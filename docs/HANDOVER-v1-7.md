# Handover V1.7 - scene packages and CLI migration

Date: 2026-12-30. Branch: v1-packages. Base: develop (V1.6 consolidated, Blood 0.0.26).

## Delivered

- Scene split under `sang/scene/` (7 packages, workspace now 61 members):
  - `sang.scene` (`sang/scene/`, caps [], dep math): document model, format
    1/2 parser and canonical writer, value helpers, `SceneOp` (moved here to
    break the diagnostic/ops cycle), `scene_value_parse` and the new public
    `scene_row_points`; 9 tests.
  - `sang.scene.ops` (`sang/scene/ops/`, deps sang.scene, math): reversible
    edits, history, block helpers, `scene_expand_rows` (moved from runtime);
    8 tests.
  - `sang.scene.check` (`sang/scene/check/`, deps sang.scene,
    sang.scene.ops, sang.scene.runtime, sang.assets.gltf, math): validation
    and repairs with a local pure AABB transform, no render/UI dependency;
    18 tests.
  - `sang.scene.runtime` (`sang/scene/runtime/`, deps sang.scene,
    sang.scene.ops, math): pure plan resolution, paths and loaded-model
    lookup; no renderer dependency; 3 tests.
  - `sang.scene.cine` (`sang/scene/cine/`, deps sang.scene,
    sang.scene.runtime, math): format 2 model, pure evaluation and player;
    public `cine_key_time`, `cine_key_duration`, `cine_cos_deg`.
  - `sang.scene.cine.check` (`sang/scene/cine/check/`, deps sang.scene,
    sang.scene.runtime, sang.scene.check, sang.scene.cine,
    sang.assets.gltf, math): cinematic controls plus the 6 cine tests.
  - `sang.scene.render` (`sang/scene/render/`, deps sang.scene,
    sang.scene.runtime, sang.scene.cine, sang.render,
    sang.core.render_api, sang.assets.gltf, math, ui,
    sang.platform.gpu and sang.platform.window allow_ffi): engine conversions, sync model loaders
    (`scene_load_models_sync`, `scene_loaded_models_free`,
    `scene_submit_static`), shared scene/cinematic render path, the GPU hook
    export and 1 moved conversion test.
- GPU C ABI hook: `@export("sang_gpu_frame")` moved from the monolith
  bridge to `sang/scene/render/gpu_hook.blood` (`GPU_HOOK_ABI`,
  `gpu_render_window`). `sang/platform_bridge.blood` keeps the historical
  `gpu_attach`/`gpu_detach`/`gpu_attached` wrappers and references both
  `WINDOW_PREPASS_ABI` and `GPU_HOOK_ABI`. Only `sang.platform.gpu` carries
  the GPU C implementation/FFI service; `sang.scene.render` only declares
  the exported Blood callback symbol (no C sources), as allowed by its
  target dependency on `sang.platform.gpu`.
- Layer helpers kept clean:
  - `sang.core.base` (new, `sang/core/base/`, caps [], no deps): deterministic
    hash helpers (`proc_hash_u64`, `proc_hash_u32`, `proc_hash4`,
    `proc_unit`, `proc_span`) moved out of procgen.
  - `sang.render`: gains `resource_loader.blood` (synchronous model load
    pipeline: `resource_load_one`, `resource_load_sync`,
    `ResourceRequest`/`ResourceResult`/`PendingTexture`/`SyncLoad`,
    `RES_*`, `res_assign_slots`) and `proc_batch.blood` (`ProcBatch`,
    `proc_batch_*`); still no FFI and no `sang.platform.gpu` dependency;
    31 pure tests.
  - `sang.assets.textures`: gains `png_encode.blood` (`encode_png_rgb` plus
    private CRC/Adler/chunk helpers).
  - Top-level `sang`: keeps the async `ResourceRegistry`, `resource_request`,
    `resource_worker_loop` etc.; the two registry-backed scene helpers
    `scene_models_request` and `scene_models_gpu_id` stay in the small
    `sang/scene_runtime_bridge.blood` bridge until V1.9 extracts resources.
- CLI migration: `sang_cli` depends on `sang.scene*`, `sang.assets.*`,
  `sang.core.*`, `sang.render`, `sang.platform.gpu/window` and `ui`; it no
  longer depends on the transitional `sang` monolith. It references
  `sang.scene.render.GPU_HOOK_ABI` and
  `sang.platform.window.WINDOW_PREPASS_ABI` to link the C hook objects.
  `sang_mcp` drops `sang` too; `sang_editor` and `street` add the scene
  package dependencies. `sang new` now generates a project that depends on
  `sang.scene`, `sang.scene.check` and `sang.scene.runtime` (no monolith,
  no UI/GPU/audio).
- Docs: `docs/PACKAGES.md`, `docs/ARCHITECTURE.md` (61 members, layout),
  `README.md`, `docs/GETTING_STARTED.md`, `docs/CLI.md`, `docs/SCENES.md`,
  `docs/resources.md`, `docs/api/index.md`, `docs/api/scene.md`,
  `docs/api/cinematics.md`, `docs/api/render.md`, `docs/api/simulation.md`,
  `docs/api/editor.md`, `docs/api/mcp.md`, `docs/api/reference.md`,
  `skills/sang/SKILL.md`, `docs/CHANGELOG.md`, `scripts/verify` (new
  package lints + CLI tests).

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang --timeout 600`: 628 picked, 628
  passed (aggregate under `sang/` unchanged; scene tests relocated to the
  new packages).
- `./scripts/blood test --release sang_cli`: 3/3.
- `./scripts/blood test --release street`: 8/8.
- `./scripts/blood test --release sang_editor`: 22/22.
- `./scripts/blood test --release sang_mcp`: 14/14.
- `scripts/verify-scenes`: passed (21 broken scenes detected, reversible fix,
  street render 640x360, frozen street == CLI byte-identical 0 differing
  pixels, cine check/render and deterministic sheet repeat).
- `sang new` standalone project (vendored engine outside the repository):
  `scripts/blood build game.main` ok, `./out/game` prints
  `game: scene ok models=0 instances=0 lights=0 cameras=1`, and
  `scripts/blood test --release game` passes 1/1.
- `scripts/check_docs`: OK (1527 public items documented, no French text,
  no local paths, links resolve).
- Lints for all new packages: exit 0 (advice only; no errors).
- Full local verify: RC=0. The local copy `verify-v17.sh` is generated from
  the committed `scripts/verify` (which keeps the new package lints and CLI
  tests) with only pre-existing develop-side stale-counter tolerances
  (`bytes_static` +16, R4A/R4B `bytes_frame` formulas) and a native viewer
  regex accepting the current `stride=…/deferred=…/gbuf=…` tokens. All
  proofs passed: R1/R2/R2b/R3A/R4A/R4B/R5, HDR keys/clip, PCSS lab, GPU
  timestamps, self-test keys, assets dogfood and the 19 reference PNGs
  compared with `verify-hashes.txt` (19/19 OK, byte-identical).
