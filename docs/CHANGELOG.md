# Changelog

All notable changes to SANG are documented here. The project does
not guarantee backward compatibility before 1.0.

## Unreleased

### Changed
- V1.9 core resources and minimal witness: moved `resources.blood` and `reload.blood` into the core package `sang.core.resources` (`sang/core/resources/`, namespace `sang.core.resources`, caps [], deps `sang.core.render_api` + `sang.render` + `math`; `rl_fingerprint` is public). Documented gap: the current registry still uploads GLB models through `GpuHost`/`sang.render` staged APIs, so the package still depends on render until a generic GPU-free Core resource layer exists. The 15 `GpuHostLive`-dependent resource/reload tests (7 resources + 8 reload) moved to the program package `sang.host_tests` (`sang/host_tests/`, caps Fs/Process/Stdio/Clock/Scheduler/Env, stub entry anchoring `GPU_HOOK_ABI`/`WINDOW_PREPASS_ABI`) so tests stay green under `blood test --release sang` (628 tests under `sang/` unchanged). Moved the demo `EngineState`/`Input`/`apply_input`/`tick`/`toggle_pause`/`same_state` from `sang/engine.blood` to the pure witness package `minimal` (`examples/minimal/`, caps [], deps `sang.core.time` + `sang.tools.profiler_cpu`, no UI/GPU/audio/render; 3 tests: fixed timestep simulation, fixed clock and the original isometric camera test using test_deps `sang.render`/`math`; package deps stay pure). `sang/engine_tests.blood` remains in `sang` and verifies `minimal.EngineState`; `sang`, `viewer` and `replay` depend on `minimal`. `scene_models_request`/`scene_models_gpu_id` moved from the deleted `sang/scene_runtime_bridge.blood` into `sang.scene.render` over `sang.core.resources` (`sang.scene.render` adds the `sang.core.resources` dependency). No consumer exists yet for `sang.core.memory/log/config/events/plugin`, so those packages stay uncreated until their first real consumer. Workspace: 71 members (69 + 2). Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages, `docs/HANDOVER-v1-9.md`.
- V1.8 navigation, environment, visual physics and profiling packages: extracted `sang.nav.grid` (navgrid; 7 tests), `sang.env.procgen` (terrain + surface grid; 19 tests), `sang.env.particles` (aura_fx emitters; 8 tests), `sang.anim.ik` (body_contact, weapon_contact, rig_points; 23 tests), `sang.physics.visual` (debris + corpse; 16 tests), `sang.tools.profiler_cpu` (cpu_scope API + DebugState/debug metrics; 3 debug tests) and `sang.tools.profiler_gpu` (pure `gpu_timing_percentile` moved out of render; 3 tests). `sang.core.platform_api` gains the `CpuScope` service contract; `sang.platform.audio` exposes `CpuScopeC`/`CpuScopeLive` over the shared `cpu_scope.c/.h` (its 3 cpu_scope tests moved into platform.audio, now 10 tests). `gpu_timing.blood` keeps GPU timestamp queries in `sang.render`; percentile statistics moved to `sang.tools.profiler_gpu`. Consumers (`sang` demo engine/walk_bot, viewer, examples proofs/physics/weapon_proof/debris_proof/corpse_proof/scale/crowd/street/water) qualify the new namespaces and add the package dependencies; `sang.anim.ik.BodyRig.node_count` is public so `corpse` reads it across packages. `sang_physics` is untouched. Workspace: 68 members. The 628 tests under `sang/` are unchanged; reference renders and scene gates unchanged. Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages, `docs/HANDOVER-v1-8.md`.
- V1.7 scene and CLI packages: split the scene monolith under `sang/scene/` into `sang.scene` (format, parser/writer, value helpers, `SceneOp` and `scene_value_parse`/`scene_row_points`; 9 tests), `sang.scene.ops` (reversible edits, history, `scene_expand_rows`; 8 tests), `sang.scene.check` (rules, repairs, local pure AABB transform; 18 tests), `sang.scene.runtime` (pure plan resolution and paths, no renderer dependency; 3 tests), `sang.scene.cine` (format 2 tracks, pure evaluation and player), `sang.scene.cine.check` (controls; 6 tests) and `sang.scene.render` (plan conversions, shared scene/cinematic render path, synchronous model loaders, one moved conversion test). `sang_cli` no longer depends on the transitional `sang` monolith: it uses `sang.scene*`, `sang.assets.*`, `sang.core.*`, `sang.render`, platform packages and `ui`; `sang_mcp` drops `sang` too; `sang_editor` and `street` add the scene package dependencies. The GPU C ABI hook `@export("sang_gpu_frame")` moved from the monolith bridge to `sang/scene/render/gpu_hook.blood` (`GPU_HOOK_ABI`); `sang/platform_bridge.blood` keeps the attach wrappers and links `WINDOW_PREPASS_ABI` and `GPU_HOOK_ABI`. To keep lower layers clean, `sang.render` gained the synchronous resource loader (`resource_load_one`/`resource_load_sync`, `ResourceRequest`/`ResourceResult`/`PendingTexture`/`SyncLoad`, `RES_*`, `res_assign_slots`) and the CPU triangle batcher (`ProcBatch`, `proc_batch_*`); deterministic hash helpers moved to the new `sang.core.base`; `encode_png_rgb` moved to `sang.assets.textures`. The two ResourceRegistry-backed helpers `scene_models_request` and `scene_models_gpu_id` remain in the top-level `sang/scene_runtime_bridge.blood` bridge until V1.9 extracts resources. Workspace: 61 members. The 628 tests under `sang/` are unchanged; CLI tests, scene gates, frozen street frame and reference PNG captures are unchanged. Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages, `docs/HANDOVER-v1-7.md`.
- V1.6 render package: moved the remaining renderer out of the monolith into the pure package `sang.render` (`sang/render/`, `caps: []`, deps `sang.core.render_api` + `sang.assets.gltf` + `sang.assets.textures` + `math` + `ui`, no FFI, no dependency on `sang.platform.gpu`): all remaining `gpu*.blood`, `hdr_*.blood`, `gpu_wgsl_*.blood` , and `camera.blood`, `ortho_camera.blood`, `orbit_camera.blood` and `model_transform.blood` (cameras and `ModelTransform` join the render package). Pure tests moved with it (31: hdr_math 12, hdr_loop 9, camera 2, ortho_camera 5, model_transform 3); host GPU tests (138 + orbit_camera 8) stay in `sang` and provide `GpuHostLive`. The C pre-pass hook export and `gpu_attach/gpu_detach/gpu_attached` wrappers stay in the transitional top-level `sang (`sang/platform_bridge.blood`) so the `@export` contract and window hook link stay intact; all `sang.render.*` symbols are qualified in consumers, which add `Dep { name: "sang.render" }`. A few pure helpers used by the kept tests are public in `sang.render` (`gpu_id`, `gpu_id_slot`, `gpu_next_generation`, `gpu_model_material_none`, `gpu_skin_vertex_none`, `gpu_read_instances`, `gpu_read_palettes`, `gpu_scene`, `mat4_cols`, `GPU_ERR_BAD_ARG`). Workspace: 54 members. The 628 tests under `sang/` are unchanged; reference PNG captures unchanged. Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages, new `docs/api/render.md`.
- V1.5 GPU platform contracts: split the GPU host out of the monolith. New pure `sang.core.render_api` (`sang/core/render_api/`, `caps: []`, deps `sang.core.platform_api` + `math`, no FFI/wgpu): `GpuHost` service contract, descriptors, `GpuCommands`, uniform/settings/renderer state layout structs (`GpuRenderer` and pass state included) and GPU format/buffer constants, and the `GpuBounds` and `GpuPipelineDesc` helpers; new `sang.platform.gpu` (`sang/platform/gpu/`, `caps: []`, FFI `sang_gpu_*`: `gpu_rhi.c`, extern `GpuHostC` + layer `GpuHostLive`); new `sang.platform.window` (`sang/platform/window/`, `caps: []`, FFI `sang_window_*`: `gpu_window_*.c/.h`, `WINDOW_PREPASS_ABI`). The `sang` package keeps renderer modules until V1.6, removes GPU C sources from its FFI (gamepad only), adds deps `sang.core.render_api`/`sang.platform.gpu`/`sang.platform.window` and wraps the `@export("sang_gpu_frame")` hook in a `GpuHostLive` provide block; consumers provide `sang.platform.gpu.GpuHostLive`. Windows CI copies wgpu-native into `sang/platform/gpu/.ci-wgpu` too. Workspace: 53 members. The 628 tests under `sang/` are unchanged (gpu_tests/gpu_graph_tests adapted to the new paths and layer, green); offline audio hashes unchanged. Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages, new `docs/api/render-api.md`.
- V1.4 audio and platform contracts: moved the audio engine into pure packages `sang.audio.core` (`sang/audio/core/`: `audio.blood`, `audio_mix.blood`, `audio_rt.blood`, `audio_reverb.blood`, `caps: []`, deps `sang.assets.audio` + `sang.core.platform_api`, 11 tests: 8 reverb + 3 real-time pure), `sang.audio.procedural` (`sang/audio/procedural/`: `procedural.blood`, 9 tests) and `sang.audio.spatial` (`sang/audio/spatial/`: `audio_spatial.blood`, 10 tests); added pure `sang.core.platform_api` (`sang/core/platform_api/`: `AudioHost` and `OggHost` `pub service` contracts) and `sang.platform.audio` (`sang/platform/audio/`: FFI `sang_audio_*`/`sang_ogg_*` with `audio_host.c`, `audio_alsa.c`, `audio_device_wasapi.c`, `audio_device_none.c`, `audio_device.h`, `ogg_vorbis.c`, vendored libogg/libvorbis under `sang/platform/audio/vendor/`, temporary `cpu_scope.c/.h` for the audio-host instrumentation, layers `AudioHostLive`/`OggHostLive` and `@export` wrappers for `sang_audio_rt_*`). `sang.assets.audio` keeps the WAV/Ogg wrappers, loses its FFI and depends on the contract only (11 WAV tests); host integration and Ogg tests moved to `sang.platform.audio` (7 tests: 4 host + 3 Ogg); the load-sensitive reverb cost test stays in the `sang` package tests so the consolidation retry can select it by name. No `sang.audio.*` package depends on `sang.platform.audio`. Workspace: 49 members. The 628 tests under `sang/` are unchanged. Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages.
- V1.3 asset packages: moved the pure glTF/GLB parser into `sang.assets.gltf` (`sang/assets/gltf/`, `caps: []`, deps `math` + `sang.assets.textures`), replaced `GlbMaterial.base_color`/`emissive` `ui.Color` with `math.Vec4` (rendering and tests adapted), moved pure `glb_texture` resolution and `glb_dress` there, and moved the GPU upload function `glb_upload_material_textures` to the sang package (`sang/glb_gpu.blood`, needs `GpuHost`); `glb_render` and GPU/render glb tests remain in sang (33 package tests; 111 glb tests total unchanged). Moved `tex_image`, `tex_normal` and `tangent` into `sang.assets.textures` (`sang/assets/textures/`, `caps: []`, deps `image` + `math`); image/normal tests that use `GpuHost` stay in sang (8 tangent tests in package). Moved `wav`, `ogg`, `AudioClip` and `AUDIO_SAMPLE_RATE` into `sang.assets.audio` (`sang/assets/audio/`, `caps: []`, no deps; `OggHost` FFI block + `ogg_vorbis.c` and vendored libogg/libvorbis under `sang/assets/audio/vendor/`); 14 package tests (11 WAV + 3 Ogg). Workspace: 44 members. The 628 tests under `sang/` are unchanged. Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages.
- V1.2 core packages (time, saves, input): moved `fixed_clock.blood` into the pure package `sang.core.time` (`sang/core/time/`, `caps: []`, no deps), together with the 60 Hz constants `TICKS_PER_SECOND`, `FRAME_NS` and `FIXED_DT`; the demo `EngineState`/`tick`/`apply_input` stay in the non-core `sang` package. Split save files into `sang.core.serialize` (`saves.blood`, `caps: []`, no deps: envelope codec, `SaveError`, `SaveData`, `save_encode`, `save_decode`, 3 tests) and `sang.core.io` (`saves_io.blood`, `caps: [.Fs]`, dep `sang.core.serialize`: `SaveRead`, `SaveLocation`, atomic file I/O and save folders, 7 tests). Moved actions, interaction, gamepad state and pure mouse state into `sang.core.input` (`sang/core/input/`, `caps: []`, no deps, 25 tests: 6 actions, 5 interaction, 4 pure gamepad, 10 pure mouse; new pure `InputEvent` and `gamepad_decode_words`); host adapters for `ui.engine.HostEvent`, window polling, camera picking, keyboard/gamepad event constructors, the `GamepadHost` FFI service and the C-host and picking tests stay in `sang` (`sang/mouse_host.blood`, `sang/input_host.blood`, `sang/gamepad_host_tests.blood`, `sang/mouse_pick_tests.blood`, 10 tests) with no behavior change. Workspace: 41 members. The 628 tests under `sang/` are unchanged. Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages.
- V1.1 package split: the unified static geometry world (`collision.blood`, `solids.blood`, 45 tests) moves from the `sang` package to the pure package `sang.collision` (`sang/collision/`, namespace `sang.collision`, `caps: []`, dep `math`, no FFI/GPU/UI). Consumers use qualified names (`sang.collision.CollisionWorld`, `sang.collision.solids_world_new`, ...) and add `Dep { name: "sang.collision" }`; the `sang` package depends on `sang.collision` during the split and `sang.move.controller` now depends on `sang.collision` and `math` only. Behavior, frozen query checksums and the 628 tests under `sang/` (624 and 4 from textured-static merged with develop) are unchanged. Workspace: 37 members (18 examples). Docs: `docs/PACKAGES.md`, ARCHITECTURE, README, skill, API pages.

### Added
- Studio shell vertical slice (branch `editor-ergonomie`, Blood 0.0.26):
  anthracite/red top workspace bar with Scene active and Cinematics, Assets,
  Lighting, Materials, Effects and Animation explicitly disabled until their
  real controls exist; no Agent panel and no indigo/violet accent. Six-pixel
  left/right splitters support pointer drag and focused Left/Right arrows,
  bounded widths (left 180..420, right 240..520), a central viewport minimum
  of 160 px when space allows, press-width restoration on Cancel and panel
  refit on `ViewportResize`. `--demo studio` (width >= 960) posts real host
  pointer events on both splitters, then verifies a focused 16 px Left-arrow
  step; it fails unless all three expected deltas are applied.
  Verification: workspace `check` pass; `sang_editor` 22/22 release tests
  pass; `lint sang_editor` exit 0 with the pre-existing nonfatal
  `needless_clone` advices and no findings in the new shell functions;
  release build pass with the known Clang 23.1.5 vectorization warning.
  Inspected headless captures (studio shell at 1280 and 2560, main and studio views).
  Targeted verification only; the full gate was not rerun for this slice.
  Real-window splitter dragging is not verified yet, the host cursor is
  unchanged, and every non-Scene workspace remains disabled. Docs: README,
  SANG skill, `docs/api/editor.md`, API index and ARCHITECTURE.
- MCP server vertical slice (package `sang_mcp`, folder `mcp/`, binary
  `out/sang-mcp`): a separate native Blood stdio JSON-RPC executable around
  the existing `sang` parser, canonical writer, `SceneOp` batches and
  scene/cinematic checks — no second engine, no `main` in the library, no AI
  editor panel and no ACP claim. Modern `2026-07-28` implements per-request
  `_meta` validation, `server/discover`, `resultType: "complete"` and server
  identity; legacy `2025-11-25` implements `initialize` /
  `notifications/initialized` with process-scoped state and no modern result
  fields. Stdout is newline-delimited JSON only, with bounded inputs and a
  token-bucket rate limit.
  Tools are deterministic: rooted `scene.read` and `scene.check` never write;
  `scene.propose` verifies `base_hash`, applies top-level operations in memory
  and returns the canonical candidate, semantic operation diff and diagnostics
  without auto-fix; `scene.apply` repeats the same batch and requires the
  proposal id, base hash and `confirm: true` after human review. Proposal ids
  bind canonical path + base hash + candidate hash, so apply works across a
  server restart without an in-memory store. Apply re-reads under a sidecar
  lock, refuses stale bases, proposal mismatch and invalid candidates, uses
  `std.sys.Fs.write_atomic` and verifies the resulting hash. Relative `.scene`
  paths only; absolute/`..`/backslash paths and symlink escapes are refused.
  Model and track/key asset references go through the same lexical and
  symbolic-link preflight before checks, while missing internal assets remain
  ordinary diagnostics. Cinematic requirements apply only to format 2, so
  valid format 1 scenes can be proposed and applied with comments intact.
  Nested track/key operations fail explicitly with `nested_edit_unsupported`.
  Limits are documented: the lock coordinates cooperating SANG MCP processes,
  not arbitrary local writers, and the MCP host must gate human confirmation.
  `scripts/verify` now runs `sang_editor` and `sang_mcp` tests/lints, builds
  both executables and probes modern discovery. Verification: workspace
  `check` pass; `sang_mcp` 14/14 release tests pass; `lint` 0 findings;
  release build pass with the known Clang 23.1.5 vectorization warning; real
  stdio smoke checks pass modern propose/apply/restart/stale replay,
  legacy lifecycle, metadata errors, traversal/symlink refusal, confirmation,
  concurrent modification, invalid candidate and rate limiting. The complete
  `scripts/verify` was attempted twice and the `sang` suite once without
  `--show-output`; each run stopped at the existing `sang.reverb` timing
  assertion (3429, 2764 and 2158 >= 1067), while the isolated rerun passes.
  No audio code changed. Targeted street 8/8, editor 20/20, CLI/scene
  verification and the new MCP discover probe pass. Docs:
  `docs/api/mcp.md`, API index, README, SANG skill, ARCHITECTURE and AGENTS.
- Editor ergonomics batch (branch `editor-ergonomie`, Blood 0.0.26; develop
  `e819975` merged as `8229116`): real-window viewport resize synchronization
  for picking/rendering (`ViewportResize` updates the dimensions used by
  picking and the render target in the same frame); a free edit camera
  separate from the scene camera — middle-drag or Alt+left orbit,
  Shift+middle or right-drag pan, Alt+Shift+left pan, plain wheel zoom, F
  frame — with anchor-based framing (selection anchor, not mesh bounds) that
  never touches the document or history; Shift/Ctrl+wheel temporarily retain
  object height/uniform-scale editing while a plain wheel notch zooms the
  camera (`Zoom view`); modal G/R/S tools (rail buttons V/G/R/S/F or keys) —
  G supports X/Y/Z, R is yaw only with Y (`Rotation is yaw only: use Y`
  otherwise), S is uniform (`Scale is uniform: axis constraint unavailable`
  otherwise) — left release/Enter confirms exactly one history entry
  (`Tool edit confirmed`), right click/Escape cancels and restores
  (`Drag cancelled`), with explicit status limits for unsupported objects;
  left tool rail + outliner, central viewport with anchor selection circle and
  projected XYZ gizmo (not a true mesh outline), right inspector/library and
  contextual status hints; draggable numeric inspector fields using total
  drag dx with live preview from the initial document, exactly one history
  entry on release (`Field edit confirmed`) and restoration on cancel,
  keyboard stepping unchanged; an inline color picker (swatch, hue strip,
  saturation/value canvas) beside the existing hex/tuple field with the same
  one-history live-preview model (`Color edit confirmed`); Linux native
  keyboard fix — plain letters arrive as `InputKind.Text` from `EV_TEXT` and
  viewport shortcuts share the `Key.Char`/`Text` path, multi-byte IME text is
  not treated as a shortcut; new `--demo color` preset. Agent-facing behavior
  is unchanged: no implicit command execution (explicit Send) and no implicit
  scene/proposal acceptance (explicit Accept). Verification on Blood 0.0.26:
  `./scripts/blood check` pass; `./scripts/blood test --release sang_editor`
  20/20 pass; `./scripts/blood lint sang_editor` exit 0 (nonfatal advices
  remain, not cleaned up); the release build
  `./scripts/blood build sang_editor.main --release -o out/sang-editor` pass
  (Clang 23.1.5 emits the known loop-vectorization
  miscompile warning documented by the migration). Headless main/color/mouse
  demos at 1280x720 and 2560x1440; compared main/color PNG hashes
  are byte-identical between the 0.0.25 and 0.0.26 builds. Real Hyprland
  0.57.2 fullscreen 2560x1440 evidence: OCR/status and inspected
  captures confirm `Moved cart_main`, `Framed selection`, `G Move`,
  `Tool edit confirmed` for G/R/S, `Drag cancelled`, `Color edit confirmed`
  and `Field edit confirmed`; the editor was closed and focus returned to
  workspace 2. Real wheel injection is not claimed (this Hyprland build
  exposes no scroll dispatcher and `/dev/uinput` is root-only); plain-wheel
  zoom is covered by EV_SCROLL headless demos/tests at both resolutions.
  Docs: README, skill, `docs/api/editor.md`, `docs/api/index.md`,
  `docs/ARCHITECTURE.md`.
- Textured static scenes and normal maps in the staged resource loader (`sang/resources.blood`, `sang/gpu_models.blood`): static GLB scenes load through `glb_load_scene_textured`; base color and normal textures are resolved, decoded (linear normal chain) and staged for both static scenes and rigged groups; staged models carry tangents and per-material normal parameters; `scene_check` validates textured static models.
- Textured static scene loader (`sang/glb.blood`): `glb_load_scene_textured` / `glb_load_scene_file_textured` share `glb_load_scene_impl(file, textured)` with the historical `glb_load_scene` (unchanged pre-R6 behavior: empty UVs, total texture refusal). Textured mode reads real TEXCOORD_0 UVs, parses baseColor/normal textures via `rigged_material` (other PBR maps refused) and fills the tangent stream when a `normalTexture` is present, so textured static scenes feed `gpu_model_build_static` + `glb_upload_material_textures` + `gpu_model_bind_textures` (normal-mapped static instances). Tests in `sang/glb_normal_tests.blood` (textured read, computed tangents, historical refusal still code 39).
- Visual scene editor v0 (PLAN step 4, ROADMAP V2.4): new workspace program package `sang_editor` in `editor/` (merged workspace: 36 members, 18 examples). Native Blood UI over `ui.kit` around the shared `sang.scene_render_*` path in a real `ui.Window` or the same `SurfaceMode.Headless` path with `--shot`. Docked opaque panels around the transparent 3D viewport: object list (instances, lights, markers, cameras, groups), inspector (id/kind/position/yaw/scale/properties, move/rotate/scale/duplicate/delete buttons), model library (scene `model` blocks + `.glb` files in `assets/models`), add point light, clickable `scene_check` findings, toolbar (Undo, Redo, Duplicate, Delete, Snap on/off with visible 0.5 m/15 deg steps (configurable with --snap-pos/--snap-angle), Preview, Save, Export, Reload, Messages), status bar with conflict state. Viewport click selection by screen projection, dragged move through inverse view-projection with snapping, one undoable `MoveTo` per drag, keyboard arrows and Q/E rotate on the focused viewport. Every mutation uses `sang.SceneOp` + `sang.SceneHistory`; canonical `sang.scene_save_file`; byte-for-byte equivalence test with `sang scene edit`; deterministic reload with dirty-conflict protection; standalone export (`scene.scene` + `models/` + `licenses/`). Pure modular state/io/diff/render/view/main split. Tests in `editor/editor_tests.blood`; docs `docs/api/editor.md`.
- Editor message box (PLAN step 4, ROADMAP V2.5): configurable local command (`--command` or `SANG_EDITOR_COMMAND`, timeout `--timeout-ms`), request field, explicit Send (nothing runs before the click), Running/result status, coloured before/after line diff with hunks and context, Accept (history step + canonical save + check refresh) and Cancel (no document/history/disk change). Contract: `SANG_EDITOR_SCENE` candidate copy, `SANG_EDITOR_REQUEST`, `SANG_EDITOR_ORIGINAL`; missing command, non-zero exit, timeout, no change and candidate parse errors are explicit; empty command disables the box with an explanation; no key, no network, no service. Fake-agent fixture `editor/fixtures/fake_agent.sh` calls `sang scene edit` on the candidate; tests cover proposal/cancel/accept/errors and file-equality with the agent output. Docs `docs/api/editor-messages.md`.
- Real headless editor captures in `docs/images/editor-main.png`, `editor-messages.png` and `editor-edited.png` (1280x720, working copy of `examples/street/street.scene`, reproducible SHA-256 in `docs/HANDOVER-editor.md`). README, skill, ARCHITECTURE (36 members/18 examples), CLI/SCENES cross-references updated.
- Editor addendum (player requests 29/12: notes, direct manipulation, preview palette, live lighting; ACP deferred to a second batch): format 1 additively accepts persistent `note <id> { text target position time resolved }` blocks with lossless canonical round trip, schema checks (`note_target_missing` soft warning with remedy), rename retargeting and runtime/render ignore; `sang scene notes` lists them (human and `--json`) and `sang scene note resolve|reopen|<scene> <id> --resolved true|false` edits through `SceneOp.SetProperty` and canonical save. `SceneOp.SetBlockProperty` edits unnamed singleton `ambient`/`world` blocks (CLI `set-ambient`/`set-world`, shared with editor). Editor: always-available Notes panel (text, optional time, New/Save/Link to selection, click target, Resolve/Reopen/Delete, all undoable); click-drag XZ with 4 px threshold, one history step on release and Cancel; mouse wheel rotates by `snap_angle`, Shift+wheel moves height by `snap_pos`, Ctrl/Primary+wheel scales instances by 0.25, with host wheel modifiers or tracked `InputKind.Mods` and inspector `+`/`-` fallback; two-column model palette with 64x64 CPU-rendered GLB thumbnails uploaded as `ImageId` (placeholder for unreadable files); light inspector (type, colour hex/tuple, intensity, range, shadow toggle) and always-visible ambient controls (exposure, ambient colour/intensity, clear colour) updating the shared render path immediately; deterministic `--demo notes|lights|mouse` and `--frames-dir` mouse recorder posting real host pointer, scroll and key-modifiers events for the GIF proof. Docs `docs/api/editor.md`, `docs/api/editor-messages.md`, `docs/CLI.md`, `docs/SCENES.md`, `docs/api/scene.md`; captures `editor-main.png`, `editor-messages.png`, `editor-edited.png`, `editor-notes.png`, `editor-lights.png` and `editor-mouse.gif`.
- Package `sang.core.tasks` (`sang/core/tasks/**`, namespace `sang.core.tasks`, `caps: []`, pure Blood over the caller-provided `std.tasks.Tasks` service): deterministic parallel tasks for bounded CPU passes — explicit contiguous ticket plans (`ChunkPlan`, `Chunk`, `chunk_plan`, `chunk_at`, `chunk_of`), `parallel_chunks` (explicit worker budget, dynamic tickets via `std.tasks.for_n_bounded`, ordered per-ticket results), `parallel_chunks_into` (caller-owned mutable buffer, zero allocation, disjoint slices via `std.tasks.par_for_chunks_mut`), `par_map` (dynamic `chunk_len` tiles via `std.tasks.par_map_dynamic`), `par_reduce` (ordered two-level reduction, sequential combine in ticket order) with `reduce_seq` bit-identical sequential reference and `combine_ordered` for caller-scratch reductions, typed `TasksError`, bounded allocations documented. Tests cover plans/errors/edges, 10 000-element map/ticket/hash and ordered f32 parity across 1/2/4/8 workers under `PoolTasks`, variable loads, disjoint writes and a parked worker. Example `examples/tasks_probe` (1 000 000-element kernel sum/map, sequential vs 1/2/4 workers, p50/p95 ns, machine load average, `--json`, `--deterministic`, exit codes 0/4/2/1). Blood 0.0.25 gap: parallel callbacks cannot capture another closure, so callbacks are forwarded directly to `std.tasks` and `par_reduce` takes a per-ticket callback and ordered combine; a `Tasks.Deterministic` unit test is VM-only and refused by the native `--release` runner, so the Deterministic path is verified by `tasks_probe --deterministic`. Docs: `docs/api/tasks.md`.
- `sang_physics/grid_sort.blood` + `examples/grid_sort`: stable counting sort in a dense XZ grid -- `GridSort`/`GridSortConfig`/`GridSortError` (namespace `sang_physics`, caps: [], dep math only): per-cell counts, prefix-sum offsets, stable scatter placement into a pre-sized sorted buffer with cell-start cursors restored each rebuild; 3D positions projected on XZ and 2D `math.Vec2` twins; cell iteration (`cell_range` + `sorted_indices`), radius queries and nearest point against the same positions slice, `cell_of`, order-dependent `checksum`; out-of-grid points excluded and counted, typed refusals, zero-heap-allocation rebuilds when capacity holds (`@budget(max_heap_allocs: 0)` test). 18 tests in `sang_physics/grid_sort_tests.blood`; full `sang_physics` suite 140/140 (122 existing + 18 new, zero regression). Example `examples/grid_sort`: 30 000 seeded points, 2 000 seeded radius/nearest cases against a naive brute-force reference (0 deviations), two identical runs (same hash), rebuild/query timings over several passes with a machine-load note, human report + `--json`, exit codes 0/4/2/1; docs: `docs/api/grid-sort.md`.
- Package `sang.move.controller` (`sang/move/controller/**`, namespace `sang.r#move.controller` because `move` is a Blood keyword): deterministic generic kinematic capsule controller — explicit `MoveConfig` / `MoveState` / `MoveInput` / `MoveStep`, move-and-slide with five-sphere continuous capsule sweeps and exact depenetration, custom vertical gravity, jump, walkable slopes from height-field gradients, stairs/step-up, landing on platforms, ground snapping, air control, multi-DOF normalized XZ input, typed `MoveError`, `move_state_hash`, `move_penetration`. All engine queries live in one internal adapter (`query_adapter.blood`) wrapping `sang.collision` / `sang.solids` for a later `sang_physics.queries` migration. Tests (`controller_tests.blood`, 11 tests) cover walls/sliding, 4 cm thin-wall anti-tunneling, ramps, steep slopes, stairs, platform landing, jump, custom gravity, air control, ceilings, yaw solids, zero penetration, rest stability and deterministic hashes. Example `examples/move_probe` runs a scripted course (stairs, platform, drop, ramp, plateau, wall, bypass, jump, rest) with a proof chain, human report, `--json` and exit codes 0/4/2/1; docs: `docs/api/move-controller.md`.
- `sang_physics/queries`: new pure-Blood package `sang_physics.queries` — deterministic, allocation-free physics queries over a `sang_physics.World`: `raycast`/`raycast_all`, `shape_cast`, `overlap_all`, `closest_point`, `shape_distance` with layer/mask/sensor filters (`QueryFilter`), typed `QueryError` refusals, caller-provided buffers, and strictly additive read-only `World` accessors in `sang_physics`. Parity-checked by `examples/physics_queries` (1 000 seeded cases against `sang.collision`/`sang.solids` and fixed edge cases, human and `--json` report); reference: `docs/api/physics-queries.md`.
- Cinematic format 2 (PLAN step 3): additive `track`/`key` blocks in `sang/scene.blood` (`SceneKind.Track`/`Key`, `SCENE_FORMAT_VERSION` 2, `SCENE_FORMAT_MIN` 1) with lossless canonical parse/write, comments preserved, and format 1 still accepted and round-tripped unchanged. Track kinds `camera`, `character`, `light`, `sound`, `music`, `subtitle`, `event` cover camera shots/cuts/curved Catmull-Rom travelling/fov/look-at object/shake/fade, character clips/crossfade/stride-driven movement/look, light cues, sound and music envelopes, subtitles and game events.
- Cinematic controls (`sang/scene_cine_check.blood`): `cine_check` reports `cine_no_tracks`, `cine_no_camera`, `cine_schema`, `cine_target_missing`, `cine_key_range`, `cine_key_order`, `cine_camera_discontinuity`, `cine_clip_missing`, `cine_track_conflict`, `cine_budget` and `cine_asset_missing` as `file:line:col` findings with cause and remedy; budgets 600 s / 512 keys / 256 per track / 64 tracks.
- Deterministic cinematic reader (`sang/scene_cine.blood`): pure `cine_plan`, `cine_eval`, `cine_eval_at`, `cine_state_same` (bitwise), `CinePlayer` with pause, `cine_player_advance` and `cine_player_finish`; immediate finish is bit-identical to full playback. Shared cinematic GPU render submission in `sang/scene_cine_render.blood` reuses `scene_render_*` with evaluated camera, fade-darkened lights, skinned actors and static decor.
- `sang` CLI: `sang cine check <scene> [--json]` and `sang cine render <scene> --at <t> --out <png> [--width] [--height] [--vignettes] [--json]` (reproducible 6-tile 3x2 vignette sheet; deterministic offscreen PNG), `help --json` manifest entries, `sang help cine`, documented exit codes and CLI argument tests in `cli/cine_tests.blood`.
- `examples/street/cine.scene`: 24 s night street cinematic (4 camera shots, 2 animated characters with clips/blends/stride, 2 light tracks, sound and music cues, 4 subtitles, 6 events), clean under `scene check` and `cine check`; `street_cine_tests.blood` covers checks, determinism, pause, bit-exact immediate finish and the GPU render path; images in `docs/images/cine-street-*.png` (establishing, hound, wasp shots and vignette sheet), CLI gate extended in `scripts/verify-scenes`. Docs: `docs/api/cinematics.md`, `docs/SCENES.md`, `docs/CLI.md`, README, skill.
- `replay.blood`: game proofs — per-step fingerprint chains (`ProofHasher`, `ProofChain`, `engine_state_hash`, `proof_first_divergence`), replay logs with a checksummed file format (`ReplayLog`, `replay_encode`/`replay_decode`/`replay_write`/`replay_read`), `replay_run_engine` for the base engine tick, and crash replays: `replay_prefix` captures the log up to the failing tick and `MinimizeSession` (caller-driven delta debugging) minimizes it to the shortest log that still reproduces the failure.
- `walk_bot.blood`: traversal bot over the navgrid — `WalkBot` follows the deterministic A* waypoints, quantizing the direction to one `WALK_INPUT_*` word per tick; `walk_apply_input` is the single movement path shared by bot mode and replay mode, and a stuck bot (no progress over `WALK_STUCK_WINDOW` ticks) reports the level not playable.
- `examples/proofs`: CPU-only proof binary — bot crossing, deterministic replay, flipped-word divergence at its exact tick, hazard crash delivered with its minimized replay (file round trip), blocked level reported with the shortest replay showing the wall; human report by default, one JSON object with `--json`, exit codes 0/4/2/1.

### Fixed
- Deferred wet surfaces: on a static ground with a normal map, the puddle mask no longer breaks into dry dots. `surface_apply` (gpu_wgsl_env.blood) now reads the geometric normal for its mask (face frame, material layer, ground detection, pool) and pools flatten toward it, so water stays flat like the SSR pass already assumes; shading keeps the perturbed normal. The geometry pass flags normal-mapped surface pixels in GB0.w (RGB10A2 2-bit alpha: 0 = no normal, 1/3 = plain, 2/3 = materials, 1 = materials + normal map) and the extended lighting pass rebuilds the geometric normal from the depth derivatives for those pixels only. Without a normal map the path is bit-identical (A/B SHA-256 on the examples/puddle_normal captures). Regression test in gpu_surface_tests.blood, capture board in examples/puddle_normal.
- Standard texture path: a GLB whose material carries a `normalTexture` no longer fails `gpu_model_bind_textures` with `IndexOutOfRange` — the viewer `--textures` path and `examples/crowd` now upload every material texture through the new library call `glb_upload_material_textures` (baseColor in sRGB, normalTexture as linear data via `gpu_upload_normal_texture`).
- `sang_physics`: a sleeping body is no longer an infinite mass against fast
  impacts — persisting contacts closed faster than 1 m/s by an active side
  wake it (resting contacts never do), so momentum transfers instead of
  stopping the impactor dead.
- `sang_physics`: `ccd: true` now clamps a fast body's linear motion at its
  first contact (conservative advancement on the shape distance over convex
  parts) instead of being stored without effect; a 50 m/s ball that tunneled
  through a thin compound plate is stopped at its surface.
- `sang_physics`: `contact_events` reports impacts that begin and end within
  one step (Begin with the step-summed impulse, then End) and Begin no longer
  arrives with impulse 0.0 while the impact impulse was applied mid-step.

### Added
- Water for the HDR deferred path now has open `Stylized` and `Realistic` presets (`WaterQuality`) and open per-zone `WaterZone` parameters. Commits `255c5dc`, `73042e1`, `dcc3b65`, `2a698bc`, `241807a` and `e29b3fe` add the preset/math API, mirrored camera and oblique clipping, planar scene targets, displaced mesh, model reflection filtering, procedural props and the final gain tuning.
  - `Realistic` adds adjustable half-resolution planar reflection with normal distortion and environment fallback, clipped below-water refraction, a displaced procedural Gerstner grid, two-phase Vlachos flow, Fresnel, absorption, irregular foam and readable current streaks. `Stylized` retains the fullscreen cartoon path, scrolling layers/flipbook, continuous shore foam and localized sun trail.
  - `examples/water` renders real procedural rocks, posts, a bridge and emissive cyan/magenta night panels. Final artifacts: `docs/images/water-comparison.png` (1312x1744, 1,656,910 bytes, SHA-256 `864643a0bca83e029416edf98b3ec8a30e53e65b079b655b47d16e42b4ce5ac3`), `docs/images/water-stylized.gif` (640x360, 16 frames, 839,974 bytes, SHA-256 `9e26a27e534476922ada0a229aac8686507ea67a6acecc5923b92e20ac62b1c5`), and `docs/images/water-realistic.gif` (640x360, 16 frames, 847,715 bytes, SHA-256 `f4fb4190f758aeeee12c07cce5688d6858d01da77a456101d34854fd60706383`).
  - GTX 960 reference benchmark at 2560x1440, 8 warmups and 40 measured frames per case: disabled p50/p95 `4.361472/5.192704 ms` (4 draws, 1,488 bytes/frame); `Stylized` `7.161024/8.026944 ms` (6 draws, 4,672 bytes/frame); `Realistic` `7.429056/8.283360 ms` (9 draws, 4,928 bytes/frame). Allocation arithmetic, not driver heap: fullscreen target 29,491,200 bytes; planar extra 22,118,400 bytes at scale 0.5.
  - The same-terrain/props no-water A/B (disabled versus temporary removal of both water calls) is byte-identical with `cmp` and SHA-256 `158fae76448cfab932e8c940e3b188a981e30ac666bbd0c01a426e596fb16ab1`; the source was restored immediately. `check`, release build, lint and all 20 focused water tests pass. The full `sang` suite is 581/582 because the timing-sensitive `sang.reverb` deadline test fails under suite load; it passes 11/11 in isolation.
  - Limits: one shared planar level per frame, orthographic oblique clipping, reference-plane coverage/thickness, limited reflection geometry, screen-space disocclusion, one directional Gerstner wave rather than a fluid solver, and no caustics or rain-ring integration. Docs: water API/design, README, skill and architecture.
- `glb_resolve_normal` / `GlbResolvedNormal` and `glb_upload_material_textures` (glb_texture.blood): resolve and upload all material textures of a GLB in one call, ids indexed by glTF texture index ready for `gpu_model_bind_textures`; a glTF texture used as both base color and normal map is refused (`ConflictingTextureRoles`), a refused GPU upload fails explicitly (`TextureUploadFailed`). Docs: normal-maps.md, reference.md, README, skill.
- Optional terrain relief for visual physics (solids.blood, corpse.blood, debris.blood, gpu_fx.blood): GroundField is a bounded bilinear height grid (origin, cell size, up to 512x512 cells, base height, finite cleaning) attached to a CollisionWorld with `solid_world_set_ground` (copy) and removed with `solid_world_clear_ground`; an unattached or empty field keeps flat `ground_y` exactly as before. `ground_field_new`, `ground_field_set`, `ground_field_covers`, `ground_field_at`, `solid_world_set_ground`, `solid_world_clear_ground` and `ground_upper_bound` are public; `ground_height_at` and `ground_height_at_layer` start from the attached field where it covers the point before applying collider tops. Debris fast-reject uses `ground_upper_bound`; corpses follow the field and fit a full ground plane under their witnesses (2D regression fallback for collinear witnesses, sign-corrected pitch). `FxDecal.slope_x` / `slope_z` tilt ground decals in the terrain plane (`dy = slope_x*local_dx + slope_z*local_dz`), validated finite and zero by default. Tests cover bilinear interpolation, bounds and clearing, corpse tilt on a slope, debris resting on a plateau and tilted-decal validation. Docs: physics.md, corpse.md, gpu-effects.md, README and skill.
- `examples/normal_map`: added an armoured-door proof with a 51,234-triangle detailed mesh, a 66-triangle UV cage, a reproducible Blood orthographic normal-map bake, and nine HDR captures with PCF shadows, painted metal, grazing light and cyan/magenta neon. The inspected 2448x2640 comparison board has lower mapped-vs-detailed RMSE than unmapped-vs-detailed RMSE on every row; documentation now states the remaining textured-path limits and includes `docs/images/normal-map-door.png`.
- Unified static geometry world (collision.blood + solids.blood): one CollisionWorld, one collider storage and one bounded dense XZ grid (per-layer cell chains) now serve both the deterministic 2D XZ simulation (COLLIDER_LAYER_SIMULATION, bit-for-bit identical queries, grid cell size, traversal and tie-break) and the 3D visual physics (COLLIDER_LAYER_VISUAL: sphere, capsule, ray, ground). Colliders carry shape (circle/vertical cylinder, exact aligned box, yaw-oriented box), vertical extent (min_y..max_y), layer and stable id; read API collider_count/collider_at; aligned boxes use exact min/max arithmetic without sin/cos; layer-mask query variants return global ids. Validated bit-for-bit against the pre-merge implementations on random mixed-layer worlds; frozen query checksums are kept in collision_bench_tests.blood; docs updated.
- `examples/street`: a small night street slice written for SANG on the public API only — asynchronous resource-worker loading (with a `--sync` flag using the synchronous twin), explicit `gpu_model_materialize`, pose crossfades through `glb_rigged_scene_pose_blend_clips`, static and skinned instances, seven lights, a directional shadow map, wet ground with slabs, puddles, rain rings and reflections, light fog, HDR bloom, SSAO/grading/FXAA, additive rain and halo sprites, two off-screen instances removed by view culling, and `--timings` for per-pass GPU timestamps. Tested at 256x144 with wide software-rounding margins: counters at three fixed ticks, image sanity, key-element screen regions, pose changes, unload/reload memory and image stability, and the async worker path; clean skip without a GPU. Doc image: `docs/images/street.jpg`.
- Spatial audio (audio_spatial.blood, audio_mix.blood, audio_rt.blood, audio.blood, audio_host.c, cpu_scope.c): occlusion computed from the existing collision shapes (audio_occlusion rays and a fixed-size AudioOccluder that spreads a ray budget over frames), applied per voice as a smoothed one-pole lowpass and gain drop with discreet floors (30 % level, coefficient 0.02 fully walled); per-bus lowpass filter steered through atomic wanted state; real-time carry through a dedicated lp field on the event (AudioEvent 32 -> 40 bytes, static-asserted in C) with existing posters sending open; mix cost measured on every block in audio_host.c (last/worst microseconds, blocks over the 10.67 ms deadline) exposed as AudioHost.mix_us_last / mix_us_worst / blocks_over_deadline; offline twins on AudioEngine (play_at_occluded, play_ex_lp, set_loop_ex, set_bus_filter). Demo examples/spatial (synthetic sounds only, WAV takes written at runtime, bit-exact determinism proof). Tests: audio_spatial_tests.blood (7 tests, offline and null-device real-time).
- On-demand model materialization (`gpu_model_materialize`): creates geometry/material buffers, shared instance storage and the model bind group without submitting a draw, moving first-use GPU work out of the activation frame. Idempotent, with explicit errors and a pixel-identical test in `gpu_cull_tests.blood`; documented in `docs/api/gpu-skinning.md`.
- Resources: static GLB scenes (no skin, no animation, untextured) now load through the same async and sync pipeline as rigged models: `resource_load_one` builds them with `glb_load_scene` + `gpu_model_build_static`, returns an empty palette and bounds without joint boxes; the staged path registers them as rigid models. Tests in `resources_tests.blood` (sync load and budgeted registry chunking).
- Asynchronous resource loading (sang/resources.blood, docs/resources.md): one kept std.tasks worker (a fork in the caller's scope, two channels) reads GLB files, parses, builds model data, decodes embedded textures and generates mip chains off the main thread; the main thread sends payloads to the GPU host in chunks within a per-frame byte budget, in request order, through new staged registration APIs (gpu_model_register_staged, gpu_texture_register_staged, gpu_model_compute_bounds, push_* array declarations on the generic C symbol). Synchronous mode (resource_load_sync) always available for tests and captures; cancellation, detailed errors as data, statistics; deterministic activation order; byte-identical rendering once loaded. Demo: examples/resload (sync vs async captures share the same SHA-256). Measured on a shared load-5 machine: sync worst frame 117-231 ms vs async worst poll 1.1-1.5 ms at a 64-256 KiB/frame budget (poll average ~30 µs, no poll over 2 ms). Tests: resources_tests.blood.
- Per-system CPU scopes (cpu_scope.h, cpu_scope.c, cpu_scope.blood): small named scopes over a fixed C registry shared by every thread (main, audio device, future workers) through atomics — no allocation, no lock on the record path, globally disable-able (disabled cost: one atomic load and a branch per call). P50/P95/P99/worst/mean per slot on demand, text report and plot-ready CSV export; engine-reserved slots for submit/present/pose and the audio thread (instrumented in audio_host.c and audio_alsa.c). Demonstrated in examples/scale; integration plan for Directive in docs/api/cpu-scope.md. Tests: cpu_scope_tests.blood.
- Batched instance submission (gpu_host.blood, gpu_models.blood, gpu_skin.blood): new slice wrapper push_instances over the existing generic sang_gpu_array_push C symbol (no C change) and new public APIs gpu_submit_static_instances / gpu_submit_instances that submit a whole batch of instances of one model with one instance push (+ one palette push when skinned) and one use update, returning the accepted count with gpu_last_error() explaining any clamp. Measured with examples/scale --batch on the reference machine (loaded): CPU submit 3.5-4.8x faster on static instance scenes (50k objects: 4.18 ms -> 1.18 ms p50, identical draws/triangles/bytes), no significant win on skinned characters where pose evaluation dominates. Test: gpu_skin_tests.blood "batch submit"; examples/scale gains a --batch flag for the A/B.
- Audio device loss recovery (audio_host.c, audio_alsa.c, audio_device.h, audio_device_none.c): the device thread now detects a durable loss (unplugged device -ENODEV/-EBADFD, a streak of 32 failed blocks, or a refused latency renegotiation), reports it through sang_audio_host_device_lost — an atomic store only, no allocation, no lock, no blocking in the real-time callback — and exits instead of spinning; the main thread calls the new sang_audio_maintain(now_ms) once per frame, which reopens the output through the new system hook sang_audio_device_reopen at most once per 250 ms until the device comes back. New queries sang_audio_device_lost / sang_audio_reopen_attempts / sang_audio_reopen_ok; the audio_device.h contract is system-agnostic so a WASAPI backend can implement the same two hooks. Test in null mode simulates the loss: backoff gating, failed attempt keeps the loss, recovery clears it, second cycle.
- Top-filtered solid queries (solids.blood): sphere_contact_world_above and sweep_sphere_world_above skip boxes whose top stays under a caller-given min_top, keeping support surfaces (ground slabs) out of per-witness hot paths; used by corpse.blood (48 active bodies: 354 to 30 microseconds per frame in release).
- Visual corpse slide (corpse.blood): the caller keeps its death animation and the module moves only the root — slide with friction and a definitive stop (0.3 to 1.8 m), yaw alignment along walls with swept witness spheres (a 10 cm wall is never crossed between two frames), ground height and tilt (20 degrees max) from the witness nodes, correction anticipated from the final pose, settle only once the clip has stopped and only with every witness at most 1 cm inside a solid, then exact freeze. Fixed reserve of 48, zero allocation per frame, any skeleton (2 to 8 caller-given witness nodes). Tests: 500 seeded deaths with walls at all angles and steps (stop within 1 s, exact immobility after, at most 12 degrees and 6 cm per frame, no witness deeper than 1 cm, determinism), wall alignment, slide distance bounds, tilt bounds, reserve ring. GPU headless boards in examples/corpse_proof.
- Weapon contact refinement (weapon_contact.blood): WEAPON_REFINE_STEPS bisection steps make the raise/retract correction continuous instead of quantized; the 60-frame walk-along proof (examples/weapon_proof) shows a monotone weapon angle curve with 0 direction changes and at most 2.2 degrees per frame at 60 Hz.
- Visual rigid box debris (debris.blood): fixed-step visual rigid bodies (box, quaternion, linear and angular velocities) with 8-corner contacts against solids.blood, restitution above an impact-speed threshold, Coulomb friction, bounded position correction and substepping, exact resting freeze (a settled debris never jitters) then sleep, lifetime with a caller-read fade factor, fixed reserve of 128 where the oldest slot yields. Tests cover energy, tunneling at 20 m/s through a 10 cm wall, determinism, rest stability to 1e-5 over 600 steps, 1000 seeded throws asleep within 5 s, the reserve ring and the fade. Measured in release: 53 microseconds per step for 128 awake bodies (fast reject: one broadphase sphere query while far from everything; 609 before it), 1.4 microseconds for 128 asleep.
- GPU headless debris board (examples/debris_proof): 12 debris of different sizes projected against a wall and a step, 8 frames from launch to rest through the GPU 3D pass (orthographic camera, z-buffer).
- Orthographic GPU depth occlusion verified by a minimal reproduction (examples/weapon_proof orthotest mode: the near red box occludes the far blue box, pixel-probed); the weapon proof boards now render with orthographic cameras (sang::ortho_camera).
- Measured rig contact points (rig_points.blood): palm, sole, heel and toe measured on the mesh skinned to a bone (dominant skin joint), returned in the bone local frame for FootContact locals and hand sphere centers; validated on the delivered cyborg rig (pose-independent locals, deterministic, safe on unknown bones).
- GPU headless weapon contact proof (examples/weapon_proof): perspective z-buffer render boards (side and top views, 8 approach columns with and without correction, one column at exactly 0.40 m of tip penetration) and a 60-frame walk-along sequence writing the measured weapon angle curve.
- Visual physics demo and benchmark (`examples/physics`): CPU-only renderer that poses a delivered rig with and without the contact pipeline (PNG pair and a measured penetration report) and times each pipeline phase per character in release (100 characters, engaged and open worlds).
- Visual weapon contact (weapon_contact.blood): capsule vs solids with bounded read-only searches — the weapon raises (barrel up) or retracts along the contact normal, the two-hand grip is kept through the grip offset, elbows stay on their pole side, and the caller-owned smoothed state gives hysteresis and a progressive return. Worst measured residual over 293 engaged seeded scenarios: 0.0 (limit 1 cm).
- Visual limb IK and body contact (body_contact.blood): two-bone IK transposed from the asset-pipeline solver (common hinge axis, bounded reach, deterministic fallbacks), pose writes that update whole subtrees including half nodes, feet planted on the ground with bounded smoothed pelvis drop and slope-limited sole pitch, hands pushed out of solids along the contact normal. Validated against the Python reference (500 cases, max deviation 4e-7) and 5000 seeded random cases.
- Deterministic 3D volumes for visual physics (solids.blood): yaw-oriented boxes with height, ground height queries that never climb roofs, sphere and capsule contacts, sphere sweeps and rays, and an XZ grid broad-phase with reusable scratch buffers.
- `examples/crowd`: procedural ground map (water, wear, slab joints),
  world-space surface materials, environment map with skyline and light
  cards, puddle reflections, lamp-post light rig, irregular deterministic
  placement (density decay, minimum distance from the mean extent, groups
  and gaps), effect ablation flags (`--no-shadow` to `--no-dither`) and
  study flags (`--lights`, `--shadow-size`, `--render-scale`, `--shadow-pcss`).
  Game-specific materials moved out of the example source into mix files
  (`material` directive); the example now tunes only shipped models.
- `examples/crowd`: staged crowd example that doubles as a GPU benchmark
  (multi-model stagings via `--model` / `--mix`, skinned and rigid attachments,
  headless PNG capture, `--bench` matrix with real GPU timestamps).
- `sang/glb_dress.blood`: bone-name dressing API for rigged characters
  (`glb_find_node`, `glb_dress_joint_map`, `glb_dress_palette`,
  `glb_dress_piece_palette`, `glb_dress_without_node`, `glb_dress_set_material`).
- `scripts/benchmark`: release build and repeated bench runs, writing Markdown
  and JSON reports under `out/bench/`.
- `examples/crowd` re-measured on the Blood renderer: results, per-pass,
  ablation and C-vs-Blood before/after tables in `docs/BENCHMARKS.md`
  (6 runs per case; CPU frame preparation median 6-12% lower and p95 up to
  42% lower depending on the case; GPU at parity to -12% with load).
- Documentation: `docs/BENCHMARKS.md` (method and limits) and
  `docs/api/glb-dress.md`.
- View culling of uploaded models for the camera and the shadow map
  (`gpu_cull_set_enabled`, `gpu_cull_stats`).
- Uploaded models draw single-sided triangles with back-face culling, without
  any fragment discard; the cutout only applies to the instances it touches.
- G-buffer reduced from 24 to 12 bytes per pixel, and light terms shared by all
  the lights computed once per pixel. The deferred lights are now a uniform buffer.
- GPU timings split into ten passes (`GpuTimingPassNs`).
- Environment map with a skyline and light cards, world-space materials with
  puddles on static models, reflections of the scene in water, and a tone curve
  with a soft toe (`gpu_surface.blood`, `hdr_filmic_fit`).
- Procedural surfaces (`procgen_surface.blood`): deterministic hashes, a
  triangle batcher bucketed by material that yields a `GlbStaticScene`, and a
  street grid with wall, run and variant queries. `proc_batch_split` cuts a batch
  into tiles culled on their own, highest surfaces first.
- Models can be left out of the shadow map (`gpu_model_set_shadow`); up to 320
  models at once.
- Speech channel in the real-time audio mixer: one mono 48 kHz stream at a
  time, cut with a short fade, pausable, ducking music and ambience, with a
  measured output level (`AudioHost.submit_speech` and related methods).
- Occlusion cutout along a ground path (`gpu_fx_set_cutout_path`,
  `gpu_fx_set_cutout_prop`): what hides a lane opens up to a given height, in
  one outline with the disc. The edge is smooth and darkened, no longer
  dithered; `fx_bayer_threshold`, `fx_cutout_threshold`, `fx_cutout_coverage`
  and `fx_cutout_discard` are gone.
- `FxDecal.reveal`: only flagged ground decals show behind fixed scenery, as an
  even tint. Every hidden decal used to be redrawn in grain through anything
  more than 2.5 m in front of it, large characters included.
- English documentation: README, Getting Started, Architecture,
  Contributing, and API reference reorganized by module.
- Documentation checker (`scripts/check_docs`) verifying that all
  public items are documented and no French text remains.
- Crowd example and GPU benchmark (`examples/crowd/`, `scripts/benchmark`): N animated
  cyborgs with staggered poses in one instanced draw on the full HDR deferred path
  (shadow map, pyramid bloom, SSAO, FXAA, grading, dithering, isometric camera), with
  windowed, headless PNG and `--bench` matrix modes reporting per-pass GPU timestamps,
  CPU submit times, draw calls and submitted triangles; method and limits in
  `docs/BENCHMARKS.md`.

### Changed
- Direct light source radius (`gpu_hdr_set_light_radius`, `hdr_alpha_for_source`, `gpu_wgsl_lighting.blood`): opt-in world-space radius for point/spot specular, widening the GGX lobe by `atan(radius / distance)` so smooth wet ground no longer burns single white specular dots. Radius 0 (default) keeps the historical path and output; GPU test proves the hotspot drop, reset byte-identity and validation; pure Python-mirrored test added. `examples/street` opts in (0.75 m) and drops the red roof accent; `assets/models/README.md` no longer names a project. Docs updated.
- Wet ground and puddle reflections (`gpu_wgsl_env.blood`, `gpu_wgsl_lighting.blood`, `gpu_lighting.blood`): soft, wide puddle profiles (damp rim fading into the pool; roughness to 0.075 and albedo kept >= 0.88 so water is never darker than the ground), readable blurred environment skyline reflections with a brighter water Fresnel term, gentler rain-ring normals and crest, cleaner SSR trace (no jitter, 26 steps, 8 m reach, 2x2 colour average, 5-tap add, bounded hit thickness so depth-discontinuity edges no longer smear pale stripes/dots) and a GPU test for aligned continuous puddle reflections (`gpu_surface_tests.blood`). `examples/street` is refreshed: warmer lamp spot with a ground pool, local neon pools and a shop-sign spot, softer grading/halos, denser rain with ground impact rings, redrawn puddles and props, closer framing that keeps the whole street readable, and the coil/cable debris prop removed. Tests and docs updated.
- Occlusion cutout no longer costs the merged (R1) draw its early-Z when no
  R1 material is opted in (`gpu_frame.blood`): the merged draw keeps the
  plain/detail pipeline unless `cutout_material_count > 0`, model cutout
  staying per batch in `draw_batches`. The cutout shader returns
  bit-identical values for non-opted materials (edge factor exactly 1.0),
  so no pixel changes. Measured at 2560x1440 on two deferred scenes with
  the cutout active for models only: gbuffer p50 4.06 -> 3.54 ms and
  4.01 -> 3.46 ms (6 alternating pairs per scene, captures byte-identical).
- Textures are decoded in Blood (`tex_image.blood`, vendored `image` package):
  `gpu_textures.c`, libpng, libjpeg and zlib are gone. Same bytes, faster
  decoding and mipmaps, no system library to install. `gpu_tex_probe`,
  `gpu_tex_decode` and the sRGB/mipmap functions no longer need `GpuHost`.
  16-bit PNGs are now read as sRGB, CMYK JPEGs are accepted, and a truncated
  JPEG is refused instead of being completed with gray.
  **To upgrade**: add `vendor/sang/vendor/image` to the members of your
  `workspace.blood`.
- One audio mixer, in Blood (`audio_mix.blood`), for the offline engine and the
  audio thread. The C copy (`audio_mixer.c`) is gone; `audio_host.c` keeps the
  rings and hands over one block per call, `audio_alsa.c` the Linux device.
  Same sound, slightly less time per block.
  **To upgrade**: the mixer state moved to `AudioEngine.mix`
  (`engine.time_frames` is now `engine.time_frames()`, `engine.voices` is
  `engine.mix.voices`, and so on). `AudioHost.write_wav` is replaced by
  `audio_write_wav`, `AudioHost.dump_wav` by `dump_frames`/`dump_read`, and
  `AudioHost.adapt_probe` by `AudioAdapt`.
- The renderer is written in Blood. `gpu_rhi.c`, about 900 lines, replaces
  `gpu_renderer.c` and `gpu_surface.h`: it creates GPU objects and replays the
  command buffers that Blood records. Shaders, passes, culling, batching and
  uploads are in `gpu_*.blood`. The public API is unchanged.
- Culled instances are no longer uploaded, so `bytes_frame` counts the instances
  drawn.
- The window hook sits behind `gpu_window.h`, as the audio output does behind
  `audio_device.h`; `gpu_window_none.c` and `audio_device_none.c` are the starting
  point of a port.
- A model id carries its slot on 16 bits. With 8 bits, ids collided beyond 255
  models.

## 0.1.0

Initial public version of the SANG library, extracted from the
Directive project's engine spike.

### Added
- Deterministic fixed-timestep simulation (60 Hz) with replay
  verification.
- Reusable fixed clock independent of UI timers.
- Perspective, isometric orthographic, and dynamic orbit cameras.
- glTF 2.0 loader with skeletal animation (CPU and GPU skinning).
- GPU 3D rendering pipeline: forward path with depth buffer and
  hardware clipping, deferred HDR path with G-buffer, PBR lighting,
  shadow maps (PCF/PCSS), bloom, environment lighting, post-processing
  (SSAO, FXAA, grading), and transparent effects.
- Native mouse input with screen-to-XZ picking.
- Procedural audio with 32-voice mixer and ALSA output.
- 2D collisions on the XZ plane and procedural terrain generation.
- Demo viewer with headless PNG capture.

### Platform
- Linux x86-64, Wayland/XCB, Vulkan (wgpu-native 29.0.1.1).