# SANG API Reference

Package `sang`, namespace `sang`, library with no entry point. All items
below are `pub` in `sang/*.blood`. Internal helpers (`priv`) are not
documented here. The V1 rework extracts packages into subfolders with their
own namespaces and `package.blood`; extracted packages are listed in the
table (for example `sang.collision` in `sang/collision/`).

## Modules

| Module | File | Description |
|---|---|---|
| Collision (package `sang.collision`) | [simulation.md](simulation.md) | Unified static geometry world: 2D XZ collision and 3D solids on one `CollisionWorld` + `GroundField`; pure package, `caps: []` |
| Core time (package `sang.core.time`) | [simulation.md](simulation.md) | Fixed clock (`fixed_clock`, `fixed_reset`, `advance_fixed`) and 60 Hz constants; pure package, `caps: []` |
| Core saves (packages `sang.core.serialize` / `sang.core.io`) | [saves.md](saves.md) | Versioned save envelope codec (pure serialize) and atomic file I/O, backup fallback, save folders (io, `caps: [.Fs]`) |
| Core input (package `sang.core.input`) | [input.md](input.md) | Pure `InputEvent`, actions, keys, mouse state, gamepad state/dead zones and interaction helpers; host adapters stay in `sang` |
| Assets glTF (package `sang.assets.gltf`) | [assets.md](assets.md) | Pure glTF 2.0/GLB parser, clips, poses, CPU skinning, materials with math.Vec4 colours, image/texture resolution, glb_dress; no UI/GPU |
| Assets textures (package `sang.assets.textures`) | [assets.md](assets.md), [normal-maps.md](normal-maps.md) | PNG/JPEG decode and mipmaps, linear normal-map chains, Toksvig roughness, tangent frames; deps image + math |
| Core base (package `sang.core.base`) | [simulation.md](simulation.md) | Deterministic hash helpers shared by procedural generation and the triangle batcher; pure package, `caps: []` |
| Core platform API (package `sang.core.platform_api`) | [audio.md](audio.md) | Pure host contracts AudioHost and OggHost; `caps: []`, no FFI |
| Core render API (package `sang.core.render_api`) | [render-api.md](render-api.md) | Pure GPU contracts: GpuHost service, descriptors, GpuCommands, layout structs and GPU constants; `caps: []`, no FFI |
| Platform GPU (package `sang.platform.gpu`) | [render-api.md](render-api.md) | wgpu-native RHI `gpu_rhi.c`, extern `GpuHostC` and layer `GpuHostLive` implementing `GpuHost` |
| Platform window (package `sang.platform.window`) | [render-api.md](render-api.md) | Window pre-pass hook C files `gpu_window_*.c/.h` and `WINDOW_PREPASS_ABI` |
| Render package (package `sang.render`) | [render.md](render.md) | Pure renderer: GPU pipeline, HDR, water, shadows, post, textures, cameras, ModelTransform, WGSL shaders, synchronous model loader and triangle batcher; caps [], no FFI; host GPU tests stay in sang |
| Assets audio (package `sang.assets.audio`) | [audio.md](audio.md) | AudioClip, AUDIO_SAMPLE_RATE, WAV decoding, Ogg Vorbis wrapper over the OggHost contract |
| Audio core/procedural/spatial (packages `sang.audio.core`, `sang.audio.procedural`, `sang.audio.spatial`) | [audio.md](audio.md) | Pure mixer, offline engine, reverb, synthesis and WAV encoding, spatial occlusion |
| Audio host (package `sang.platform.audio`) | [audio.md](audio.md) | FFI C host ALSA/WASAPI/null, Ogg decoder, layers AudioHostLive and OggHostLive |
| Simulation | [simulation.md](simulation.md) | Fixed timestep, engine demo state, fixed clock, `sang.nav.grid` grid navigation (A*, flow fields) and `sang.env.procgen` terrain/surfaces |
| Movement controller (package `sang.move.controller`) | [move-controller.md](move-controller.md) | Deterministic capsule movement controller: move-and-slide, custom gravity, jump, slopes, stairs/platform step-up, surfaces, air control, state hashes, adapter boundary |
| Filming (package `sang.film`) | [film.md](film.md) | Capture plan, 5-digit frame numbering, film.json manifest, offline stereo audio written as 48 kHz WAV, game-agnostic FilmSession (begin/capture/finish) |
| Game proofs | [game-proofs.md](game-proofs.md) | Per-step fingerprints, replay logs and comparison, crash replays with minimization, traversal bot |
| Visual physics | [physics.md](physics.md) | 3D volumes, `sang.anim.ik` body/weapon IK and contacts, `sang.physics.visual` visual debris |
| Deterministic parallel tasks (package `sang.core.tasks`) | [tasks.md](tasks.md) | Explicit chunk tickets, `parallel_chunks` / `par_map` / `par_reduce`, caller buffers and ordered bit-identical reductions over `std.tasks` |
| 3D rigid-body physics (package `sang_physics`) | [physics3d.md](physics3d.md) | Deterministic 3D rigid-body engine: bodies, shapes, broadphase, solver, sleeping, contact events |
| Physics queries (package `sang_physics.queries`) | [physics-queries.md](physics-queries.md) | Raycast, shape cast, overlap, closest point and shape distance over a `sang_physics.World`, with layer/mask/sensor filters |
| Dense grid counting sort (package `sang_physics`) | [grid-sort.md](grid-sort.md) | Stable counting sort in a dense XZ grid: per-cell counts, prefix offsets, stable index placement, cell iteration, radius queries, nearest point; zero-allocation rebuilds |
| Corpses | [corpse.md](corpse.md) | `sang.physics.visual` visual death slide: root slide, wall alignment, ground height and tilt |
| Camera | [camera.md](camera.md) | Perspective, isometric orthographic, dynamic orbit |
| Input & Debug | [input.md](input.md) | Native mouse and keyboard, gamepad, named actions, picking, interaction, metrics |
| Assets & Animation | [assets.md](assets.md) | glTF 2.0 loader, clips, skinning, triangle submission, instance transforms |
| Glb Dress | [glb-dress.md](glb-dress.md) | Bone-name dressing of rigged characters: skinned pieces, rigid attachments, node hiding, material tuning |
| GPU Forward | [gpu-forward.md](gpu-forward.md) | 3D pass, depth buffer, clipping, mesh submission |
| GPU Skinning | [gpu-skinning.md](gpu-skinning.md) | GPU skinning, instancing, bone mask posing |
| GPU HDR | [gpu-hdr.md](gpu-hdr.md) | HDR deferred pipeline, G-buffer, PBR, tonemapping |
| GPU Shadows | [gpu-shadows.md](gpu-shadows.md) | Shadow maps, PCF, PCSS, contact shadows, GPU timing |
| GPU Effects | [gpu-effects.md](gpu-effects.md) | Bloom, environment, post-processing, transparent FX, textures |
| Water | [water.md](water.md) | Opt-in screen-space water zones: depth color, refraction, continuous shore foam, two-scale waves, directional swell, current streaks, env/neon/sun reflections and 1440p GPU benchmark |
| Normal Maps | [normal-maps.md](normal-maps.md) | Tangent frames, linear normal-map textures (renormalized mips, Toksvig alpha), TBN transform |
| Audio | [audio.md](audio.md) | Procedural audio, mixer, spatial audio, adaptive buffer, WAV/Ogg decoding |
| Profiling | [cpu-scope.md](cpu-scope.md) | `sang.tools.profiler_cpu` CPU scopes and DebugState metrics over `CpuScope`, `sang.tools.profiler_gpu` percentile statistics |
| Environment particles | [viewer.md](viewer.md) | `sang.env.particles` aura emitters: budgets, paths, bone orbits, shards, fans, ground ring/line |
| Resources | [../resources.md](../resources.md) | Asynchronous loading: kept worker, chunked send budget, sync mode |
| Scene packages (packages `sang.scene`, `sang.scene.ops`, `sang.scene.check`, `sang.scene.runtime`, `sang.scene.cine`, `sang.scene.cine.check`, `sang.scene.render`) | [scene.md](scene.md) | Scene text format, parser/writer, reversible edits, check rules and repairs, pure runtime plans, cinematic model/player/controls, shared scene render path and model loaders |
| Cinematics | [cinematics.md](cinematics.md) | Format 2 dated tracks and keys, cinematic controls, pure deterministic evaluation and player, cinematic GPU render submission |
| Editor (package `sang_editor`) | [editor.md](editor.md) | Visual scene editor v0: anthracite/red workspace bar (Scene active; future workspaces disabled), resizable side panels, tool rail + object list, central 3D viewport with anchor selection circle and projected XYZ gizmo, free edit camera (orbit/pan/wheel zoom/anchor frame) separate from the scene camera, modal G/R/S tools, inspector with draggable numeric fields and inline color picker, ambient and light controls, thumbnail model palette, persistent scene notes, click-drag/wheel manipulation, clickable findings, undo/redo, reload, export, headless captures and deterministic mouse/studio demos |
| Editor messages | [editor-messages.md](editor-messages.md) | Message box: local configurable command on a candidate copy, before/after diff, explicit Send, Accept and Cancel |
| MCP server (package `sang_mcp`) | [mcp.md](mcp.md) | Separate stdio JSON-RPC server: modern 2026-07-28 discovery and legacy 2025-11-25 initialize, rooted scene read/check, stateless top-level SceneOp proposals and explicit confirmed atomic apply; no AI panel, ACP or nested track/key editing |
| Saves | [saves.md](saves.md) | Versioned atomic save files, backup copy, corruption detection, explicit migration, Linux and Windows save folders |
| Hot reload | [reload.md](reload.md) | Development-time reloading of models and textures on the resource registry |
| Viewer & Tools | [viewer.md](viewer.md) | Demo viewer, HDR loop, game loop example, render scale |
| Complete Reference | [reference.md](reference.md) | Every public item, auto-generated from source |
| Section Mapping | [MAPPING.md](MAPPING.md) | Original French sections -> new locations |

## Conventions

- **Units**: distances in world units (meters by convention), angles in
  radians, times in seconds or nanoseconds as indicated, colors in linear
  space unless marked sRGB.
- **Errors**: functions that can fail declare `fails { ErrorType }` and
  return `Result<T, ErrorType>`. Error variants are listed per function.
- **Call order**: where order matters (e.g. `gpu_begin_frame()` before
  submissions, `gpu_detach()` before host close), it is stated explicitly.
