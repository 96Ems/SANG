---
name: sang
description: Use the SANG game engine libraries (Blood packages sang.*, no `sang` monolith since V1.I) for a game session — fixed-timestep clock (package sang.core.time: FixedClock/advance_fixed), 60 Hz tick, Y-up isometric orthographic camera with ground basis (consistent WASD/arrows) and follow, multi-entity triangle submission (ModelTransform: position/yaw/scale/tint), rigged GLB loading with clip listing and selection by index or name (package sang.assets.gltf), runtime animation graph with timed transitions and walk-phase foot sync during a fade (package sang.anim.graph), phase-driven support-foot lock (package sang.anim.ik foot_lock_*), CPU skinning, HDR rendering, water zones with Stylized/Realistic presets (planar reflection/refraction, Gerstner mesh, depth color, shore foam, waves/currents, sun/neon reflections), tangent-space normal maps, text scenes (format 1 and 2), cinematic tracks with deterministic `sang cine` check/render/record, offline filming and demo capture (package sang.film: FilmPlan/FilmSession, 5-digit PNG frames, film.json manifest, 48 kHz stereo audio.wav), the `sang_editor` visual scene editor with its anthracite/red studio shell, resizable side panels and local message box, free edit camera (orbit/pan/wheel zoom/anchor frame) separate from the scene camera, modal G/R/S tools, draggable inspector fields and inline color picker, scene notes readable and resolvable by `sang`, mouse drag/wheel edits, rendered preview palette, live light and ambient editing, unified collision world (package sang.collision: CollisionWorld, solids, GroundField), deterministic capsule movement controller (package sang.move.controller) with kinematic platform riding and bounded crate pushes against sang_physics bodies (package sang.move.bodies), navigation, gamepad and named actions (package sang.core.input), spatial audio, save files (packages sang.core.serialize/sang.core.io: game-tagged versioned envelope, chained pure migrations, atomic writes with backup, guarded writes that never overwrite an unreadable original), asset packages (sang.assets.gltf/textures/audio), audio packages (sang.audio.core/procedural/spatial, sang.core.platform_api contracts, sang.platform.audio host), GPU contracts and platform host (sang.core.render_api, sang.platform.gpu and sang.platform.window; provide GpuHostLive), render package (sang.render: renderer, HDR, water, cameras, ModelTransform), hot reload, game proofs (per-step fingerprints, replay logs, crash replays, bounded local crash reports with complete origin-checked input replays, prefix exploration over a game-defined cell archive, traversal bot), gameplay components (package sang.game: persistent ids, bounded ordered event queue, zone triggers, objectives and data rules, entity prefabs with variants), physics queries (sang_physics.queries: raycast, shape cast, overlap, closest point, shape distance), deterministic 3D rigid-body physics (sang_physics: bodies, shapes, solver, sleeping, hinge and ball joints, static per-mesh BVH accelerating convex/sphere/capsule vs triangle-mesh contacts), deterministic parallel tasks (package sang.core.tasks: chunk plans, parallel_chunks, par_map, par_reduce, ordered bit-exact reductions, tasks_probe), dense grid counting sort (sang_physics grid_sort: stable per-cell counting sort in a dense XZ grid, cell iteration, radius queries, nearest point, zero-alloc rebuilds), Linux and Windows, debug/FPS. Load when the game uses the SANG packages or asks for engine/tick/iso camera/GLB/animation/normal maps/water/flow map/Fresnel/current/cinematics/filming/trailer/demo capture/cine record/film package/editor/studio shell/panel resize/edit camera/modal tools/scene notes/movement/controller/platform/elevator/crate push/animation graph/foot sync/sang.move.bodies/proofs/replay/bot/game events/objectives/prefabs/physics queries/grid sort/counting sort/dense grid/neighbor radius/deterministic parallel tasks/chunked CPU passes/task tickets/MCP scene tools and the `game.*` session tools (MCP `game.list`/`game.run`/`game.step`/`game.observe`/`game.assert`/`game.replay`, CLI `sang game list|run|step|observe|assert|replay`), temporal anti-aliasing option (`gpu_taa_set_enabled`, off by default, deferred HDR path only, not recommended on GTX 960-class cards), standalone game packaging (`scripts/package-game`, `scripts/games/` descriptions, reproducible archives with manifest verification and out-of-repo smoke, rendered games with bundled native libraries and assets) in this project.
---

# SANG — Game Engine Library (Blood)

SANG is a set of Blood library packages (no entry point; the historical `sang`
monolith was removed in V1.I): engine library for a game. The `main`, CLI,
and window loop stay in the game. Every consumer declares explicit package dependencies (`Dep { name: ... }`);
the `blood test --release sang` target still selects all 639 tests of the
`sang.*` packages.
Full reference: `docs/api/index.md` in the SANG repository. Blood is
**pre-alpha**; always use **`--release`** and **target the package** for
tests.

## Initialization and loop (no timer chain)

```blood
namespace my_game

// Dependencies (example): Dep { name: "minimal" }, Dep { name: "sang.core.time" }, Dep { name: "sang.render" }, Dep { name: "sang.platform.gpu" }, Dep { name: "ui" }, Dep { name: "math" }.

let clock = sang.core.time.fixed_clock(std.sys.Clock.now(), 5u64)   // max_steps = max catch-up

// Each frame:
let next = sang.core.time.advance_fixed(mut clock, now_ns)
for _ in 0..next.1.steps { state = game_tick(mut state) }  // 60 Hz simulation
render(state)                                               // then render
clock = next.0
```

- `sang.core.time.advance_fixed(mut clock, now_ns) -> (FixedClock, FixedAdvance)`: `steps`
  ticks to execute (<= `max_steps`), `dropped_ns` = abandoned stall time,
  remainder `< FRAME_NS` preserved. `FRAME_NS = 16_666_667` (in `sang.core.time`).
- Backward clock (`now < last`): no tick, no burst.
- Pause/restart: `clock = sang.core.time.fixed_reset(clock, now_ns)` (clears debt).
- Basic simulation: `state = tick(mut state)`, `apply_input(mut state, .Left)`,
  `toggle_pause(mut state)`, `same_state(a, b)` (compares bits); `EngineState`
  and these functions live in the pure witness package `minimal`
  (`examples/minimal/`, no UI/GPU/audio/render), not in a core package.

## Isometric camera (XZ ground, Y = height)

```blood
let cam = iso_camera(target, 12.0f32, 6.0f32)   // eye = target + normalize(1,1,1)*distance
let vp = ortho_view_projection(cam, width, height)
let p = project_point(vp, world_pos, width, height)   // reusable as-is

// Visually consistent arrow/WASD inputs:
let move = ground_input_vector(cam, right_input, forward_input)  // normalized XZ Vec3
state.position = state.position.add(move.scale(speed * sang.core.time.FIXED_DT))

// Follow the player without changing the offset (angle/distance/zoom unchanged):
cam = ortho_follow(cam, state.position)
```

- `half_height` = zoom (doubling halves apparent size).
- `ground_base(cam)` gives `right`/`forward` (normalized XZ); classic iso:
  `right ~= (1,0,-1)/sqrt(2)`, `forward ~= (-1,0,-1)/sqrt(2)`.
- Perspective camera always available: `default_camera()`,
  `view_projection(cam, w, h)`, `project_point(...)`.
- Dynamic orbit camera: `sang/render/orbit_camera.blood` — target, yaw, pitch, distance,
  zoom read/changed every frame with smoothed advancement. Limits are game
  parameters (`OrbitLimits`); the engine enforces only mathematical guardrails.

## Asset packages

Pure asset packages live under `sang/assets/`: `sang.assets.gltf`
(glTF/GLB parser, clips, CPU skinning, dress), `sang.assets.textures` (image
decode, normal-map chains, tangents) and `sang.assets.audio` (WAV, Ogg Vorbis
wrapper over the `OggHost` contract, `AudioClip`, `AUDIO_SAMPLE_RATE`).
Consumers add `Dep { name: "sang.assets.gltf" }` (which depends on
`sang.assets.textures`) or `Dep { name: "sang.assets.audio" }` (which
depends on `sang.core.platform_api`). Since V1.I the `glb_upload_material_textures` GPU
upload adapter and `glb_render` triangle submission live in `sang.render`
(`sang/render/glb_gpu.blood` and `sang/render/glb_render.blood`); the GPU
texture helpers live in `sang.render` and `sang.assets.textures`.

## Audio packages

Pure packages live under `sang/audio/`: `sang.audio.core` (`sang/audio/core/`:
offline `AudioEngine`, 32-voice mixer, real-time `AudioRt` side, shared
reverb), `sang.audio.procedural` (`sang/audio/procedural/`: synthesis,
envelopes, loop wrap, buffer mixing, WAV encoding) and `sang.audio.spatial`
(`sang/audio/spatial/`: occlusion from the collision world and fixed-size
`AudioOccluder`). Contracts `AudioHost` and `OggHost` live in the pure
`sang.core.platform_api` package. `sang.platform.audio` (`sang/platform/audio/`)
owns the FFI C sources (`sang/platform/audio/audio_host.c`, `audio_alsa.c`,
`audio_device_wasapi.c`, `audio_device_none.c`, `ogg_vorbis.c`, vendored
libogg/libvorbis) and the layers `AudioHostLive` / `OggHostLive`; no
`sang.audio.*` package depends on it. Calls needing `AudioHost` or
`OggHost` provide the layer in tests or `main`:
`provide { sang.platform.audio.AudioHostLive }`,
`provide { sang.platform.audio.OggHostLive }`.

## GPU platform packages

`sang.core.render_api` (`sang/core/render_api/`, `caps: []`, deps
`sang.core.platform_api` + `math`) holds the pure GPU contracts: `GpuHost`
service, descriptors and state layout structs, `GpuCommands`, format/buffer
constants and `GpuBounds`/`GpuPipelineDesc` helpers.
`sang.platform.gpu` (`sang/platform/gpu/`, FFI `sang_gpu_*`) owns
`gpu_rhi.c`, extern `GpuHostC` and layer `GpuHostLive`;
`sang.platform.window` (`sang/platform/window/`, FFI `sang_window_*`) owns
the `gpu_window_*.c/.h` pre-pass hook and `WINDOW_PREPASS_ABI`. Provide the
GPU layer in tests and `main`: `provide { sang.platform.gpu.GpuHostLive }`;
the `@export("sang_gpu_frame")` hook in `sang/scene/render/gpu_hook.blood`
(package `sang.scene.render`, `GPU_HOOK_ABI`) wraps its call the same way;
`sang/scene/render/gpu_bridge.blood` keeps the historical attach wrappers
(`sang.scene.render.gpu_attach` / `gpu_detach` / `gpu_attached`) with the
`GPU_HOOK_ABI` and `WINDOW_PREPASS_ABI` anchors. The pure renderer lives in
`sang.render` (`sang/render/`, `caps: []`, test_caps `.Fs`, no FFI): GPU
pipeline, HDR, water, shadows, post, textures, cameras (`Camera`,
`OrthoCamera`, `OrbitCamera`), `ModelTransform`, WGSL shaders, the synchronous
resource loader (`resource_load_one` / `resource_load_sync`, `RES_*`, quality variants via `base_level`), the CPU
triangle batcher (`ProcBatch`, `proc_batch_*`, including `proc_batch_cost`, the render
cost of a batch computed without a GPU), `glb_gpu.blood`,
`glb_render.blood`, `mesh.blood` and `mouse_host.blood` (host mouse adapters
and orthographic picking); it depends on `sang.core.base`, `sang.core.input`,
`sang.core.render_api`, assets, math and `ui`; no dependency on
`sang.platform.gpu`. Host GPU/glTF/texture tests live in `sang.host_tests`.

## Scene packages

Scene and cinematic code lives under `sang/scene/` in pure packages:

- `sang.scene` (`sang/scene/`, dep `math`): format 1/2 document model, parser,
  canonical writer, value helpers, `SceneOp`, `scene_value_parse`,
  `scene_row_points` (9 tests).
- `sang.scene.ops` (`sang/scene/ops/`, deps `sang.scene`, `math`): reversible
  edits, `SceneHistory`, block helpers, `scene_expand_rows` (8 tests).
- `sang.scene.check` (`sang/scene/check/`, deps `sang.scene`,
  `sang.scene.ops`, `sang.scene.runtime`, `sang.assets.gltf`, `math`):
  validation, diagnostics and repairs, no render/UI dependency (20 tests).
- `sang.scene.runtime` (`sang/scene/runtime/`, deps `sang.scene`,
  `sang.scene.ops`, `math`): pure plans, paths and loaded-model lookup;
  no renderer dependency (6 tests).
- `sang.scene.cine` (`sang/scene/cine/`) and `sang.scene.cine.check`
  (`sang/scene/cine/check/`): format 2 tracks, pure evaluation/player and
  cinematic controls (6 tests in cine.check).
- `sang.scene.render` (`sang/scene/render/`, deps `sang.scene*`,
  `sang.render`, `sang.core.resources`, `sang.core.render_api`, `sang.assets.gltf`,
  `math`, `ui`, `sang.platform.gpu` and `sang.platform.window` allow_ffi): plan conversions, sync model
  loaders (`scene_load_models_sync`, `scene_loaded_models_free`,
  `scene_submit_static` and its screen-size LOD variant
  `scene_submit_static_lod`, with caller-owned SceneLodState hysteresis state
  (reset when the instance list changes); model
  blocks declare levels with the lod property, empty path = draw-nothing),
  registry-backed `scene_models_request`/
  `scene_models_gpu_id`, shared scene/cinematic render path and the
  `@export("sang_gpu_frame")` hook; 12 pure tests.

Consumers add the matching `sang.scene*` package dependencies. The
transitional `sang` monolith was removed in V1.I: `sang_cli`, `sang_mcp`,
`sang_viewer`, `sang_editor` and all examples declare explicit package
dependencies. `sang_cli` uses `sang.scene*`, `sang.assets.*`, `sang.core.*`,
`sang.render`, the platform packages and `ui`, and references
`sang.scene.render.GPU_HOOK_ABI` and `sang.platform.window.WINDOW_PREPASS_ABI`
to keep the C hook objects linked. The registry-backed `scene_models_request`
and `scene_models_gpu_id` live in `sang.scene.render` over
`sang.core.resources`; attach wrappers are called through
`sang.scene.render.gpu_attach`/`gpu_detach`.

## Navigation, environment, visual physics and profiling packages

- `sang.nav.grid` (`sang/nav/grid/`, deps `sang.collision`, `math`): A* grid
  navigation, flow fields and line queries (20 tests).
- `sang.env.procgen` (`sang/env/procgen/`, deps `sang.core.base`,
  `sang.assets.gltf`, `math`): terrain heightfields, surface grids, the district
  world and missions (42 tests).
- `sang.env.procgen_geometry` (`sang/env/procgen_geometry/`, deps `sang.env.procgen`,
  `sang.render`, `math`): `world_geometry`, one box per world box (6 tests).
- `sang.env.particles` (`sang/env/particles/`, deps `sang.render`,
  `sang.assets.gltf`, `math`): `fx_budget`, path helpers and `fx_emit_*` aura
  emitters producing `FxSprite`/`FxDecal` values (8 tests).
- `sang.anim.ik` (`sang/anim/ik/`, deps `sang.collision`,
  `sang.assets.gltf`, `math`): body/weapon IK and mesh contact points
  (`body_rig`, `limb_solve`, `limb_solve_weighted`, `feet_solve`, `foot_lock_new`/`foot_lock_step`/`foot_lock_solve`, `hand_solve`, `weapon_solve`,
  `foot_mesh_points`, `palm_mesh_point`; 43 tests + 1 bench).
- `sang.anim.graph` (`sang/anim/graph/`, deps `sang.assets.gltf`, `math`): runtime animation graph — anim_graph_new/anim_graph_start/anim_graph_step clip nodes and timed transitions, anim_graph_blend fade weight, anim_walk_phase common-phase foot synchronization during a fade, anim_graph_pose evaluation through sang.assets.gltf, anim_graph_hash per-field fingerprint (7 tests + 1 bench).
- `sang.physics.visual` (`sang/physics/visual/`, deps `sang.collision`,
  `sang.anim.ik`, `sang.assets.gltf`, `math`): visual `debris_*` and `corpse_*`
  (16 tests); `sang_physics` stays untouched.
- `sang.tools.profiler_cpu` (`sang/tools/profiler_cpu/`, caps [], deps
  `sang.core.platform_api` and `sang.tools.profiler_gpu`): `cpu_scope_*` API
  over the `CpuScope` contract and `DebugState`/`decimal_1`/`record_present`/
  `refresh_fps`/`sample_process`/`sample_gpu` (3 debug tests). Provide
  `sang.platform.audio.CpuScopeLive` in programs and tests that call CPU scopes
  (`cpu_scope_tests` live in `sang/platform/audio`).
- `sang.tools.profiler_gpu` (`sang/tools/profiler_gpu/`, caps []): pure
  `gpu_timing_percentile` (3 tests); GPU timestamp queries stay in
  `sang.render.gpu_timing`.

The pure `CpuScope` service lives in `sang.core.platform_api`; its C registry
`cpu_scope.c/.h` and `CpuScopeLive` layer remain in `sang.platform.audio`.
V1.I moved the remaining monolith families into explicit packages (see
below): `sang.proofs`, `sang.platform.input` and `sang.render` additions;
the root `sang` package is gone.

## Core resources and the minimal witness (V1.9)

- `sang.core.resources` (`sang/core/resources/`, `caps: []`, deps
  `sang.core.render_api`, `sang.render`, `math`): `resource_registry_new`,
  `resource_request`, `resource_poll`, `resource_state`, `resource_error`,
  `resource_worker_loop`, `reload_set_new`, `reload_poll` and the rest of
  `resources.blood`/`reload.blood`, plus the pure residency core `residency.blood`
  (roadmap point 14): `residency_new`, `residency_declare`, `residency_set_zone`,
  `residency_set_preload`, `residency_plan` — zone priorities, RAM/VRAM budgets,
  preload of the next zone, pinned items, definitive and temporary typed
  refusals (WarmRam/WarmVram with wait_ticks), hysteresis with a settled-player
  rule and GreedyDual-Size eviction, with 15 pure tests in `residency_tests.blood`, wired into the registry via `resource_request_zone`, `resource_poll_resident` and `resource_release`, plus the off-by-default automatic quality policy (`quality_max`/`quality_margin`: reduced-quality load instead of refusal, margin-gated upgrade) (18 host tests in `sang/host_tests/residency_tests.blood`: gating, eviction and revival, typed refusal, warm wait, stale GPU ids, measured peak, failure injection, 100 round-trips, cancel during load, quality level riding, reduced-quality load, refusal at the cap, margin-gated upgrade, 100 zone changes with the policy).
  Content fingerprints are shared in `sang/core/resources/fingerprint.blood` (`fingerprint_file_digest`/`_u64`/`_hex`, used by hot reload and the CLI); the `sang` CLI generates and verifies the model manifest and the incremental import cache (`sang assets manifest [--check]`, `sang assets import`, tests in `cli/assets_tests.blood` and `sang/core/resources/fingerprint_tests.blood`).
  Its 15 host tests (providing `GpuHostLive`)
  live in the program package `sang.host_tests` (`sang/host_tests/`).
  Documented gap: the current registry still uploads GLB data through
  `GpuHost`/`sang.render`; a generic GPU-free Core resource layer is future work.
- `minimal` (`examples/minimal/`, caps [], deps `sang.core.time` and
  `sang.tools.profiler_cpu`): pure witness with no UI, GPU, audio or render
  dependency; it owns `EngineState`, `Input`, `apply_input`, `tick`,
  `toggle_pause` and `same_state` (extracted from the old engine monolith in V1.9) and 3
  tests (2 pure witness tests + isometric camera test with test_deps
  `sang.render`/`math`; package deps have no render/UI/GPU/audio). `scene_models_request`/`scene_models_gpu_id` now live in
  `sang.scene.render`. No consumer exists yet for `sang.core.memory/log/config/`
  `events/plugin`, so those packages are not created until their first real
  consumer.

## V1.I integration packages (monolith removed)

- `sang.proofs` (`sang/proofs/`, caps `.Fs`, deps `minimal`, `sang.collision`,
  `sang.nav.grid`, `sang.core.time`): `replay.blood` and `walk_bot.blood`
  (fingerprints, `ProofHasher`/`ProofChain`, replay logs, `MinimizeSession`,
  traversal bot, `WALK_*` constants); 28 tests. Use `sang.proofs.replay_new`,
  `sang.proofs.proof_chain_step`, `sang.proofs.walk_bot_new`, etc.
- `sang.platform.input` (`sang/platform/input/`, caps [], deps `sang.core.input`
  and `ui`): FFI `sang_gamepad_*` with `gamepad_host.c`, `gamepad_linux.c`,
  `gamepad_win.c`, `gamepad_none.c`, `gamepad.h`; extern service
  `GamepadHost`, `gamepads_poll`/`gamepads_rumble` and the keyboard host-event
  adapters (`keys_handle_event`, `key_event_named`/`text`/`up` in
  `input_host.blood`); 1 test. Provide `sang.platform.input.GamepadHost` at the
  game root.
- `sang.render` receives `glb_gpu.blood` (`glb_upload_material_textures`),
  `glb_render.blood` (`glb_triangles*`, `glb_scene_triangles*`,
  `glb_rigged_scene_triangles*`, `rasterize_triangles_rgb`,
  `render_rigged_scene_png`, `load_model_result*`, `model_camera`),
  `mesh.blood` (`CubeTri`, `CUBE_*`, `cube_mesh`) and `mouse_host.blood`
  (`poll_window_mouse`, `mouse_handle_event(s)`, `mouse_event_*`,
  `pick_ray_ortho`/`pick_xz`/`pick_dash_direction`, `PollMouseResult`);
  51 tests (2 camera, 5 ortho_camera, 4 glb_render, 9 hdr_loop, 12 hdr_math, 3 model_transform, 8 mouse_pick, 8 orbit_camera).
- `sang.host_tests` (242 tests) absorbs the remaining host/resource/GPU/glTF/
  texture/engine/audio-cost tests; `sang.core.resources` keeps 0 package tests.
- No C FFI source or link block lives outside `sang.platform.*`; only the
  Blood `@export("sang_gpu_frame")` hook/`GPU_HOOK_ABI` export remains in
  `sang.scene.render` (no C sources).

## Loading a GLB and choosing a clip

```blood
let model = sang.assets.gltf.glb_load_model_file("assets/models/goblin.glb")?   // needs std.sys.Fs
let clips = sang.assets.gltf.glb_clips(model)          // Vec<sang.assets.gltf.GlbClipInfo { index, name, duration, channel_count }>
let n = sang.assets.gltf.glb_clip_count(model)

// Selection by name: exact full name first, otherwise unique suffix after '|'.
let idle = sang.assets.gltf.glb_find_clip(model, "Idle")?        // matches "EnemyArmature|...|Idle"
// Explicit errors: NoSuchAnimation (absent), AmbiguousAnimationName (shared
// suffix -> use full name), AnimationIndexOutOfRange (index).

// Pose + CPU skinning:
let pose = sang.assets.gltf.glb_pose_clip_named_at(model, "Idle", t)?   // or sang.assets.gltf.glb_pose_clip_at(model, i, t)
let skinned = sang.assets.gltf.glb_skin(model, pose)?                   // world-space sang.assets.gltf.GlbSkinned
```

- **Non-indexed** primitives supported: sequential indices generated
  (`info.indexed == false`); normals generated when `NORMAL` is absent.
- Explicit refusals: multi-primitive, modes != TRIANGLES, sparse,
  CUBICSPLINE, required extensions, external buffers.
- Inspection without loading: `sang.assets.gltf.glb_info(file)`, `sang.assets.gltf.glb_clip_infos(file)`.
- Error messages: `sang.assets.gltf.glb_error_message(err)`.

Textured static scenes (UVs + normal maps, no skin): use the strict textured loader, which shares its implementation with the historical one (`textured=false` keeps the exact pre-R6 behavior: empty UVs, total texture refusal):

```blood
let file = sang.assets.gltf.glb_load_file("assets/models/bld_shop.glb")?
let scene = sang.assets.gltf.glb_load_scene_textured(file)?      // or sang.assets.gltf.glb_load_scene_file_textured(path)
let ids = sang.render.glb_upload_material_textures(file)   // baseColor sRGB + normal linear data
let data = sang.render.gpu_model_build_static(scene)?       // packs UVs, tangents, normal keys
let bound = sang.render.gpu_model_bind_textures(move data, ids.view_of())?
let id = sang.render.gpu_upload_static_model(bound)
// Per frame: gpu_set_textures_enabled(true) once, then
// gpu_submit_static_instance(id, matrix, tint) with any Mat4.
```

Resource loader (`resource_load_sync` / `resource_request` + `resource_poll`, quality level `base_level`): static scenes and rigged groups now carry base-color and normal textures (linear data), tangents and normal parameters. Scene model loading (`scene_load_models_sync`) uses this path automatically.

Trap: normal-mapped GLBs refuse to load through the historical `sang.assets.gltf.glb_load_scene` (UnsupportedTexture) — that is expected; use the textured loader. Same for metallicRoughness, occlusion and emissive maps. The non-textured legacy `glb_load_model` path intentionally ignores textureInfo contents for pre-R6 compatibility; use a textured loader for validation or rendering.

## Rigged multi-mesh scene

```blood
let scene = sang.assets.gltf.glb_load_rigged_scene_file("assets/models/cyborg-rig.glb")?
let clips = sang.assets.gltf.glb_rigged_scene_clips(scene)       // idle/walk/run/attack/death
let pose = sang.assets.gltf.glb_rigged_scene_pose_clip_named_at(scene, "idle", t)?
let skinned = sang.assets.gltf.glb_rigged_scene_skin(scene, pose)?
let tris = sang.render.glb_rigged_scene_triangles_ortho(skinned, cam, w, h, transform, true)
view.tris(tris.view_of())
```

- Loads all `mesh`+`skin` nodes, all primitives with real JOINTS_0/WEIGHTS_0,
  shared skin (joints + inverse bind matrices), all clips.
- Per-primitive glTF materials (baseColor, emissive, metallic/roughness,
  doubleSided) with **linear -> sRGB** conversion.

## Native mouse and screen-to-XZ picking

Pure mouse state lives in `sang.core.input` (`InputEvent`, `MouseState`,
`MouseButton`, `mouse_state_init`, pure `mouse_handle_event(s)` and
`mouse_event_*`); host adapters for `ui.engine.HostEvent`, window polling and
orthographic picking live in `sang.render` (`sang/render/mouse_host.blood`)
and are called as `sang.render.mouse_handle_events`,
`sang.render.poll_window_mouse`, `sang.render.pick_xz`, etc.

```blood
// In the loop: scan raw events (buffer reset to kind=0 before each poll).
state.mouse = sang.render.mouse_handle_events(state.mouse, into, 32u64)   // host adapter

// Aim picking: screen pixel -> world point on XZ plane (y=0).
let aim = sang.render.pick_xz(cam, state.mouse.x, state.mouse.y, width, height)

// Dash direction toward cursor:
let dash = sang.render.pick_dash_direction(cam, state.mouse.x, state.mouse.y, width, height, state.position)
```

- `sang.render.mouse_handle_event(state, ev: ui.engine.HostEvent)` (host adapter;
  pure `sang.core.input.mouse_handle_event` takes `InputEvent`): processes a
  raw `HostEvent` (EV_MOVE=3, EV_DOWN=4, EV_UP=5; fixed-point coords x16 in
  `a`/`b`; button in `mods` bits 16..17: 0=Left, 1=Right, 2=Middle).
- Headless injection: `sang.render.mouse_event_move(x, y, t_ns)`,
  `sang.render.mouse_event_down(x, y, button, t_ns)`, `sang.render.mouse_event_up(x, y, button, t_ns)`
  (host adapters returning `ui.engine.HostEvent`; pure `sang.core.input`
  versions return `InputEvent`).
- `sang.render.pick_ray_ortho(cam, sx, sy, w, h) -> (origin, dir)`: world ray.
- `sang.render.pick_xz(...) -> Option<Vec3>`: `None` if ray parallel to XZ plane or
  intersection behind.

## Submitting triangles (single/multi-entity)

```blood
let transform = ModelTransform {          // defaults: identity, white tint
    position: state.position,
    yaw: state.yaw,
    scale: 1.0f32,
    tint: ui.Color { r: 1.0f32, g: 0.4f32, b: 0.4f32, a: 1.0f32 },
}
let tris = glb_triangles_ortho(skinned, cam, width, height, transform)
view.tris(tris.view_of())
```

- `glb_triangles(skinned, camera: Camera, w, h)`: perspective wrapper.
  `glb_triangles_ortho(skinned, cam: OrthoCamera, w, h, transform)`: iso + instance.
  `glb_triangles_vp(...)`: arbitrary view-projection.
- Pipeline: scale -> Y rotation -> translation on positions; face normal
  recomputed; backface culling; flat shading x tint; painter sort.
- Reference cube: `cube_mesh(yaw, pitch, camera, w, h)`.

## GPU 3D pass — native depth + hardware near clipping

Alternative to the 2D path for games that want a real depth buffer.
The renderer (`sang/render/gpu_frame.blood`) attaches to the ui host: the 3D
pass encodes **before** the HUD on the same device/queue/target, with no
CPU readback or per-frame image upload.

```blood
// At the game root: provide { sang.platform.gpu.GpuHostLive } (like ui.WindowHost).
// After opening the host, before sh.close() (LIFO defers: detach first):
let ok = sang.scene.render.gpu_attach(ui.Window.host_handle(sh))
defer sang.scene.render.gpu_detach()

// Each frame, BEFORE the ui present:
sang.render.gpu_begin_frame()
sang.render.gpu_set_camera_ortho(cam, width, height)      // or gpu_set_camera (perspective)
let _ = sang.render.gpu_submit_rigged_scene(skinned, transform)
let _ = sh.present(mut scene, kind, active)        // the 3D pass triggers here
```

- `GpuVertex` `@repr(C)`: `{ position: Vec3, normal: Vec3, uv: Vec2, material_index: u32 }`.
  `GpuMaterial` `@repr(C)`: `{ base_color: Vec4, emissive: Vec4, metallic, roughness, ... }`
  (linear colors).
- `gpu_submit_mesh(verts, indices, material_index)`: mesh-local indices.
- Uniforms: `gpu_set_view_proj(math.Mat4)`, `gpu_set_eye`, `gpu_set_light_dir`,
  `gpu_set_clear_color(r,g,b,a)` (linear), `gpu_set_ambient`.
- `gpu_frame_stats()`: counters; `gpu_last_error()`: error code.
- Windows: `gpu_attach` refuses with `GPU_ERR_NO_DXC` when `dxcompiler.dll`/`dxil.dll` are not loadable (without them D3D12 falls back to FXC and renders incomplete frames while reporting success); put the DXC redist next to the executable or on PATH (https://github.com/microsoft/DirectXShaderCompiler/releases).
- On this path the root background must be **transparent** (otherwise it
  covers the 3D); the HUD composites above normally.

## GPU skinning + instancing — for instance waves

When CPU skinning becomes the bottleneck (many animated mobs): primitives
of a multi-primitive rigged scene are **merged once** into vertex/index
buffers; each frame only **instances** (model, tint, palette_base) and
**joint palettes** are re-uploaded, and **ONE instanced indexed draw per
model type** draws all instances.

```blood
// Once, at load time:
let data = sang.render.gpu_model_build(scene)?        // pure, testable without GPU
let model_id = sang.render.gpu_upload_model(data)     // generational id
defer sang.render.gpu_free_model(model_id)           // BEFORE gpu_detach()

// Each frame (gpu_begin_frame REQUIRED on this path):
sang.render.gpu_begin_frame()
sang.render.gpu_set_camera_ortho(cam, width, height)
for i in 0..n {
    let pose = sang.assets.gltf.glb_rigged_scene_pose_clip_at(scene, clip, t_i)?
    let tr = sang.render.ModelTransform { position: ..., yaw: ..., tint: ... }
    let _ = sang.render.gpu_submit_instance(model_id, sang.render.model_matrix(tr), tr.tint, pose.joint_palette.view_of())
}
let _ = sh.present(mut scene, kind, active)
let st = sang.render.gpu_draw_stats()                 // draws == 1 per model type
```

- The vertex shader skins (4 influences, same semantics as CPU skinning)
  then applies the model transform.
- Budgets: 64 models / 256 instances / 16384 palette matrices.

## HDR deferred + direct PBR

For coherent PBR lighting (key/rim/fill, distinct metal/roughness
materials, HDR emissive): enable `sang.render.gpu_hdr_set_enabled(true)` then
per frame submit VP + inverse via `gpu_hdr_set_inv_view_proj`, lights via
`gpu_hdr_set_lights` (constructors `gpu_light_directional/point/spot`),
ambient (`gpu_hdr_set_ambient`), exposure (`gpu_hdr_set_exposure`), and
camera near/far (`gpu_hdr_set_clip_planes`).

The 3D pass then chains **3 passes**: geometry -> offscreen G-buffer
(normal+roughness+flags, baseColor+metallic, HDR emissive — 12 bytes per
pixel: RGB10A2 + RGBA8 + RG11B10F — + Depth32Float), deferred lighting -> `hdr_color` RGBA16Float (**linear HDR,
emissive > 1, no tonemap**), composite -> host target (exposure + ACES).

- Debug views `gpu_hdr_set_debug_view`: FINAL/NORMAL/ALBEDO/DEPTH/EMISSIVE/
  METALLIC/ROUGHNESS (tonemap bypass).
- `gpu_hdr_debug_read_hdr_color(x, y)` reads a pre-tonemap texel after
  present. `gpu_hdr_info()` exposes ready/format/dimensions.

## Temporal anti-aliasing (optional, off by default)

`sang.render.gpu_taa_set_enabled(true)` enables TAA on the **deferred HDR path only**; on
the forward path the option stays inactive (`gpu_taa_state()` reports `.ForwardPath`) and
the image stays byte-identical to off. Off by default and **not recommended on a GTX
960-class card** (+2.95 ms at 1080p); submit instances with a stable key
(`gpu_submit_static_instance_keyed`) so swaps never reuse another instance's history —
details in `docs/api/gpu-taa.md`.

## Directional shadow map + PCF/PCSS

With HDR enabled, activate `sang.render.gpu_shadow_set_enabled(true)` then per
frame: `gpu_shadow_set_caster(i)` (directional light index),
`gpu_shadow_set_light_vp(...)` (pure, tested), and
`gpu_shadow_set_params(bias, normal_offset, near, far)`.

- Depth-only pass (Depth32Float, size bounded [256,4096], default 1024)
  encodes **before** the G-buffer with the real vertex shaders (shadows
  follow skinning).
- PCF 3x3 filtering by default; PCSS mode via `gpu_shadow_set_mode(...)`
  + `gpu_shadow_set_pcss(softness, world_per_texel, max_radius)`.
- **Explicit fail-closed**: shadows requested + missing/invalid caster ->
  `gpu_last_error() == GPU_ERR_SHADOW` + clear + non-zero exit.

## Bloom, environment, post-processing

- **Bloom** (`sang/render/gpu_bloom.blood`): HDR bloom in the pre-pass, classic or
  pyramid quality. Enable with `gpu_bloom_set_enabled(true)`.
- **Environment** (`sang/render/gpu_env.blood`): analytical IBL (sky/horizon/ground),
  procedural triplanar detail, distance and height fog.
- **Post-processing** (`sang/render/gpu_post.blood`): SSAO (half-resolution), FXAA,
  color grading (contrast/saturation/vignette), dithering.

### Water zones (opt-in): Stylized and Realistic

Use `sang/render/gpu_water.blood` on the HDR deferred path for horizontal rect/disc
water zones. Choose a preset with `gpu_water_set_quality`, then override any
open field for the game. `Realistic` is an art-direction preset, not a photorealistic rendering mode. Enable the environment map for the fallback reflection,
set the sun and global parameters, upload at most 8 validated zones, enable the
pass and advance time explicitly:

```blood
sang.render.gpu_hdr_set_enabled(true)
// Also call gpu_env_set_colors and gpu_env_set_map_enabled(true).
let _ = sang.render.gpu_water_set_quality(sang.render.WaterQuality.stylized())
// Use sang.render.WaterQuality.realistic() for planar scene reflection/refraction,
// a displaced Gerstner grid, two-phase flow and irregular foam.
sang.render.gpu_water_set_sun(sun_dir, sun_color, 1.2f32)
sang.render.gpu_water_set_params(sang.render.WATER_MODE_LAYERS, 0.30f32, 0.25f32, 1.0f32, 40.0f32)
let zones: Vec<sang.render.WaterZone> = []
zones.push(sang.render.WaterZone {
    shape: sang.render.WATER_SHAPE_RECT,
    x0: -30.0f32, z0: -5.5f32, x1: 30.0f32, z1: 5.5f32,
    level: 0.0f32, deep_distance: 0.65f32, foam_width: 0.10f32,
    wave_scale: 0.18f32, wave_speed: 0.04f32,
    swell_x: 1.0f32, swell_z: 0.15f32, swell_strength: 0.28f32,
    current_x: 4.0f32, current_z: 0.15f32, current_gain: 1.40f32
})
let _ = sang.render.gpu_water_set_zones(zones.view_of())
sang.render.gpu_water_set_enabled(true)
sang.render.gpu_water_set_time(t)
// Optional: pin the sun trail to a fixed world point so it no longer swims
// when the camera moves. Without this call the trail follows the camera eye
// (legacy behavior, bit-identical). Non-finite values are refused.
let _ = sang.render.gpu_water_set_trail_anchor(anchor_x, anchor_z)
// sang.render.gpu_water_clear_trail_anchor() restores the legacy behavior.
```

`Stylized` keeps the fullscreen cartoon path. `Realistic` adds a mirrored
camera with oblique clipping, independent half-resolution reflection/refraction
targets, normal distortion, a below-water clipped refraction source, a displaced
procedural Gerstner grid, two-phase Vlachos flow, Fresnel/absorption and open
foam/reflection/specular/emissive gains. Use
`gpu_model_set_planar_reflection(model_id, false)` for enclosing terrain that
must not occlude the mirror; refraction still includes that terrain.

See `docs/api/water.md` and `examples/water` (GIFs:
`docs/images/water-stylized.gif` and `docs/images/water-realistic.gif`).
`./out/water --bench` reports disabled/Stylized/Realistic GPU p50/p95 at 1440p;
unavailable timestamps are an explicit error.

Limits: one shared planar level per frame, orthographic oblique clipping,
adjustable but limited reflection geometry, screen-space disocclusion artifacts,
one directional Gerstner wave rather than a fluid solver, no caustics or
rain-ring integration, and a fullscreen target whose memory follows the HDR
format. Disabling water is a strict no-op for water draws and new uploads.

## Transparent effects and occlusion cutout

`gpu_fx.blood` provides transparent decals, ribbons, sprites, occlusion
cutout (see-through walls), and X-ray silhouettes. Enable per frame with
`gpu_fx_set_cutout_enabled(true)` / `gpu_fx_set_silhouette_enabled(true)`.

- Fixed order in the FX pass: premultiplied (decals -> ribbons -> sprites)
  then additive (decals -> ribbons -> sprites) then silhouette.
- Cutout: static geometry only, never skinned, never shadow pass, ground
  never cut by default. One smooth outline, no dithering.
- Hidden decals stay hidden, unless flagged `reveal` with `gpu_fx_xray_set(true)`:
  an even tint through static scenery, never through a skinned model.
- `FxDecal.slope_x` / `slope_z` = world ground slope dy/dx, dy/dz; the quad
  tilts through `position` by `slope_x*local_dx + slope_z*local_dz` before the
  global `decal_offset`. Zero (default) keeps it horizontal.
- Strict validation: non-finite/out-of-bounds (including slopes) -> entire
  batch rejected.

### Flipbook sprites (animated textured FX)

- Upload a sheet with sang.render.gpu_fx_set_flipbook, choose a LINEAR RGB
  palette with gpu_fx_set_flipbook_palette, then stage FxFlipbookSprite values
  with gpu_fx_submit_flipbooks (legacy slots 0..3). R = heat, G = smoke light,
  A = density.
- On a device exposing texture-compression-bc, gpu_fx_flipbook_bc3_available
  selects gpu_fx_set_flipbook_bc3_dds for a standard DDS DX10 BC3_UNORM array.
  Each frame has its own complete mip chain. Keep the original PNG name/SHA
  fields and add `fichier_bc3`/`sha256_bc3` so unsupported devices use the PNG
  fallback (legacy RGBA deliveries remain supported); see docs/api/gpu-effects.md
  for the exact container and byte budget.
- Delivery manifest palette hex colors are sRGB. Convert them to linear
  light before gpu_fx_set_flipbook_palette; R/G/A texture channels remain
  UNORM data. Emission is applied once, then linear HDR goes through ACES.
  The manifest `chaleur` field is the palette heat scale: pass it to
  gpu_fx_set_flipbook_palette_heat_scale (h = sat(R * `chaleur`) before gamma,
  the colorizer formula applied once; 1.0 is bit-identical, 0.0 smoke only).
- For repacked relief sheets, R is alpha-weighted reference luminance on
  one absolute animation scale, G is local relief and A is unchanged. Use
  gpu_fx_set_flipbook_palette_relief and gpu_fx_set_flipbook_palette_p3_at
  for opt-in fire relief and plateau removal; zero defaults are bit-identical.
- Before BC3, run `python3 tools/flipbook_extend_rg.py SOURCE OUTPUT --workers 4`.
  It filters each frame cell independently: integer A<26 receives R/G from
  the confidence-weighted mean of eight neighbours, six passes with 0.85
  decay. A and B stay byte-identical. Compress only afterwards, per frame
  and mip. The delivery viewer reads `chaleur`/`gamma`/`coeur`/`hdr`/`relief`/`p3a` from JSON.
- For a multi-layer effect, pass every FxFlipbookLayer to
  gpu_fx_submit_flipbook_effect in one call (16 logical slots). The engine
  sorts far-to-near, then explicit layer, then submission sequence, across lit
  / unlit and additive / premultiplied sheets. time_offset is per layer.
  Do not mix legacy and composed submission in one frame.
- FxFlipbookSprite.thickness=0 keeps the exact flat card; 1 gives per-fragment
  camera-facing ellipsoid depth and a short soft ground contact, with
  intermediate values in between. Orthographic and perspective cameras are
  supported; no inter-stage variables are added.
- FxFlipbookSprite.erosion defaults to true and keeps the built-in end-of-life
  erosion. Set it to false when the asset owns its fade (for example fondu_fin);
  the default preserves every existing packed sprite word.
- Thickness does not write transparent depth. Six-way lighting is optional per
  slot via gpu_fx_set_flipbook_lighting and may use a smaller resolution than
  the base sheet; see docs/api/gpu-effects.md for formats, budgets and limits.
- Cost reductions are opt-in through FxFlipbookOptimizations (all false by
  default): tight_rects uses per-frame alpha bounds and unions the two blended
  frames, early_reject skips empty lighting fetches, and light_culling uses a
  conservative eight-light mask. Set gpu_hdr_set_lights before effect submission.

## Textures / baseColor UVs

Opt-in, disabled by default: samples embedded GLB `baseColorTexture`
(PNG/JPEG decoded in Blood by `sang/assets/textures/tex_image.blood`, full mipmaps in
linear space, `RGBA8UnormSrgb`) with real `TEXCOORD_0` UVs.

```blood
sang.render.gpu_set_textures_enabled(true)                 // default false
```


### Uploading every material texture in one call

Use `sang.render.glb_upload_material_textures(file)` (needs GpuHost): it resolves and uploads every texture referenced by the GLB materials — baseColorTexture in sRGB, normalTexture as linear data via gpu_upload_normal_texture — and returns GPU ids indexed by glTF texture index, ready for gpu_model_bind_textures. A glTF texture used as both color and normal is refused (ConflictingTextureRoles); the same image under two texture indices is allowed. The viewer --textures path and examples/crowd use this call.

### PBR maps (metallicRoughness, occlusion, emissive)

- The textured loaders parse `metallicRoughnessTexture` (G roughness, B metal),
  `occlusionTexture` (R, `strength` in [0, 1]) and `emissiveTexture` (sRGB,
  times `emissiveFactor`). `glb_upload_material_textures` uploads them with
  their roles: data for the first two (one texture may serve both), colour for
  emissive; a role clash is `ConflictingTextureRoles`.
- The deferred path applies occlusion too, through a fourth R8 G-buffer target
  (indirect light only). A pass with more than four colour targets is refused with
  `GPU_ERR_PASS_TARGETS` (25).
- Full page and limits: `docs/api/normal-maps.md` (PBR section).

## Normal map tangents

```blood
// Deterministic per-vertex tangent frames (xyz + handedness w) for normal
// mapping, from positions, normals, UVs and indices (glTF conventions,
// OpenGL +Y up). Degenerate vertices get a finite fallback, never NaN.
let tangents = sang.assets.textures.compute_mesh_tangents(positions, normals, uvs, indices)
let b = sang.assets.textures.tangent_bitangent(n, tangents[i])
let wn = sang.assets.textures.tangent_normal_to_world(map_n, tangents[i], n)
let fb = sang.assets.textures.tangent_fallback_for_normal(n)
```

- Corner-angle weighting like MikkTSpace, Gram-Schmidt orthogonalized
  against the normal, handedness from the accumulated bitangent; mirrored
  UVs flip `w` and keep the same world bitangent (relief not inverted).
- A flat map `(0, 0, 1)` returns the normal exactly.
- GPU stream (2b): the builders carry it in `GpuModelData.tangents`,
  stored apart by `gpu_model_add` and bound by `need_model` as group(1)
  binding 4 (shared 1-vec4 dummy without a map); `vs_main` skins it like
  the normal and flips `w` when `determinant(model) < 0`.
- Sampling (2c): `gpu_model_bind_textures` also maps each material
  normalTexture into the shared slot pool; the textured model shaders
  (direct `fs_main_tex`, deferred `fs_gbuffer_tex`) build the TBN and apply
  the Toksvig roughness from the map alpha. Slot NONE = unchanged path.
  Debug: `gpu_debug_read_tangent`, `gpu_debug_read_normal_params`.
- Full page: `docs/api/normal-maps.md`. Prior art: the MIT-licensed
  Fletch engine (c) 2026 Jonathan Peris.

## Normal map textures

```blood
// Normal maps are linear DATA, never sRGB: level 0 keeps the authored RGB
// bytes, mips are renormalized in normal space and the detail lost by
// filtering rides in alpha as the Toksvig factor (`sang/assets/textures/tex_normal.blood`).
let id = sang.render.gpu_upload_normal_texture(png_bytes, sang.assets.textures.GPU_TEX_FMT_PNG, sampler)
let info = sang.render.gpu_tex_info(id)                         // info.normal == 1
let r = sang.assets.textures.normal_toksvig_roughness(0.5f32, 0.8f32)     // lost detail -> rougher
```

- Chain builders: `sang.assets.textures.gpu_tex_normal_chain(image)`, `sang.assets.textures.gpu_tex_normal_mip(src, w, h)`;
  the renderer creates the texture `RGBA8Unorm` (flag `normal` on `GpuTexture`
  and `GpuTexInfo`), never `RGBA8UnormSrgb`.
- Full page: `docs/api/normal-maps.md`. The textured model
  shaders sample the map with the TBN frame; merged R1, cutout passes and the
  staged resource loader remain explicit limits.
- Reproducible proof: `examples/normal_map/door_bake.blood` bakes the
  detailed door mesh with an orthographic z-buffer, and
  `examples/normal_map/door_render.blood` renders the 66-triangle
  mapped cage against the 51,234-triangle detailed mesh in HDR with shadows
  and neon light. Use `--bake-only` to regenerate only the PNG.

## Audio packages and mixer

`sang.audio.procedural` provides synthesized sound effects, envelopes, loop
wrap and WAV encoding; `sang.audio.core` provides the 32-voice mixer with
per-voice gain/pan/pitch, deterministic offline rendering for tests, the
real-time `AudioRt` side and the shared reverb; `sang.audio.spatial` provides
occlusion against the collision world. `sang.assets.audio` decodes PCM16 WAV
and streams Ogg Vorbis through `OggHost`. Audio output uses ALSA on Linux and
WASAPI on Windows in `sang.platform.audio` (`audio_host.c`, `audio_alsa.c`,
`audio_device_wasapi.c`). Tests: `sang.audio.core` (11),
`sang.audio.procedural` (9), `sang.audio.spatial` (10),
`sang.platform.audio` (10: host/reverb/rt/spatial integration, CPU scope and Ogg),
`sang.assets.audio` (11 WAV).

## Collision package and procedural terrain

`sang/collision/collision.blood` and `sang/collision/solids.blood` live in the pure package
`sang.collision` (`sang/collision/`, namespace `sang.collision`, `caps: []`,
dep `math`, no FFI/GPU/UI). Consumers add
`Dep { name: "sang.collision" }` and write qualified names such as
`sang.collision.CollisionWorld`, `sang.collision.collision_world_new`,
`sang.collision.solid_box` and `sang.collision.GroundField`.

- `sang.collision`: one unified static CollisionWorld
  (one collider Vec, one bounded dense grid) with simulation XZ and visual
  3D layers; circle/cylinder, aligned box, yaw box; ray casts, sphere,
  capsule, ground queries; collider_count/collider_at read API.
- Optional terrain relief: `ground_field_new` / `ground_field_set` build a
  bounded bilinear 512x512 height grid, `ground_field_at` / `ground_field_covers`
  query it, `solid_world_set_ground` attaches a copy to a CollisionWorld and
  `solid_world_clear_ground` restores flat `ground_y`; `ground_height_at` and
  `ground_height_at_layer` then start from the field height where it covers
  the point, and `ground_upper_bound` gives the fast-reject bound used by
  debris. Corpse and debris follow the attached field.
- `sang/env/procgen/procgen.blood`: deterministic height maps from integer seeds.
- `sang/env/procgen/procgen_surface.blood`: batched ground and building detail per material
  (`ProcBatch` to `sang.assets.gltf.GlbStaticScene`), street grid queries.
- `sang/env/procgen/procgen_world.blood`: one district (`world_district(seed, dx, dz, variant)`):
  streets joining four fixed exits through generated arteries (loops, dead ends), accessible
  yards, a goal far from the start,
  lots, buildings, interiors and props. The variant changes only the decor. Each element has
  a stable id (`world_id`). `world_boxes` gives the solid boxes for collision;
  `world_apply_retouches` reapplies a layer of hand changes keyed by id. Traps: positions
  are world metres (district (dx, dz) starts at 36 dx, 36 dz); a removed element keeps its
  slot with `live` false; a retouch whose id is gone is an orphan; a shift with a
  non-finite offset (NaN or infinity) is refused and counted in `refused`; district
  indices beyond `WORLD_COORD_MAX` (200000) are refused with an empty district (f32
  coordinate limit).
- `sang/env/procgen/procgen_mission.blood`: missions as a stateful overlay on a district (`mission_generate(d, seed, kind, no_jump)` returns a `MissionGen` — a `MissionLayout` with a key, a locked door, closed secondary streets and, for an infiltration, a jump shortcut, or a typed `MissionRefusal`; `mission_state_step` advances the key/door/goal state from the player cell; `mission_boxes(d, m, st)` gives the state-dependent collision boxes; `mission_verify` rechecks any layout against the district by an independent search and returns a `MissionFault`; `mission_with_time_limit(d, m, measured)` sets the chase limit from the bot-measured ticks with a margin, floored at the ideal ticks; `mission_retype` changes the kind and reports the changed cells). Traps: the world is never changed, so retouches keyed by id survive a change of mission; the closed streets are a bitmask (`closed_lo`/`closed_hi`); `MISSION_NONE` (81) marks an absent cell.
- `sang/env/procgen_geometry/procgen_geometry.blood`: `world_geometry` batches the boxes of a
  district with `sang.render.proc_batch` (no GLB).

## Movement controller (package `sang.move.controller`)

Optional deterministic kinematic capsule controller over a static
`MoveWorld` (solid boxes + one bilinear height field). `move` is a Blood
keyword: files declare `namespace sang.r#move.controller` and consumers
write `sang.r#move.controller.<item>`; the package name in `package.blood`
is `sang.move.controller`.

```blood
// Dep { name: "sang.move.controller" } in package.blood
let world = sang.r#move.controller.move_world_new(2.0f32)
let _ = sang.r#move.controller.move_world_add_box(mut world, 1.0f32, -1.0f32, 1.6f32, 1.0f32, 0.0f32, 0.2f32)
// Optional ramp: sang.r#move.controller.move_world_set_heightfield(mut world, ...)
let config = sang.r#move.controller.MoveConfig {}      // radius .35, height 1.7, gravity -20, jump 6.5, slope 45 deg
let state = sang.r#move.controller.MoveState { grounded: true, surface: .Ground }
let input = sang.r#move.controller.MoveInput { wish_dir: math.Vec3.new(1.0f32, 0.0f32, 0.0f32), jump: false }
let step = sang.r#move.controller.move_step(state, input, config, mut world, sang.r#move.controller.MOVE_FIXED_DT)?
state = step.state                                      // position = feet bottom center
let pen = sang.r#move.controller.move_penetration(mut world, state, config)?
```

- `MoveState`: `position` (feet point = bottom center of the capsule),
  `velocity`, `grounded`, `surface` (`Air`/`Ground`/`Slope`),
  `ground_normal`. `MoveConfig` fields: `radius`, `height`, `gravity`
  (vertical Y, negative downward, 0 disables), `max_speed`,
  `ground_accel`, `air_accel`, `ground_friction`, `jump_speed`,
  `max_slope_deg`, `step_height`, `snap_distance`, `max_fall_speed`.
- `MoveStep` returns `state`, up to 4 `contacts` (`kind`, `normal`,
  `index`; ground uses `MOVE_TERRAIN_INDEX`), and flags `jumped`,
  `landed`, `hit_wall`, `hit_ceiling`, `stepped_up`.
- `move_state_hash(state)` hashes raw state bits for replay chains;
  `move_penetration` reports residual overlap (`fails { MoveError }`).
- Physics coupling (package `sang.move.bodies`, deps `sang_physics` and the
  controller; neither depends on it): per frame, step the physics world;
  `move_ride(state, base, phys, others, support, config, dt)` carries a grounded
  character (`others` = listed bodies except the support; check `blocked` and
  `crushed`: a crushed character is not teleported, the game decides); then
  `move_world_with_bodies(base, phys, [ids])` + `move_step(r.state, input, ...)`
  with every listed body; then `move_push_bodies(mut phys, base, [ids], step,
  input, config, PushConfig {})`. Invalid `PushConfig` (NaN, negative) fails
  with `InvalidInput`. Only dynamic bodies with mass <= `max_push_mass` are
  pushed; `max_impulse` bounds each step. Boxes come from every
  collider (`move_world_with_bodies`); never read `collider_world_aabb` (it lags
  a sub-step). On `crushed` the game must stop or reverse the support before the
  next `move_step`, or the character penetrates the ceiling.
- Query isolation: only `sang/move/controller/query_adapter.blood` names the `sang.collision`
  package (wrapping a `sang.collision.CollisionWorld` +
  `sang.collision.SolidsScratch`). Swapping to
  `sang_physics.queries` later edits that one file and the package deps,
  not the controller.
- Traps: fixed `dt` per tick (use `MOVE_FIXED_DT`), `wish_dir` is
  world-space and Y-ignored with XZ length clamped to 1; `jump` is level
  (holding it re-jumps on landing); the static world takes boxes and Y height
  fields, moving bodies only through `sang.move.bodies` (`move_world_with_bodies`
  rebuilt each step, `move_ride` for platforms, `move_push_bodies` for crates); no trimesh or sideways gravity; a jump from
  a moving platform keeps only the character's own velocity; step-up may advance forward by up to `radius + MOVE_SKIN`;
  height-field terrain is point-sampled under the capsule center. No genre
  rules (no wall run, crouch, combat).
- Proof: `examples/move_probe` runs a scripted course (stairs, platform,
  ramp, wall, bypass, jump, rest), prints a human report or `--json`, and
  exits 0/4/2/1. Run `./scripts/blood build move_probe.main --release -o
  out/move_probe` then `env -u LD_LIBRARY_PATH ./out/move_probe`; docs:
  `docs/api/move-controller.md`.

## Debug metrics

`sang/tools/profiler_cpu/debug.blood` — `DebugState`: FPS counted only on presents accepted by
the host, never on draw calls or ticks.

## Scenes without a UI: write, check, render, look, fix

SANG scenes are text data files (`*.scene`, formats 1 and 2). Blood code stays
the game logic. See `docs/SCENES.md` (format, rules, repairs), `docs/CLI.md`
(commands, JSON contract), `docs/api/scene.md` (`sang.scene.scene_*` API) and
`docs/api/cinematics.md` (`sang.scene.cine.*` / format 2 API).

```sh
# build the CLI once
./scripts/blood build sang_cli.main --release -o out/sang

# create a minimal standalone project that loads a scene
./out/sang doctor . --json
./out/sang new /path/to/project

# 1. write or edit: one block per entity, one value per line, stable ids
./out/sang scene edit my.scene add instance wall_a model=wall "position=(0, 0, 0)"
./out/sang scene edit my.scene move wall_a 2 0 0 -- rotate wall_a 30

# 2. check; every finding is file:line:col with cause and remedy
./out/sang scene check my.scene
./out/sang scene check my.scene --fix --dry-run --json   # show reversible repairs
./out/sang scene check my.scene --fix                    # apply one undoable batch

# 3. render headless, 4. look at the PNG with your image reader
./out/sang scene render my.scene --out preview.png --width 1280 --height 720

# 5. fix the scene from what you saw, then check again
./out/sang scene export my.scene /path/to/exported_folder

# 6. drive a registered game windowless (names and legends from game list)
./out/sang game list --json                     # games, goals, legends, bounds, open sessions
./out/sang game run waves --json                # inputs carry their descriptions
./out/sang game step gs-1 wait wait wait --json # events and objectives carry names, status its description
./out/sang game observe gs-1 --json             # end_reason + end_reason_text when the run is finished
./out/sang game assert gs-1 status eq defeat --json
./out/sang game replay gs-1 --minimize --json
```

Rules: identifiers are explicit and never regenerated; comments survive
round-trips; model paths are relative to the scene file with forward slashes;
`--json` prints one stable object on stdout and `sang help --json` is the
command manifest. Check exit code 0 means clean; 4 means findings remain.
Colours accept linear `(r, g, b)` tuples or sRGB `#rrggbb`, and the writer
keeps the form you wrote. Fixed decor belongs in the scene: `material`,
`ground` (with nested `puddle`), `shape` (`box`, `cylinder`, `beam`,
`surface`, `dashes`) and `env_card` nested in `ambient`; blood keeps only
animated/playing things. `sang scene edit ... rename <old> <new>` rewrites
every reference in one undoable operation. Prefabs have at most two levels
and named `overrides { child.prop = value }`; orphan overrides are reported.
Water is a level in a terrain `basin` and must stay below its rim; relief is
reserved through the `terrain` block kind. A `row` rule repeats a model/prefab
along a line and expands to ordinary instances with frozen ids `<row>_<n>`
(`n` starts at 1; `sang scene expand`). A light with a halo needs a model or
emissive-material surface within 2 m (`halo_without_source`). `examples/street`
and `sang scene render` share `sang.scene.render.scene_render_*`; `examples/street --frozen`
renders the same static frame as the CLI (byte-identical PNG).

## Visual scene editor and message box

The visual editor is the workspace program package `sang_editor` in `editor/`
(binary `out/sang-editor`): `ui.Window` `SurfaceMode.Standard` for a real
window, or `--headless --shot <png>` for the same UI + 3D path offscreen. It
uses the scene file as the single source of truth and every mutation is a
`sang.scene.SceneOp` on `sang.scene.ops.SceneHistory`. See `docs/api/editor.md` and
`docs/api/editor-messages.md`. During a disk conflict the toolbar offers Overwrite, Save elsewhere
(writes the local version to the first free same-folder `<stem>-N.scene` and
follows it, refusing existing targets, symbolic links and other folders) and
Discard edits; none of the three is the default action.

```sh
./scripts/blood build sang_editor.main --release -o out/sang-editor
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --command "sh editor/fixtures/fake_agent.sh" --demo messages --headless \
  --shot editor-messages.png
# persistent notes and live lighting captures
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --headless --shot editor-notes.png --demo notes
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --headless --shot editor-lights.png --demo lights
# inline color picker capture
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --headless --shot editor-color.png --demo color
# disk conflict choices (simulated, never writes the scene)
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --headless --shot editor-conflict.png --demo conflict
# studio shell: pointer drags and focused-arrow resizing (width >= 960)
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot editor-studio.png --demo studio
# deterministic mouse demo frames (pointer drag, wheel zoom, Shift/Ctrl wheel)
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 960 --height 540 --headless --demo mouse --frames-dir out/mouse
```

- Selecting in the object list or the 3D viewport, arrow keys/Nudge buttons,
  click-drag on XZ (4 px threshold, one `MoveTo` on release, Cancel restores),
  Shift+wheel height by `snap_pos`, Ctrl/Primary+wheel scale by 0.25,
  rotate/scale buttons, duplicate/delete, thumbnail model-palette add, add
  light, light colour/intensity/range/shadow inspector fields, ambient
  exposure/colour/intensity/clear fields (`SceneOp.SetBlockProperty`), snap
  toggle, preview, undo/redo and save all go through `SceneOp`. A plain wheel
  notch now zooms the free edit camera instead of rotating (no scene or
  history change); Shift/Ctrl+wheel temporarily retain object height and
  uniform-scale editing.
- Studio shell: the top bar registers Scene, Cinematics, Assets, Lighting,
  Materials, Effects and Animation, but only Scene is enabled; unavailable
  workspaces are disabled rather than mocked, and there is no Agent panel.
  Drag either six-pixel splitter or focus it and use Left/Right arrows. Panel
  widths are bounded, cancelling a drag restores the press width, and
  `ViewportResize` refits both panels around the central viewport.
  `--demo studio` posts real headless host pointer events on both splitters,
  then checks a focused Left-arrow step; it fails unless all three expected
  deltas are applied. Real-window splitter dragging is not verified yet.
- Free edit camera, separate from the scene camera and never touching the
  document or history: middle-drag or Alt+left orbit, Shift+middle or
  right-drag pan, Alt+Shift+left pan, plain wheel zoom, F frames the selection
  anchor (anchor-based, not mesh bounds). A real-window resize resynchronizes
  picking and rendering (`ViewportResize`).
- Modal G/R/S tools (rail buttons V/G/R/S/F or keys): G moves with X/Y/Z axis
  constraints, R rotates yaw only (Y; X/Z report
  `Rotation is yaw only: use Y`), S scales uniformly (an axis constraint
  reports `Scale is uniform: axis constraint unavailable`). Left release/Enter
  confirms exactly one history entry; right click/Escape cancels and restores.
  Contextual status hints show the bindings (for example
  `X/Y/Z: axis · LMB/Enter: confirm · RMB/Esc: cancel`).
- Inspector numeric fields are draggable: total drag dx from the press point,
  live preview from the initial document, exactly one history entry on
  release, restoration on cancel; keyboard stepping (arrows, `+`/`-`) remains.
  Color fields open an inline picker (swatch, hue strip, saturation/value
  canvas) beside the hex/tuple field with the same one-history live-preview
  model.
- Keyboard (Linux native): plain letters arrive as `InputKind.Text` from
  `EV_TEXT` and viewport shortcuts share the `Key.Char`/`Text` path;
  multi-byte IME text is not treated as a shortcut. The selection overlay is
  an anchor circle with a projected XYZ gizmo, not a true mesh outline.
- Notes are persistent format 1 `note` blocks saved with the scene and edited
  through the always-available Notes panel (target from selection, position,
  optional cinematic time, Resolve/Reopen/Delete). Agents read and resolve the
  same blocks with `sang scene notes <scene> [--json]` and `sang scene note
  resolve|reopen|set <scene> <id> [--resolved true|false]`; a missing target is the soft
  `note_target_missing` finding.
- The palette shows 64x64 thumbnails rendered from the real GLB files (static,
  rigged and skinned paths) on a dark placeholder; upload once via
  `ui.Window.upload_image` and draw with `ui.View.image`.
- `scene_check` findings are listed and clickable (select their target). A
  change of the scene file on disk reloads only when there are no unsaved local
  edits; otherwise the status bar reports a conflict without losing edits.
  Ordinary saves and accepted proposals do not override a conflict. Choose
  **Overwrite** to keep local edits or **Discard edits** to load the disk scene.
- Export writes a standalone folder (`scene.scene`, `models/`, `licenses/`)
  and refuses a non-empty target.
- The message box is opt-in: `--command <cmd>` or `SANG_EDITOR_COMMAND`;
  empty disables it with an explanation. The command receives
  `SANG_EDITOR_SCENE` (candidate copy), `SANG_EDITOR_REQUEST` and
  `SANG_EDITOR_ORIGINAL`, runs in the editor's working directory with a timeout, and must
  edit the candidate only. Nothing runs before the explicit Send button.
  Accept pushes the parsed candidate through history, saves canonical and
  closes the box; Cancel leaves document, history and disk untouched.
  Failures (missing command, non-zero exit, timeout, no change, parse error)
  are explicit. The command blocks the UI thread while running. ACP dialogue
  is not implemented; agent composition uses the separate `sang_mcp` server.
- Traps: the editor's own test suite checks byte-for-byte equivalence with
  `sang scene edit`; build `out/sang` first so the CLI comparison runs (a
  library-reference fallback exists). Do not save the original while testing;
  capture demos on a working copy. On Linux, wheel events omit modifiers:
  track `InputKind.Mods` (Wayland `EV_MODS`) or use the inspector `+`/`-`
  controls. Agent-facing behavior is unchanged: no implicit command execution
  (explicit Send) and no implicit scene or proposal acceptance (explicit
  Accept). Do not claim that the disabled studio workspaces are implemented;
  their buttons only expose an explicit disabled state; no workspace content
  is mocked.

## MCP scene server (sang_mcp)

The separate executable package `mcp/` (binary `out/sang-mcp`) exposes the
same textual scenes to MCP agents; it is not an editor panel and not ACP.
Build and launch it with an explicit root:

```sh
./scripts/blood build sang_mcp.main --release -o out/sang-mcp
env -u LD_LIBRARY_PATH ./out/sang-mcp --root /absolute/path/to/project
```

For Street, run `./out/sang scene export examples/street/street.scene out/street-mcp --json`
into a fresh directory. Start `sang-mcp --root out/street-mcp` and use
`scene.scene` as the tool path. The source scene contains `..` asset segments;
changing the server root does not make them valid.

Blood 0.0.30 cannot create symbolic links on Windows (`std.os.symlink` fails
`ENOSYS`), so `blood test --release sang_mcp --skip-tag symlink` runs only the
portable subset on Windows: report the two excluded tests separately. The
Windows CI job creates the link fixture with PowerShell and sets
`SANG_MCP_LINK_FIXTURE`, then runs `blood test --release sang_mcp --tag symlink`.

Use the workflow **read → check → propose → human review → apply**:

- Check `structuredContent.schema_version` (1) and `isError`. Use `error.kind`
  for recovery, not the optional `error.remedy` text or the transport date.
- Each tool's `outputSchema` (in `tools/list`) describes its success and error
  results; validate against it when the client can. Argument errors are
  JSON-RPC errors without `schema_version`.
- `scene.read` returns raw text and `base_hash`; `scene.check` returns shared
  scene/cinematic findings without applying fixes.
- `scene.propose` takes `path`, `base_hash` and a top-level `operations`
  array. Values are strings in the SANG scene grammar. It returns a canonical
  `candidate`, semantic operation diff, diagnostics and `proposal_id` without
  writing. The id binds the absolute path, base and candidate hashes and needs
  no in-memory store.
- `scene.apply` repeats the same path/base/batch and adds `proposal_id` and
  `confirm: true` only after human review. It re-reads under a sidecar lock,
  rejects stale bases, batch mismatch and invalid candidates, writes
  atomically and verifies the new hash. A fresh server can apply the proposal.

Modern requests use protocol `2026-07-28` and require `_meta` protocolVersion
and clientCapabilities; `server/discover` is implemented. Legacy `2025-11-25`
uses `initialize` then `notifications/initialized`. Stdout is JSONL only.

Traps: only portable relative `.scene` paths below `--root` are allowed;
absolute paths, `..` and symlink escapes are refused. Model and track/key
asset references are preflighted against the same root before checks. Nested track/key
operations fail with `nested_edit_unsupported`. The lock coordinates
cooperating SANG MCP processes, not arbitrary writers. The MCP host must show
the candidate/diff and gate `confirm: true`; never call apply implicitly or
retry it blindly. See `docs/api/mcp.md` for the full contract.

## Cinematics (format 2): dated tracks, pure evaluation, CLI

Format 2 adds top-level `track` blocks with dated `key` blocks. Format 1 stays
accepted and round-trips byte-identically; `track` in a format 1 file is a
syntax error. Key times are seconds, increasing inside a track (event keys may
tie). Track kinds: `camera`, `character`, `light`, `sound`, `music`,
`subtitle`, `event`.

```
format 2

camera main {
  projection = perspective
  eye = (10.0, 6.0, 14.0)
  target = (0.0, 2.0, 0.0)
  fov = 50.0
}

track camera_main {
  kind = camera
  target = main
  end = 8.0
  key k0 {
    time = 0.0
    shot = wide
    eye = (10.0, 6.0, 14.0)
    target = (0.0, 2.0, 0.0)
    fov = 50.0
    fade = 1.0
  }
  key k1 {
    time = 8.0
    eye = (4.0, 3.0, 6.0)
    look_at = actor_a
    look_offset = (0.0, 0.8, 0.0)
    fov = 42.0
    fade = 0.0
  }
}

track actor_performance {
  kind = character
  target = actor_a
  key a0 {
    time = 0.0
    position = (0.0, 0.0, 0.0)
    clip = "walk"
    stride = 1.2
  }
  key a1 {
    time = 4.0
    position = (3.0, 0.0, 0.0)
    yaw = 90.0
    clip = "attack"
    blend = 0.25
  }
}
```

```sh
./out/sang cine check examples/street/cine.scene [--json]
./out/sang cine render examples/street/cine.scene --at 3.5 --out frame.png --width 960 --height 540
./out/sang cine render examples/street/cine.scene --vignettes --out sheet.png --width 960 --height 540
```

Blood API:

```blood
let plan = sang.scene.runtime.scene_plan(doc)?
let cp = sang.scene.cine.cine_plan(doc, plan)
let rep = sang.scene.cine.check.cine_check(doc, "examples/street")   // needs std.sys.Fs
let st = sang.scene.cine.cine_eval(cp.clone(), 3.5f32)          // pure; same plan + t = same bits
let player = sang.scene.cine.cine_player_new(cp)
sang.scene.cine.cine_player_set_paused(mut player, true)        // pause holds time/state
let end_a = sang.scene.cine.cine_player_finish(mut player)      // immediate finish
// same as full playback: sang.scene.cine.cine_state_same(end_a, played_to_end)
```

Traps:

- `clip` is a quoted GLB clip name checked against the target instance model
  (`cine_clip_missing`); the first character key must set it.
- `shot` change or `cut = true` is a cut; inside a shot smooth moving is
  Catmull-Rom and a jump over 12 m or view swing over 110 degrees is
  `cine_camera_discontinuity`. Use `ease = linear` only when wanted.
- `look_at` resolves characters, lights, instances and markers at time `t`;
  use `look_offset` to aim above a character origin.
- `stride` advances clip time from distance walked (no foot sliding); without
  it clip time follows seconds from the key.
- `fade` is 0..1 and darkens exposure/ambient/lights; `sang cine render`
  returns subtitles/sounds/music/events in the state and JSON but does not play
  audio or draw subtitle text in the PNG.
- `sang cine check` exits 4 on findings (file:line:col + cause + remedy), 3 on
  missing scene; `sang cine render` exits 2 on bad flags or `--at` past the
  duration, 4 on invalid scene; `--vignettes` makes a reproducible 6-tile
  (3x2) sheet. See `docs/api/cinematics.md` for all key fields, rules and
  budgets.

## Filming and demo capture (`sang.film`, `sang cine record`)

Record a fixed-fps range of a format 2 cinematic scene to PNG frames, an
offline WAV and a JSON manifest (headless, no window; video encoding with
ffmpeg stays external):

```sh
./out/sang cine record examples/street/cine.scene --out out/film --duration 4 --fps 60 --width 1280 --height 720 --json
```

Output in `--out`: `f_00000.png`, `f_00001.png`, ... (5-digit numbering from
0), `audio.wav` (48 kHz 16-bit stereo; silent in this lot), `film.json`
(`schema_version`, `width`, `height`, `fps`, `images`, `duration`,
`first_frame`, `last_frame`, `audio { sample_rate, channels, frames, file }`,
optional `note`), and `cues.json` / `subtitles.srt` when the scene has cue
keys (`subtitles.srt` is empty when there are events but no subtitles).
`--duration <d>` is required; `--start <t>` (default 0) selects the first
evaluated time (frames are always numbered from 0); the range must fit the
scene duration; `--fps` must divide 48000 (default 60); `--width`/`--height`
minimum 64 (default 1280x720); at most 1000000 frames.

Game-side API (package `sang.film`, add `Dep { name: "sang.film" }`; the
caller supplies the rendered PNG bytes and the interleaved stereo audio block
of each fixed step, so the package stays game- and GPU-agnostic):

```blood
let plan = sang.film.FilmPlan {
    out_dir: "out/trailer", width: 2560, height: 1440, fps: 60,
    frames: 600, first_frame: 0, note: "trailer",
}
let s = sang.film.film_session_begin(plan)      // needs std.sys.Fs
// each fixed step: PNG bytes + 2*48000/fps interleaved stereo floats
s = sang.film.film_session_capture(mut s, move png_bytes, audio_block)
let m = sang.film.film_session_finish(mut s)    // writes audio.wav + film.json
```

Traps: `fps` must divide 48000 (`film_audio_frames_per_frame` returns
`Option.None` otherwise); a wrong audio-block length fails with
`BadAudioBlock`; capture past `frames` or after finish fails; finish with no
frame fails with `NoCapturedFrames`; audio is buffered in memory until finish;
the package never renders or opens an audio device; `sang cine record` exits
2 on bad flags or a range past the scene duration, 3 on a missing scene, 4 on
check failure and 1 on GPU/PNG/IO failure. See `docs/api/film.md`.

## Gamepad and named actions

```blood
// Game root: provide { sang.platform.input.GamepadHost, ... } { loop }
// Each frame (host poll stays in sang.platform.input; state/injection in sang.core.input):
sang.platform.input.gamepads_poll(mut pads)                          // hot-plug: generation bumps on connect/disconnect
let stick = pads.states[0u64]                         // dead-zoned: sticks -1..1, triggers 0..1
if sang.core.input.gamepad_button_down(stick, sang.core.input.PAD_BTN_A) { jump() }
// Tests / bots, no hardware and no C call:
sang.core.input.gamepads_inject(mut pads, 0u64, sang.core.input.GamepadRaw { connected: true, left_x: 16384i64 })

// Named actions over keys, mouse and pad; rebindable and saveable (sang.core.input):
let set = sang.core.input.action_set_new()
let b: Vec<sang.core.input.ActionBinding> = []
b.push(.Key { code: 32i32 })
b.push(.PadButton { pad: 0u64, mask: sang.core.input.PAD_BTN_A })
sang.core.input.action_bind(mut set, move "attack", move b)
sang.platform.input.keys_handle_event(mut keys, ev)                  // host adapter in sang.platform.input: raw host event
if sang.core.input.action_down(set, "attack", keys, mouse, pads) { fire() }
sang.core.input.actions_save(set, "controls.txt")?    // versioned text file (header sang-actions 1)
sang.core.input.actions_load("controls.txt", mut set)?
```

- `gamepad` package split: pure state, dead zones, injection and `gamepad_decode_words` live in `sang.core.input` (`sang/core/input/gamepad.blood`); the `GamepadHost` extern service and `gamepads_poll` / `gamepads_rumble` live in `sang.platform.input` (`sang/platform/input/input_host.blood`) with the C layer: evdev on Linux (hot-plug rescan of `/dev/input`, FF_RUMBLE), XInput on Windows (runtime-loaded; tests run in CI, never tried with a real gamepad). Dead zones live in Blood (`apply_stick_deadzone` radial, `apply_trigger_deadzone` linear); `gamepads_inject` needs no hardware.
- `actions` (`sang.core.input`, `sang/core/input/actions.blood`): `ActionBinding` is `Key` / `Mouse` / `PadButton` / `PadAxis` (with `negate`); `action_value` returns -1..1 (largest absolute binding wins); `KeysState` tracks the EV_KEY/EV_TEXT/EV_KEY_UP codes (pure `keys_handle_event` takes `InputEvent`, host adapter `sang.platform.input.keys_handle_event` takes `ui.engine.HostEvent`); load failures are explicit `ActionsLoadError` values.

## Grid navigation (A* and crowd flow fields)

```blood
// One-time, from the collision world (read-only):
let nav = sang.nav.grid.navgrid_build(world, 1.0f32, 0.0f32, 0.0f32, 64u64, 64u64, 0.4f32)
let scratch = sang.nav.grid.nav_scratch_new(nav)
// Occasional path request; unreachable target -> nearest reachable cell:
let path = sang.nav.grid.nav_find_path(nav, mut scratch, from_x, from_z, to_x, to_z)
// Crowd: one shared field per target, steered per frame without allocation:
let field = sang.nav.grid.flow_field_build(nav, mut scratch, target_x, target_z)
let dir = sang.nav.grid.flow_step(field, nav, agent_x, agent_z)
```

- `sang/nav/grid/navgrid.blood`: cells blocked by the character radius against the collision world (read-only) and by world bounds; deterministic A* (8 directions, no corner cutting, ties on lower index) with greedy string-pulling smoothing; every returned segment but the first is clear for the radius and the first follows the start rule, so a caller in contact with a collider or inside one still gets a path; `NavPath.reached` is false when the target was unreachable (last point = nearest reachable cell); `flow_step` applies the same start rule with no allocation — measured 22 to 39 ms for 200 agents x 600 steps on the shared reference machine under load (~190 to 330 ns per call; a call at an exact cell centre is cheaper, an off-centre call pays an exact segment test).

## 3D rigid-body physics (package `sang_physics`)

Optional workspace package `sang_physics` (namespace `sang_physics`, dependency
`math` only, no FFI, no GPU): deterministic 3D rigid bodies. Full reference:
`docs/api/physics3d.md`; design and proofs: `docs/design/physics3d.md`.

```blood
// Names below are qualified with the sang_physics namespace in a game package.
let w = World.new(WorldConfig.DEFAULT)
let ground = w.add_static(StaticImport {
    shape: Shape.Box { half_extents: math.Vec3.new(50.0f32, 0.5f32, 50.0f32) },
    position: math.Vec3.new(0.0f32, -0.5f32, 0.0f32),
})?
let ball = w.add_body(BodyDef {
    kind: BodyKind.Dynamic,
    position: math.Vec3.new(0.0f32, 5.0f32, 0.0f32),
    mass: 1.0f32,
}, [ColliderDef.new(Shape.Sphere { radius: 0.5f32 })])?
// Each fixed tick:
w.step(1.0f32 / 60.0f32)?
let p = w.body_position(ball)          // Option<math.Vec3>, .None if stale
for e in w.contact_events() { /* e.kind: .Begin / .Stay / .End */ }
```

- Ids are generational: a stale id gives `.None` (getters) or `StaleId`
  (mutations). Capacities are fixed at `World.new`; exhaustion gives
  `CapacityFull`. `step` allocates zero heap (test-proven); a sleeping world
  costs ~10–165 µs/step depending on body count.
- `ccd: true` clamps a body's linear motion at its first contact
  (conservative advancement on the shape distance over convex parts;
  trimesh and heightfield targets are skipped). Sleeping bodies wake on new
  contacts and on persisting contacts closed faster than 1 m/s by an active
  side — resting contacts never wake them. `contact_events` emits Begin+End
  for impacts that begin and end within one step; `Begin` carries the
  impulse summed over the whole step.
- Hinge joints (`joint.blood`): `World.add_hinge(HingeDef { a, b, anchor,
  axis, limits: .Some(HingeLimits { min: 0.0f32, max: 1.2f32 }), motor:
  .Some(HingeMotor { speed: 1.0f32, max_torque: 20.0f32 }) })?` returns a
  `JointId`; `w.joint_angle(id)` gives the angle (zero at creation).
- Traps: `remove_body` fails with `JointAttached` while a hinge references the
  body (remove the hinge with `remove_joint` first). Contacts between the two
  bodies are off unless `collide_connected: true`. Chain accuracy is bounded (see docs/api/physics3d.md):
  3 sphere links 1.8 cm, 10 sphere links with a 10 kg tip 0.29 m. Use short light
  chains only; check `joint_anchor_error`.
- Convex vs trimesh (`convex_mesh.blood`): `collide_convex_trimesh` /
  `collide_trimesh_convex` sample-point contacts for box, cylinder and hull
  against `Shape.TriMesh` (sphere/capsule have dedicated handlers); the
  dispatch routes these pairs there instead of failing `UnsupportedPair`.
- Tests: `./scripts/blood test --release sang_physics` (always `--release`,
  always target the package).

## Physics queries (package `sang_physics.queries`)

Optional workspace package `sang_physics.queries` (namespace
`sang_physics.queries`, dependencies `math` + `sang_physics`, no FFI, no
GPU): deterministic, allocation-free queries over a `sang_physics.World`.
Full reference: `docs/api/physics-queries.md`.

```blood
let hit = sang_physics.queries.raycast(w, origin, dir, 100.0f32, sang_physics.queries.QueryFilter.DEFAULT)?
let cast = sang_physics.queries.shape_cast(w, Shape.Sphere { radius: 0.5f32 }, pose, dir, 10.0f32, sang_physics.queries.QueryFilter.DEFAULT, mut scratch)?
let near = sang_physics.queries.closest_point(w, point, 2.0f32, sang_physics.queries.QueryFilter.DEFAULT)?
```

- Filters: `QueryFilter { layer, mask, sensors }`; a collider matches when
  `(filter.mask & c.layer) != 0 && (c.mask & filter.layer) != 0`, and
  sensors are skipped unless `sensors: true`. `QueryFilter.ALL` matches
  everything.
- Zero heap allocation: collection queries append to caller buffers with an
  explicit `cap`; `shape_cast` reuses a caller `scratch` (`Vec<ContactPoint>`,
  capacity >= 8). Proven by a `@budget(max_heap_allocs: 0)` test.
- Conventions: directions are normalized internally, distances are meters
  along the normalized direction, normals point from the surface toward the
  query, a query starting inside a target reports distance 0 with the
  outward least-penetration normal, and exact ties keep the first
  storage-slot collider.
- Limits: linear scan over colliders, trimesh rays iterate triangles,
  heightfield rays march in half-cell steps, non-sphere casts against
  trimesh/heightfield are refused (`UnsupportedPair`), and non-sphere cast
  normals are GJK-manifold approximations. The cast march caps at 128
  iterations; the sang 3D sweeps cap at 32.
- Parity example: `examples/physics_queries` — 1 000 seeded cases against
  `sang.collision` and fixed edge cases, human and `--json`
  report.
- Tests: `./scripts/blood test --release sang_physics.queries` (always
  `--release`, always target the package).

## Deterministic parallel tasks (package `sang.core.tasks`)

Optional workspace package `sang.core.tasks` (folder `sang/core/tasks/`,
namespace `sang.core.tasks`, `caps: []`, no FFI/GPU/UI): bounded CPU passes
split into explicit contiguous ticket chunks `(lo, len)` claimed dynamically
by the caller-provided `std.tasks.Tasks` service (`PoolTasks` in a game,
`Tasks.Deterministic` for purity). Full reference:
`docs/api/tasks.md`.

```blood
// Dependency: Dep { name: "sang.core.tasks" } and caps ... .Scheduler in the game.
let plan = sang.core.tasks.chunk_plan(items.len(), 4096u64)?
// One partial per ticket; workers 1..64 (clamped), dynamic tickets.
let sum = sang.core.tasks.par_reduce<f32>(
    items.len(), 4096u64, 4u64, 0.0f32,
    |ticket: u64| -> f32 {
        let c = sang.core.tasks.chunk_of(plan, ticket)
        sum_chunk(items, c, 0.0f32)
    },
    |a: f32, b: f32| -> f32 { a + b })?
// Sequential reference with the exact same operation order and bits:
let seq = sang.core.tasks.reduce_seq<f32>(
    items.len(), 4096u64, 0.0f32,
    |ticket: u64| -> f32 {
        let c = sang.core.tasks.chunk_of(plan, ticket)
        sum_chunk(items, c, 0.0f32)
    },
    |a: f32, b: f32| -> f32 { a + b })?
assert sum.to_bits() == seq.to_bits()

// Other entry points:
// parallel_chunks(total, chunk_len, workers, ticket -> T) -> Vec<T>
// parallel_chunks_into(mut out, chunk_len, |ticket, mut slice|) -> ()  (zero alloc)
// par_map(items, chunk_len, map) -> Vec<U>  (dynamic tiles, Tasks.width())
// combine_ordered(partials, identity, combine)  (folds scratch partials)
```

- Tickets: `chunk_plan(total, chunk_len) -> ChunkPlan`, `chunk_at(plan, i)`
  (fails `ChunkOutOfRange`), `chunk_of(plan, i)` for callbacks (requires
  `i < count`, non-failing). Errors are typed `TasksError`:
  `ZeroChunkLen`, `ZeroWorkers`, `ChunkOutOfRange`. `MAX_WORKERS = 64`.
- Determinism: results are ordered by ticket; `par_reduce` combines ticket
  partials sequentially in ticket order, bit-identical to `reduce_seq` for
  every worker count/repeat (ordered f32 sum, u64 hash). A chunked float sum
  is ordered by ticket, not a naive left fold.
- Captures: Blood 0.0.30 rejects a parallel callback that captures another
  closure (`worker_violation`), so callbacks are forwarded straight to
  `std.tasks`. Write per-ticket work inline or call a named helper taking
  plain data; `par_reduce` takes a per-ticket partial callback + `combine`,
  not separate item-fold/combine closures.
- Allocations: `parallel_chunks_into` and `reduce_seq` allocate nothing;
  `parallel_chunks`/`par_reduce` allocate one bounded buffer of ticket
  count inside `std.tasks`; `par_map` one result Vec of item count.
- Limits: `parallel_chunks_into`/`par_map` use `Tasks.width()`;
  `parallel_chunks`/`par_reduce` take an explicit worker budget. Small
  inputs can be slower than sequential. A `Tasks.Deterministic` unit test
  cannot run in `--release` (VM-fiber-only in the test runner); check it
  with `tasks_probe --deterministic`.
- Tests and probe:
  `./scripts/blood test --release sang.core.tasks --show-output`,
  `./scripts/blood test --release tasks_probe --show-output`,
  `./scripts/blood build tasks_probe.main --release -o out/tasks_probe`,
  `env -u LD_LIBRARY_PATH ./out/tasks_probe --json` (human + `--json`, exit
  0/4/2/1, p50/p95 ns, load average, limits).

## Dense grid counting sort (sang_physics grid_sort)

`sang_physics/grid_sort.blood` (namespace `sang_physics`, dep `math` only):
a stable counting sort in a dense XZ grid -- a reusable neighborhood index
for many mobile points, rebuilt from positions each step with zero heap
allocation when the capacity is reserved.

```blood
// Dep { name: "sang_physics" } in package.blood; items qualified sang_physics.*
let cfg = sang_physics.GridSortConfig {
    origin_x: -64.0f32, origin_z: -64.0f32, cell_size: 2.0f32,
    cols: 64u32, rows: 64u32, capacity: 30000u64,
}
let g = sang_physics.GridSort.new(cfg)?
let n = g.rebuild(positions.view_of())?      // math.Vec3, projected on XZ (Y ignored)
// iterate one cell:
let (start, end) = g.cell_range(cell)?
let sorted = g.sorted_indices()
for at in start..end { let idx = sorted[at] }   // idx = point index into positions
// radius query (same positions slice as the rebuild):
let out: Vec<u32> = Vec.with_capacity(256u64)
let added = g.query_radius(positions.view_of(), x, z, 5.0f32, mut out)?
let near = g.nearest(positions.view_of(), x, z, 5.0f32)?   // Option<u32>, ties keep lowest index
```

- Counting sort in three passes: per-cell counts, prefix-sum offsets,
  stable scatter placement into a pre-sized sorted buffer; the cell starts
  serve as cursors and are restored from the counts each rebuild.
- Out-of-grid points are excluded and counted (`outside_count`); non-finite
  positions fail `GridSortError.InvalidInput`; more in-grid points than the
  capacity fail `CapacityFull`; any failed rebuild leaves the grid empty.
- Queries take the same positions slice as the last rebuild; sorted indices
  refer to it. Radius queries scan a one-cell margin around the query
  square, then filter by exact XZ distance; reserve `out` capacity to stay
  allocation-free. 2D twins (`rebuild_2d`, `query_radius_2d`,
  `nearest_2d`) read `math.Vec2` as world x/z.
- Determinism: same input gives the same offsets, order and
  `checksum`. Proof: `examples/grid_sort` (30 000 seeded points, 2 000
  cases vs a naive reference, two identical runs, timings; human report,
  `--json`, exit codes 0/4/2/1). Docs: `docs/api/grid-sort.md`.
- Tests: `./scripts/blood test --release sang_physics` (always
  `--release`, always target the package).
## Save files (atomic, versioned, migratable)

```blood
// Per-user folder (APPDATA on Windows, XDG_DATA_HOME or ~/.local/share on Linux):
let loc = sang.core.io.save_location("My Game")
if loc is .Some {
    let l = loc ?? sang.core.io.SaveLocation { dir: "", windows: false }
    sang.core.io.save_ensure_dir(l)?
    let path = l.path("slot1")
    sang.core.io.save_write_checked(path, MY_GAME, MY_VERSION, state.view_of(), MY_VERSION, migrate)?
    let r = sang.core.io.save_read(path, MY_GAME, MY_VERSION, migrate)?
    // r.payload, r.version, r.recovered, r.game (.None for a legacy format 1 file)
}
```

- Save packages: `sang.core.serialize` (`saves.blood`) owns the envelope codec, `SaveError`, `SaveData` (with the `game` id found, `.None` for legacy format 1 files) and pure chained migrations (`save_encode`, `save_decode`, `save_migrate_chain`); `sang.core.io` (`saves_io.blood`, `caps: [.Fs]`, dep `sang.core.serialize`) owns `SaveRead`, `SaveLocation`, `save_read_file`, `save_read`, `save_write`, `save_write_checked`, `save_location` and `save_ensure_dir`. Envelope format 2 = magic + format + game id + game version + length + FNV-1a checksum + payload; the legacy format 1 (no game id) is still read so old files are not lost, and the next save rewrites it as format 2 with the old bytes kept in `<path>.bak`; `save_write` stages to an exclusive sibling temp, flushes, and renames over the target, so the old or the new version is always readable (tests cut the write at every byte); the previous file is copied to `<path>.bak` first and `save_read` falls back to it with `recovered = true`; migration is an explicit `fn(u32, [u8]) -> Option<Vec<u8>>` called only when versions differ (`NoMigration` otherwise); `save_write_checked` never overwrites an original that does not decode with the game own context; `save_location` keeps accents and spaces verbatim; `sang/core/io/settings.blood` adds the versioned validated settings file (`SETTINGS_HEADER`, `Settings`, `SettingWarning`, `settings_load` never fails, `settings_save` atomic with a `.bak` copy before overwriting an unreadable file), and `sang.core.texts` (`sang/core/texts/texts.blood`, `caps: []`) adds localization text tables (`texts_parse`, `texts_lookup`, `texts_or` with english fallback, `texts_plural`, `texts_format`, `texts_display_len`), used by `waves_cli` (`--lang en|fr`, `--help`: human texts on stderr, machine lines untranslated).

## Shipping a standalone game archive

`scripts/package-game <game>` packages a game described in
`scripts/games/<game>.json` (entry, binary, archive root, save app,
smoke protocol and arguments, assets, native libraries, licenses) into a
reproducible archive: Linux `tar.gz`, Windows `zip`. The archive carries
the program, `engine-version.txt` (stamped `sang@<commit>`, read first by
`sang.proofs.crash_engine_version`), `HELP.txt`, every license and a
`manifest.json` with per-file size and SHA-256. Controls fail the command
on any local build path in files or binaries, on a native library outside
the explicit system whitelist, on a missing license, on an unsafe archive
member, and on any manifest mismatch after extraction
(`scripts/package-game verify <archive>`). The smoke test runs the
extracted game outside the repository with a minimal environment
(launch, play, save, resume, crash report). See `docs/packaging.md`.
Limits: bit-identical archives require the same zlib; the Windows DLL
whitelist needs `objdump`, otherwise the smoke launch is the proof.

## Hot reload (dev only)

```blood
// opt-in per resource; a shipped game never calls reload_poll:
let set = sang.core.resources.reload_set_new()
let slot = sang.core.resources.reload_watch(mut set, reg, model_id)
// per frame, instead of resource_poll:
let sent = sang.core.resources.reload_poll(mut set, mut reg, req, res, budget)
// draw sang.core.resources.reload_current(set, slot); show sang.core.resources.reload_message(set, slot) if not ""
```

- `sang/core/resources/reload.blood`: fingerprint = BLAKE3 of the entire content (std.hash.Blake3, 64 KiB chunks), every file checked about once per cadence (default 500 ms, at most one file per call, round-robin; `reload_set_cadence` tunes, 0 = every call); `reload_poll` needs std.sys.Clock; the reload uses the same channel, single worker and send budget as `resource_poll`; the old version stays active until the new one is Active, then old GPU model/textures are freed and the watch swaps; invalid file = old kept + message (`reload_message`); measured: 50 x 1 MiB full hash pass ~20 ms, one bounded scan+poll ~0.4 ms, real-forked-worker swap worst frame ~0.94 ms; tested with the real worker and 50 reloads, every superseded GPU object freed.

## Game proofs (fingerprints, replays, traversal bot)

```blood
// per-step fingerprints: hash your state after each tick, chain it
let chain = sang.proofs.proof_chain_new(seed)
let fps: Vec<u64> = []
// after each fixed tick:
fps.push(sang.proofs.proof_chain_step(mut chain, my_state_hash(state)))
// compare two runs:
let divergence = sang.proofs.proof_first_divergence(run_a.view_of(), run_b.view_of())

// replay log: one u32 input word per tick
let log = sang.proofs.replay_new(seed)
sang.proofs.replay_push(mut log, word)          // during the run
sang.proofs.replay_write(path, log)?            // checksummed file
let back = sang.proofs.replay_read(path)?

// crash delivered with its replay: capture, then minimize (caller re-runs)
let captured = sang.proofs.replay_prefix(log, failing_tick + 1u64)
// idle = the game's no-input word: phase 1 idles chunks, phase 2 removes them
let s = sang.proofs.minimize_begin(move captured, idle)
while !sang.proofs.minimize_done(s) {
    let cand = sang.proofs.minimize_candidate(s) ?? sang.proofs.replay_new(0u64)
    sang.proofs.minimize_feedback(mut s, still_fails(cand))   // your re-run
}
let shortest = sang.proofs.minimize_result(move s)

// prefix exploration: archive of cells, replay budget; typed outcome
let res = sang.proofs.explore_run(cfg, initial, map, step, hash, cell, goal, progress)
// .Reached { log, runs, cells } or .NotReachedInBudget { frontier, runs, cells }
// (never "impossible": a state not found is not found within the budget)

// traversal bot over the navgrid
let bot = sang.proofs.walk_bot_new(radius)
let reached = sang.proofs.walk_bot_plan(mut bot, grid, from_x, from_z, to_x, to_z)
let decision = sang.proofs.walk_bot_step(mut bot, x, z, speed)   // { input, done, stuck }
let moved = sang.proofs.walk_apply_input(world, x, z, decision.input, speed, radius)
```

### Crash reports

Keep the bounded readable journal separate from the complete input stream.
Record the seed, build and every origin step/fingerprint while the game runs;
never compute the expected fingerprint by re-running the same inputs when
writing the report. crash_report_write (format 3) stores report.txt,
report.bin and inputs.bin in each slot. crash_reproduce answers
SameErrorAtSameStep { step, fingerprint }, DivergedAt { step }, or
IncompleteReplay. A partial final record is tolerated at the last complete
step; an over-bound or invalid stream is refused. In waves_cli, C prints the
replayed step and fingerprint, or the first divergent input step.

## Game components (sang.game)

Package `sang.game` (`sang/game/`, namespace `sang.game`, `caps: []`, only dep
`sang.core.base`) holds small, pure, deterministic gameplay components; the
full API is in `docs/api/game.md`:

- `IdBook`: persistent `u64` ids starting at 1, never reissued — `id_retire`
  tombstones, the book travels with the game state (save/restore) and restarts
  keep it.
- `EventQueue`: FIFO, fixed capacity; `event_push` returns false and bumps the
  public `dropped` counter on overflow (signaled, never silent).
- `ZoneTrigger`: strict-radius zone, `entered`/`exited`/`fired` edges, `once`
  latching, arming `delay` in ticks, segment examination (a zone crossed
  within one tick reports `entered`+`exited`; a declared teleport never
  counts as a crossing).
- `ObjectiveBook` + `GameRule`: insertion-ordered objectives
  (Pending/Done/Failed), queried with `objective_status`, rules applied
  atomically from drained event kinds.
- Prefabs: `PrefabSet` of `Prefab` models and `PrefabVariant` overrides,
  resolved by name with typed `PrefabError` refusals; data, no generated code.

Each component has a `*_hash` fingerprint folding every field that influences
the future one at a time (lengths included, no XOR of fields); games fold
them into their `ProofHasher` the same way and hand the hash fn to
`sang.proofs.replay_run`. Clone a state
to snapshot it, restore the clone to resume — the copy/restore base later
multiplayer work (issue #53) can build on; nothing network-related here.
Current users: the Courier proof in `examples/proofs/` (converted,
bit-identical fingerprints) and the `waves` command game in
`examples/waves/`.

## Benchmarks and statistics

- `sang.tools.bench_stats` gives p50/p95/p99, max, count, and a within-run block
  bootstrap interval (indicative only). Its verdict (`bench_compare`) compares one
  statistic per execution with an exact permutation test: faster, slower or
  inconclusive, at least 5 runs per side. See `docs/api/bench-stats.md`.
- `env -u LD_LIBRARY_PATH ./out/street --bench out/street-bench.json` writes the 90 s
  camera-path report (cold, then hot). Night only, constant rain: no day phase.
  Do not claim a FPS from the report; read `presented_frames` and the p95 frame time.
