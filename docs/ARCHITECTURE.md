# SANG Architecture

## Overview

SANG is a Blood workspace of 73 members (`workspace.blood`): 39 library
packages under `sang/` (namespaces `sang.*`, each folder with its own
`package.blood`; no package is named `sang` since V1.I removed the old
monolith), the standalone physics packages `sang_physics` and
`sang_physics/queries`, four executable program packages (`viewer/` ->
`sang_viewer`, `cli/` -> `sang_cli`, `editor/` -> `sang_editor`, `mcp/` ->
`sang_mcp`), eighteen example packages under `examples/` (`minimal` is the
pure witness package) and ten vendored dependencies under `vendor/` (`abi`,
`image`, `math`, `ui`, `ui.authority`, `ui.doc`, `ui.handoff`,
`ui.render_plan`, `ui.tokens`, `verify`).

The library packages cover the core timing, input, save, task and host
contracts (`sang.core.*`), glTF and texture assets (`sang.assets.*`), audio
(`sang.audio.*`), platform FFI hosts (`sang.platform.*`), rendering
(`sang.render`), text scenes and cinematics (`sang.scene.*`), collision and
movement (`sang.collision`, `sang.move.controller`), navigation, procedural
generation, particles, IK and visual physics (`sang.nav.grid`,
`sang.env.*`, `sang.anim.ik`, `sang.physics.visual`), profiling tools
(`sang.tools.*`), filming and capture (`sang.film`), game proofs
(`sang.proofs`) and host-dependent tests (`sang.host_tests`). Rigid-body physics lives in `sang_physics` and
`sang_physics.queries`.

A game consumes SANG as a workspace dependency and owns the main loop, the
window and the game state. Blood 0.0.30, release builds on the reference
machine (dev builds fail there with a TLS error).

Repository layout: `sang/` holds the library packages only (no root package;
the monolith was removed in V1.I). `sang/collision/` is the pure
static-geometry package (2D XZ + 3D solids, no FFI). Assets live under
`sang/assets/` (gltf, textures, audio), core packages under `sang/core/`
(time, serialize, io, input, base, platform_api, render_api, resources,
tasks), pure audio packages under `sang/audio/` (core, procedural, spatial),
FFI hosts under `sang/platform/` (audio, gpu, window, input), the renderer
under `sang/render/`, scenes under `sang/scene/`, tools under `sang/tools/`,
proofs under `sang/proofs/` and host tests under `sang/host_tests/`.
`examples/` are runnable boards and benchmarks, `viewer/` is the model
viewer, `cli/` is the scene command tool, `editor/` is the visual scene
editor and `mcp/` is the separate stdio MCP scene server. `vendor/` holds
the vendored dependencies, `scripts/` the build and verification entry
points (scripts/blood wrapper, verify, benchmark), `docs/` this document,
the API reference (docs/api/) and the benchmarks (docs/BENCHMARKS.md).

## Layers

~~~
+---------------------------+
|  Game (your code)          |  main loop, game state, input mapping
+---------------------------+
|  Editor (editor/, pkg      |  visual scene editor v0: anthracite/red workspace bar
|  sang_editor)              |  (Scene active; future disabled), resizable panels, tool
|                            |  rail + object list, 3D viewport (anchor circle + projected
|                            |  XYZ gizmo), free edit camera separate from the scene
|                            |  camera, modal G/R/S tools, draggable inspector fields,
|                            |  inline color picker, ambient/light controls, thumbnail
|                            |  palette, persistent scene notes, findings, message box,
|                            |  export, EV_TEXT (InputKind.Text) keyboard path
+---------------------------+
|  MCP server (mcp/,         |  separate stdio JSON-RPC agent boundary: rooted
|  sang_mcp)                 |  read/check, stateless SceneOp proposal, explicit
|                            |  confirmed atomic apply, modern 2026-07-28 + legacy
|                            |  2025-11-25, no editor panel/ACP
+---------------------------+
|  SANG library packages     |  no root sang package since V1.I
|  -------------------------|
|  minimal (examples/)       |  deterministic 60 Hz witness EngineState (no UI/GPU/
|                            |  audio/render in package deps); test_deps sang.render,
|                            |  math for the camera test
|  sang.core.base            |  deterministic hash helpers
|  sang.core.time            |  fixed clock, FRAME_NS/FIXED_DT/TICKS_PER_SECOND
|  sang.core.serialize/io    |  save envelope codec (pure) + atomic files and save
|                            |  folders (io declares caps [.Fs])
|  sang.core.tasks           |  explicit chunk tickets, work stealing, ordered
|                            |  bit-exact reductions
|  sang.core.input           |  pure InputEvent, actions, mouse, gamepad, interaction
|  sang.core.platform_api    |  pure host contracts AudioHost, OggHost, CpuScope
|  sang.core.render_api      |  pure GPU contracts: GpuHost, descriptors, GpuCommands,
|                            |  layout structs and constants
|  sang.core.resources       |  resource registry, async loading, hot reload
|                            |  (documented render/GPU coupling gap; 15 tests in host_tests)
|  sang.assets.gltf          |  pure glTF/GLB parser, clips, poses, CPU skinning,
|                            |  materials, textures metadata, glb_dress
|  sang.assets.textures      |  image decode, mipmaps, normal maps, tangents, PNG encoder
|  sang.assets.audio         |  WAV, Ogg Vorbis wrapper, AudioClip, AUDIO_SAMPLE_RATE
|  sang.audio.core           |  offline engine, 32-voice mixer, real-time thread side,
| sang.audio.procedural      |  reverb; synthesis, envelopes, loop wrap, WAV bytes
|  sang.audio.spatial        |  occlusion from CollisionWorld and AudioOccluder
|  sang.film                 |  generic filming/capture: FilmPlan/FilmSession, film.json,
|                            |  48 kHz stereo audio.wav (11 tests)
|  sang.platform.audio       |  FFI host: ALSA/WASAPI device, Ogg decoder, cpu_scope
|                            |  registry; layers AudioHostLive, OggHostLive, CpuScopeLive
|  sang.platform.gpu         |  FFI host: wgpu-native RHI gpu_rhi.c, GpuHostC,
|                            |  GpuHostLive
|  sang.platform.window      |  FFI window pre-pass hook gpu_window_*.c/.h,
|                            |  WINDOW_PREPASS_ABI
|  sang.platform.input       |  FFI host: gamepad C layer, GamepadHost extern service,
|                            |  host input adapters
|  sang.render               |  pure renderer: GPU pipeline, HDR, water, shadows, post,
|                            |  textures, cameras, ModelTransform, WGSL shaders,
|                            |  glb_render/glb_gpu/mesh/mouse_host, resource_loader,
|                            |  proc_batch
|  sang.collision            |  pure static world: collider Vec + dense grid, XZ + 3D
|                            |  layers, GroundField height grid
|  sang.move.controller      |  kinematic capsule controller: move-and-slide, gravity,
|                            |  jump, slopes, stairs, surfaces, query_adapter
|  sang.nav.grid             |  A* grid navigation, flow fields
|  sang.env.procgen          |  deterministic terrain and surface-grid generation
|  sang.env.particles        |  aura emitter helpers (FxSprite/FxDecal)
|  sang.anim.ik              |  body_contact, weapon_contact, rig_points
|  sang.physics.visual       |  visual debris and corpse death slide
|  sang.tools.profiler_cpu   |  CPU scope API and DebugState metrics (CpuScope)
|  sang.tools.profiler_gpu   |  pure GPU timing percentile statistics
|  sang.proofs               |  replay/fingerprints/crash minimization, prefix exploration, walk bot
|  sang.scene, .ops, .check, |  text scene format 1/2, canonical parser/writer,
|  .runtime, .cine,          |  reversible edits, validation/repair rules, pure plans,
|  .cine.check, .render      |  cinematic tracks/evaluation/controls, shared render path
|  sang.host_tests           |  host-dependent resource/reload/GPU/glTF/texture/engine
|                            |  and audio-cost tests (242)
|  sang_physics, .queries    |  deterministic 3D rigid bodies + queries
+---------------------------+
|  FFI C sources             |  all SANG C sources live under sang/platform/*:
|                            |  audio: audio_host.c, audio_alsa.c (Linux),
|                            |  audio_device_wasapi.c (Windows), ogg_vorbis.c,
|                            |  cpu_scope.c/.h, audio_device.h (vendored libogg/
|                            |  libvorbis for Windows); gpu: gpu_rhi.c; input:
|                            |  gamepad_host.c + gamepad_linux.c/win.c + gamepad.h;
|                            |  window: gpu_window_linux.c/win.c + gpu_window.h.
|                            |  The *_none.c files (audio_device_none.c,
|                            |  gamepad_none.c, gpu_window_none.c) are documented
|                            |  stubs not compiled by any package manifest.
|                            |  sang.scene.render exports only the Blood
|                            |  @export("sang_gpu_frame") hook.
+---------------------------+
|  Vendored dependencies     |  abi, image, math, ui, ui.authority, ui.doc,
|                            |  ui.handoff, ui.render_plan, ui.tokens, verify
+---------------------------+
|  Host platform             |  Linux (Vulkan, ALSA) and Windows (Direct3D 12,
|                            |  WASAPI) via wgpu-native
+---------------------------+
~~~

## Path of a frame

1. **Input**: the host delivers raw events; `sang/core/input/mouse.blood`
   derives mouse state, `sang/core/input/gamepad.blood` holds gamepad state
   (polled through `sang.platform.input.GamepadHost`), and the game maps
   inputs to actions (`sang/core/input/actions.blood`). Host event adapters
   live in `sang/render/mouse_host.blood` and
   `sang/platform/input/input_host.blood`.
2. **Simulation**: `advance_fixed()` (`sang/core/time/fixed_clock.blood`)
   converts elapsed time into a bounded number of fixed 60 Hz steps
   (`sang.core.time.FIXED_DT`); each step calls the game tick, which uses the
   minimal witness `EngineState` primitives (`examples/minimal`) and the
   physics modules.
3. **Animation and CPU submit**: the game advances clip time and evaluates
   poses (`glb_rigged_scene_pose_clip_at`, `sang/assets/gltf/glb.blood`; GPU
   skinning does the blending in the vertex shader,
   `sang/render/gpu_skin.blood`), then submits instances between
   `gpu_begin_frame()` and the flush — per instance
   (`gpu_submit_static_instance` / `gpu_submit_instance`) or per batch of one
   model (`gpu_submit_static_instances` / `gpu_submit_instances`). Measured on
   the reference machine: ~14-15 us per skinned pose (cyborg-rig, 48 joints),
   ~74-94 ns per statically submitted instance single vs ~17-24 ns batched
   (3.5-4.8x faster on static scenes; no significant win on skinned
   characters, where pose evaluation dominates).
4. **Rendering**: the game sets camera uniforms and presents
   (`ui.Window.flush`). The renderer runs either the simple forward path
   (`sang.render.gpu_set_view_proj`, one directional light) or the HDR deferred
   path (`sang.render.gpu_hdr_*`: shadow, gbuffer, ssao, lighting, planar water
   reflection/refraction (opt-in), water mesh/fullscreen composite, reflect,
   fx, bloom, composite, fxaa, upscale). The 3D pass encodes before the UI HUD
   on the same encoder — no CPU readback, no per-frame image upload. Real GPU
   timestamps are readable through
   `sang.render.gpu_timing_read`/`gpu_timing_pass_ns` on the HDR path; the
   simple forward path reports `cpu_only`.
5. **Audio**: the game triggers sounds;
   `sang/audio/core/audio_rt.blood` drives `sang/audio/core/audio_mix.blood`
   in the device thread, one call per block (see Audio architecture).

At crowd scale the CPU submit crossed 464 native C calls per frame before
batching, 94 percent of them HostArray staging operations (measured with a
temporary instrumented build, audit section c).

## Determinism

The simulation layer (minimal witness EngineState, `sang.core.time`,
`sang.collision`, `sang.env.procgen`) and the `sang_physics` rigid-body
package are fully deterministic:

- Fixed 60 Hz timestep — no variable delta time in simulation.
- `same_state()` compares state bits for replay verification.
- `sang/proofs/replay.blood` proves it: per-step fingerprint chains, replay
  comparison with the first diverging tick, and minimized crash replays (same
  build and platform; cross-platform bit-exactness is not claimed).
- `sang/env/procgen/procgen.blood` generates terrain from integer seeds.
- `sang/scene/cine/scene_cine.blood` evaluates a format 2 cinematic purely at
  time t (no wall clock, no network): same scene and t give bit-identical
  state, pause holds time, and immediate finish reaches the same final state
  as full playback (checked with bitwise state comparison, including the 24 s
  street scene).
- Catch-up is bounded; excess time is dropped, never spirals.
- `sang.core.tasks` splits bounded CPU passes into explicit contiguous
  tickets (lo, len) claimed dynamically by `std.tasks`; results stay in ticket
  order and `par_reduce` combines ticket partials sequentially in ticket
  order, so it matches the sequential chunked reference `reduce_seq`
  bit-for-bit across worker counts (1, 2, 4, 8) and repeats, for u64 hashes
  and ordered f32 sums alike. The Deterministic scheduler path is probed by
  `examples/tasks_probe --deterministic`.

Rendering is not bit-deterministic across GPUs, but the simulation that
drives it is. Parallel pose evaluation (std.tasks.par_map) was measured
bit-identical to the sequential evaluation on the same inputs (audit
section f.4).

## C / Blood boundary

C (C23) holds what needs a native handle or a thread boundary, and is
exposed to Blood via FFI:

| C file | Role | FFI symbols |
|---|---|---|
| sang/platform/gpu/gpu_rhi.c | Execution layer over wgpu-native: creates objects from descriptors, replays command buffers; the only file that names wgpu-native (extern service GpuHostC + layer GpuHostLive in sang.platform.gpu) | sang_gpu_* |
| sang/platform/window/gpu_window_linux.c / gpu_window_win.c / gpu_window_none.c | Pre-pass hook of the window system, behind gpu_window.h (in sang.platform.window) | none |
| sang/platform/audio/audio_host.c | Lock-free rings, clip memory, null mode, device-loss state machine; hands blocks to the Blood mixer | sang_audio_* |
| sang/platform/audio/audio_alsa.c | Linux output and its thread, behind audio_device.h | none (calls the host) |
| sang/platform/audio/audio_device_wasapi.c | Windows WASAPI shared-mode output and its thread, behind audio_device.h | none (calls the host) |
| sang/platform/audio/audio_device_none.c | No-output stub behind audio_device.h | none |
| sang/platform/audio/cpu_scope.c | Cross-thread CPU scope registry used by the audio host and the profiler CpuScopeLive layer | sang_cpu_scope_* |
| sang/platform/input/gamepad_host.c | Gamepad slot table, hot-plug generation, packed u64 word transport | sang_gamepad_* |
| sang/platform/input/gamepad_linux.c / gamepad_win.c / gamepad_none.c | evdev / XInput / stub gamepad backends behind gamepad.h | none (called by the host) |
| sang/platform/audio/ogg_vorbis.c | OGG/Vorbis decoding (libvorbisfile), main thread only | sang_ogg_* |

The GPU boundary is declared in sang/platform/gpu/package.blood, the window
hook in sang/platform/window/package.blood, the gamepad and sang_gamepad_*
hook declarations in sang/platform/input/package.blood, and the audio and
Ogg boundary in sang/platform/audio/package.blood. No C FFI source or link
block lives outside sang.platform.*. GpuHost is a
pure contract in sang/core/render_api, implemented by the layer GpuHostLive
over extern service GpuHostC (gpu_rhi.c). AudioHost and OggHost are pure
contracts in sang/core/platform_api, implemented by the layers AudioHostLive
and OggHostLive over the extern services AudioHostC and OggHostC; the
sang_audio_rt_* exports are thin wrappers over the pure mixer in
sang.audio.core; the CpuScope service is declared in sang.core.platform_api and
implemented by CpuScopeLive in sang.platform.audio over cpu_scope.c. The
@export("sang_gpu_frame") hook now lives in
sang/scene/render/gpu_hook.blood (package sang.scene.render) and wraps the
renderer call in provide { sang.platform.gpu.GpuHostLive } so the C pre-pass
callback needs no outer service context; sang/scene/render/gpu_bridge.blood
(package sang.scene.render) keeps the gpu_attach/gpu_detach/gpu_attached
wrappers with the WINDOW_PREPASS_ABI and GPU_HOOK_ABI link anchors. Consumers
call sang.scene.render.gpu_attach/detach; the CLI links its scene.render
dependency and references GPU_HOOK_ABI directly. The sandbox is not
disabled; C sources are compiled with the workspace's compiler wrapper
(tools/wgpu-cc). All game-facing logic — simulation, cameras, GLB parsing,
animation sampling, texture decoding and mipmaps — is pure Blood, and so
is the whole renderer. C is used only where direct hardware access (GPU,
audio device, gamepad) requires it.

Three rules keep the boundary cheap:

- **Commands are grouped.** A pass is recorded in Blood as u32 words
  (GpuCommands) and replayed by one run call, whatever the number of draws
  (measured: 1 record + 1 run per frame at crowd scale).
- **Bulk data does not cross twice.** Meshes, instances and palettes are
  handed over as slices; per-frame arrays are uploaded in one write each.
  Instance submission additionally offers batched APIs
  (gpu_submit_static_instances / gpu_submit_instances) that push a whole
  model's instances in one call — measured 3.5-4.8x faster CPU submit on
  static scenes (50k objects: 4.18 ms -> 1.18 ms p50) with identical
  draws and bytes.
- **Objects belong to scopes.** Every GPU object is created in a numbered
  scope, and releasing a scope releases what it holds. Losing the device
  releases all.

A backend other than wgpu-native replaces gpu_rhi.c; if it does not read
WGSL, it also has to translate the shaders.

## Renderer

Blood owns the frame: which passes run, with which pipelines, what is
culled, sorted, batched and uploaded, and every shader. gpu_rhi.c holds
no shader and takes no rendering decision.

| File | Role |
|---|---|
| sang/core/render_api/gpu_host.blood | Pure contracts: GpuHost service, descriptors, format and state codes and GpuCommands; FFI implementation GpuHostC/GpuHostLive in sang/platform/gpu/gpu_host.blood |
| gpu_graph.blood | State of a frame, creation helpers, lifetime scopes, pipeline builders (GpuRenderer contract lives in sang/core/render_api/contracts.blood) |
| gpu_frame.blood | Entry point of the hook, order of the passes, prewarm, offscreen capture; gpu_begin_frame clears the per-frame arrays |
| gpu_geometry.blood | Static and skinned geometry, culling, batching, shadow map, cutout |
| gpu_models.blood / gpu_skin.blood | Uploaded models, instances and palettes; single and batched submission APIs; draw and cull stats |
| gpu_state.blood / gpu_values.blood | Limits, runtime state accessors, settings and counters, input checks (contract structs live in sang/core/render_api/contracts.blood) |
| gpu_textures.blood / gpu_tex.blood / tex_image.blood | Texture objects, bind groups, image decode and mip chains |
| gpu_lighting.blood | G-buffer, deferred lighting, environment, reflections, light volume |
| gpu_water*.blood / gpu_wgsl_water.blood / gpu_water_planar*.blood | Opt-in Stylized/Realistic water after lighting: open presets, mirrored planar reflection and clipped below-water refraction with independent targets, displaced Gerstner mesh or fullscreen cartoon shading, two-phase flow, foam/currents and environment fallback; strict no-op when disabled |
| gpu_shadow.blood / gpu_pcss.blood | Shadow map, PCF and PCSS filtering |
| gpu_env.blood / gpu_bloom.blood | Environment map, sky, fog, wet surfaces; bloom pyramid |
| gpu_post.blood / gpu_effects.blood | Post-processing (SSAO, FXAA, grading, dither), bloom composite, transparent effects, render scale |
| gpu_hdr.blood / hdr_loop.blood / hdr_math.blood | HDR deferred path and its loop helpers |
| gpu_fx.blood / aura_fx.blood | Sprites, ribbons, decals, extra effects |
| gpu_timing.blood | GPU timestamp queries and percentiles (HDR path) |
| gpu_clip.blood / gpu_surface.blood | Clip planes, surface flags |
| gpu_wgsl_*.blood | Shaders |

The files in the table above live in sang/render/ (package sang.render,
namespace sang.render: 51 tests) together with the synchronous model loader
(resource_loader.blood), the CPU triangle batcher (proc_batch.blood), glb_gpu.blood,
glb_render.blood, mesh.blood and mouse_host.blood (host mouse adapters and
orthographic picking). The pure percentile statistics helper moved to
sang.tools.profiler_gpu; the GPU timestamp query itself stays in
sang/render/gpu_timing.blood. The pure contracts (GpuHost,
descriptors, GpuCommands, layout structs of uniforms, settings and renderer
pass state, and the GPU_* format/buffer constants) live in
sang.core.render_api (sang/core/render_api/); the C execution layer gpu_rhi.c
and its GpuHostC/GpuHostLive layer live in sang.platform.gpu
(sang/platform/gpu/); the window pre-pass hook C files live in
sang.platform.window (sang/platform/window/). sang.render depends only on the
contracts (sang.core.render_api), sang.assets.gltf, sang.assets.textures,
sang.core.base, sang.core.input, math and ui; it has no FFI and does not
depend on sang.platform.gpu. The platform host packages do not depend on each
other; sang.scene.render (sang/scene/render/gpu_bridge.blood) references
WINDOW_PREPASS_ABI and GPU_HOOK_ABI so gpu_window_*.c and the hook object
stay linked. Host GPU/glTF/texture tests live in sang.host_tests
(sang/host_tests/) and provide GpuHostLive; host mouse picking tests live in
sang.render. The scene/cinematic render path, engine conversions and sync
model loaders live in sang.scene.render (sang/scene/render/); scene.runtime
stays pure and has no renderer dependency.

## Engine budgets (sang/render/gpu_state.blood, sang/physics/visual/debris.blood, sang/physics/visual/corpse.blood)

| Budget | Value |
|---|---|
| materials | 1024 |
| vertices / indices (global arrays) | 4 194 304 / 8 388 608 |
| models | 320 |
| instances per model per frame | 256 |
| joint palette matrices per frame (all instances) | 16 384 |
| lights (HDR path) | 64 |
| textures | 64 |
| fx sprites / ribbon points / segments / decals | 4096 / 4096 / 4096 / 1024 |
| debris bodies (DEBRIS_CAP) | 128 |
| corpses (fixed reserve) | 48 |

Scale consequences, measured with examples/scale (reference machine,
loaded): 50 000 objects need 196 model slots (256 instances each), 196
instanced draws per pass, 600 000 triangles and 7.2 MB of instance upload
per frame (144 B per instance); CPU submit 4.18 ms p50 single-submit,
1.18 ms p50 batched. Animated characters are capped by the palette budget
(16384 / joints, e.g. 341 characters of the 48-joint cyborg-rig) and by
256 instances per model, whichever comes first; 340 characters submit
cleanly over 2 model slots. GPU timestamps are not wired on the simple
forward path, so these scenes report CPU times and counters (status
cpu_only); per-pass GPU times come from crowd --bench on the HDR path.

## Audio architecture

- sang.audio.core (sang/audio/core/: audio.blood, audio_mix.blood,
  audio_rt.blood, audio_reverb.blood) is the pure mixer and engine:
  audio_mix.blood is the mixer (fixed size, never allocates); two callers:
  AudioEngine (offline, calling thread) and AudioRt (device thread,
  audio_rt.blood). sang.audio.procedural and sang.audio.spatial add synthesis
  and occlusion without depending on the platform host.
- sang.platform.audio (sang/platform/audio/) holds the portable C host
  audio_host.c, which owns the lock-free SPSC rings and their atomics, the
  clip memory, and the opaque AudioRt state; the game thread produces events
  and music/speech, the device thread consumes. The module also provides the
  AudioHost/OggHost layers and the C ABI export wrappers.
- audio_device.h is the contract between host and one system backend:
  the backend opens/starts/closes the device, runs the thread that pulls
  blocks (sang_audio_host_block) and reports writes
  (sang_audio_host_written), reports a durable loss through
  sang_audio_host_device_lost, and reopens through
  sang_audio_device_reopen. ALSA is implemented (audio_alsa.c);
  audio_device_none.c is the no-output stub; a WASAPI backend implements
  the same contract.
- Device loss: the device thread detects a durable loss (unplug,
  -ENODEV/-EBADFD, a streak of 32 failed blocks, refused latency
  renegotiation), reports it with an atomic store only (no allocation,
  no lock, no blocking in the real-time callback) and exits instead of
  spinning. The main thread calls sang_audio_maintain(now_ms) once per
  frame, which reopens at most once per 250 ms until the device returns.
  Queries: sang_audio_device_lost, sang_audio_reopen_attempts,
  sang_audio_reopen_ok.
- Latency: 25 ms requested (SANG_AUDIO_LATENCY_US, 5000..60000), adaptive
  buffer (AudioAdapt) steps up after two misses in 10 s and back down
  after two clean minutes; 512-frame blocks at 48 kHz.
- Null mode (open_null + pump + dump_read) runs the same mixer without
  device or thread, for deterministic tests.

## Porting to another system

Linux is the reference system; Windows is built and tested by CI. What
depends on the system is behind two headers, so that a port adds files
instead of changing the engine:

| Interface | Linux | Windows | Without an implementation |
|---|---|---|---|
| gpu_window.h: run a function before the interface is drawn, on the device, encoder and target of the window | gpu_window_linux.c | gpu_window_win.c | gpu_window_none.c: gpu_attach fails with GPU_ERR_NO_HOST |
| audio_device.h: open, start, close, reopen a 48 kHz stereo output that pulls blocks from its own thread, and report durable loss | audio_alsa.c | audio_device_wasapi.c | audio_device_none.c: AudioHost.open fails, null mode works, reopen fails |

A port adds its GPU section to sang/platform/gpu/package.blood (gpu_rhi.c),
its window hook to sang/platform/window/package.blood (gpu_window_*.c) and
its audio section to sang/platform/audio/package.blood with audio_host.c,
ogg_vorbis.c and one file per interface. The Windows CI copies wgpu-native
into sang/platform/gpu/.ci-wgpu and vendor/ui/.ci-wgpu. The larger part of
the work is in the window host of vendor/ui, which has to offer a WebGPU
device for the 3D pass. That is done on Linux and Windows; on macOS the
host presents with Metal and does not offer one yet.

## Testing and benchmarks

- Tests live in sibling *_tests.blood files of their package; blood test
  --release sang still selects all 639 tests of the sang.* packages (no root
  sang package exists any more): sang.collision 45, sang.assets.gltf 33,
  sang.assets.textures 8, sang.assets.audio 11, sang.film 11, sang.audio.core 11,
  sang.audio.procedural 9, sang.audio.spatial 10, sang.platform.audio 10,
  sang.platform.input 1, sang.proofs 18, sang.core.time 6,
  sang.core.serialize 3, sang.core.io 7, sang.core.input 25,
  sang.core.tasks 3, sang.move.controller 11, sang.nav.grid 7,
  sang.env.procgen 19, sang.env.particles 8, sang.anim.ik 23,
  sang.physics.visual 16, sang.tools.profiler_cpu 3,
  sang.tools.profiler_gpu 3, sang.scene 9, sang.scene.ops 8,
  sang.scene.check 18, sang.scene.runtime 3, sang.scene.cine.check 6,
  sang.scene.render 1, sang.render 51 (render 31, glb_render 4,
  orbit_camera 8, mouse_pick 8; render 31 = hdr_math 12, hdr_loop 9,
  ortho_camera 5, camera 2, model_transform 3) and sang.host_tests 242
  (host GPU/glTF/texture/engine/audio-cost tests plus the 15
  resources/reload tests; provides GpuHostLive). blood test --release
  sang.assets.gltf selects one package. sang.core.base,
  sang.core.platform_api, sang.core.render_api, sang.core.resources,
  sang.platform.gpu, sang.platform.window and sang.scene.cine carry
  contracts/FFI or data with 0 direct tests; host GPU tests live in
  sang.host_tests and provide GpuHostLive. The independent minimal witness
  has 3 tests (2 pure witness tests and 1 isometric camera test using
  test_deps sang.render and math; no UI/GPU/audio/render in package deps).
  scripts/verify runs blood check; release tests for sang, sang_cli,
  minimal, street, sang_editor and sang_mcp; targeted lints; release builds
  of out/sang-editor and out/sang-mcp; an MCP server/discover probe;
  ./scripts/verify-scenes; and the viewer build with --list-clips smoke,
  native run when a display is available, Cyborg dogfood and the headless
  GPU proof boards R1/R2/R2b/R3A/R4A/R4B/R5 with PNG assertions (including
  the bytes_static budget check with its +16 tolerance).
- Examples double as headless GPU boards and benchmarks: crowd --bench
  (per-pass GPU timestamps on the HDR path, P50/P95, study flags
  --lights/--shadow-size/--render-scale/--shadow-pcss) and examples/scale
  (objects 1k/10k/50k, animated characters up to the palette budget,
  physical bodies, P50/P95/P99, with a --batch A/B flag for the
  submission path). scripts/benchmark drives the crowd matrix.
- Headless captures do not prove native keyboard focus; manual validation
  stays separate.

## Platforms

Linux first (gpu_window_linux.c, audio_alsa.c, Vulkan through
wgpu-native 29.x). Windows uses gpu_window_win.c, Direct3D 12 through the
same wgpu-native, audio_device_wasapi.c and gamepad_win.c. Its CI has no
GPU, sound card or gamepad, so real hardware is not proven there.
The wgpu-native feature set actually proven on the reference GPU
(GTX 960, driver 580.196.11): timestamp queries (inside and outside
passes), occlusion queries, compute, drawIndirect, multiDrawIndirect and
multiDrawIndirectCount, timestamp period 1 ns.

## Workspace layout

~~~
workspace.blood          74 members: sang/anim/ik, sang/assets/audio, sang/assets/gltf, sang/assets/textures, sang/audio/core, sang/audio/procedural, sang/audio/spatial, sang/collision, sang/film, sang/core/base, sang/core/input, sang/core/io, sang/core/platform_api, sang/core/render_api, sang/core/resources, sang/core/serialize, sang/core/tasks, sang/core/time, sang/env/particles, sang/env/procgen, sang/host_tests, sang/move/controller, sang/move/bodies, sang/nav/grid, sang/physics/visual, sang/platform/audio, sang/platform/gpu, sang/platform/input, sang/platform/window, sang/proofs, sang/render, sang/scene, sang/scene/check, sang/scene/cine, sang/scene/cine/check, sang/scene/ops, sang/scene/render, sang/scene/runtime, sang/tools/profiler_cpu, sang/tools/profiler_gpu, sang_physics, sang_physics/queries, viewer, cli, editor, mcp, examples/*, vendor/*
sang/                    library packages only (no root package: the V1 monolith was removed in V1.I)
sang/proofs/             game proofs package (namespace sang.proofs, caps [.Fs], deps minimal + sang.collision + sang.nav.grid + sang.core.time; replay.blood + walk_bot.blood; 28 tests)
sang/platform/input/     gamepad FFI and host input adapter package (namespace sang.platform.input, caps [], deps sang.core.input + ui; FFI sang_gamepad_*: gamepad_host.c, gamepad_linux.c, gamepad_win.c, gamepad_none.c, gamepad.h; extern GamepadHost service, gamepads_poll/rumble, key_event host adapters; 1 test)
sang/assets/gltf/        pure glTF asset package (namespace sang.assets.gltf, caps [], deps math + sang.assets.textures; GlbMaterial colors math.Vec4)
sang/assets/textures/    pure texture asset package (namespace sang.assets.textures, caps [], deps image + math; includes the RGB PNG encoder encode_png_rgb)
sang/assets/audio/       pure audio asset package (namespace sang.assets.audio, caps [], dep sang.core.platform_api; WAV, Ogg Vorbis wrapper, AudioClip)
sang/audio/core/         pure audio core package (namespace sang.audio.core, caps [], deps sang.assets.audio + sang.core.platform_api; offline engine, mixer, real-time side, reverb)
sang/audio/procedural/   pure procedural audio package (namespace sang.audio.procedural, caps [], deps sang.assets.audio + sang.audio.core; synthesis, loop wrap, WAV bytes)
sang/audio/spatial/      pure spatial audio package (namespace sang.audio.spatial, caps [], deps sang.audio.core + sang.collision; occlusion and AudioOccluder)
sang/film/               filming/capture package (namespace sang.film, caps [.Fs], deps sang.assets.audio + sang.audio.procedural; FilmPlan/FilmSession, film.json, 48 kHz audio.wav; 11 tests)
sang/core/base/          deterministic hash helpers package (namespace sang.core.base, caps [], no deps; proc_hash_u64, proc_hash_u32, proc_hash4, proc_unit, proc_span)
sang/platform/audio/     audio host FFI package (namespace sang.platform.audio, caps [], FFI sang_audio_*/sang_ogg_*/sang_cpu_scope_*: audio_host.c, audio_alsa.c, audio_device_wasapi.c, audio_device_none.c, audio_device.h, ogg_vorbis.c, cpu_scope.c/.h, vendored libogg/libvorbis; layers AudioHostLive, OggHostLive and CpuScopeLive; 10 tests)
sang/platform/gpu/       GPU host FFI package (namespace sang.platform.gpu, caps [], deps sang.core.render_api + math, FFI sang_gpu_*: gpu_rhi.c; extern GpuHostC + layer GpuHostLive; .ci-wgpu on Windows CI)
sang/platform/window/    window hook FFI package (namespace sang.platform.window, caps [], dep ui allow_ffi, FFI sang_window_*: gpu_window.h, gpu_window_linux.c, gpu_window_win.c, gpu_window_none.c; WINDOW_PREPASS_ABI)
sang/render/             pure render package (namespace sang.render, caps [], test_caps [.Fs], deps sang.core.base + sang.core.input + sang.core.render_api + sang.assets.gltf + sang.assets.textures + math + ui; GPU pipeline, HDR, water, shadows, post, textures, cameras, ModelTransform, WGSL shaders, resource_loader.blood, proc_batch.blood, glb_gpu.blood, glb_render.blood, mesh.blood, mouse_host.blood; 51 tests)
sang/scene/              pure scene format package (namespace sang.scene, caps [], dep math; scene.blood, scene_tests.blood; 9 tests)
sang/scene/ops/          reversible scene edits and history package (namespace sang.scene.ops, caps [], deps sang.scene + math; 8 tests)
sang/scene/check/        scene validation and repairs package (namespace sang.scene.check, caps [], deps sang.scene + sang.scene.ops + sang.scene.runtime + sang.assets.gltf + math; 18 tests)
sang/scene/runtime/      pure runtime plan package (namespace sang.scene.runtime, caps [], deps sang.scene + sang.scene.ops + math; 3 tests)
sang/scene/cine/         cinematic format 2 model, evaluation and player package (namespace sang.scene.cine, caps [], deps sang.scene + sang.scene.runtime + math)
sang/scene/cine/check/   cinematic controls package (namespace sang.scene.cine.check, caps [], deps sang.scene + sang.scene.runtime + sang.scene.check + sang.scene.cine + sang.assets.gltf + math; 6 tests)
sang/scene/render/       shared scene/cinematic render path package (namespace sang.scene.render, caps [], deps sang.scene + sang.scene.runtime + sang.scene.cine + sang.render + sang.core.resources + sang.core.render_api + sang.assets.gltf + math + ui + sang.platform.gpu allow_ffi + sang.platform.window allow_ffi; C ABI export sang_gpu_frame, GPU_HOOK_ABI; gpu_hook.blood + gpu_bridge.blood (gpu_attach/detach/attached wrappers); 1 test)
sang/collision/          pure static-geometry package (namespace sang.collision, caps [], dep math; collision.blood, solids.blood and tests)
sang/core/platform_api/  pure host contracts package (namespace sang.core.platform_api, caps [], no deps; AudioHost, OggHost and CpuScope services)
sang/core/render_api/    pure GPU contracts package (namespace sang.core.render_api, caps [], deps sang.core.platform_api + math; GpuHost service, descriptors, GpuCommands, layout structs and constants)
sang/core/time/          pure fixed clock and 60 Hz constants package (namespace sang.core.time, caps [], no deps)
sang/core/serialize/     pure save envelope codec package (namespace sang.core.serialize, caps [], no deps)
sang/core/io/            save file I/O package (namespace sang.core.io, caps [.Fs], dep sang.core.serialize)
sang/core/input/         pure input package (namespace sang.core.input, caps [], no deps; InputEvent, actions, mouse, gamepad, interaction)
sang/core/resources/     resource registry, async GLB/texture loading and hot reload package (namespace sang.core.resources, caps [], deps sang.core.render_api + sang.render + math; documented render/GPU coupling gap; 0 tests in package, 15 in sang.host_tests)
sang/host_tests/         host-dependent resource/reload/GPU/glTF/texture/engine/audio-cost test program (namespace sang.host_tests, caps .Fs .Process .Stdio .Clock .Scheduler .Env; deps core.resources, render, core.render_api, platform.gpu/window/audio, scene.render, scene, ui, ui.tokens, math, minimal, assets.gltf/textures, core.platform_api; 242 tests)
sang/anim/ik/            pure body/weapon IK and mesh contact points package (namespace sang.anim.ik, caps [], deps sang.collision + sang.assets.gltf + math; body_contact, weapon_contact, rig_points; 23 tests)
sang/env/procgen/        pure procedural terrain, surface grid, district world and missions package (namespace sang.env.procgen, caps [], deps sang.core.base + sang.assets.gltf + math; 42 tests)
sang/env/procgen_geometry/ district batcher geometry (namespace sang.env.procgen_geometry, caps [], deps sang.env.procgen + sang.render + math; 6 tests)
sang/env/particles/      pure aura emitter package (namespace sang.env.particles, caps [], deps sang.render + sang.assets.gltf + math; 8 tests)
sang/nav/grid/           pure grid navigation package (namespace sang.nav.grid, caps [], deps sang.collision + math; 7 tests)
sang/physics/visual/     pure visual debris/corpse package (namespace sang.physics.visual, caps [], deps sang.collision + sang.anim.ik + sang.assets.gltf + math; 16 tests)
sang/tools/profiler_cpu/ CPU scope API and DebugState metrics package (namespace sang.tools.profiler_cpu, caps [], deps sang.core.platform_api + sang.tools.profiler_gpu; 3 debug tests; cpu_scope C tests in platform.audio)
sang/tools/profiler_gpu/ pure GPU timing percentile package (namespace sang.tools.profiler_gpu, caps [], test dep sang.render; 3 tests)
sang/core/tasks/         optional deterministic parallel tasks package (pure Blood, caps [], needs std.tasks.Tasks)
sang/move/controller/    optional movement controller package (deps: sang.collision, math)
sang/move/bodies/        optional controller ↔ sang_physics bodies package (deps: math, sang.move.controller, sang_physics)
sang_physics/            optional rigid-body package (pure Blood, dep: math)
  grid_sort.blood        dense XZ grid counting sort (stable, zero-alloc rebuilds)
  joint.blood            hinge and ball joints (anchor, axis, limits, capped motor, position projection)
  queries/               sang_physics.queries query package (pure, deps math + sang_physics)
examples/                minimal (pure witness, no UI/GPU/audio/render; owns
                         EngineState), physics, weapon_proof, debris_proof,
                         corpse_proof, crowd (GPU bench), street, scale
                         (scale bench), normal_map, puddle_normal, water,
                         resload, spatial, proofs, physics_queries, move_probe,
                         grid_sort, tasks_probe
viewer/                  demo executable (sang_viewer.main)
cli/                     sang command-line application (sang_cli.main)
editor/                  visual scene editor program (sang_editor.main)
mcp/                     separate stdio MCP scene server (sang_mcp.main)
vendor/                  vendored dependencies
  math/                  math types (Vec3, Mat4, ...)
  ui/                    window, 2D rendering, text (+ ui.* satellites)
  image/                 image decode
  abi/                   host ABI definitions
  verify/                verification helpers
scripts/                 blood wrapper, verify, verify-native, benchmark
docs/                    ARCHITECTURE.md, api/, BENCHMARKS.md, CHANGELOG.md
~~~