# Scene packages (`sang.scene*`)

Scene and cinematic code is split under `sang/scene/` into `sang.scene`
(format), `sang.scene.ops` (reversible edits), `sang.scene.check` (rules and
repairs), `sang.scene.runtime` (pure plan resolution), `sang.scene.cine` and
`sang.scene.cine.check` (format 2) and `sang.scene.render` (shared render path,
engine conversions and synchronous model loaders). Only `scene_load_file`,
`scene_save_file`, `scene_check` and the loader helpers require services or
GPU; parsing, writing, editing and planning are pure and testable without a
graphics card. `sang.scene.runtime` has no renderer dependency; only
`sang.scene.render` depends on `sang.render`.

## Document model and format (`sang.scene`, `sang/scene/scene.blood`)

- `SCENE_FORMAT_VERSION` — newest accepted format number (`2`; format 1 stays valid and round-trips unchanged).
- `SCENE_FORMAT_MIN` — oldest accepted format number (`1`).
- `ScenePos { line, col }` — 1-based source position.
- `SceneValue` — typed property value: `Float(f32)`, `Bool(bool)`,
  `Ident(str)`, `Text(str)`, `ColorHex(str)` (`#rrggbb` sRGB, linear tuples
  stay valid and the writer preserves the written form),
  `Tuple(Vec<f32>)`, `List(Vec<SceneValue>)`.
- `SceneProp { key, value, comments, trailing, pos }` — one property line.
- `SceneKind` — `Ambient, World, Model, Prefab, Instance, Group, Light,
  Camera, Collider, Marker, Water, Basin, Halo, Exception, Terrain, Row,
  Overrides, Material, Ground, Shape, Puddle, EnvCard, Properties, Track, Key,
  Note` (format 2 cinematic tracks and keys; format 1 additive persistent
  notes; see [cinematics.md](cinematics.md) and [../SCENES.md](../SCENES.md)).
- `scene_hex_linear(text)` converts `#rrggbb` to linear RGB.
- `SceneBlock { kind, id, props, children, comments, trailing, end_comments,
  pos }` — one block with its attached comments.
- `SceneDoc { format, format_comments, format_trailing, blocks,
  trailing_comments }` — parsed document.
- `SceneOp` — one reversible edit operation (`Add { block }`,
  `Remove { id }`, `Move { id, dx, dy, dz }`, `MoveTo { id, x, y, z }`,
  `Rotate { id, delta_deg }`, `Scale { id, scale }`,
  `Duplicate { id, new_id }`, `SetProperty { id, key, value }`,
  `SetBlockProperty { kind, key, value }`, `UnsetProperty { id, key }`,
  `Rename { id, new_id }`). Defined in `sang.scene` so diagnostics can carry
  repair operations without a dependency cycle.
- `SceneDiagnostic { line, col, rule, level, target, message, remedy, fix }`
  — one finding; `fix` holds `Vec<SceneOp>` reversible operations.
- `SceneError { file, line, col, kind, message, remedy }` — parse/I/O error.

Functions:

- `scene_kind_name(kind)` / `scene_kind_parse(name)` — block kind names.
- `scene_ident_valid(s)` — `[A-Za-z_][A-Za-z0-9_-]*` check.
- `scene_key_valid(s)` — identifier or dotted `child.property`.
- `scene_diagnostic_line(file, d)` — `file:line:col: level [rule]: ...`.
- `scene_error_format(err, fallback_file)` — error with cause and remedy.
- `scene_prop(block, key)` — first property value.
- Typed getters: `scene_get_f32`, `scene_get_bool`, `scene_get_text`,
  `scene_get_ident`, `scene_get_tuple`, `scene_get_vec3`, `scene_get_vec2`,
  `scene_get_idents`.
- `scene_find(doc, id)` — named top-level block by id.
- `scene_parse(text)` — parse LF/CRLF/BOM text, preserving comments.
- `scene_write(doc)` — canonical writer; byte-identical round-trip for
  canonical files, comments included.
- `scene_load_file(path)` / `scene_save_file(doc, path)` — filesystem I/O
  (atomic save) with typed errors.
- `scene_value_parse(text)` — parse one property value using the scene value
  grammar.
- `scene_row_points(block)` — row sample points from `from`/`to`/`spacing`
  (capped at 4096 points); pure helper shared by plan resolution and
  `scene_expand_rows`.

## Reversible editing (`sang.scene.ops`, `sang/scene/ops/scene_ops.blood`)

- `SceneOp` (defined in `sang.scene`) — `Add { block }`, `Remove { id }`,
  `Move { id, dx, dy, dz }`, `MoveTo { id, x, y, z }`,
  `Rotate { id, delta_deg }`, `Scale { id, scale }`,
  `Duplicate { id, new_id }`, `SetProperty { id, key, value }`,
  `SetBlockProperty { kind, key, value }` (edits the unnamed singleton
  `ambient`/`world` block, creating it when absent), `UnsetProperty { id, key }`,
  `Rename { id, new_id }` (rewrites references, including note targets).
- `SceneHistory { present, past, future }` — snapshot undo/redo.
- `scene_history_new(doc)`, `scene_can_undo(h)`, `scene_can_redo(h)`,
  `scene_undo(mut h)`, `scene_redo(mut h)`.
- `scene_edit(mut h, op)` — one undoable operation.
- `scene_apply(doc, op)` — pure document transform.
- `scene_apply_batch(doc, ops)` — apply operations, returning the new doc only
  when all succeed.
- `scene_edit_batch(mut h, ops)` — apply a batch as one undoable step.
- `scene_block_new(kind, id)` — empty block.
- `scene_block_set`, `scene_block_unset`, `scene_block_set_free`,
  `scene_block_unset_free`, `scene_block_set_override`,
  `scene_block_unset_override` — property and nested block helpers.
- `scene_id_exists(doc, id)` — top-level id lookup.
- `scene_expand_rows(scene)` — materialize `row` blocks into ordinary instance
  blocks with stable ids `<row>_1`, `<row>_2`, ...

- `scene_touched_blocks(before, after)` -> `Vec<SceneTouchedBlock>`
  (`{ id, kind, change, properties }`): added, removed and modified top-level
  blocks with their changed property keys, matching id-less blocks (ambient,
  world) by kind; `scene_block_same` and `scene_value_same` are the
  deep-equality helpers behind it.

## Check and repairs (`sang.scene.check`, `sang/scene/check/scene_check.blood`)

- `SceneCheckReport { findings, errors, warnings, exceptions_used,
  triangles, lights }`.
- `SCENE_FIXTURE_RADIUS` (2 m), `SCENE_GROUND_TOLERANCE` (0.05 m),
  `SCENE_OVERLAP_TOLERANCE` (0.25 m).
- `scene_check(scene, base_dir)` — schema, model/clip files and every rule
  (`duplicate_id`, `unknown_reference`, `model_missing`, `model_invalid`,
  `clip_missing`, `invalid_property`, `invalid_exception`,
  `prefab_override_orphan`, `water_unretained`, `halo_without_light`,
  `halo_without_source`, and warnings `floating_object`, `sunk_object`,
  `overlap`, `light_without_fixture`, `suspicious_scale`, `outside_world`,
  `triangle_budget`, `light_budget`, `note_target_missing`). Notes also check
  their keys and types: `text` is required and non-empty, optional `target`
  (ident), `position` (vec3), `time` (non-negative float), `resolved` (bool),
  and no nested blocks. `note` blocks are ignored by plan resolution and the
  renderer. Motivated `exception` blocks suppress one rule for one id (or
  `scene`).
- `scene_check_fix_ops(report)` — repair operations in finding order.
- `scene_check_fixable_count(report)` — findings carrying a repair.

## Runtime plan (`sang.scene.runtime`, `sang/scene/runtime/scene_runtime.blood`)

- `SceneXform`, `SceneProjection { Ortho, Perspective }`, `SceneLightType
  { Directional, Point, Spot }`, `SceneShape { Box, Sphere, Capsule }`.
- `SceneModelFile { alias, path }`, `SceneMaterialPlan`, `SceneShapeType`,
  `SceneShapePlan`, `ScenePuddlePlan`, `SceneGroundPlan`,
  `SceneEnvCardPlan`.
- `SceneInstancePlan { id, source_id, model, position, yaw_deg, scale, clip,
  tint }`.
- `SceneLightPlan`, `SceneHaloPlan`, `SceneMarkerPlan`, `SceneColliderPlan`,
  `SceneWaterPlan { id, level, basin }`, `SceneBasinPlan
  { id, min, size, rim, floor }`, `SceneCameraPlan`.
- `SceneAmbient` (colors, fog, shadows including `shadow_target`,
  `shadow_distance`, `shadow_half_extents`, `shadow_near`, `shadow_far`,
  `shadow_bias`, `shadow_normal_offset`, bloom, `env_cards`) and
  `SceneWorld` settings with `scene_ambient_default()` and
  `scene_world_default()`.
- `SceneRuntimePlan { ambient, world, models, cameras, instances, lights,
  halos, markers, colliders, waters, basins, materials, ground, shapes }`.
- `SceneModelResource { alias, path, resource_id }`, `SceneModelFile
  { alias, path, lod }` with `SceneLodLevel { below_px, path }` (one declared
  screen-size LOD level; empty path = draw-nothing level), and
  `SceneLoadedModels { aliases, paths, model_ids, tex_ids, fingerprint,
  heights, bounds_lo, bounds_hi, emissive, casts_shadow, lod_below, lod_ids }`;
  heights and bounds are the union of the rest and joint boxes of each model
  (`sang.render.gpu_model_posed_bounds`), so a fully articulated model gets a
  finite height. `SceneStaticPrepared` lives in `sang.scene.render` (below): it owns its plan.
- `scene_plan(scene)` — resolve groups, prefab instances (with named
  overrides) and `row` rules into world-space plans.
- `scene_resolve_path(base_dir, rel)` and `scene_models_files(scene,
  base_dir)` — relative model paths; the latter returns `Result` and refuses
  invalid lod declarations.
- `scene_loaded_model_id(loaded, alias)` — GPU model id for a loaded alias.
- `scene_loaded_model_index(loaded, alias)` — index of a loaded alias in the
  loaded arrays.
- `scene_model_lod_levels(block)` — LOD levels declared by the lod property
  of a model block, as `Result`: a list of [below_px, path] pairs with finite,
  strictly positive, strictly decreasing thresholds; an invalid declaration is
  refused with a typed `SceneError` (kind `lod_schema` or `lod_thresholds`) instead
  of being skipped. `scene_models_files(scene, base_dir)` and `scene_plan(scene)`
  propagate that refusal.
- `scene_loaded_fingerprint(model_ids)` — FNV-1a content fingerprint of the GPU
  model ids; changes when a set is freed and reloaded, so a stale
  `SceneStaticPrepared` is refused at submission. `scene_loaded_content_fingerprint(loaded)`
  folds the base model ids then the declared LOD level ids one by one; the sync
  load path uses it, so a stale preparation is refused even when only a level
  model changed.
- Plan resolution and paths stay pure in this package; conversions, model
  loading and submission live in `sang.scene.render` below.

## Conversions, model loading and shared render path (`sang.scene.render`, `sang/scene/render/`)

- Conversions: `scene_instance_transform(inst)` -> `ModelTransform`,
  `scene_light_gpu(light)` -> `GpuLight`, `scene_halo_sprite(halo)` ->
  `FxSprite`, `scene_camera_ortho(cam)` -> `OrthoCamera`,
  `scene_camera_perspective(cam)` -> `Camera`.
- Synchronous model loading: `scene_load_models_sync(scene, base_dir)` loads
  and materializes through `sang.render.resource_load_sync`;
  `scene_loaded_models_free(loaded)` frees models and textures.
- Static decor submission is prepared once at load: `scene_prepare_static(move
  plan, loaded)` takes ownership of the plan, resolves every instance model
  alias to its GPU id, precomputes the model matrices, stores the tints and
  a `SceneShadowPrepared` (caster index, light view-projection with its
  bounds, bias params — all derived from the plan alone) in a
  `SceneStaticPrepared` whose fields are private to this package.
  `scene_shadow_caster(plan)` is the pure plan query behind it: the index of
  the first directional light, the shadow caster. The plan is read through
  `scene_prepared_plan(prepared)` (a read-only view) and taken back to be
  modified with `scene_prepared_take_plan(prepared)`, which consumes the
  preparation; prepare again afterwards. `scene_submit_static(prepared,
  loaded)` takes no plan parameter, so a stale plan cannot be submitted at
  all; it returns `Result<(), StaticSubmitError>`: `StaleModels` when the
  loaded models changed (fingerprint check), `GpuRefused` on GPU rejection.
  `scene_render_begin(..., shadow)` reuses the prepared shadow data when the
  caller passes `Option.Some` (`scene_prepared_shadow(prepared)`) and
  recomputes it per frame only for `Option.None` callers (cinematics, whose
  plan changes every frame). What still depends on the frame: the camera, the
  light table (animated by the caller) and the visual time.
- Registry-backed helpers live here since V1.9: `scene_models_request(scene,
  base_dir, mut registry, request_channel)` (through
  `sang.core.resources.resource_request`) and `scene_models_gpu_id(registry,
  handle)`.
- C ABI hook: `GPU_HOOK_ABI` and `gpu_render_window(...)` (namespace
  `sang.scene.render`) export `@export("sang_gpu_frame")` and wrap
  `sang.render.gpu_render_window` in `provide { sang.platform.gpu.GpuHostLive }` and references `WINDOW_PREPASS_ABI` so the window hook C object links with the GPU C object.
  `gpu_bridge.blood` in this package keeps `gpu_attach`/`gpu_detach`/
  `gpu_attached` wrappers and references `GPU_HOOK_ABI` and `WINDOW_PREPASS_ABI`.

- `SceneGroundMap { px, w, h, x0, z0, sx, sz }` and `scene_ground_map(plan)` —
  deterministic wetness/wear/slab map from the ground block and puddles.
- `SceneStage { ground_id, props_id }`, `scene_stage_upload(plan)` — builds and
  uploads fixed decor (ground + flat surfaces/dashes without shadow; boxes,
  cylinders and beams with shadow) from material/ground/shape blocks;
  `scene_stage_free(stage)`.
- `scene_render_lights(plan)` — base `GpuLight` table.
- `scene_render_configure(plan, camera, shadow_size)` — the one environment /
  occlusion / grade / reflections / fog / bloom configuration used by both
  `examples/street` and `sang scene render`.
- `scene_render_begin(plan, camera, width, height, shadow_size, lights,
  visual_time)` — per-frame camera, shadows, lights, ambient, exposure and
  clear state.
- `scene_render_submit_decor(plan, loaded, stage)` — submits stage models and
  scene instances; `scene_render_submit_fx(plan, extra_sprites, include_halos)`
  — submits scene halos and optional animated sprites in one additive batch.

- `scene_render_headless(doc, plan, base_dir, cam, width, height)` ->
  `Result<SceneHeadlessFrame, SceneHeadlessError>`: one camera on a headless
  surface with a tight BGRA8 readback plus counters;
  `SceneHeadlessFrame { pixels, width, height, camera_id, draws, triangles,
  bytes_static, instances, lights, halos, shapes }` and
  `SceneHeadlessError { stage, message, remedy }` naming the failing stage.

## Preview comparison (`sang.scene.preview`, `sang/scene/preview/`)

- `preview_run(base_doc, candidate_text, base_dir, temp_root, request)` — the
  shared preview operation behind the MCP `scene.propose` `preview` argument
  and `sang scene preview`: renders the base document and an isolated copy of
  the candidate (written as `candidate.scene` in `request.out_dir`, never the
  original file) through each requested camera with `scene_render_headless`,
  compares the frames and writes before/after/diff PNGs into `out_dir`.
  `temp_root` is the trusted system temp dir the output directory is created
  under (see `preview_write_file` for the component-by-component verification).
  Returns a `PreviewReport` whose `status` is `ok`, `unavailable` (no
  usable GPU) or `failed` (with `reason`); a non-ok status never
  invalidates the proposal. Needs
  `{ ui.WindowHost, sang.core.render_api.GpuHost, std.sys.Fs }`.
- `PreviewRequest { cameras, width, height, out_dir }` — empty `cameras`
  means every camera, capped at `PREVIEW_MAX_CAMERAS` (8); size bounds
  `PREVIEW_MIN_SIZE` (64), `PREVIEW_MAX_WIDTH` (1280),
  `PREVIEW_MAX_HEIGHT` (720), defaults `PREVIEW_DEFAULT_WIDTH` /
  `PREVIEW_DEFAULT_HEIGHT` (640x360).
- `preview_report_json(report)` — the JSON shape shared by MCP and CLI:
  status, reason, directory, size, per-camera `before_png`/`after_png`/
  `diff_png` paths with `changed_pixels`, `total_pixels`,
  `changed_ratio` and optional `bbox`, `budgets` (measured or
  `not_measured` with `reason`), `touched` blocks and the
  `diagnostics` delta.
- Report types: `PreviewError { status, message }`,
  `PreviewBudget { status, before, after, reason }`, `PreviewBudgets` (the
  six metrics), `PreviewCameraReport { id, width, height, before_png,
  after_png, diff_png, changed_pixels, total_pixels, box }`,
  `preview_budget_unmeasured(reason)` and `preview_empty_budgets(reason)`.
- Pure, GPU-free pieces: `ImageDiff { changed_pixels, total_pixels, box }`,
  `ImageDiffBox { x, y, width, height }`, `ImageDiffError { message }` and
  the `IMAGE_DIFF_DEFAULT_THRESHOLD` (0.1) weighted YIQ distance threshold; `image_diff_compare` / `image_diff_rgb` /
  `image_diff_bgra_to_rgb` (BGRA8 frame comparison: changed pixels, ratio,
  bounding box, magenta diff image), `preview_slug`, `preview_default_dir`,
  `preview_static_budgets`, `preview_findings_delta`, and
  `scene_touched_blocks` in `sang.scene.ops` for the touched-block listing.
- Directory safety: `preview_write_file(temp_root, dir, name, bytes)` writes one
  file atomically after re-verifying the whole chain. Under `temp_root` (the
  trusted system temp dir, itself never checked because it may legitimately be
  a symbolic link) each component is lstat-checked and created one at a time,
  outermost first: a symbolic link or an ordinary file at any component is
  refused with `failed` and a reason, never followed, and the file target is
  lstat-checked unconditionally just before the atomic write. Outside
  `temp_root` (an explicit `--out-dir`) every component of the path is
  verified the same way from the root down. `preview_slug` keeps only ASCII
  letters, digits, dot, dash and underscore ('/' becomes '--', any other byte
  '-'), strips leading dots and dashes so the result is never "." or "..",
  bounds the visible part to `PREVIEW_SLUG_MAX` (48) bytes, prefixes Windows
  reserved device names (`CON`, `PRN`, `AUX`, `NUL`, `COM1`..`COM9`, `LPT1`..`LPT9`, with any
  extension) with "_" and appends 8 hex characters of the SHA-256 of the
  original input, so two different scenes never share a directory after
  cleaning. Limit: the owner and permissions of existing directories are not
  verified (`std.sys.Stat` exposes no owner query and
  `std.sys.Fs.create_dir` takes no mode).
