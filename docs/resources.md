# Resources — asynchronous loading with a kept worker

Status: design page for the resource system (feuille de route step 2).
The first slice (GLB models + textures, one kept std.tasks worker, chunked
send on the main thread) implements the sections marked [slice 1].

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

Every resource gets a generational id, the same scheme as GPU models and
textures: `(generation << 16) | (slot + 1)`. A stale id (old generation)
is refused after the slot is reused. Ids are allocated by the registry in
request order, so the activation order is deterministic by construction.

## Registry and states

The registry is a main-thread value (Blood has no mutable globals) held by
the game next to its other world state:

```blood
let res = sang.core.resources.resource_registry_new()
// per frame:
sang.core.resources.resource_poll(mut res, send_budget_bytes)
```

States, one per resource:

| State | Meaning |
|-------|---------|
| `Requested` | queued for the worker, not started yet |
| `Reading` | worker is reading the file |
| `Decoded` | worker finished parse/decode, result in flight |
| `ReadyToSend` | payload on the main thread, waiting for send budget |
| `Sending` | chunked send to the GPU host in progress |
| `Active` | registered, usable for drawing |
| `Error` | detailed error recorded (see below) |
| `Released` | freed, slot reusable with a new generation |

## Dependencies

A model can depend on textures (glTF baseColor). The registry records the
dependency model -> texture ids; a model only reaches `Active` when all its
textures are `Active` too. Textures are requested first (they are smaller),
so in practice models activate right after their textures. [slice 1: the
dependency is recorded and enforced; the demo scene uses embedded textures.]

## Per-frame send budget

The main thread never sends more than `send_budget_bytes` per frame to the
GPU host (default 1 MiB, tunable per call). The send is chunked: vertices,
indices, materials and texture levels are pushed as slices through the
generic C array API (`sang_gpu_array_push`), so a 60 MB texture chain is
spread over as many frames as the budget requires. Registration (the moment
the resource becomes `Active`) happens only when every byte is sent, in
request order. [slice 1]

## Worker model [slice 1]

Exactly ONE `std.tasks` worker, kept alive for the whole session:

```blood
let req = std.sync.Channel.new<sang.render.ResourceRequest>(8u64)
let res = std.sync.Channel.new<sang.render.ResourceResult>(8u64)
scope {
    let t = fork { sang.core.resources.resource_worker_loop(req, res) }
    // ... game loop: sang.core.resources.resource_request(mut registry, ...),
    //     sang.core.resources.resource_poll(mut registry, budget) ...
    let _ = sang.core.resources.resource_shutdown(mut registry)   // sends Stop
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

Communication is two MPMC channels (request, result). The worker processes
requests one at a time (single worker), so results come back in request
order; the registry still re-orders by request id before activating, which
makes the order deterministic even when the worker pool grows later.

## Cancellation

`sang.core.resources.resource_cancel(mut registry, id)` marks a resource cancelled: if the
worker has not started it, the request is dropped; if a payload is in
flight, it is discarded on arrival; if it is `Sending`, the staged arrays
are freed. Cancellation never blocks the main thread. [slice 1: cancel
before/during send; worker-side cancel of an in-flight read arrives with
the next request.]

## Errors

Every failure is data, not a trap: `ResourceError { kind, message }` with
kinds `Io`, `Glb`, `Decode`, `Gpu`, `Cancelled`. The registry keeps
the error with the resource id; `sang.core.resources.resource_error(registry, id)`
returns it. The worker wraps every step in try/catch and reports the error
through the result channel. [slice 1]

## Statistics

`sang.core.resources` exposes `resource_bytes`/`resource_count`/`resource_state`
for per-state counts; the demo prints aggregate stats including total bytes
read, bytes sent, mean and worst load time (worker clock), and the worst
frame time observed while sending. Printed by the demo as
`resload.stats ...` lines. [slice 1]

## Synchronous mode

`sang.render.resource_load_sync(path, id)` does the whole pipeline on the
calling thread (same code path as the worker, minus the channels) and
registers immediately. Since V1.7 the synchronous loader pipeline
(`resource_load_one`, `resource_load_sync`, `ResourceRequest`,
`ResourceResult`, `PendingTexture`, `SyncLoad`, `RES_*`, `res_assign_slots`)
lives in `sang.render`; the async registry (`ResourceRegistry`,
`resource_request`, `resource_poll`, `resource_state`, the worker loop and hot reload)
lives in package `sang.core.resources` since V1.9. Its 15 tests move to
`sang.host_tests` because they provide `GpuHostLive`. Documented gap: the
registry still uploads GLB models and textures through `GpuHost` and
`sang.render` staged APIs, so `sang.core.resources` depends on
`sang.core.render_api`, `sang.render` and `math` instead of being GPU-free.
Tests and headless captures use it; the async demo compares
its final image against the sync one byte for byte. [slice 1]

## Decisive measurement [slice 1]

`examples/resload` loads the five GLB models of `assets/models/`
(~1.7 MB) into a headless scene, twice: sync (all on the main thread) and
async (kept worker + chunked send, 1 MiB/frame budget). It records per-frame
times around the loading window and prints the worst frame of each run and
`resload.stats`. Target: the async worst frame stays within 2 ms of the
baseline frame time, while the sync run shows the full load hitch. Final
offscreen captures of both runs must be byte-identical.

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
