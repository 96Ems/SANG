# SANG

![Vane facing the giant mechanical chimera in a rainy city street](docs/images/directive-chimera.jpg)

| | |
|---|---|
| ![Vane surrounded by a crowd of machines in a flooded neon avenue](docs/images/directive-crowd.jpg) | ![Vane facing the Superviseur in a sterile underground laboratory](docs/images/directive-lab.jpg) |

*In-engine captures from **Directive**, an action RPG in development built
entirely on SANG: skinned characters, dynamic lights, shadows, bloom,
particles and rain. Nothing is retouched beyond cropping and resizing.*

**SANG** — *System for Authoring Native Games* — is a game engine library
written in [Blood](https://blood-lang.org). The name is also the French word
for "blood", a wink to the language it is built with.

SANG provides the building blocks a native game needs: deterministic
fixed-timestep simulation, glTF 2.0 loading with skeletal animation, a GPU
3D rendering pipeline (forward and deferred HDR), cameras, keyboard, mouse and
gamepad input, collisions, a generic movement controller, navigation, spatial audio, save files, and debugging
tools. It runs on Linux and Windows. The engine libraries have no `main`:
your game owns the main loop and the window; the workspace also ships the
`sang` command, the visual editor, the MCP server and the demo viewer.

Scenes are plain text files, and the `sang` command checks, repairs and renders
them without opening a window, so a person and a coding agent work on the same
file and see the same image. Format 2 adds dated cinematic tracks (camera
shots, travelling, object look-at, shake, fade, character clips and blending,
lights, sound, music, subtitles, game events) with a deterministic reader and
`sang cine check` / `sang cine render` / `sang cine record`.

## What it does

### Standalone delivery
- **One-command game packages** (`scripts/package-game`, descriptions in
  `scripts/games/`): a release build staged with its licenses, help text,
  a stamped `engine-version.txt` and a SHA-256 manifest into a
  reproducible archive (Linux `tar.gz`, Windows `zip`), verified after
  extraction and smoke-tested outside the repository without Blood or a
  checkout. See [Packaging a standalone game](docs/packaging.md).

### Simulation
- **Fixed-timestep engine** (witness package `minimal`, `examples/minimal/minimal.blood`): 60 Hz deterministic ticks.
  `tick()` advances one step; `apply_input()` modifies state without
  advancing time, preserving bit-exact replays.
- **Reusable fixed clock** (package `sang.core.time`, `sang/core/time/fixed_clock.blood`):
  `advance_fixed()` converts elapsed nanoseconds into bounded steps,
  independent of UI timers; `FRAME_NS`, `FIXED_DT` and `TICKS_PER_SECOND`
  live in the same package.
- **Static geometry world** (package `sang.collision`, folder
  `sang/collision/`: `sang/collision/collision.blood`, `sang/collision/solids.blood`): one bounded dense
  grid and collider store with simulation (XZ) and visual (3D) layers;
  circle/AABB/cylinder/yaw-box shapes, ray casts, sphere/capsule/ground queries,
  and an optional GroundField height grid for variable terrain. Pure package
  (`caps: []`, dep `math`); see [Collision package](#collision-package).
- **Navigation** (package `sang.nav.grid`, `sang/nav/grid/navgrid.blood`): deterministic A* on the collision world with
  path smoothing, nearest reachable fallback, and shared flow fields for crowds.
- **Rigid-body physics** (`sang_physics` package): deterministic 3D rigid
  bodies — sub-stepped solver, friction, restitution, sleeping, `ccd` motion
  clamping, contact events. See [Rigid-body physics](#rigid-body-physics).
- **Movement controller** (package `sang.move.controller`): deterministic
  capsule controller over solid boxes and height-field ramps — move-and-slide,
  custom gravity, jump, walkable slopes, stairs/platform step-up, landing,
  surfaces, air control, multi-DOF input, state hashes, riding kinematic
  platforms and pushing light dynamic crates (`sang.move.bodies` package). See
  [Movement controller](#movement-controller).
- **Visual physics** (`sang/physics/visual/debris.blood`,
  `sang/physics/visual/corpse.blood`, `sang/anim/ik/body_contact.blood`,
  `sang/anim/ik/weapon_contact.blood`): bouncing debris and corpse slide following an
  optional GroundField (corpses fit the ground plane under their witnesses),
  feet and hands placed on the world, weapons that avoid walls. Never touches
  the simulation.
- **Procedural world** (`sang/env/procgen/procgen_world.blood`): one district described
  as biome, a tree of streets with dead ends and squares, accessible yards, lots, buildings,
  interiors and props, with path-derived stable ids (the layout is the same in every variant),
  a retouch layer keyed by those ids, and the collision boxes and geometry read from the
  same data (no GLB). Missions are a stateful overlay on it: a key, a locked door,
  closed secondary streets that make the door an obligatory passage and, for an
  infiltration, a jump shortcut (a building cell or a closed street with a low
  0.8 m barrier) proposed only when its measured gain on the complete route is
  strictly positive, with a mission state that acts on collisions and navigation,
  an independent verifier that refuses a useless or lock-bypassing shortcut, a
  chase time limit computed from the measured route, and a no-jump variant that
  carries no shortcut; `proofs --missions N` plays every proposed mission
  with the walk bot and replays it bit for bit; `proofs --controller N` plays every
  seed with the real capsule controller (sang.move.controller) over three distinct
  routes plus a chase replay of the no-jump route as a time-limit control, bit for
  bit too.
  Mission geometry is batched from
  the same boxes (`mission_geometry`, `mission_markers` in
  `sang.env.procgen_geometry`), with distinct colours for door, barriers and shortcut.
- **Procedural terrain** (package `sang.env.procgen`,
  `sang/env/procgen/procgen.blood`): deterministic height maps.
- **Procedural surfaces** (`sang/env/procgen/procgen_surface.blood`): batched ground and
  building detail, street grid queries.
- **Deterministic parallel tasks** (package `sang.core.tasks`): explicit
  chunk tickets, caller-owned buffers, dynamic work-stealing tickets over
  `std.tasks`, and ordered bit-identical reductions for bounded CPU passes.
  See [Deterministic parallel tasks](#deterministic-parallel-tasks).

### Collision package

The optional pure package `sang.collision` (`sang/collision/`, namespace
`sang.collision`, `caps: []`, dep `math`, no FFI/GPU/UI) holds the unified
static geometry world: 2D XZ simulation queries and 3D visual solid queries
on one `CollisionWorld` and one bounded dense grid, with the optional
`GroundField` height grid. Consumers add `Dep { name: "sang.collision" }`
and use the package namespace:

```blood
let world = sang.collision.collision_world_new(4.0f32)
let box = sang.collision.collision_aabb(-4.0f32, -4.0f32, 4.0f32, 4.0f32)
let _ = sang.collision.add_box(mut world, box)
let moved = sang.collision.move_circle(world, 0.0f32, 0.0f32, 1.0f32, 0.0f32, 0.5f32)
```

Full API: [docs/api/simulation.md](docs/api/simulation.md) (2D XZ world) and
[docs/api/physics.md](docs/api/physics.md) (3D solids, height field, visual
contacts). Run `./scripts/blood test --release sang.collision --show-output`.

### Core packages

The V1 split extracts pure core packages under `sang/core/`:

- `sang.core.time` (`sang/core/time/`, `caps: []`, no deps): deterministic
  fixed clock (`fixed_clock`, `fixed_reset`, `advance_fixed`) and the 60 Hz
  constants (`TICKS_PER_SECOND`, `FRAME_NS`, `FIXED_DT`). Consumers add
  `Dep { name: "sang.core.time" }` and write `sang.core.time.fixed_clock(...)`,
  `sang.core.time.advance_fixed(mut clock, now)`.
- `sang.core.serialize` (`sang/core/serialize/`, `caps: []`, no deps):
  save envelope codec (`sang/core/serialize/saves.blood`: `save_encode`, `save_decode`,
  `SaveError`, `SaveData`, `SaveStep`, `save_migrate_chain`).
- `sang.core.io` (`sang/core/io/`, `caps: [.Fs]`, dep `sang.core.serialize`):
  atomic save files and per-user folders (`sang/core/io/saves_io.blood`: `save_read_file`,
  `save_read`, `save_write`, `save_write_checked`, `save_location`, `save_ensure_dir`, `SaveRead`,
  `SaveLocation`).
  Settings file (`sang/core/io/settings.blood`): versioned validated settings
  (`SETTINGS_HEADER`, `Settings`, `SettingWarning`, `settings_load`, `settings_save`),
  atomic writes and a backup copy before overwriting an unreadable file.
- `sang.core.texts` (`sang/core/texts/`, `caps: []`, no deps): localization text
  tables (`texts_parse`, `texts_lookup`, `texts_or`, `texts_plural`, `texts_format`,
  `texts_display_len`).
- `sang.core.input` (`sang/core/input/`, `caps: []`, no deps): pure input
  state and bindings (`InputEvent`, `KeysState`, actions, `MouseState`,
  gamepad state and dead zones, interaction helpers). Host-event adapters and
  the gamepad FFI service live in `sang.platform.input` (`sang/platform/input/`:
  key/input host adapters, `GamepadHost`, `gamepads_poll`, `gamepads_rumble`
  and the `sang_gamepad_*` C sources), while mouse host adapters and
  orthographic picking live in `sang.render` (`sang/render/mouse_host.blood`).
- `sang.core.base` (`sang/core/base/`, `caps: []`, no deps): deterministic hash
  helpers (`proc_hash_u64`, `proc_hash_u32`, `proc_hash4`, `proc_unit`,
  `proc_span`) shared by procedural generation and the CPU triangle batcher.

The demo `EngineState`/`tick`/`apply_input` live in the pure `examples/minimal`
witness package (no UI, GPU, audio or render dependency), together with the
fixed-clock and simulation tests. `sang.core.resources` (`sang/core/resources/`,
`caps: []`) holds the resource registry, async loader, hot reload and the pure residency core (`residency.blood`, roadmap point 14: zone priorities, RAM/VRAM budgets, preload, hysteresis with a settled-player rule and temporary warm refusals), wired via `resource_request_zone` and `resource_poll_resident` (automatic quality policy via `quality_max` and `quality_margin`, off by default); its
render/GPU coupling is documented as a gap; the residency tests live in the package and the wiring tests in `sang.host_tests`. V1.I removed the transitional `sang` monolith:
every package is explicit, no package is named `sang`, all SANG C FFI
sources live under `sang/platform/*`, and `sang.scene.render` only exports the
Blood `@export("sang_gpu_frame")` hook. Run tests per package, for example
`./scripts/blood test --release sang.core.time --show-output` or
`./scripts/blood test --release minimal --show-output`.

### Asset packages

The V1 split extracts asset packages under `sang/assets/`:

- `sang.assets.gltf` (`sang/assets/gltf/`, `caps: []`, deps `math` and `sang.assets.textures`): pure glTF/GLB parser, clips, poses, CPU skinning, material colours as `math.Vec4`, pose, normal-map and PBR map (metallicRoughness, occlusion, emissive) metadata, image/texture/sampler resolution, `glb_dress`. No UI, no GPU host. The GPU upload adapter `sang.render.glb_upload_material_textures` (needs `GpuHost`, `sang/render/glb_gpu.blood`) and triangle submission `sang.render.glb_*` (`sang/render/glb_render.blood`) live in `sang.render` since V1.I; host glTF/GPU tests live in `sang.host_tests`.
- `sang.assets.textures` (`sang/assets/textures/`, `caps: []`, deps `image` and `math`): PNG/JPEG decode and mipmaps, linear normal-map chains and Toksvig roughness, tangent frames, and the headless RGB PNG encoder `encode_png_rgb` (moved here in V1.7).
- `sang.assets.audio` (`sang/assets/audio/`, `caps: []`, dep `sang.core.platform_api`): `AudioClip`, `AUDIO_SAMPLE_RATE`, WAV decoding and Ogg Vorbis streaming over the `OggHost` contract. The C decoder and its FFI block live in `sang.platform.audio` since V1.4.

### Audio packages

The V1 split extracts the audio engine and its platform host under `sang/audio/` and `sang/platform/audio/`:

- `sang.core.platform_api` (`sang/core/platform_api/`, `caps: []`, no deps): pure host service contracts `AudioHost`, `OggHost` and `CpuScope`.
- `sang.audio.core` (`sang/audio/core/`, `caps: []`, deps `sang.assets.audio` + `sang.core.platform_api`): offline `AudioEngine`, 32-voice `AudioMix`, the real-time thread side `AudioRt` and the shared place reverb.
- `sang.audio.procedural` (`sang/audio/procedural/`, `caps: []`, deps `sang.audio.core` + `sang.assets.audio`): deterministic synthesis, oscillator/FM/noise, short reverb, loop wrap, buffer mixing and WAV encoding.
- `sang.audio.spatial` (`sang/audio/spatial/`, `caps: []`, deps `sang.audio.core` + `sang.collision`): occlusion from the collision world and the fixed-size `AudioOccluder` tracker.
- `sang.platform.audio` (`sang/platform/audio/`, `caps: []`, deps `sang.core.platform_api` + `sang.audio.core`): FFI block `sang_audio_*`/`sang_ogg_*`/`sang_cpu_scope_*` with `sang/platform/audio/audio_host.c`, `sang/platform/audio/audio_alsa.c` (Linux), `sang/platform/audio/audio_device_wasapi.c` (Windows), `sang/platform/audio/ogg_vorbis.c` (vendored libogg/libvorbis under `sang/platform/audio/vendor/` on Windows) and the shared CPU scope registry `cpu_scope.c/.h`; layers `AudioHostLive`, `OggHostLive` and `CpuScopeLive` implement the contracts. `sang/platform/audio/audio_device_none.c` is a documented stub not compiled by any link. No `sang.audio.*` package depends on `sang.platform.audio`. Its 10 tests cover 7 audio-host tests and 3 cpu_scope tests.

Run tests per package, for example
`./scripts/blood test --release sang.assets.gltf --show-output`.

### GPU platform packages

The GPU host contracts and the native GPU/window layer live in dedicated packages:

- `sang.core.render_api` (`sang/core/render_api/`, `caps: []`, deps `sang.core.platform_api` + `math`): pure GPU contracts: the `GpuHost` service, descriptors, `GpuCommands`, uniform/settings/renderer layout structs and format/buffer constants.
- `sang.platform.gpu` (`sang/platform/gpu/`, `caps: []`, deps `sang.core.platform_api`, `sang.core.render_api` + `math`): FFI block `sang_gpu_*` with `sang/platform/gpu/gpu_rhi.c` (wgpu-native execution layer), extern `GpuHostC` and layer `GpuHostLive`.
- `sang.platform.window` (`sang/platform/window/`, `caps: []`, dep `ui` with `allow_ffi`): FFI block `sang_window_*` with `sang/platform/window/gpu_window.h`, `sang/platform/window/gpu_window_linux.c`, `sang/platform/window/gpu_window_win.c`, the uncompiled `sang/platform/window/gpu_window_none.c` stub and `WINDOW_PREPASS_ABI`.
- `sang.platform.input` (`sang/platform/input/`, `caps: []`, deps `sang.core.input` + `ui`): FFI block `sang_gamepad_*` with `sang/platform/input/gamepad_host.c`, `sang/platform/input/gamepad_linux.c`, `sang/platform/input/gamepad_win.c`, the uncompiled `sang/platform/input/gamepad_none.c` stub and `sang/platform/input/gamepad.h`; extern service `GamepadHost`, `gamepads_poll`/`gamepads_rumble` and the host keyboard event adapters (`sang/platform/input/input_host.blood`; 1 test).
- `sang.render` (`sang/render/`, `caps: []`, test_caps `.Fs`, deps `sang.core.base`, `sang.core.input`, `sang.core.render_api`, `sang.assets.gltf`, `sang.assets.textures`, `math` and `ui`): pure renderer: GPU pipeline, HDR, water, shadows, post, textures, cameras, `ModelTransform`, WGSL shaders, the synchronous model loader (`resource_load_one`/`resource_load_sync`, `ResourceRequest`/`ResourceResult`/`PendingTexture`/`SyncLoad`, `RES_*`, `res_assign_slots`, quality variants via `base_level`), the CPU triangle batcher (`ProcBatch`, `proc_batch_*`), the GPU GLB texture upload adapter (`glb_upload_material_textures` in `sang/render/glb_gpu.blood`), triangle/raster GLB helpers (`sang/render/glb_render.blood`), the reference cube mesh (`sang/render/mesh.blood`) and mouse host adapters/picking (`sang/render/mouse_host.blood`); no FFI and no dependency on `sang.platform.gpu` (51 tests).

Provide `sang.platform.gpu.GpuHostLive` in tests and games, like `ui.WindowHost`. The `@export("sang_gpu_frame")` hook lives in `sang/scene/render/gpu_hook.blood` (package `sang.scene.render`, `GPU_HOOK_ABI`) and wraps its renderer call in that provide block; `sang/scene/render/gpu_bridge.blood` keeps the historical `gpu_attach/gpu_detach/gpu_attached` wrappers with `WINDOW_PREPASS_ABI` and `GPU_HOOK_ABI` references. The platform host packages do not depend on each other; host GPU/glTF/texture tests live in `sang.host_tests` (providing `GpuHostLive`).

### Scene packages

Scene and cinematic code lives in pure packages under `sang/scene/`:

- `sang.scene` (`sang/scene/`, `caps: []`, dep `math`): scene format 1/2 document model, parser, canonical writer, value helpers and `SceneOp`/`scene_value_parse`/`scene_row_points` (9 tests).
- `sang.scene.ops` (`sang/scene/ops/`, `caps: []`, deps `sang.scene` + `math`): reversible edits, undo/redo history, block helpers, `scene_expand_rows` (8 tests).
- `sang.scene.check` (`sang/scene/check/`, `caps: []`, deps `sang.scene`, `sang.scene.ops`, `sang.scene.runtime`, `sang.assets.gltf`, `math`): validation rules, diagnostics and repairs; no render or UI dependency (18 tests).
- `sang.scene.runtime` (`sang/scene/runtime/`, `caps: []`, deps `sang.scene`, `sang.scene.ops`, `math`): pure plan resolution, row expansion helpers, path resolution and loaded-model lookup; no renderer dependency (3 tests).
- `sang.scene.cine` (`sang/scene/cine/`, `caps: []`, deps `sang.scene`, `sang.scene.runtime`, `math`): format 2 cinematic tracks, pure evaluation and player.
- `sang.scene.cine.check` (`sang/scene/cine/check/`, `caps: []`, deps `sang.scene`, `sang.scene.runtime`, `sang.scene.check`, `sang.scene.cine`, `sang.assets.gltf`, `math`): cinematic controls (6 tests).
- `sang.scene.render` (`sang/scene/render/`, `caps: []`, deps `sang.scene`, `sang.scene.runtime`, `sang.scene.cine`, `sang.render`, `sang.core.resources`, `sang.core.render_api`, `sang.assets.gltf`, `math`, `ui`, `sang.platform.gpu` and `sang.platform.window` allow_ffi): shared scene/cinematic render path, plan-to-engine conversions, synchronous model loaders (`scene_load_models_sync`, `scene_loaded_models_free`, `scene_submit_static`), the registry-backed helpers `scene_models_request`/`scene_models_gpu_id`, the `@export("sang_gpu_frame")` hook (`GPU_HOOK_ABI`), the `gpu_attach`/`gpu_detach`/`gpu_attached` host wrappers and anchors (`sang/scene/render/gpu_bridge.blood`) and 1 pure conversion test.

All consumers (`sang_cli`, `sang_mcp`, `sang_viewer`, `sang_editor` and every example) declare explicit package dependencies; the transitional `sang` monolith is gone. The registry-backed helpers `scene_models_request` and `scene_models_gpu_id` live in `sang.scene.render` over `sang.core.resources`, and host attach wrappers are called as `sang.scene.render.gpu_attach`/`gpu_detach`.

#### Navigation, environment, visual physics and profiling packages

The simulation helpers live under `sang/nav/`, `sang/env/`, `sang/anim/`,
`sang/physics/` and `sang/tools/`:

- `sang.nav.grid` (`sang/nav/grid/`, `caps: []`, deps `sang.collision` and `math`):
  deterministic A* grid navigation, flow fields and grid queries (7 tests).
- `sang.env.procgen` (`sang/env/procgen/`, `caps: []`, deps `sang.core.base`,
  `sang.assets.gltf` and `math`): deterministic terrain heightfields, surface
  grids, the district world and missions (59 tests).
- `sang.env.procgen_geometry` (`sang/env/procgen_geometry/`, `caps: []`, deps
  `sang.env.procgen`, `sang.render` and `math`): batched geometry of a district
  (8 tests).
- `sang.env.particles` (`sang/env/particles/`, `caps: []`, deps `sang.render`,
  `sang.assets.gltf` and `math`): aura emitter helpers producing `FxSprite` and
  `FxDecal` values (8 tests, from `sang/env/particles/aura_fx.blood`).
- `sang.anim.ik` (`sang/anim/ik/`, `caps: []`, deps `sang.collision`,
  `sang.assets.gltf` and `math`): `sang/anim/ik/body_contact.blood`,
  `sang/anim/ik/weapon_contact.blood` and `sang/anim/ik/rig_points.blood` visual IK and mesh contact
  helpers (28 tests + 1 bench; limb_blend_tests.blood weighted solve, ik_bench_tests.blood IK cost).
- `sang.anim.graph` (`sang/anim/graph/`, `caps: []`, deps `sang.assets.gltf`
  and `math`): runtime animation graph — clip nodes, timed transitions and
  walk-phase foot synchronization during a fade (7 tests + 1 bench).
- `sang.physics.visual` (`sang/physics/visual/`, `caps: []`, deps
  `sang.collision`, `sang.anim.ik`, `sang.assets.gltf` and `math`): visual box
  debris and corpse death slide, still separate from `sang_physics` (16 tests).
- `sang.tools.profiler_cpu` (`sang/tools/profiler_cpu/`, `caps: []`, deps
  `sang.core.platform_api` and `sang.tools.profiler_gpu`): CPU scope API and
  `DebugState` metrics (3 debug tests; the C registry `sang/platform/audio/cpu_scope.c` and the
  `CpuScopeLive` layer live in `sang.platform.audio` with 3 cpu_scope tests).
- `sang.tools.profiler_gpu` (`sang/tools/profiler_gpu/`, `caps: []`, test dep
  `sang.render`): pure percentile statistics moved from `sang/render/gpu_timing.blood`
  (3 tests); GPU timestamp queries remain in `sang.render`.
- `sang.tools.bench_stats` (`sang/tools/bench_stats/`, `caps: []`, dep
  `sang.tools.profiler_gpu`): benchmark summary, within-run block bootstrap (indicative)
  and a between-run exact permutation verdict (13 tests). See [docs/api/bench-stats.md](docs/api/bench-stats.md).

`sang.core.platform_api` declares the pure `CpuScope` service contract and
`sang.platform.audio` provides the `CpuScopeLive` layer over the shared
`sang/platform/audio/cpu_scope.c` registry. GPU timing percentiles are
`sang.tools.profiler_gpu.gpu_timing_percentile` (replacing the old
`sang.render` helper). Game proofs live in `sang.proofs`, gamepad/input host
code in `sang.platform.input`, GLB render/mesh/mouse host code in `sang.render`,
and the host/GPU/glTF/texture/engine tests in `sang.host_tests` (242 tests).

#### Core resources and the minimal witness (V1.9)

- `sang.core.resources` (`sang/core/resources/`, `caps: []`, deps
  `sang.core.render_api`, `sang.render`, `math`): `sang/core/resources/resources.blood` and
  `sang/core/resources/reload.blood` (registry, async GLB/texture loading, hot reload). Its 15 tests
  provide `GpuHostLive` and live in the program package `sang.host_tests`
  (`sang/host_tests/`). Documented gap: the current registry still uploads GLB
  data through `GpuHost`/`sang.render`, so a generic GPU-free Core resource
  layer remains future work.
- `minimal` (`examples/minimal/`): pure witness package with no UI, GPU, audio
  or render dependency (deps `sang.core.time`, `sang.tools.profiler_cpu`); it
  owns `EngineState`, `Input`, `apply_input`, `tick`, `toggle_pause` and
  `same_state` (extracted from the old engine monolith in V1.9; 3 tests: 2
  pure witness tests and the isometric camera test using test-only
  `sang.render`/`math` dependencies).

#### Final package integration (V1.I)

The monolith package `sang` was removed. Workspace now has 73 members and no
package named `sang`; `blood test --release sang` still selects all 639 tests
of the `sang.*` packages. New/updated packages:

- `sang.proofs` (`sang/proofs/`, `caps: [.Fs]`, deps `minimal`, `sang.collision`,
  `sang.nav.grid`, `sang.core.time`): `sang/proofs/replay.blood` (fingerprints, replay logs,
  crash minimization), `sang/proofs/explore.blood` (prefix exploration) and
  `sang/proofs/walk_bot.blood` (traversal bot), 28 tests.
- `sang.platform.input` (`sang/platform/input/`, `caps: []`, deps
  `sang.core.input`, `ui`): gamepad C FFI (`sang_gamepad_*`), `GamepadHost`,
  `gamepads_poll`/`gamepads_rumble` and host keyboard event adapters, 1 test.
- `sang.render` gains `sang/render/glb_gpu.blood`, `sang/render/glb_render.blood`, `sang/render/mesh.blood` and
  `sang/render/mouse_host.blood` (51 tests); `sang.scene.render` gains
  `sang/scene/render/gpu_bridge.blood` with the attach wrappers; `sang.host_tests` absorbs the
  remaining host, GPU, glTF, texture, engine and audio-cost tests (242 tests).
- All C FFI sources and link blocks live under `sang/platform/*`; only the
  Blood `@export("sang_gpu_frame")` hook/`GPU_HOOK_ABI` export remains in
  `sang.scene.render` (no C sources).

## Rigid-body physics

The optional `sang_physics` package is a deterministic, CPU-only 3D
rigid-body engine written in pure Blood: bodies, convex shapes, compounds
and heightfields, a BVH broadphase, a sub-stepped soft-constraint solver
with friction, restitution, rolling resistance and sleeping, `ccd` motion
clamping for fast bodies, and contact events. Full API:
[docs/api/physics3d.md](docs/api/physics3d.md).

Query API (raycast, shape cast, overlap, closest point, shape distance,
with layer/mask/sensor filters) lives in the companion
`sang_physics.queries` package: [docs/api/physics-queries.md](docs/api/physics-queries.md),
parity-checked against `sang.collision` by
`examples/physics_queries`.

A dense-grid neighborhood index lives in `sang_physics` itself
(`sang_physics/grid_sort.blood`): a stable counting sort rebuilt from positions --
per-cell counts, prefix offsets, stable index placement -- with cell
iteration, radius queries and nearest-point lookup, and zero-allocation
rebuilds when the capacity is reserved. Full API:
[docs/api/grid-sort.md](docs/api/grid-sort.md), proven against a naive
reference by `examples/grid_sort`.

Captures from a small private test game built on the public API only —
ballistics against stacks, pins and breakable plates:

| | |
|---|---|
| ![stand1](docs/images/stand1.gif) | ![stand2](docs/images/stand2.gif) |
| Cylinder pyramid under cannon fire | Crate stacks toppled by a ball |
| ![stand3](docs/images/stand3.gif) | ![stand4](docs/images/stand4.gif) |
| Bottles and pins under fire | Breakable plates under fire |

Current limits: hinge and ball joints (no slider, weld, distance or ragdoll).
Convex shapes against triangle meshes have a sample-point contact handler
(`convex_mesh.blood`, candidates accelerated by a static per-mesh BVH): a pair
with no sample within the margin gives an empty manifold (a large box
straddling a thin wall can be missed), and the reported depth is the deepest
sample penetration, not the true shape depth. The `ccd` clamp covers convex parts;
trimesh and heightfield targets rely on their own contact handlers.

### Movement controller

The optional `sang.move.controller` package (namespace
`sang.r#move.controller` in source, because `move` is a Blood keyword)
provides a deterministic kinematic capsule controller. `move_step` takes an
explicit `MoveState`, `MoveInput`, `MoveConfig`, a static `MoveWorld` and a
fixed `dt`, and returns the next state with contacts and event flags. It
handles walls and sliding, thin-wall anti-tunneling, custom gravity, jumps,
slopes with a configurable limit, stairs/step-up, platforms, landing, ground
snapping and air control; it has no genre rules. The optional `sang.move.bodies`
package connects it to `sang_physics`: a character rides a kinematic platform's
velocity and pushes a dynamic crate with a bounded impulse, while heavy or
static bodies block it. Reference:
[docs/api/move-controller.md](docs/api/move-controller.md) and
[docs/api/move-bodies.md](docs/api/move-bodies.md).
[docs/api/move-controller.md](docs/api/move-controller.md).

```blood
let world = sang.r#move.controller.move_world_new(2.0f32)
let _ = sang.r#move.controller.move_world_add_box(mut world, 1.0f32, -1.0f32, 1.6f32, 1.0f32, 0.0f32, 0.2f32)
let config = sang.r#move.controller.MoveConfig {}
let state = sang.r#move.controller.MoveState { grounded: true, surface: .Ground }
let step = sang.r#move.controller.move_step(state, input, config, mut world, sang.r#move.controller.MOVE_FIXED_DT)?
state = step.state
```

All engine queries live in one internal adapter (`sang/move/controller/query_adapter.blood`) so a
later migration to `sang_physics.queries` stays local. `examples/move_probe`
runs a scripted course (stairs, platform, ramp, wall, bypass, jump, rest)
with a proof chain, human report, `--json` and exit codes 0/4/2/1:

```sh
./scripts/blood build move_probe.main --release -o out/move_probe
env -u LD_LIBRARY_PATH ./out/move_probe --json
./scripts/blood test --release sang.move.controller --show-output
./scripts/blood test --release move_probe --show-output
```

### Deterministic parallel tasks

The optional `sang.core.tasks` package (folder `sang/core/tasks/`,
namespace `sang.core.tasks`, `caps: []`, no FFI/GPU/UI dependency) splits a
bounded CPU pass into explicit contiguous tickets `(lo, len)`, claims them
dynamically through the `std.tasks` work-stealing combinators, and places
results in ticket order. `parallel_chunks` and `par_reduce` take an explicit
worker budget (1..64), `parallel_chunks_into` fills a caller-owned buffer
with zero allocation in the package, and `par_map` maps with dynamic
`chunk_len` tiles. `par_reduce` combines ticket partials sequentially in
ticket order, so its result is bit-for-bit identical to the sequential
reference `reduce_seq` for every worker count and repeat. Full reference:
[docs/api/tasks.md](docs/api/tasks.md).

```blood
let plan = sang.core.tasks.chunk_plan(n, 4096u64)?
let sum = sang.core.tasks.par_reduce<f32>(n, 4096u64, 4u64, 0.0f32,
    |ticket: u64| -> f32 { chunk_sum(items, sang.core.tasks.chunk_of(plan, ticket)) },
    |a: f32, b: f32| -> f32 { a + b })?
```

`examples/tasks_probe` runs the bounded proof (1 000 000 elements), compares
sequential against 1, 2 and 4 workers, checks `par_map` bit parity and hash
equality, and reports p50/p95 ns with the machine load average:

```sh
./scripts/blood build tasks_probe.main --release -o out/tasks_probe
env -u LD_LIBRARY_PATH ./out/tasks_probe --json
env -u LD_LIBRARY_PATH ./out/tasks_probe --deterministic --json
./scripts/blood test --release sang.core.tasks --show-output
./scripts/blood test --release tasks_probe --show-output
```

Limits: callbacks cannot capture another closure in Blood 0.0.30, so per-ticket
work is written inline or calls a named helper; a `Tasks.Deterministic` test
cannot run in `--release` (VM-fiber-only in the test runner), so the
deterministic scheduler is checked with `tasks_probe --deterministic`; small
inputs can be slower than the sequential path, and chunked float sums are
ordered by ticket rather than a naive left fold.

### Rendering
- **GPU 3D pass** (`sang/render/gpu.blood`, `sang/render/gpu_frame.blood`): real 3D on the host's
  device via wgpu-native, driven from Blood through command buffers. Native depth buffer, hardware clipping, indexed
  meshes. Encoded before the UI HUD on the same encoder.
- **GPU skinning + instancing** (`sang/render/gpu_skin.blood`): 4-influence skinning,
  batched instanced draws (up to 256 instances per model type).
- **HDR deferred pipeline** (`sang/render/gpu_hdr.blood`): offscreen HDR with G-buffer,
  direct PBR lighting, ACES tonemapping, linear-to-sRGB.
- **Temporal anti-aliasing, optional** (`sang/render/gpu_taa.blood`): `gpu_taa_set_enabled(true)`,
  **off by default**, deferred HDR path only (on the forward path it stays inactive and the
  image stays byte-identical to off). Measured +2.95 ms at 1080p on a GTX 960 — **not
  recommended on a GTX 960-class card**; details in `docs/api/gpu-taa.md`.
- **Shadows** (`sang/render/gpu_shadow.blood`, `sang/render/gpu_pcss.blood`): directional shadow
  maps with PCF 3x3 and PCSS soft shadows.
- **Bloom** (`sang/render/gpu_bloom.blood`): HDR bloom, classic or pyramid quality.
- **Environment** (`sang/render/gpu_env.blood`): analytical IBL, procedural detail, fog,
  wet ground, puddles and reflections.
- **Post-processing** (`sang/render/gpu_post.blood`): SSAO, FXAA, color grading, dithering.
- **Transparent effects** (`sang/render/gpu_fx.blood`): ground decals (optionally tilted
  onto a slope with `slope_x`/`slope_z`), occlusion cutout, X-ray silhouettes.
- **Textures** (`sang/assets/gltf/glb_texture.blood`, `sang/render/gpu_tex.blood`): embedded GLB baseColor
  textures (PNG/JPEG, full mipmaps, sRGB, real UVs, textured static scenes via `sang.assets.gltf.glb_load_scene_textured`) and tangent-space normal
  maps on the textured model path (linear data, real UV tangents,
  renormalized mips and Toksvig roughness). Other texture maps are not
  supported yet.
- **Asynchronous loading** (package `sang.core.resources`, `sang/core/resources/resources.blood` + `sang/core/resources/reload.blood`; 15 tests in `sang.host_tests`): one worker reads and decodes,
  uploads are spread over frames within a byte budget.
- **Headless PNG** (`sang/assets/textures/png_encode.blood`): software
  rasterizer and PNG encoder for deterministic offscreen captures.

### Normal-map proof

`examples/normal_map` contains an armoured science-fiction door with a
51,234-triangle detailed mesh and a 66-triangle UV cage. A reproducible Blood
script bakes the detailed mesh into a 1024px orthographic normal map, then
renders light/mapped/detailed triplets in HDR with PCF shadows, painted metal,
a grazing key light and cyan/magenta neon lighting.

![Armoured door: low-poly without map, same low-poly with normal map, detailed mesh — left to right](docs/images/normal-map-door.gif)

*Left to right: low-poly without map (66 triangles), the same low-poly with its baked normal map (66 triangles), detailed mesh (51,234 triangles).*

```sh
./scripts/blood build normal_map.main --release -o out/normal-map
mkdir -p out/normalmaps
env -u LD_LIBRARY_PATH ./out/normal-map --out out/normalmaps --size 1024 --width 800 --height 800
```

### Water: Stylized and Realistic

`examples/water` demonstrates opt-in water zones on the HDR deferred path with
two open presets. `Realistic` is an art-direction starting point, not a photorealistic rendering mode. `Stylized` keeps the bright cartoon gradient, continuous
shore foam and sun trail. `Realistic` adds mirrored planar reflections,
clipped below-water refraction, a displaced Gerstner mesh, two-phase flow and
irregular foam. Both use real procedural rocks, posts and a bridge; the night
scene uses emissive cyan/magenta panels and their planar reflections instead of
striped environment cards. `gpu_water_set_trail_anchor(x, z)` pins the sun
trail to a fixed world point so it no longer swims when the camera moves;
`gpu_water_clear_trail_anchor()` restores the legacy camera-following
behavior. `--trail-demo` captures both behaviors at two camera positions.

![Stylized water](docs/images/water-stylized.gif)

![Realistic water](docs/images/water-realistic.gif)

[Side-by-side comparison board](docs/images/water-comparison.png)

```sh
./scripts/blood build water.main --release -o out/water
env -u LD_LIBRARY_PATH ./out/water --out out/water-stylized
env -u LD_LIBRARY_PATH ./out/water --realistic --out out/water-realistic
env -u LD_LIBRARY_PATH ./out/water --bench
```

The GIFs have 16 frames at 640x360. `--bench` measures disabled, Stylized and
Realistic cases with the same props and camera at 2560x1440, using real GPU
timestamps. Per-preset p50/p95, allocation arithmetic and the no-water identity
proof are in [docs/api/water.md](docs/api/water.md) and
[docs/CHANGELOG.md](docs/CHANGELOG.md).

Limits: one shared planar level per frame, orthographic oblique clipping,
adjustable but limited reflection geometry, screen-space disocclusion artifacts,
one directional Gerstner wave rather than a fluid solver, and no caustics or
rain-ring integration. The fullscreen target and the optional planar targets
are real memory costs.

### Animation
- **glTF 2.0 loader** (`sang/assets/gltf/glb.blood`): pure Blood, CPU-only. All clips,
  selection by index or name, non-indexed primitives, generated normals,
  CPU skinning (4 weights).
- **Static multi-mesh scenes**: all nodes/primitives, world transforms,
  materials (baseColor, emissive, metallic/roughness, doubleSided).
- **Rigged multi-mesh scenes**: all mesh+skin nodes with real
  JOINTS_0/WEIGHTS_0, shared skin, all clips, per-primitive materials.
- **Instance transforms** (`sang/render/model_transform.blood`): position, yaw, scale, tint.

### Camera
- **Perspective** (`sang/render/camera.blood`): eye/target/up, FOV, view-projection.
- **Isometric orthographic** (`sang/render/ortho_camera.blood`): Y-up iso view with
  ground basis so WASD/arrows stay consistent at any rotation. Follow.
- **Dynamic orbit** (`sang/render/orbit_camera.blood`): target, yaw, pitch, distance,
  zoom changed every frame with smoothed advancement. Limits are game
  parameters.

### Input and interface
- **Native mouse** (`sang.core.input` state in `sang/core/input/mouse.blood`;
  host adapters and picking in `sang.render`, `sang/render/mouse_host.blood`):
  state from raw host events, headless injection, screen-to-XZ picking
  for orthographic cameras.
- **Gamepad** (`sang.core.input` state in `sang/core/input/gamepad.blood`;
  `GamepadHost` FFI in `sang.platform.input`, `sang/platform/input/gamepad_host.c`):
  hot-plug, dead zones, rumble; evdev on Linux, XInput on Windows.
- **Named actions** (`sang.core.input`): rebindable keyboard, mouse and gamepad
  bindings, saved to a versioned text file.
- **Interaction helpers** (`sang.core.input`): input aggregation.
- **Debug metrics** (`sang/tools/profiler_cpu/debug.blood`): FPS counted only
  on accepted presents.

### Audio
- **Procedural audio** (package `sang.audio.procedural`, `sang/audio/procedural/procedural.blood`; core `sang.audio.core`, `sang/audio/core/audio.blood`): synthesized effects, 32-voice mixer with per-voice gain/pan/pitch, offline engine and WAV bytes.
- **Spatial audio** (package `sang.audio.spatial`, `sang/audio/spatial/audio_spatial.blood`; reverb in `sang.audio.core`, `sang/audio/core/audio_reverb.blood`): sounds muffled by walls, computed from the collision world, and reverb per place.
- **WAV and OGG** (package `sang.assets.audio`, `sang/assets/audio/wav.blood` / `sang/assets/audio/ogg.blood`; decoder in `sang.platform.audio`, `sang/platform/audio/ogg_vorbis.c`): PCM16 WAV and Ogg Vorbis music.
- **Audio device** (`sang.platform.audio`, `sang/platform/audio/audio_host.c` + `sang/platform/audio/audio_alsa.c` / `sang/platform/audio/audio_device_wasapi.c`; contracts in `sang.core.platform_api`): ALSA on Linux, WASAPI on Windows, with recovery when the device disappears.

### Game services
- **Save files** (packages `sang.core.serialize` and `sang.core.io`): atomic,
  versioned and game-tagged, with a backup copy, corruption detection, chained pure
  migrations and guarded writes that never overwrite an unreadable original.
- **Hot reload** (`sang/core/resources/reload.blood`): models and textures reload while the game
  runs, during development only; an invalid file keeps the previous version.

### Game proofs
- **Per-step fingerprints** (`sang/proofs/replay.blood`): FNV-1a 64 over raw state bits,
  chained per tick; same seed + same inputs give the same chain on the same
  build and platform (cross-platform bit-exactness is not claimed).
- **Replay logs** (`sang/proofs/replay.blood`): one input word per tick in a checksummed
  file; two runs compare fingerprint by fingerprint and report the first
  diverging tick.
- **Crash replays** (`sang/proofs/replay.blood`): a failure is captured with its input log
  and minimized by delta debugging: first the inputs of a chunk are idled (the log keeps its length), then chunks of the whole log are removed; every candidate is replayed before it is accepted.
- **Crash reports** (`sang/proofs/crash_report.blood`): complete inputs are appended during the run and replay is compared with origin steps and fingerprints, including save checkpoints; partial tails are flagged and incomplete replays are refused. `waves_cli C` prints the replayed fingerprint or the first divergent step.
- **Prefix exploration** (`sang/proofs/explore.blood`): a light Go-Explore search over
  a game-defined cell archive, within a replay budget. It returns the log that reaches
  the goal, or "not reached in budget"; it never claims a state is impossible.
- **Traversal bot** (`sang/proofs/walk_bot.blood`): walks the deterministic navgrid path,
  one quantized input word per tick; a stuck bot reports the level not
  playable, with the replay that shows the problem. See
  [examples/proofs](examples/proofs/).
- **Gameplay components** (`sang/game/`, package `sang.game`): persistent ids
  never reissued, a bounded ordered event queue with signaled overflow, zone
  triggers, ordered objectives with data rules and entity prefabs with
  variants; component fingerprints fold into `replay_run`. See
  [docs/api/game.md](docs/api/game.md). Two games use it: the Courier proof
  ([examples/proofs](examples/proofs/), converted with bit-identical replay
  fingerprints) and the `waves` command game
  (library [examples/waves](examples/waves/), program [examples/waves_cli](examples/waves_cli/): victory, defeat, restart, replay, first
  divergence, minimization).
- **District gate** (`examples/proofs`, `proofs --districts N`): plays N seeded districts with
  the same bot, keeps going after a rejection, reports the typed cause and reproduction command of
  each one, and judges the player-facing figures (distinct street networks and routes, route share,
  turns, length, detours, open cells, goal on an exit, decor). Its checks are listed under
  `gate.checks` in the JSON. A route is the shortest path of open cells from the west exit
  (cell 36) to the goal, breadth-first in west, east, north, south order; distinct routes
  are distinct cell sequences. Over 72 lots of 1000 seeds, 96.3 per cent of the districts
  have a detour around a route cell (54.6 per cent same length, 45.4 per cent a longer
  second itinerary). With the exact segment clearance of
  `sang.nav.grid`, 1000 of 1000 seeds are accepted. `proofs --district-map
  <seed>` prints the map, the bot status and its positions. It also measures the render
  budget of every seed — the cost actually submitted, computed without a GPU by the same
  builders the renderer uses — and rejects a seed over the limit with the `render_budget`
  cause (value and limit in the JSON); jumping variants are measured by the missions gate,
  not here.

### Scenes and command line
- **Text scenes** (packages under `sang/scene/`, [docs/SCENES.md](docs/SCENES.md)):
  models, prefabs, lights, ground, puddles and cameras in one readable file,
  with reversible edits.
- **Cinematics** (packages `sang.scene.cine` / `sang.scene.cine.check` under `sang/scene/cine/`, [docs/api/cinematics.md](docs/api/cinematics.md)):
  format 2 `track`/`key` blocks for camera plans and cuts, curved travelling,
  focal changes, object look-at, shake and fade; character clips, crossfades,
  movement with stride-driven clip time and gaze; light cues; sound, music,
  subtitles and game events. Pure deterministic evaluation at `t`, pause,
  bit-exact immediate finish, controls with `file:line:col` cause/remedy, and
  `sang cine check` / `sang cine render --at` / `--vignettes` on the shared
  scene render path.
- **Filming and demo capture** (package `sang.film`, folder `sang/film/`,
  [docs/api/film.md](docs/api/film.md), 11 tests): generic offline capture for
  trailers and demos. A plan (size, fps dividing 48000, frame count), stable
  5-digit `f_00000.png` numbering, a `film.json` manifest and offline
  interleaved stereo audio written as a 48 kHz 16-bit stereo `audio.wav`.
  The game-agnostic session (`film_session_begin` / `film_session_capture` /
  `film_session_finish`) takes the PNG bytes and audio block of each fixed
  step; `sang cine record` renders a format 2 cinematic range at fixed fps to
  PNG frames, `audio.wav` (silent in this lot), `film.json`, and `cues.json` /
  `subtitles.srt` when the scene has event or subtitle tracks. Video encoding
  (ffmpeg) stays external.
- **`sang` command** (`cli/`, [docs/CLI.md](docs/CLI.md)): list, check, repair,
  edit, render and export a scene, record a cinematic range (`sang cine
  record`), or create a project. Every answer exists as JSON. The checks find
  floating objects, halos without a lamp and more, and give the cause and the
  fix. It also writes and verifies the model directory manifest and runs the
  incremental import cache (`sang assets manifest [--check]`, `sang assets
  import`; see [docs/CLI.md](docs/CLI.md)).
- **MCP scene server** (`mcp/`, package `sang_mcp`,
  [docs/api/mcp.md](docs/api/mcp.md)): separate native stdio JSON-RPC server
  for agent composition of the same textual scenes. Modern 2026-07-28 and
  legacy 2025-11-25 are supported; rooted `scene.read`/`scene.check` are
  read-only, `scene.propose` returns a canonical candidate and semantic diff
  without writing, and `scene.apply` requires the same batch, base hash,
  proposal id and explicit confirmation before an atomic verified write.
  Nested track/key editing is refused until shared nested operations exist.
- **Visual scene editor** (`editor/`, package `sang_editor`,
  [docs/api/editor.md](docs/api/editor.md)): native anthracite/red Blood studio shell around
  the shared 3D scene render path (workspace bar with Scene active and future
  workspaces disabled, resizable side panels, left tool rail + object list,
  central 3D
  viewport with anchor selection circle and projected XYZ gizmo, right
  inspector and model library, ambient and light controls, thumbnail model
  palette, persistent scene notes, clickable `scene_check` findings,
  contextual status hints). Select in the list or the viewport; a free edit
  camera separate from the scene camera (middle-drag or Alt+left orbit,
  Shift+middle or right-drag pan, plain wheel zoom, F frame — anchor-based),
  modal G/R/S tools (move with X/Y/Z, yaw-only rotate, uniform scale; left
  release/Enter confirms one history entry, right click/Escape cancels),
  click-drag XZ move, Shift+wheel height and Ctrl/Primary+wheel scale,
  draggable inspector numeric fields (live preview, one history entry on
  release, cancel restores) and an inline color picker (swatch, hue strip,
  saturation/value canvas); edit light colour/intensity/range/shadow and
  ambient exposure/colour with
  immediate viewport updates, add models from rendered previews, write notes
  saved with the scene (readable and resolvable from `sang scene notes` /
  `sang scene note`), snap, undo/redo, preview, save, reload on external
  changes with explicit Overwrite / Save elsewhere / Discard edits conflict
  resolution (save elsewhere keeps both versions and follows the new file),
  export a standalone folder. Every edit is
  a `SceneOp` on `SceneHistory`, and the same action sequence as `sang scene
  edit` writes the same bytes. Its **message box**
  ([docs/api/editor-messages.md](docs/api/editor-messages.md)) sends a
  natural-language request to a user-configured local command (no key, no
  network, nothing runs before the explicit Send click); the command edits a
  candidate copy, the editor shows a coloured before/after line diff, and the
  original file changes only after Accept. ACP dialogue is not implemented. Agent access is provided separately by
  `sang_mcp`; no agent panel is added to the editor.

### Tools
- **Demo viewer** (`viewer/`): loads a GLB, animates it in a native window,
  headless PNG capture. Demonstrates every rendering path.
- **GPU timing** (`sang/render/gpu_timing.blood`): real GPU timestamps
  (p50/p95 per pass); pure percentiles in `sang.tools.profiler_gpu`.
- **CPU scopes** (`sang/tools/profiler_cpu/cpu_scope.blood` API, C registry in
  `sang/platform/audio/cpu_scope.c`): time per system, p50/p95/p99, CSV export.

## Native code and permissions

SANG asks for more than a pure Blood package, for these reasons:

- **Native code (FFI)**: a small C layer drives the window hook, the GPU host
  (wgpu-native), audio devices, gamepads, OGG decoding and CPU timers in the
  platform packages (`sang.platform.gpu` and `sang.platform.window` for GPU and
  window, `sang.platform.audio` for audio and Ogg). Everything else is Blood.
  A program or test that provides a service from an FFI package (for example
  `ui.WindowHost` or `sang.platform.gpu.GpuHostLive`) declares
  `allow_ffi: true` on that dependency in `package.blood`.
- **Files (`.Fs`)**: loading assets and saving user settings.
- **Processes (`.Process`)**: only the debug panel
  (`sang/tools/profiler_cpu/debug.blood`), which runs
  `nvidia-smi` with fixed arguments, and only while the panel is visible.
- **BLAKE3** in `vendor/image` identifies cached images. It protects nothing.

See [SECURITY.md](SECURITY.md) to report a vulnerability.

## Minimal example

A compilable, tested example lives in [`examples/minimal/`](examples/minimal/).
It demonstrates deterministic fixed-timestep simulation, the fixed clock,
and isometric camera projection:

```blood
fn simulate(steps: u64) -> minimal.EngineState {
    let state = minimal.EngineState {}
    let state = minimal.apply_input(mut state, .Right)
    for _ in 0..steps { state = minimal.tick(mut state) }
    state
}

test "minimal: fixed-timestep simulation is deterministic" {
    let a = simulate(30u64)
    let b = simulate(30u64)
    assert minimal.same_state(a, b)
    assert a.tick == 30u64
}
```

Run it with:

```sh
./scripts/blood test --release minimal
```

## Night street example

![A wet night street with a lamp post, two neon signs, a hound automaton and a hovering wasp drone](docs/images/street.jpg)

[`examples/street/`](examples/street/) is a small playable showcase written
for SANG: asynchronous GLB loading, model materialization, blended skeletal
poses, instances, dynamic lights, a directional shadow map, wet ground with
puddles and reflections, light fog, bloom, rain sprites and view culling on
the public API only. `--bench <out.json>` runs a deterministic 90 s camera path
(cold then hot pass) and writes a JSON report; the scene has no day or dry phase.

```sh
./scripts/blood build street.main --release -o out/street
env -u LD_LIBRARY_PATH ./out/street --headless out/street.png --width 1280 --height 720
./scripts/blood test --release street --show-output
```

The street layout (materials, wet ground and puddles, shapes, environment
cards, models, instances, lights, camera, halos, groups, prefab, prefab
overrides, exceptions) lives in [`examples/street/street.scene`](examples/street/street.scene);
its animation logic stays in Blood and shares the single `sang.scene.render.scene_render_*`
render path with the CLI (`examples/street --frozen` matches `sang scene
render` byte for byte). The scene format and check rules are in
[docs/SCENES.md](docs/SCENES.md), the `sang` command reference in
[docs/CLI.md](docs/CLI.md), and the API in
[docs/api/scene.md](docs/api/scene.md).

```sh
./scripts/blood build sang_cli.main --release -o out/sang
./out/sang scene check examples/street/street.scene
./out/sang scene render examples/street/street.scene --out out/street-scene.png
```

`examples/street/cine.scene` is a 24 s cinematic in the same street: four
camera shots (fade-in wide, curved travelling following the hound, wasp shot
with shake, crane-out with fade to black), two character tracks with clips,
crossfades and stride-driven walking, two light cues, sound and music cues,
four subtitles and six game events. Its images are in `docs/images/cine-*`
(establishing shot, hound shot, wasp shot and a reproducible 6-tile vignette
sheet). The scene check, deterministic reader and bit-exact immediate-finish
state are covered by `examples/street/street_cine_tests.blood`.

```sh
./out/sang cine check examples/street/cine.scene
./out/sang cine render examples/street/cine.scene --at 3.0 --out out/cine-3.png --width 960 --height 540
./out/sang cine render examples/street/cine.scene --vignettes --out out/cine-sheet.png --width 960 --height 540
```

See [examples/README.md](examples/README.md) for the command list and what
the scene test checks, and [docs/GETTING_STARTED.md](docs/GETTING_STARTED.md)
for a complete guide from empty directory to animated model.

## Visual scene editor

![SANG editor: street scene viewport with object list, inspector, model library and findings](docs/images/editor-main.png)

The editor is the `editor/` program package (binary `out/sang-editor`,
package `sang_editor`). It shares the scene file, the reversible
`SceneOp`/`SceneHistory` operations and the SANG scene render path with the
CLI; the viewport draws the scene with the same `sang.scene.render.scene_render_*` path
and the opaque UI panels sit over it via the ui host pre-pass.

The studio shell keeps the accent red (`0xdc2626`, text `0xf87171`) on an
anthracite background. Its top bar registers Scene, Cinematics, Assets,
Lighting, Materials, Effects and Animation; only Scene is enabled, and the
others are explicitly disabled until their real controls exist. There is no
Agent panel. Six-pixel splitters resize the left and right panels by drag or
focused Left/Right arrows; widths are bounded, and cancelling a drag
restores the press value. Window resizes refit the panels around a minimum
central viewport.

```sh
# build once
./scripts/blood build sang_editor.main --release -o out/sang-editor

# windowed editor on a working copy of the street scene
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene

# deterministic offscreen capture with the same UI and 3D pass
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot out/editor.png --demo main

# message box: the command receives SANG_EDITOR_SCENE (candidate copy),
# SANG_EDITOR_REQUEST and SANG_EDITOR_ORIGINAL; Accept saves its result
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --command "sh editor/fixtures/fake_agent.sh" --demo messages --headless \
  --shot out/editor-messages.png

# persistent notes panel, live light/ambient edits, and deterministic mouse demo frames
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot out/editor-notes.png --demo notes
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot out/editor-lights.png --demo lights
# inline color picker demo
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot out/editor-color.png --demo color
# studio shell: pointer drags and focused-arrow resizing (width >= 960)
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot out/editor-studio.png --demo studio
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 960 --height 540 --headless --demo mouse --frames-dir out/mouse
```

Notes are ordinary format 1 `note` blocks in the scene file, linked to an
object, a position and an optional cinematic instant; read or resolve them
from a terminal with `sang scene notes <scene>` and `sang scene note resolve
<scene> <id>`. The viewport supports click-drag XZ movement, a free edit camera separate
from the scene camera (orbit/pan/plain-wheel zoom/F frame, anchor-based),
modal G/R/S tools, Shift+wheel height and Ctrl/Primary+wheel scale, all
undoable; a real-window resize resynchronizes picking and rendering, and
plain letters arrive as `InputKind.Text` from `EV_TEXT` to drive the viewport
shortcuts (multi-byte IME text is not a shortcut); the light inspector and
ambient controls update the shared render path immediately; the model palette
shows rendered thumbnails. The message box sends nothing until
the explicit **Send** button; a command failure, timeout, empty change or
invalid candidate is reported without touching the scene. **Cancel** discards
a proposal; **Accept** installs it as one undoable history step and saves the
canonical scene. An empty command disables the box with an explanation.
ACP dialogue is not implemented. The separate `sang_mcp` stdio server is
the agent integration path; the editor has no agent panel.
`editor/editor_tests.blood` checks the model/messages/diff logic, notes and
CLI round trip, mouse/wheel/modifiers edits, thumbnail pixels and upload ids,
light/ambient edits, the fake-agent flow (cancelled and accepted), byte for
byte equivalence with `out/sang scene edit`, reload/conflict, export and
reproducible headless captures, workspace refusal, panel bounds/cancel and
real pointer routing and focused-arrow resizing (`--demo studio`). The captures are
`docs/images/editor-main.png`, `docs/images/editor-messages.png`,
`docs/images/editor-edited.png`, `docs/images/editor-notes.png`,
`docs/images/editor-lights.png` and `docs/images/editor-mouse.gif`; the
interface is laid out for 960x540, 1280x720 and 2560x1440; narrow windows
show fewer workspace tabs.

## MCP scene server

Build and launch the separate server with an explicit project root:

```sh
./scripts/blood build sang_mcp.main --release -o out/sang-mcp
env -u LD_LIBRARY_PATH ./out/sang-mcp --root /absolute/path/to/project
```

For [Street](docs/api/mcp.md#try-street), export a standalone copy first:
the source scene uses parent-relative model paths that MCP rejects.

The agent workflow is **read → check → propose → human review → apply**.
Every tool result, `isError` included, carries `schema_version`; each tool
publishes an `outputSchema` that `scripts/mcp_contracts.py` checks against real
results.
Proposal state is self-contained, so apply also works after a server restart.
Read/check/propose never write; apply re-reads under a sidecar lock, rejects
stale bases and invalid candidates, writes atomically and verifies the result.
Only relative `.scene` files beneath the root are exposed; model and track/key
asset references are confined to the same root before checks. See
[docs/api/mcp.md](docs/api/mcp.md) for the protocol, operation schema and
security limits. There is no AI panel and no ACP adapter in this slice.

The same server also drives registered games windowless (`game.list`,
`game.run`, `game.step`, `game.observe`, `game.assert`, `game.replay`;
CLI `sang game ...`): each game publishes its goal, input descriptions,
legends and end reasons, and every response names what its numbers mean,
with an explicit end reason when a run finishes. See
[docs/api/game-proofs.md](docs/api/game-proofs.md).

## Prerequisites

On both systems: **Blood** 0.0.30 (pre-alpha), **wgpu-native** 29.0.1.1, and
**Clang** 19 or later (C23, `#embed`) for the C sources.

- **Linux x86-64**: Wayland or XCB, a **Vulkan** driver, and the development
  files of **ALSA** and **libvorbis**.
- **Windows x64**: a Direct3D 12 driver, and LLVM (`clang`, `lld-link`) on the
  `PATH`. Ogg and Vorbis are built from the vendored sources. Follow
  [the Windows workflow](.github/workflows/windows.yml) step by step: it is the
  exact recipe used to build and test.

## Installation as a dependency

Before `sang new`, run `sang doctor [sang-root] --json` to check that the
scaffold package manifests and build wrapper are readable. This read-only
check does not probe the compiler, drivers or GPU.

SANG is a multi-package workspace: there is no `sang` package to depend on.
Place a SANG checkout inside your project (`vendor/sang/`, a copy or a Git
submodule) and list your game package plus the SANG packages in the
dependency closure as workspace members in `workspace.blood`:

```
Workspace {
    toolchain: "0.0.30"
    members: [
        "game",
        "vendor/sang/examples/minimal",
        "vendor/sang/sang/core/time",
        "vendor/sang/sang/tools/profiler_cpu",
        "vendor/sang/sang/tools/profiler_gpu",
        "vendor/sang/sang/core/platform_api",
        "vendor/sang/sang/core/render_api",
        "vendor/sang/sang/core/base",
        "vendor/sang/sang/core/input",
        "vendor/sang/sang/assets/gltf",
        "vendor/sang/sang/assets/textures",
        "vendor/sang/sang/render",
        "vendor/sang/vendor/image",
        "vendor/sang/vendor/math",
        "vendor/sang/vendor/ui",
        "vendor/sang/vendor/abi",
        "vendor/sang/vendor/ui.authority",
        "vendor/sang/vendor/ui.doc",
        "vendor/sang/vendor/ui.handoff",
        "vendor/sang/vendor/ui.render_plan",
        "vendor/sang/vendor/ui.tokens",
        "vendor/sang/vendor/verify",
    ]
}
```

Workspace members must be real directories inside the workspace root.
Then depend on the packages you use directly from `game/package.blood`:

```
Package {
    name: "my_game"
    deps: [
        Dep { name: "minimal" },
        Dep { name: "sang.core.time" },
        Dep { name: "sang.render" },
        Dep { name: "math" },
    ]
}
```

Add packages to `members` and `deps` together as you use them; a program or
test that provides a service from an FFI package (for example
`ui.WindowHost`, `sang.platform.gpu.GpuHostLive` or
`sang.platform.audio.AudioHostLive`) declares `Dep { name: "...",
allow_ffi: true }`. See [docs/GETTING_STARTED.md](docs/GETTING_STARTED.md)
for the complete executable walkthrough.

## Tests

The [portable checks](.github/workflows/contracts.yml) run on pushes and
pull requests to main, on Linux and Windows, from a clean clone. They run
blood check, lint of the contract packages, and the gate, portable and UI test
plans declared in scripts/ci-packages.tsv. The software-render job runs the
editor, sang.host_tests and Street tests and requires a lavapipe or WARP
adapter; no hardware GPU or file outside the repository is needed. Street is
also rendered headless on that software driver. [docs/CI.md](docs/CI.md) lists
every workspace package and whether CI tests it or excludes it, with the reason.
The Windows workflow (windows.yml, manual or on the windows branch) builds the
viewer and runs the two MCP symlink tests against a fixture made by PowerShell;
it is not triggered by every pull request. GPU captures on published hardware
and benchmarks are separate: see [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

```sh
./scripts/blood test --release sang
```

That selects all 639 tests of the `sang.*` packages. Tests are colocated
with sources in `*_tests.blood` files (plus inline tests in programs). The example
packages have their own tests (`./scripts/blood test --release street`,
`./scripts/blood test --release crowd`,
`./scripts/blood test --release proofs`).

## Platforms tested

- **Linux x86-64**: Wayland and XCB, Vulkan. The reference platform, measured on
  a GTX 960; the editor ergonomics batch was also validated on Hyprland 0.57.2
  at 2560x1440 fullscreen. The new studio shell and splitter drags are
  currently verified headless at 1280x720 and 2560x1440, not yet in a real
  window.
- **Windows x64**: Direct3D 12, WASAPI, XInput. The portable, UI and
  software test plans, the CLI, MCP and Street tests run on Windows by
  contracts.yml on every pull request to main. windows.yml builds the viewer
  only on pushes to the windows branch and on manual dispatch, not on every PR.
  CI has no hardware GPU, sound card or gamepad: rendering is checked with a
  software rasterizer (WARP), and speed, sound and gamepads on real Windows
  hardware are not measured yet.
- **Linux CI**: Ubuntu 24.04 without GPU; rendering is checked with the lavapipe
  software driver.
- **macOS**: no port yet.

## Status and limits

SANG is **pre-alpha**, tracking the pre-alpha Blood language (0.0.30).
Expect breaking changes between any two versions. No backward
compatibility is guaranteed before 1.0.

Known limits:

- The district world builds no interior geometry (interiors are described only), and
  the district gate measures walking without jumps.
- District indices are limited to |dx|, |dz| <= `WORLD_COORD_MAX` (200000): beyond it the
  f32 world position (36 m per district) can no longer represent the 4 m cells and prop
  offsets, so `world_district` refuses with an empty district instead of degenerate boxes
  (first zero-width prop box measured at |dx| = 233017).
- **Windows without DXC**: `gpu_attach` is refused (`GPU_ERR_NO_DXC`) when `dxcompiler.dll`/`dxil.dll` are not loadable; without them D3D12 falls back to FXC and renders incomplete frames while reporting success, so the refusal is explicit (`sang scene render` exits non-zero). Get the DXC redist from https://github.com/microsoft/DirectXShaderCompiler/releases and put `dxcompiler.dll` and `dxil.dll` next to the executable or on `PATH`.
- Flipbook depth thickness (FxFlipbookSprite.thickness, 0..1) interpolates
  between the exact flat card (0) and a camera-facing ellipsoid impostor (1),
  with soft-particle fade. Transparent flipbooks do not write depth. Use
  gpu_fx_submit_flipbook_effect for one far-to-near order across all layers;
  do not mix legacy and composed submission in the same frame.
- Flipbook cost options (FxFlipbookOptimizations) are opt-in and composed-only:
  per-frame tight rectangles, early lighting-fetch rejection and an eight-light
  effect mask. All default to false; see docs/api/gpu-effects.md for the measured
  cost and the remaining budget limits.
- BC3 flipbooks use standard DDS DX10 arrays and require the conditional
  texture-compression-bc device feature. Compressed slots use conservative
  full-cell visible rectangles; the existing RGBA path is unchanged. Original
  PNG sheets, or legacy RGBA deliveries, remain the fallback. See
  docs/api/gpu-effects.md for the delivery layout and real
  padded byte budget.
- Repacked relief sheets store alpha-weighted reference luminance in R,
  local relief in G and the original density in A. Palette manifest hex
  colors are sRGB and are converted to linear before lighting; emission is
  applied once, followed by ACES. Before BC3, tools/flipbook_extend_rg.py
  extends R/G into integer A<26 pixels independently per frame cell,
  preserving A and B. The viewer reads `chaleur`/`gamma`/`coeur`/`hdr`/`relief`/`p3a` from
  the manifest (`chaleur` becomes the palette heat scale, h = sat(R * `chaleur`));
  default API values remain bit-identical. See docs/api/gpu-effects.md.
- No macOS port exists; what one has to add is listed in
  [Architecture](docs/ARCHITECTURE.md).
- Editor v0 is a desktop editor validated on the Linux reference platform; its
  free edit camera is separate from the scene camera (no cinematic timeline
  editing, material/puddle authoring, multi-object selection or multi-window
  workspace yet; ACP dialogue is not implemented). Rotation is yaw
  only (R tool, Y axis), scale is uniform only, framing is anchor-based (not
  mesh bounds) and the selection overlay is an anchor circle with a projected
  XYZ gizmo, not a true mesh outline. Real wheel injection is not verified on
  this Hyprland build (no scroll dispatcher, root-only `/dev/uinput`);
  plain-wheel zoom is covered by headless EV_SCROLL demos/tests at 1280x720
  and 2560x1440. Only the Scene workspace is enabled; the other registered
  workspaces are disabled, real-window splitter dragging is not verified yet,
  and splitters do not yet change the host cursor. The message command runs
  synchronously on the UI thread with a timeout; the editor has no network
  access and stores no keys.
  Scenes whose relative model paths leave the working copy layout still open,
  with missing-model findings reported by `scene_check`.
- MCP 0.1.0 exposes only top-level `SceneOp` batches: nested track/key
  editing, asset import, rendering and interactive editor control are not
  implemented. Its sidecar lock coordinates cooperating `sang_mcp` processes,
  not arbitrary local writers, and `confirm: true` must be gated by the MCP
  host after human review.
- Windows is young: see the platforms above for what is not proven.
- The visual physics (`sang.physics.visual` debris and corpses) is separate
  from real rigid bodies, which live in the optional [sang_physics](docs/api/physics3d.md) package
  (`Rigid-body physics` above): hinge and ball joints; convex shapes
  collide against triangle meshes via sample-point contacts
  (`convex_mesh.blood`, BVH-accelerated).
- The dense grid counting sort (`sang_physics/grid_sort.blood`) is an XZ
  neighborhood index for many mobile points: fixed capacity chosen at
  construction, positions projected on the XZ plane, out-of-grid points
  excluded and counted. It complements the BVH broadphase; it is not a
  contact broadphase.
- Normal maps are sampled on the textured model path only (rigged and static
  scenes, synchronous and staged resource loader); cutout passes do not carry
  them yet, and other texture maps remain unsupported.
- The deferred HDR path requires a multi-primitive rigged scene.
- Audio output on Linux uses ALSA only.
- Water is available on the HDR deferred path only, with horizontal rect/disc
  zones (max 8), optional displaced Gerstner geometry, planar reflection and
  clipped refraction, and environment-map fallback. The view is orthographic,
  one planar level is shared per frame, and disocclusion remains screen-space;
  see [the water API and limits](docs/api/water.md).
- Deterministic parallel tasks (`sang.core.tasks`) are limited to bounded CPU passes over explicit `(lo, len)` chunks: worker budgets cap at 64, `par_map` and `parallel_chunks_into` use `Tasks.width()` rather than an explicit budget, the package allocates only bounded result buffers (or none with a caller buffer), small inputs can be slower than sequential, and chunked float reductions are ordered by ticket (bit-identical to `reduce_seq`, not a naive left fold). A Blood 0.0.30 parallel callback cannot capture another closure, so `par_reduce` takes a per-ticket callback and an ordered combine; `Tasks.Deterministic` cannot run in a `--release` test (use `tasks_probe --deterministic`).
- The software rasterizer is a fallback for headless captures.
- Game proofs are simulation-only: fingerprints prove bit-exact determinism on the same build and platform, not across platforms, and the traversal bot moves on the XZ plane with 8 quantized directions (no jumping, no dynamic obstacles).
- The movement controller is kinematic and capsule-only (solid boxes and one bilinear height field). Moving bodies are AABB boxes rebuilt each step by the caller, so rotated crates are approximated by their bounds; there are no trimesh obstacles, no non-vertical gravity, and a jump drops the platform's velocity; height-field terrain is point-sampled under the capsule center, and step-up may advance forward by up to one capsule radius.
- Filming (`sang.film`) captures only: the package declares `.Fs` and holds no
  GPU or audio device; the caller supplies rendered PNG bytes and offline
  audio blocks. WAV output is 48 kHz 16-bit stereo only and is collected in
  memory until finish; `sang cine record` writes a silent audio track in this
  lot, does not mix game audio and does not burn subtitles into the frames;
  its range must fit the scene duration, `--width`/`--height` minimum 64, at
  most 1000000 frames, and frame numbering starts at `f_00000.png`; video
  encoding (ffmpeg) stays external.
- Cinematics (format 2) have no depth of field; camera fade darkens exposure,
  ambient and lights rather than compositing a 2D overlay (halos are not
  faded); `sang cine render` evaluates subtitles, music, sounds and events
  in the state and JSON report but does not play audio or burn subtitle text
  into the PNG; character crossfades blend two clips; bit-exactness is claimed
  on one build and platform only.

## Repository layout

```
sang/          engine library packages (40 packages, no root package since V1.I)
  core/          base, input, io, platform_api, render_api, resources, serialize, tasks, time
  assets/        gltf, textures, audio
  audio/         core, procedural, spatial
  collision/     sang.collision (static world, solids, height fields)
  move/controller/ sang.move.controller (kinematic capsule controller)
  nav/grid/      sang.nav.grid (grid navigation and flow fields)
  anim/ik/       sang.anim.ik (visual IK, body/weapon contacts)
  physics/visual/ sang.physics.visual (debris and corpse slide)
  env/           procgen (terrain/surfaces) and particles (aura FX)
  render/        sang.render (GPU pipeline, HDR, water, shadows, cameras, GLB render, mouse host; 51 tests)
  scene/         sang.scene + ops, check, runtime, cine, cine/check, render
  film/          sang.film (filming and capture: FilmPlan/FilmSession, film.json, 48 kHz WAV; 11 tests)
  tools/         profiler_cpu (CPU scope API, DebugState) and profiler_gpu (percentiles)
  platform/      audio, gpu, input, window (C FFI hosts, FFI layers)
  proofs/        sang.proofs (replay, crash minimization, prefix exploration, walk bot; 28 tests)
  host_tests/    host-dependent resource/reload/GPU/glTF/texture/engine tests (sang.host_tests; 242 tests)
sang_physics/  optional rigid-body package (sang_physics, 125 tests) + sang_physics/queries (15 tests) + dense grid counting sort (grid_sort.blood)
viewer/        demo viewer executable (namespace sang_viewer)
cli/           'sang' command-line application (namespace sang_cli)
editor/        visual scene editor executable (namespace sang_editor; 22 tests)
mcp/           MCP stdio scene server (namespace sang_mcp; 17 tests, two require symlinks)
examples/      example programs and proofs (examples/README.md; minimal is the pure witness package with EngineState)
docs/          documentation (API reference, guides, SCENES.md, CLI.md)
assets/        test models (GLB fixtures with their licenses)
scripts/       build, verification, and documentation scripts
skills/        agent skill documentation
tools/         compiler wrapper (wgpu-cc)
vendor/        vendored dependencies (abi, image, math, ui, ui.authority, ui.doc, ui.handoff, ui.render_plan, ui.tokens, verify)
```

## License

MIT — see [LICENSE](LICENSE). Copyright (c) 2026 96Ems.

Bundled test models carry their own licenses; see
[assets/models/README.md](assets/models/README.md) for details.