# SANG Package Map

SANG is a Blood workspace. Each package is a workspace member with its own
folder, `package.blood`, namespace, and sibling `*_tests.blood` files. This
page tracks the V1 package rework: packages leave the `sang` library one
family at a time, with no behavior change.

## Packages

| Package | Folder | Namespace | Layer | Dependencies | caps / FFI | State |
| --- | --- | --- | --- | --- | --- | --- |
| `sang` | `sang/` | `sang` | library (transitional monolith) | image, math, minimal, sang.assets.audio, sang.assets.gltf, sang.assets.textures, sang.collision, sang.core.base, sang.core.input, sang.core.render_api, sang.core.time, sang.nav.grid, sang.platform.audio, sang.platform.gpu, sang.platform.window, sang.render, sang.scene.render, sang.tools.profiler_cpu, ui | `.Fs`, `.Process`; FFI gamepad C (`gamepad_*.c`), `sang_gamepad_*` symbols; platform_bridge wrapper references `GPU_HOOK_ABI` | holds remaining glb/mesh/input hosts, platform bridge, replay/walk_bot and GPU host tests until V1.I (266 tests) |
| `sang.collision` | `sang/collision/` | `sang.collision` | collision primitive | math | `caps: []`; no FFI | extracted in V1.1 (45 tests) |
| `sang.assets.gltf` | `sang/assets/gltf/` | `sang.assets.gltf` | assets | math, sang.assets.textures | `caps: []`; no FFI | extracted in V1.3 (33 tests in package; GPU glb tests stay in sang) |
| `sang.assets.textures` | `sang/assets/textures/` | `sang.assets.textures` | assets | image, math | `caps: []`; no FFI | extracted in V1.3 (8 tangent tests in package; image/normal tests stay in sang for GpuHost) |
| `sang.assets.audio` | `sang/assets/audio/` | `sang.assets.audio` | assets | sang.core.platform_api | `caps: []`; no FFI | extracted in V1.3; Ogg FFI moved to `sang.platform.audio` in V1.4 (11 WAV tests in package) |
| `sang.core.platform_api` | `sang/core/platform_api/` | `sang.core.platform_api` | core contracts | none | `caps: []`; no FFI | V1.4 AudioHost/OggHost and V1.8 CpuScope contracts (0 tests) |
| `sang.core.render_api` | `sang/core/render_api/` | `sang.core.render_api` | core contracts | sang.core.platform_api, math | `caps: []`; no FFI | extracted in V1.5 (GpuHost contract, descriptors, GpuCommands, layout structs and constants; 0 tests) |
| `sang.core.time` | `sang/core/time/` | `sang.core.time` | core | none | `caps: []`; no FFI | extracted in V1.2 (6 tests) |
| `sang.core.serialize` | `sang/core/serialize/` | `sang.core.serialize` | core | none | `caps: []`; no FFI | extracted in V1.2 (3 codec tests) |
| `sang.core.io` | `sang/core/io/` | `sang.core.io` | core I/O | sang.core.serialize | `caps: [.Fs]`; no FFI | extracted in V1.2 (7 file tests) |
| `sang.core.input` | `sang/core/input/` | `sang.core.input` | core | none (test dep math) | `caps: []`; no FFI | extracted in V1.2 (25 tests) |
| `sang.core.tasks` | `sang/core/tasks/` | `sang.core.tasks` | core | none | `caps: []`; no FFI | existing (3 tests) |
| `sang.audio.core` | `sang/audio/core/` | `sang.audio.core` | audio | sang.assets.audio, sang.core.platform_api | `caps: []`; no FFI | extracted in V1.4 (11 tests: 8 reverb + 3 real-time core) |
| `sang.audio.procedural` | `sang/audio/procedural/` | `sang.audio.procedural` | audio | sang.assets.audio, sang.audio.core | `caps: []`; no FFI | extracted in V1.4 (9 tests) |
| `sang.audio.spatial` | `sang/audio/spatial/` | `sang.audio.spatial` | audio | sang.audio.core, sang.collision (test deps sang.audio.procedural, sang.assets.audio) | `caps: []`; no FFI | extracted in V1.4 (10 tests) |
| `sang.platform.audio` | `sang/platform/audio/` | `sang.platform.audio` | platform | sang.core.platform_api, sang.audio.core (test deps sang.assets.audio, sang.tools.profiler_cpu) | `caps: []`; test_caps `.Fs`; FFI `sang_audio_*`/`sang_ogg_*`/`sang_cpu_scope_*` (`audio_host.c`, `audio_alsa.c`, `audio_device_wasapi.c`, `audio_device_none.c`, `audio_device.h`, `ogg_vorbis.c`, `cpu_scope.c/.h`, vendored libogg/libvorbis); layers AudioHostLive, OggHostLive, CpuScopeLive | V1.4 (7 audio tests) + V1.8 CpuScope layer and 3 cpu_scope tests (10 tests total) |
| `sang.platform.gpu` | `sang/platform/gpu/` | `sang.platform.gpu` | platform | sang.core.platform_api, sang.core.render_api, math | `caps: []`; FFI `sang_gpu_*` (`gpu_rhi.c`), extern `GpuHostC` + layer `GpuHostLive` | extracted in V1.5 (0 tests in package; gpu_tests and gpu_graph_tests stay in sang) |
| `sang.platform.window` | `sang/platform/window/` | `sang.platform.window` | platform | ui (allow_ffi) | `caps: []`; FFI `sang_window_*` (`gpu_window_linux.c` / `gpu_window_win.c`, `gpu_window.h`), `WINDOW_PREPASS_ABI` | extracted in V1.5 (0 tests in package) |
| `sang.render` | `sang/render/` | `sang.render` | render | sang.core.base, sang.core.render_api, sang.assets.gltf, sang.assets.textures, math, ui | `caps: []`; no FFI; no dependency on `sang.platform.gpu` | extracted in V1.6; V1.7 adds the synchronous resource loader (`resource_load_one`/`resource_load_sync`, `ResourceRequest`/`ResourceResult`/`PendingTexture`/`SyncLoad`, `RES_*`), `res_assign_slots` and the CPU triangle batcher (`ProcBatch`, `proc_batch_*`); 31 pure tests (host GPU tests stay in sang) |
| `sang.core.base` | `sang/core/base/` | `sang.core.base` | core | none | `caps: []`; no FFI | created in V1.7 for deterministic hash helpers (`proc_hash_u64`, `proc_hash_u32`, `proc_hash4`, `proc_unit`, `proc_span`; 0 tests here, covered by procgen tests in sang) |
| `sang.core.resources` | `sang/core/resources/` | `sang.core.resources` | core | sang.core.render_api, sang.render, math | `caps: []`; no FFI | extracted in V1.9 (resources.blood + reload.blood; 0 tests in package, 15 resource/reload tests in `sang.host_tests`). Documented gap: the current registry uploads GLB models through `GpuHost` and `sang.render` staged APIs, so the package still depends on render until a generic Core resource layer exists |
| `sang.host_tests` | `sang/host_tests/` | `sang.host_tests` | test host (program) | sang.core.resources, sang.render, sang.core.render_api, sang.platform.gpu, sang.platform.window, sang.scene.render, ui, math | `.Fs`, `.Process`, `.Stdio`, `.Clock`, `.Scheduler`, `.Env`; FFI via deps | created in V1.9 for the 15 resource/reload tests that provide `GpuHostLive` (the stub entry only anchors the hook and window link constants) |
| `sang.scene` | `sang/scene/` | `sang.scene` | scene format | math | `caps: []`; no FFI | extracted in V1.7 (9 tests: parser, canonical writer, comments, CRLF, errors, value helpers) |
| `sang.scene.ops` | `sang/scene/ops/` | `sang.scene.ops` | scene editing | sang.scene, math | `caps: []`; no FFI | extracted in V1.7 (8 tests: edits, undo/redo, refusals, row expansion) |
| `sang.scene.check` | `sang/scene/check/` | `sang.scene.check` | scene validation | sang.scene, sang.scene.ops, sang.scene.runtime, sang.assets.gltf, math | `caps: []`; no FFI, no render/UI dependency | extracted in V1.7 (18 tests; 21 broken scenes gate stays in verify-scenes) |
| `sang.scene.runtime` | `sang/scene/runtime/` | `sang.scene.runtime` | scene runtime plan | sang.scene, sang.scene.ops, math | `caps: []`; no FFI, no render/UI dependency | extracted in V1.7 (3 pure tests: plan resolution, reference errors, materials/rows) |
| `sang.scene.cine` | `sang/scene/cine/` | `sang.scene.cine` | cinematic model | sang.scene, sang.scene.runtime, math | `caps: []`; no FFI | extracted in V1.7 (format 2 tracks, pure evaluation and player; tests in sang.scene.cine.check) |
| `sang.scene.cine.check` | `sang/scene/cine/check/` | `sang.scene.cine.check` | cinematic validation | sang.scene, sang.scene.runtime, sang.scene.check, sang.scene.cine, sang.assets.gltf, math | `caps: []`; no FFI | extracted in V1.7 (6 tests in package: cine check rules, evaluation and player) |
| `sang.scene.render` | `sang/scene/render/` | `sang.scene.render` | scene rendering | sang.scene, sang.scene.runtime, sang.scene.cine, sang.render, sang.core.resources, sang.core.render_api, sang.assets.gltf, math, ui, sang.platform.gpu (allow_ffi), sang.platform.window (allow_ffi) | `caps: []`; C ABI export `sang_gpu_frame` and `GPU_HOOK_ABI`; no C sources | extracted in V1.7 (1 pure conversion test; shared scene + cinematic render path, sync model loaders, hook export); V1.9 adds `scene_models_request` and `scene_models_gpu_id` |
| `sang.move.controller` | `sang/move/controller/` | `sang.r#move.controller` | movement primitive | math, sang.collision | `caps: []`; no FFI | existing (11 tests), depends on sang.collision |
| `sang_physics` | `sang_physics/` | `sang_physics` | physics primitive | math | `caps: []`; no FFI | preserved unchanged (includes grid_sort) |
| `sang_physics.queries` | `sang_physics/queries/` | `sang_physics.queries` | physics queries | math, sang_physics | `caps: []`; no FFI | preserved unchanged |
| `sang.nav.grid` | `sang/nav/grid/` | `sang.nav.grid` | nav | sang.collision, math | `caps: []`; no FFI | extracted in V1.8 (7 tests: A*, flow fields, grid queries) |
| `sang.env.procgen` | `sang/env/procgen/` | `sang.env.procgen` | env | sang.core.base, sang.assets.gltf, math (test dep sang.render) | `caps: []`; no FFI | extracted in V1.8 (19 tests: 12 terrain + 7 surface batcher/grid) |
| `sang.env.particles` | `sang/env/particles/` | `sang.env.particles` | env | sang.render, sang.assets.gltf, math | `caps: []`; no FFI | extracted in V1.8 from aura_fx (8 tests) |
| `sang.anim.ik` | `sang/anim/ik/` | `sang.anim.ik` | animation | sang.collision, sang.assets.gltf, math | `caps: []`; no FFI | extracted in V1.8 (23 tests: body_contact 11, weapon_contact 7, rig_points 5) |
| `sang.physics.visual` | `sang/physics/visual/` | `sang.physics.visual` | visual physics | sang.collision, sang.anim.ik, sang.assets.gltf, math | `caps: []`; no FFI | extracted in V1.8 (16 tests: debris 9, corpse 7) |
| `sang.tools.profiler_cpu` | `sang/tools/profiler_cpu/` | `sang.tools.profiler_cpu` | tool library | sang.core.platform_api, sang.tools.profiler_gpu | `caps: []`; test_caps `.Fs`; no FFI | extracted in V1.8 (3 tests: debug FPS/process sampling; cpu_scope API over the CpuScope contract; cpu_scope tests live in platform.audio) |
| `sang.tools.profiler_gpu` | `sang/tools/profiler_gpu/` | `sang.tools.profiler_gpu` | tool library | none (test dep sang.render) | `caps: []`; no FFI | extracted in V1.8 from gpu_timing (pure percentile; 3 tests) |
| `sang_mcp` | `mcp/` | `sang_mcp` | tool (program) | sang.scene, sang.scene.ops, sang.scene.check, sang.scene.runtime, sang.scene.cine, sang.scene.cine.check | `.Fs`, `.Process`, `.Stdio`, `.Clock`, `.Env`; no monolith dependency | merged from editor-ergonomie; V1.7 drops sang |
| `sang_cli` | `cli/` | `sang_cli` | tool (program) | sang.assets.gltf, sang.assets.textures, sang.core.render_api, sang.render, sang.platform.gpu, sang.platform.window, sang.scene, sang.scene.ops, sang.scene.check, sang.scene.runtime, sang.scene.render, sang.scene.cine, sang.scene.cine.check, math, ui, ui.tokens | `.Fs`, `.Process`, `.Stdio`, `.Clock`, `.Scheduler`, `.Env`; FFI via deps; no sang dependency | migrated in V1.7; exports the GPU hook locally and anchors WINDOW_PREPASS_ABI |
| `sang_viewer` | `viewer/` | `sang_viewer` | tool (program) | sang, minimal, sang.tools.profiler_cpu, sang.tools.profiler_gpu, math, ui, ui.tokens | FFI via deps | existing; V1.8 profiler dependencies; V1.9 minimal witness dependency |
| `sang_editor` | `editor/` | `sang_editor` | tool (program) | sang, sang.scene, sang.scene.ops, sang.scene.check, sang.scene.runtime, sang.scene.render, math, ui, ui.tokens | `.Fs`, `.Process`, `.Stdio`, `.Clock`, `.Scheduler`, `.Env`; FFI via deps | existing; V1.7 scene packages + allow_ffi on scene.render |

Examples live under `examples/<name>/` as workspace members. Vendor
packages (`math`, `image`, `ui`, `ui.*`, `abi`, `verify`) stay under
`vendor/`.

## Layer rules

- Core packages depend on nothing except `std`, `math`, and other core
  packages (`sang.core.io` depends on `sang.core.serialize`); only
  `sang.core.io` declares the `.Fs` capability. `sang.core.platform_api`
  holds pure host contracts (`AudioHost`, `OggHost`). Host-event adapters,
  UI types, camera picking and FFI services stay in `sang` until later V1 lots.
- Audio packages (`sang.audio.core`, `sang.audio.procedural`,
  `sang.audio.spatial`) carry `caps: []` and no FFI; none depends on
  `sang.platform.audio`. The audio FFI block (device backends, Ogg decoder,
  ABI export wrappers and layers) lives in `sang.platform.audio`.
- `sang.core.render_api` carries the pure GPU contracts (`GpuHost`,
  descriptors, `GpuCommands`, layout structs and constants) with `caps: []`
  and no FFI; `sang.platform.gpu` owns `gpu_rhi.c` and the `GpuHostC` /
  `GpuHostLive` layer. `sang.platform.window` owns the `gpu_window_*.c/.h`
  pre-pass hook C files. The renderer modules remain in `sang` until V1.6;
  the transitional `sang` package links both platform packages, and the two
  platform packages do not depend on each other.
- `sang.render` is the pure render package: GPU pipeline, HDR, water, shadows,
  post, textures, cameras, `ModelTransform`, the synchronous resource loader
  and the CPU triangle batcher; `caps: []`, no FFI, no dependency on
  `sang.platform.gpu`. The C pre-pass hook export moved to
  `sang/scene/render/gpu_hook.blood` (`GPU_HOOK_ABI`, namespace
  `sang.scene.render`); the attach wrappers stay in `sang/platform_bridge.blood`
  with `WINDOW_PREPASS_ABI` and `GPU_HOOK_ABI` references. Host GPU tests stay
  in `sang`. Only `sang.platform.gpu` carries GPU C FFI.
- Navigation, environment, visual physics and profiling: `sang.nav.grid` (mesh
  navigation), `sang.env.procgen` (terrain and surface grid), `sang.env.particles`
  (aura emitters), `sang.anim.ik` (body/weapon IK and mesh contact points) and
  `sang.physics.visual` (debris and corpse slide) carry `caps: []` and no FFI;
  `sang.tools.profiler_cpu` holds the CPU scope API and the DebugState metrics
  over the `sang.core.platform_api.CpuScope` contract, while the C registry and
  CpuScopeLive layer remain in `sang.platform.audio`; `sang.tools.profiler_gpu`
  holds `gpu_timing_percentile`, with the GPU timestamp query still in
  `sang.render.gpu_timing`. In V1.9 the demo `EngineState`/`apply_input`/`tick`/
  `toggle_pause`/`same_state`/`Input` moved to the pure witness package
  `minimal` (`examples/minimal/`, deps `sang.core.time` + `sang.tools.profiler_cpu`,
  test_deps `sang.render` + `math` for the camera test, no UI/GPU/audio/render in package deps); `sang/host_tests/` hosts the 15 resource/reload tests
  that need `GpuHostLive`; `resources.blood`/`reload.blood` moved to
  `sang.core.resources` with the documented render dependency gap. No consumer
  exists yet for `sang.core.memory/log/config/events/plugin`, so those stay
  uncreated until their first real consumer (per the target rule).
- Scene packages: `sang.scene` (format), `sang.scene.ops` (reversible edits and
  history), `sang.scene.check` (rules and repairs), `sang.scene.runtime` (pure
  plan resolution), `sang.scene.cine` (tracks, evaluation and player),
  `sang.scene.cine.check` (cinematic controls) and `sang.scene.render` (shared
  scene/cinematic render path, engine conversions, sync model loading and hook).
  `sang.scene`, `.ops`, `.check`, `.runtime`, `.cine` and `.cine.check` depend
  on no GPU, UI or renderer; only `.render` depends on `sang.render`.
  `sang.scene.ops` owns `scene_expand_rows`; `sang.scene` owns `SceneOp` and
  `scene_value_parse`; `sang.scene.render` owns `scene_load_models_sync`,
  `scene_loaded_models_free`, `scene_submit_static` and (since V1.9)
  `scene_models_request`/`scene_models_gpu_id` over `sang.core.resources`.
- Collision and movement primitives depend on `math` and lower primitives
  (`sang.collision`); they carry no FFI, UI, GPU, or platform dependency.
- Physics (`sang_physics`) depends on `math` only; its extensions and queries
  are separate packages.
- The target dependency matrix is the project roadmap; the current layers
  and layout are described in `docs/ARCHITECTURE.md`.
- During V1 the `sang` package still depends on extracted packages until
  V1.I removes the monolith.

## Tests

Run tests with `--release` and target a package. `blood test --release sang`
selects all 628 tests under `sang/` (including extracted packages inside it);
target one package directly with its name, for example
`blood test --release sang.collision` (45 tests),
`blood test --release sang.assets.gltf` (33 tests),
`blood test --release sang.assets.textures` (8 tests),
`blood test --release sang.assets.audio` (11 tests),
`blood test --release sang.audio.core` (11 tests),
`blood test --release sang.audio.procedural` (9 tests),
`blood test --release sang.audio.spatial` (10 tests),
`blood test --release sang.platform.audio` (7 tests),
`blood test --release sang.core.time` (6 tests),
`blood test --release sang.core.serialize` (3 tests),
`blood test --release sang.core.io` (7 tests),
`blood test --release sang.core.input` (25 tests),
`blood test --release sang.core.tasks` (3 tests), or
`blood test --release sang.move.controller` (11 tests). The contract and
platform packages `sang.core.render_api`, `sang.platform.gpu` and
`sang.platform.window` carry no tests; the GPU host tests (`gpu_tests`,
`gpu_graph_tests` and the other `gpu_*_tests`) stay in `sang` and provide
`GpuHostLive`. The pure render tests live in `sang.render` (31 tests:
`blood test --release sang.render`). Scene tests live in `sang.scene` (9),
`sang.scene.ops` (8), `sang.scene.check` (18), `sang.scene.runtime` (3),
`sang.scene.cine.check` (6) and `sang.scene.render` (1). V1.8 packages:
`sang.nav.grid` 7, `sang.env.procgen` 19, `sang.env.particles` 8,
`sang.anim.ik` 23, `sang.physics.visual` 16, `sang.tools.profiler_cpu` 3,
`sang.tools.profiler_gpu` 3; `sang.platform.audio` 10 (includes 3 cpu_scope);
`sang.host_tests` 15 (resources 7 + reload 8) and `sang.core.resources` 0 in
package. The top-level `sang` package has 266 tests. The independent `minimal`
witness has 3 tests (fixed timestep simulation, fixed clock, and an isometric camera projection test using a test-only sang.render dependency) with no UI, GPU, audio or render dependency in its package deps.
