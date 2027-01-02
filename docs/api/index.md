# SANG API Reference

SANG is a Blood workspace of 74 members, not a single library package:
there is no root package named `sang`. The 40 library packages live under
`sang/` with a matching namespace (for example `sang.collision` in
`sang/collision/`). The standalone physics packages are `sang_physics` and
`sang_physics.queries`; the programs are `viewer` (package `sang_viewer`),
`cli` (`sang_cli`), `editor` (`sang_editor`) and `mcp` (`sang_mcp`); 18
examples and 10 vendor packages complete the workspace. Every item
documented here is `pub`; internal helpers (`priv`) are not documented.
`docs/PACKAGES.md` is the source of truth for folders, namespaces,
dependencies, capabilities and test counts.

## API pages

| Package(s) | Page | What it covers |
|---|---|---|
| `sang.assets.gltf`, `sang.render` (glTF upload and submission) | [assets.md](assets.md) | glTF 2.0/GLB parser, clips, poses, CPU skinning, material colours, image/texture resolution, `glb_dress`, material texture upload, triangle submission and instance transforms |
| `sang.audio.procedural`, `sang.audio.core`, `sang.audio.spatial`, `sang.assets.audio`, `sang.platform.audio`, `sang.core.platform_api` | [audio.md](audio.md) | Procedural synthesis, mixer/offline engine/real-time side/reverb, spatial occlusion and bus filtering, WAV and Ogg Vorbis decoding, ALSA/WASAPI/null host, AudioHost/OggHost contracts |
| `sang.render` | [camera.md](camera.md) | Perspective camera, isometric orthographic camera and dynamic orbit camera |
| `sang.scene`, `sang.scene.cine`, `sang.scene.cine.check`, `sang.scene.render` | [cinematics.md](cinematics.md) | Format 2 dated tracks and keys, cinematic evaluation, player, controls and GPU render submission |
| `sang.physics.visual` | [corpse.md](corpse.md) | Visual death slide: root slide, wall alignment, ground height and tilt |
| `sang.tools.profiler_cpu`, `sang.tools.profiler_gpu`, `sang.core.platform_api` | [cpu-scope.md](cpu-scope.md) | CPU scopes and DebugState metrics over the CpuScope service, GPU timestamp percentile statistics |
| `sang.tools.bench_stats` | [bench-stats.md](bench-stats.md) | Benchmark summary (p50/p95/p99, max, count), within-run block bootstrap (indicative), between-run exact permutation verdict; street camera-path benchmark report |
| `sang_editor` (`editor/`) | [editor.md](editor.md) | Visual scene editor: studio shell, viewport, panels, tools, notes, lighting, thumbnails, undo/redo, reload/export, headless captures |
| `sang_editor` (`editor/`) | [editor-messages.md](editor-messages.md) | Message box: local configurable command on a candidate copy, diff, explicit Send, Accept and Cancel |
| `sang.proofs` | [game-proofs.md](game-proofs.md) | Per-step fingerprints, replay logs, crash replays with minimization, bounded local crash reports with replay re-run, prefix exploration, traversal bot |
| `sang.game` | [game.md](game.md) | Persistent ids never reissued, bounded ordered event queue with signaled overflow, zone triggers (enter/exit/once/tick delay), ordered objectives with data rules, entity prefabs with variants; component fingerprints fold into replay_run |
| `sang.assets.gltf` | [glb-dress.md](glb-dress.md) | Bone-name dressing of rigged characters: skinned pieces, rigid attachments, node hiding, material tuning |
| `sang.render` (bloom, surfaces, environment, post, FX), `sang.env.particles` | [gpu-effects.md](gpu-effects.md) | HDR bloom, environment lighting and reflections, world-space surface materials, post-processing, transparent FX and cutout, aura emitters and generic particle systems, per-material glow, normal antialiasing, flipbook sprites, BC3 delivery and R/G preparation |
| `sang.render` | [gpu-forward.md](gpu-forward.md) | Forward 3D pass, depth buffer, clipping and mesh submission |
| `sang.render` | [gpu-hdr.md](gpu-hdr.md) | HDR deferred pipeline, G-buffer, PBR lighting, tonemapping and the windowed HDR loop |
| `sang.render` | [gpu-shadows.md](gpu-shadows.md) | Directional shadow map, PCF, PCSS soft shadows and GPU timestamp queries |
| `sang.render` | [gpu-skinning.md](gpu-skinning.md) | GPU skinning, instancing and bone-mask posing |
| `sang_physics` | [grid-sort.md](grid-sort.md) | Stable counting sort in a dense XZ grid: counts, prefix offsets, stable placement, cell iteration, radius queries and nearest point with zero-allocation rebuilds |
| `sang.core.input`, `sang.platform.input`, `sang.render` (mesh, host) | [input.md](input.md) | Pure InputEvent, actions, keys, mouse and gamepad state, interaction helpers, host keyboard/gamepad/mouse adapters, screen-to-XZ picking, reference mesh and debug metrics |
| `sang_mcp` (`mcp/`) | [mcp.md](mcp.md) | Separate stdio JSON-RPC server: modern 2026-07-28 discovery, legacy 2025-11-25 initialize, rooted scene read/check, stateless proposals and explicit confirmed atomic apply |
| `sang.move.bodies` | [move-bodies.md](move-bodies.md) | Riding kinematic platforms and elevators, crate pushes with bounded impulses, and blocking by heavy or static bodies: the bridge between `sang.move.controller` and `sang_physics` |
| `sang.move.controller` | [move-controller.md](move-controller.md) | Deterministic capsule controller: move-and-slide, gravity, jump, slopes, step-up, surfaces, air control, state hashes, adapter boundary and carry with blocked and crushed reports |
| `sang.film` | [film.md](film.md) | Generic filming and demo capture: capture plan, 5-digit frame numbering, `film.json` manifest, offline 48 kHz stereo `audio.wav`, game-agnostic FilmSession |
| `sang.assets.textures`, `sang.render` (normal-aware shading) | [normal-maps.md](normal-maps.md) | Tangent frames, linear normal-map chains, Toksvig roughness, TBN transform, normal-aware surface lighting and glTF PBR maps (metallicRoughness, occlusion, emissive) |
| `sang_physics` | [physics3d.md](physics3d.md) | Deterministic 3D rigid-body engine: bodies, shapes, broadphase, solver, sleeping and contact events |
| `sang.collision`, `sang.anim.ik`, `sang.physics.visual` | [physics.md](physics.md) | Unified static geometry world, 3D queries, limb IK, phase-driven support-foot lock (foot_lock_*) and body/weapon contact, visual debris and corpses |
| `sang.anim.graph` | [anim-graph.md](anim-graph.md) | Runtime animation graph: clip nodes, timed transitions with fade weight, walk-phase foot synchronization during a fade, pose evaluation through sang.assets.gltf and per-field state fingerprint |
| `sang_physics.queries` | [physics-queries.md](physics-queries.md) | Raycast, shape cast, overlap, closest point and shape distance over a `sang_physics.World` with layer/mask/sensor filters |
| all packages | [reference.md](reference.md) | Complete public item list generated from source (one line per public function, type and constant) |
| `sang.core.resources`, `sang.render` (synchronous loader) | [../resources.md](../resources.md) | Asynchronous model/texture loading with one kept worker, chunked send budget, states, errors, statistics and synchronous mode |
| `sang.core.resources` | [reload.md](reload.md) | Development-time hot reload of watched models and textures on the resource registry |
| `sang.core.resources` (residency) | [residency.md](residency.md) | Pure deterministic residency core: zone priorities, RAM/VRAM budgets, preload of the next zone, pinned items, definitive and temporary typed refusals with wait_ticks, hysteresis with a settled-player rule, GreedyDual-Size eviction |
| `sang.core.resources` (fingerprint) | [fingerprint.md](fingerprint.md) | Shared BLAKE3 content fingerprints of files (full digest, u64 hot-reload form, 64-char hex), streamed in 64 KiB chunks; used by hot reload and the sang assets manifest/import cache |
| `sang.core.render_api`, `sang.platform.gpu`, `sang.platform.window` | [render-api.md](render-api.md) | Pure GPU contracts (GpuHost, descriptors, commands, layout structs, constants), wgpu-native RHI host and window pre-pass hook |
| `sang.render` | [render.md](render.md) | Renderer modules, WGSL shaders, synchronous model loader, triangle batcher, public test/adapter helpers and test ownership |
| `sang.core.serialize`, `sang.core.io` | [saves.md](saves.md) | Game-tagged versioned save envelope codec, atomic file I/O, backup copy, corruption detection, chained pure migrations, guarded writes and save folders |
| `sang.core.texts` | [texts.md](texts.md) | Localization text tables: key=value data blobs, lookup with a fallback table, simple one/other plurals, numbered parameters and displayed length in characters |
| `sang.core.io` (settings) | [settings.md](settings.md) | Versioned validated settings file: per-field defaults with precise warnings, atomic writes, backup copy before overwriting an unreadable file |
| `sang.scene`, `sang.scene.ops`, `sang.scene.check`, `sang.scene.runtime`, `sang.scene.render`, `sang.scene.preview` | [scene.md](scene.md) | Scene text format, parser/writer, reversible edits and history, check rules and repairs, pure runtime plans, shared scene render path and model loaders, base/candidate render preview and image comparison |
| `sang.core.time`, `sang.core.base`, `sang.nav.grid`, `sang.env.procgen`, `sang.env.procgen_geometry`, `minimal` | [simulation.md](simulation.md) | Fixed timestep witness state, fixed clock and 60 Hz constants, deterministic hash helpers, grid navigation (A*, flow fields), procedural terrain/surfaces, the district world and its missions (`sang.env.procgen_geometry`: its batched geometry and render cost) |
| `sang.core.tasks` | [tasks.md](tasks.md) | Explicit chunk tickets, `parallel_chunks` / `par_map` / `par_reduce`, caller buffers and bit-identical ordered reductions over `std.tasks` |
| `sang.render` | [taa-math.md](taa-math.md) | Pure temporal anti-aliasing math: Halton (2,3) sub-pixel jitter, reprojection and motion vectors, YCoCg neighborhood clipping, history base weight and linear blend |
| `sang.render` | [gpu-taa.md](gpu-taa.md) | Temporal anti-aliasing option: off by default, lazy RG16F motion target and RGBA16F histories, released when disabled and recreated on resize |
| `sang_viewer` (`viewer/`) | [viewer.md](viewer.md) | Demo viewer, HDR loop, game loop example, frosted scene UI, render scale and tools |
| `sang.render` (water) | [water.md](water.md) | Opt-in screen-space water zones: depth color, refraction, shore foam, waves, swell, current, reflections and benchmark |
| — | [MAPPING.md](MAPPING.md) | Historical map of the original French API sections to current pages |

## Programs

| Program | Package | Folder | Role |
|---|---|---|---|
| `sang view` toolchain | `sang_cli` | `cli/` | Scene listing, check/fix, reversible edits, notes, expand, export, headless scene render, cinematic check/render/record, `sang doctor` scaffold file checks, `sang new` project scaffold |
| `sang-editor` | `sang_editor` | `editor/` | Visual scene editor sharing the scene file and operations with the CLI |
| `sang-mcp` | `sang_mcp` | `mcp/` | Stdio JSON-RPC scene server for agents |
| `sang-viewer` | `sang_viewer` | `viewer/` | Demo viewer, HDR loop and GPU proof boards |

## Examples

The 19 example packages in `examples/` double as headless proof boards and
benchmarks; `examples/README.md` lists commands and expected reports.

| Example package | Folder | Focus |
|---|---|---|
| `minimal` | `examples/minimal/` | Deterministic fixed-timestep simulation, fixed clock, isometric projection and the base-engine replay adapter |
| `crowd` | `examples/crowd/` | Staged battle scene on the full GPU path and benchmark matrix |
| `street` | `examples/street/` | Night street scene, asynchronous loading, materials, lights, fog, rain, culling and cinematic `cine.scene` |
| `static_dense` | `examples/static_dense/` | Dense static-decor capture and benchmark: 2000 instances of nine existing models, prepared submission path |
| `scale` | `examples/scale/` | Instance and character scaling with frame timings |
| `normal_map` | `examples/normal_map/` | Armoured-door normal-map bake and capture board |
| `puddle_normal` | `examples/puddle_normal/` | Wet ground with normal map: coherent puddle mask over perturbed shading |
| `water` | `examples/water/` | Stylized and Realistic water presets and 1440p benchmark |
| `resload` | `examples/resload/` | Synchronous vs asynchronous resource loading with send budgets |
| `spatial` | `examples/spatial/` | Spatial audio occlusion, bus filters and reverb |
| `physics` | `examples/physics/` | Limb IK, body contact and weapon contact on a rigged character |
| `physics_queries` | `examples/physics_queries/` | `sang_physics.queries` parity against `sang.collision` |
| `weapon_proof` | `examples/weapon_proof/` | Weapon contact board and orthographic depth occlusion |
| `debris_proof` | `examples/debris_proof/` | Rigid box debris against walls and steps |
| `corpse_proof` | `examples/corpse_proof/` | Death slide, wall alignment, ground height and tilt |
| `proofs` | `examples/proofs/` | Bot crossing, deterministic replay fingerprints, crash replay minimization |
| `waves` | `examples/waves/` | Windowless wave-defense command game library on `sang.game` and `sang.proofs`: spec, named inputs, fingerprinted run; the buildable program entry is `waves_cli` |
| `waves_cli` | `examples/waves_cli/` | Thin buildable program: provides the host and calls the waves library main `waves_cli_main` |
| `game_catalog` | `examples/game_catalog/` | Single registry table of drivable games: both game.* facades look specs up here; the catalog test enforces the legend contract on every registered game |
| `move_probe` | `examples/move_probe/` | Capsule movement controller course and proof chain |
| `loco_proof` | `examples/loco_proof/` | Real-chain locomotion captures on cyborg-rig.glb: graph -> pose -> phase-driven foot lock + weighted arm IK -> palette -> software render, with per-frame witnesses |
| `tasks_probe` | `examples/tasks_probe/` | Deterministic parallel tasks scaling and parity |
| `grid_sort` | `examples/grid_sort/` | Dense grid counting sort proof and parity against a naive reference |

## Tests and vendors

`sang.host_tests` (`sang/host_tests/`) is a program package holding 242
host-side tests that need `GpuHostLive` or the real file system: GPU, glTF,
texture, engine, audio-cost and the 15 resource/reload tests. All other
library tests live in sibling `*_tests.blood` files; `docs/PACKAGES.md` and
`docs/ARCHITECTURE.md` give the per-package counts.

`sang.test_support.gpu_fault` (`sang/test_support/gpu_fault/`) is test-only GPU failure injection: the `GpuHost.Refuse` layer refuses the n-th call of one kind (`FAULT_ARRAY`, `FAULT_SEND`, `FAULT_TEXTURE`, `FAULT_BUFFER`, `FAULT_SHADER`, `FAULT_DXC`) and forwards the rest. It is used by `sang.host_tests` and by the Street example tests; no production package names it. See `render-api.md`.

The 10 vendor packages are `abi` (`vendor/abi/`), `image`,
`math`, `ui`, `ui.authority`, `ui.doc`, `ui.handoff`, `ui.render_plan`,
`ui.tokens` and `verify` (`vendor/verify/`). They are workspace members
used by SANG and by games; their sources live under `vendor/`.

## Guides

- [README](../../README.md) — project overview, installation as a dependency, quick tour.
- [GETTING_STARTED.md](../GETTING_STARTED.md) — from an empty directory to an animated model.
- [PACKAGES.md](../PACKAGES.md) — package map: folders, namespaces, dependencies, caps and tests.
- [ARCHITECTURE.md](../ARCHITECTURE.md) — engine architecture, layers, budgets and verification gates.
- [CLI.md](../CLI.md) — `sang` command reference and JSON envelope.
- [SCENES.md](../SCENES.md) — scene format, operations, checks and cinematic authoring.
- [SPATIAL-AUDIO.md](../SPATIAL-AUDIO.md) — spatial audio design and measurements.
- [BENCHMARKS.md](../BENCHMARKS.md) — crowd benchmark method, results and limits.
- [CONTRIBUTING.md](../CONTRIBUTING.md) — build, test, lint and documentation rules.
- [SECURITY.md](../../SECURITY.md) — security policy and private reporting.

## Conventions

- **Units**: distances in world units (meters by convention), angles in
  radians, times in seconds or nanoseconds as indicated, colours in linear
  space unless marked sRGB.
- **Errors**: functions that can fail declare `fails { ErrorType }` and
  return `Result<T, ErrorType>`. Error variants are listed per function.
- **Call order**: where order matters (for example `gpu_begin_frame()` before
  submissions, `gpu_detach()` before host close), it is stated explicitly.
- **Namespaces**: calls across packages use the qualified namespace
  (`sang.collision.solids_world_new`, `sang.render.gpu_begin_frame`); no
  package is named `sang`.
