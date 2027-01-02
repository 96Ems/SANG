# Resources — asynchronous loading with a kept worker

Status: design page for the resource system (feuille de route step 2).
The first slice (GLB models + textures, one kept std.tasks worker, chunked
send on the main thread) implements the sections marked [slice 1].
Source: `sang/core/resources/resources.blood` (package `sang.core.resources`,
namespace `sang.core.resources`). The synchronous loader and the shared
packet formats live in `sang/render/resource_loader.blood` (package
`sang.render`). Tests: `sang/host_tests/resources_tests.blood` (15 tests,
alongside the reload tests). Hot reload on top of the registry is documented
in `docs/api/reload.md`.

Both rigged GLBs (skin and animation clips, with embedded base-color
textures) and static GLB scenes (no skin, no animation, untextured) load
through the same pipeline. A static model arrives with an empty palette
and is submitted with `gpu_submit_static_instance`; `glb_load_scene` keeps
its explicit refusal of textures for static scenes.

## Goals

- Never block the main thread on file I/O, GLB parsing, image decoding or
  mipmap generation: a loaded scene must not add more than 2 ms to any frame
  while its models stream in.
- Deterministic activation order: resources become active in request order,
  regardless of how fast each load finishes.
- No data races: the worker and the main thread never touch the same memory
  without a channel or an atomic in between.
- Clean shutdown: the worker is joined and every channel released.
- A synchronous mode always available for tests and captures, with
  pixel-identical rendering once everything is loaded.

## Stable identifiers

Every resource gets a sequential id (`next_id` starts at 1 in a fresh
registry). A stale id is refused after the entry is released. Ids are
allocated by the registry in request order, so the activation order is
deterministic by construction.

## Registry and states

The registry is a main-thread value (Blood has no mutable globals) held by
the game next to its other world state:

```blood
let reg = sang.core.resources.resource_registry_new()
// when issuing a load (returns the resource id, or 0 if the request
// channel is full — retry next frame, it never blocks):
let id = sang.core.resources.resource_request(mut reg, req, path)
// per frame:
let _ = sang.core.resources.resource_poll(mut reg, res, send_budget_bytes)
```

States are plain `u64` constants from package `sang.render`, one per
resource:

| Constant | Value | Meaning |
|----------|-------|---------|
| `RES_REQUESTED` | 0 | queued for the worker, not started yet |
| `RES_READY` | 1 | worker finished parse/decode, payload received on the main thread |
| `RES_SENDING` | 2 | chunked send to the GPU host in progress |
| `RES_ACTIVE` | 3 | registered, usable for drawing |
| `RES_ERROR` | 4 | failure recorded (see below) |
| `RES_RELEASED` | 5 | freed or cancelled, id is stale (unmanaged entries) |
| `RES_PENDING` | 6 | declared by `resource_request_zone`, waiting for the residency plan (managed entries) |

`resource_state(reg, id)` returns the state (an unknown id reads as
`RES_RELEASED`). `resource_model_id(reg, id)`, `resource_palette(reg, id)`
and `resource_tex_ids(reg, id)` read the active GPU handles for drawing.

## Dependencies

A model can depend on textures (glTF baseColor). The registry records the
dependency model -> texture ids (`resource_tex_ids`); a model only reaches
`ACTIVE` when all its textures are `ACTIVE` too. Textures are requested first
(they are smaller), so in practice models activate right after their
textures. [slice 1: the dependency is recorded and enforced; the demo scene
uses embedded textures.]

## Per-frame send budget

The main thread never sends more than `budget_bytes` per `resource_poll` call
to the GPU host (default in the demo: 256 KiB, tunable per call).
`resource_poll(mut reg, res, budget_bytes)` drains up to 4096 worker results,
then sends payload bytes in chunks in request order; it returns the number of
bytes sent in this call. Vertices, indices, materials and texture levels are
pushed as slices through the generic C array API (`sang_gpu_array_push`), so
a 60 MB texture chain is spread over as many frames as the budget requires.
Registration (the moment the resource becomes `ACTIVE`) happens only when
every byte is sent, in request order. [slice 1]

## Worker model [slice 1]

Exactly ONE `std.tasks` worker, kept alive for the whole session:

```blood
let req = std.sync.Channel.new<sang.render.ResourceRequest>(8u64)
let res = std.sync.Channel.new<sang.render.ResourceResult>(8u64)
scope {
    let t = fork {
        try { sang.core.resources.resource_worker_loop(req, res)? } catch { std.sync.ChannelClosed { .. } => {} }
    }
    // ... game loop: sang.core.resources.resource_request(mut reg, req, path),
    //     sang.core.resources.resource_poll(mut reg, res, budget) ...
    sang.core.resources.resource_shutdown(reg, req)   // sends RES_REQ_STOP
    let _ = std.tasks.Task.join(move t)
    std.sync.Channel.release(move req)
    std.sync.Channel.release(move res)
}
```

The worker borrows the channels from the enclosing scope (proven by probe:
fork + channel + `std.sys.Fs.read` inside the worker + clean join).
`std.sys.Fs` is a shareable service, so file reads happen off the main
thread. The worker does: read bytes -> `glb_parse` -> scene build ->
`gpu_model_build*` (vertex packing) -> bounds, or for textures
`gpu_tex_decode` -> packed mip chain. All of these are pure functions.
The main thread only receives finished payloads and sends them to the GPU
host in chunks. GPU host calls (FFI) never happen in the worker.
`resource_worker_loop` needs `std.sys.Fs` and fails with
`std.sync.ChannelClosed` when a channel is closed under it; it returns when it
receives `RES_REQ_STOP` or sees a closed request channel.

Communication is two MPMC channels (request, result). The worker processes
requests one at a time (single worker), so results come back in request
order; the registry still re-orders by request id before activating, which
makes the order deterministic even when the worker pool grows later.

## Cancellation

`sang.core.resources.resource_cancel(mut reg, id)` returns `true` when the
resource was still pending: if the worker has not started it, the request is
dropped; if a payload is in flight, it is discarded on arrival; if it is
`SENDING`, the staged arrays are freed. The entry becomes `RELEASED` with
error `RES_ERR_CANCELLED`. It returns `false` for an unknown id or an entry
already `ACTIVE`, `ERROR` or `RELEASED`. Cancellation never blocks the main
thread. [slice 1: cancel before/during send; worker-side cancel of an
in-flight read arrives with the next request.]

## Errors

Every failure is data, not a trap: the registry stores an error kind
(`u64`) and a message (`str`). Kinds are constants in package `sang.render`:

| Constant | Value |
|----------|-------|
| `RES_ERR_NONE` | 0 |
| `RES_ERR_IO` | 1 |
| `RES_ERR_GLB` | 2 |
| `RES_ERR_DECODE` | 3 |
| `RES_ERR_GPU` | 4 |
| `RES_ERR_CANCELLED` | 5 |

`sang.core.resources.resource_error(reg, id) -> (u64, str)` returns the kind
and message (unknown id: `(RES_ERR_NONE, "")`). The worker wraps every step
in try/catch and reports the error through the result channel; a failed
entry moves to `RES_ERROR` and the message is kept for the game to display.
[slice 1]

## Statistics

`sang.core.resources.resource_bytes(reg) -> (u64, u64)` returns
`(bytes_read, bytes_sent)`; `resource_count(reg)` is the number of entries
the registry has allocated and `resource_state(reg, id)` the per-resource
state. The demo prints aggregate stats including bytes read and sent, mean
and worst load time (worker clock), and the worst frame time observed while
sending, as `resload.result ...` and per-model `resload.model ...` lines.
[slice 1]

## Synchronous mode

`sang.render.resource_load_sync(path, id, base_level)` does the whole pipeline on the
calling thread (same code path as the worker, minus the channels) and
registers immediately through the one-shot upload APIs. It returns
`SyncLoad { err: u64, message: str, model_id: u64, tex_ids: Vec<u64>, palette: Vec<math.Mat4> }`
(`err == RES_ERR_NONE` on success, otherwise `message` explains the failure).

Quality variants: `base_level` (0 = full quality, the default) skips the
first mip levels of every texture of the model, bounded by each chain so a
1x1 texture keeps its last level. The staged chain is the exact byte tail of
the full chain (copied, never re-encoded), so level 0 stays bit-identical and
`gpu_texture_register_staged` accepts the smaller chain unchanged. The async
path carries the same level: `resource_request_level` stamps it on the request
and `ResourceEntry.base_level` keeps it across re-emissions and hot reload.
Measured on `assets/models/goblin.glb`: 5460 bytes of texture chains at level 0,
1364 at level 1, 340 at level 2.
`PendingTexture` keeps the source dimensions of the full chain (`src_width`,
`src_height`, `src_levels`) before the truncation, so the residency quality
policy can project the exact chain size of every level (review B4).
Since V1.7 the synchronous loader pipeline (`resource_load_one`,
`resource_load_sync`, `ResourceRequest`, `ResourceResult`,
`PendingTexture`, `SyncLoad`, `RES_*`, `res_assign_slots`) lives in
`sang.render`; the async registry (`ResourceRegistry`, `resource_request`,
`resource_poll`, `resource_state`, the worker loop and hot reload) lives in
package `sang.core.resources` since V1.9. Its 15 tests moved to
`sang.host_tests` because they provide `GpuHostLive`. Documented gap: the
registry still uploads GLB models and textures through `GpuHost` and
`sang.render` staged APIs, so `sang.core.resources` depends on
`sang.core.render_api`, `sang.render` and `math` instead of being GPU-free.
Tests and headless captures use it; the async demo compares its final image
against the sync one byte for byte. [slice 1]

MASK base-colour textures add synthetic `PendingTexture` indices, one per
(source texture, exact 24-bit cutoff) pair. Materials with the same pair share
a variant; different cutoffs never share one. The original index and chain are
kept when an OPAQUE base colour or another map still references them, and are
dropped otherwise. `tex_ids` and `resource_tex_ids` include these
synthetic indices, with zeroes in unused gaps. Staged registration adjusts an
independent copy, so synchronous and progressive loads consume the same
worker result and produce identical pixels and logical slots. Non-MASK textures
use `GPU_TEX_ALPHA_ORIGINAL` and remain byte-identical. Quality levels compose
with the variants: the mip truncation happens first in the loader and each
variant clones the already-truncated chain, so a `base_level` load registers
variant textures with the truncated dimensions and a coverage adjustment
computed from the truncated base level (test: MASK variants at quality level
1 keep coverage and dimensions).

Direct uploads can call
`gpu_model_bind_alpha_textures(data, original_ids)`, which returns the bound
model plus the owned synthetic ids; release that second list with
`gpu_free_textures`. Original ids remain caller-owned. With no MASK base
colour the variant list is empty and the pure bind is used unchanged.

## Decisive measurement [slice 1]

`examples/resload` loads the five GLB models of `assets/models/`
(~1.7 MB) into a headless scene, twice: sync (all on the main thread) and
async (kept worker + chunked send, 1 MiB/frame budget). It records per-frame
times around the loading window and prints the worst frame of each run and
`resload.result ...`. Target: the async worst frame stays within 2 ms of the
baseline frame time, while the sync run shows the full load hitch. Final
offscreen captures of both runs must be byte-identical. The demo defaults to
a 256 KiB send budget and also prints byte-identity comparison instructions
(`cmp out/resload-sync.rgba out/resload-async.rgba`).

## Measured results (reference machine, shared load 4-7)

`examples/resload` loads the five GLB models of `assets/models/` (13.2 MB of
decoded payloads, including one 5.9 MB mip chain):

| Mode | Worst frame | Worst poll | Poll average | Load spread |
|------|-------------|------------|--------------|-------------|
| sync | 117-231 ms (frame 0) | — | — | 1 frame |
| async, 1 MiB/frame | 4.7-7.4 ms | 3.0-6.6 ms | 61 µs | 439-1076 frames |
| async, 256 KiB/frame | 2.9 ms | 1.5 ms | 28 µs | 478 frames |
| async, 64 KiB/frame | 3.0 ms | 1.1 ms | 32 µs | 432 frames |

- Target met at 64-256 KiB/frame: **no poll ever exceeded 2 ms** (0 polls
  over 2 ms in the traces), worst poll 1.1-1.5 ms, average ~30 µs, while
  sync hitches 117-231 ms on the loading frame. The per-frame send work is
  strictly bounded by the budget (a memcpy of at most budget bytes and a
  handful of FFI calls).
- The 1 MiB budget exceeds the target on cold buffers: the cost scales with
  the bytes copied per frame (first-touch page faults dominate on a loaded
  machine). 256 KiB is the demo default.
- All captures (sync and async, every budget, repeated runs) share the same
  SHA-256 `3b0a017b5b5130d0e9cc4c06265dbae73c2ea3214ad8a8aaafdeb79c54b89d50`:
  rendering is byte-identical once loaded.
- `bytes_sent == bytes_read` (13194788) in every async run: the send
  accounting is exact.
- Note on `sang_gpu_array_push`: the C symbol returns 1 on success, not the
  item count — callers advance by the requested count.


## Textures and normal maps

The worker decodes base-color textures as sRGB and normal maps as linear data
(renormalized mips, Toksvig alpha). Static GLB scenes go through the strict
textured loader (`glb_load_scene_textured`): real UVs, tangents and
base-color/normal textures are staged into the same rigid GPU model as
procedural decor; rigged groups use the same slot pool. The main thread
registers staged textures with their normal flag and streams tangents and
per-material normal parameters alongside vertices, indices, materials and
slots.

## Residency core (roadmap point 14)

`sang/core/resources/residency.blood` is a pure, deterministic core (no GPU, no file, no clock) that decides what to load, keep, cancel and free for streamed assets, from per-zone priorities, RAM and VRAM sizes and budgets. `residency_plan` applies the decisions to the core and returns them (`ResidencyPlan { refused, load, keep, cancel, free }`); the caller executes them against the registry. After a non-refused plan the software counters satisfy `ram_used <= ram_budget` and `vram_used <= vram_budget`; when the strict minimum (pinned + current zone + warm in-flight or resident items) exceeds a budget the plan refuses with a typed reason instead of freeing what is in use or churning load/free at a zone edge; counter sums are checked too, so an overflowing budget arithmetic (two items of 2^63 bytes) is a typed refusal, never a trap. The current zone is mandatory, the preload zone (the next zone) is best-effort with the leftover budget, pinned items are never cancelled nor evicted, and a zone that stops being current or preload stays warm for `hysteresis_ticks` ticks and counts in the strict minimum while warm, so a player on a zone edge does not oscillate load/free (the budget always wins over warmth). Once the player has stayed in the current zone for `hysteresis_ticks` ticks, warm items of the other zones stop counting and become evictable, so the current zone always finishes loading at the latest `hysteresis_ticks` ticks after entering it; a refusal caused only by warm items is temporary (`WarmRam`/`WarmVram` with `wait_ticks`) rather than definitive. Eviction follows GreedyDual-Size (Cao and Irani, USITS 1997) with `h = cost / size * 1024 + L`, ties by zone priority then id. Budgets are software byte counters because WebGPU exposes no memory budget. Tests: `sang/core/resources/residency_tests.blood` (seeded trace included); API: `docs/api/residency.md`.

The registry adds an automatic quality policy, off by default (`ResourceRegistry.quality_max` 0): when enabled, `resource_poll_resident` lowers mandatory entries one quality level while the hard VRAM minimum exceeds the budget (up to `quality_max`) instead of refusing, and raises one back only with `quality_margin` bytes of headroom, so an over-tight budget loads at reduced quality and a still over-tight one keeps the definitive typed refusal. Projections (review B4) keep the geometry bytes (`ResourceEntry.geom_bytes`) and move only the texture chain, at its exact measured per-level size (`ResourceEntry.chain_by_level`, measured at accept from the loader source dimensions kept on `PendingTexture`; quarter/times-4 heuristic before the first accept), so a texture-less model is never reloaded for nothing and a budget too tight for every level combination refuses immediately instead of churning reloads. The measured payload replaces the projection on accept; a quality change re-loads the entry, except that a visible (ACTIVE) entry is never re-leveled (review B3): its level and GPU id stay frozen while displayed and an over-tight budget shows the definitive readable refusal. Tests: the quality policy tests in `sang/host_tests/residency_tests.blood` (texture-less cyborg-rig, single-texture goblin, mixed CesiumMan).

## Registry wiring (roadmap point 14)

The residency core drives the registry through three entry points (`sang/core/resources/resources.blood`):

- `resource_request_zone(reg, core, path, zone, ram, vram, cost)` declares a managed entry in `RES_PENDING` and declares the item in the core with size estimates; nothing is sent to the worker yet.
- `resource_poll_resident(reg, core, req, res, budget_bytes)` drains results, syncs the core with the registry states, runs one `residency_plan` and applies it: `load` ids are sent to the worker (a revived `RES_RELEASED` managed entry returns to `RES_PENDING` first), `cancel` and `free` ids go through `resource_release`, then payload bytes are sent within `budget_bytes` exactly like `resource_poll`. On a typed refusal nothing is requested or freed, an in-progress send finishes, and `reg.last_refusal` carries the reason (1 RAM, 2 VRAM, 3 temporary warm RAM wait, 4 temporary warm VRAM wait) with `reg.last_refusal_wait` the ticks after which a temporary refusal is guaranteed to clear.
- `resource_release(reg, id)` frees the GPU model and textures and drops the CPU payload; managed entries (zone != 0) return to `RES_PENDING` so the plan can request them again (revival), unmanaged entries become `RES_RELEASED` (stale id). It also clears `model_id`, so a released id never hands out a stale GPU handle.

The core is synced with the registry on every poll: `ACTIVE` entries are marked loaded, `ERROR` entries release their reservation, `RELEASED` and `PENDING` entries are forgotten (`residency_forget`), and the measured payload bytes (`payload_bytes`, pushed once per entry via `bytes_synced`) replace the declared estimates with `residency_resize`. Only `RES_REQUESTED` entries accept a worker result, so late or duplicate results of revived entries are dropped; each emission also stamps a `generation` (entry, request and result field) and a result whose generation is not the current one of the entry is dropped, so a late result of a cancelled emission can never serve stale content after a new demand of the same id. An application that never calls `resource_poll_resident` keeps `resource_poll` behavior exactly; `reload_poll` now reuses `resource_release` for its swap and error paths.

Proofs on the reference machine (host tests on the software GPU host): the old+new zone peak measures 658384 bytes, exactly the budget, with the old zone usable throughout the transition; 100 zone round-trips at a one-zone budget peak at 354752 bytes (the budget) with `bytes_read` == `bytes_sent` == 33222832 and every RAM/VRAM counter back exactly to baseline; from round 2 on, each round is additionally compared to its same-parity baseline (RAM/VRAM counters, live GPU counts, registry entries and internal Vec sizes), not only the final state; a refused array creation mid switch keeps the old zone active, preserves the error kind, GPU code and message, and leaks nothing; a cancelled in-flight load drops its late result. VRAM is software accounting only (WebGPU exposes no memory budget).

Failed managed loads are retried a bounded number of times
(`RESIDENCY_MAX_ATTEMPTS`, 3) with a growing wait in ticks driven by the
core (`residency_mark_retry`: `retry_at = tick + failures`, never the
clock); the plan does not re-request a definitively failed item
(`resource_failed_final`, reason kept in `resource_error`, so the application
can display the failure to the player), which removes the per-tick retry loop. `resource_release` resets the retry state and
restarts the lifecycle.


