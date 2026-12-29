# Scene module (`sang/scene*.blood`)

Pure scene document model, parser, canonical writer, validation, reversible
editing and runtime plan resolution. Only `scene_load_file`,
`scene_save_file`, `scene_check` and the loader helpers require services or
GPU; parsing, writing, editing and planning are pure and testable without a
graphics card. No existing simulation API depends on this module.

## Document model and format (`scene.blood`)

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
- `SceneDiagnostic { line, col, rule, level, target, message, remedy, fix }`
  — one finding; `fix` holds reversible operations.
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

## Reversible editing (`scene_ops.blood`)

- `SceneOp` — `Add { block }`, `Remove { id }`, `Move { id, dx, dy, dz }`,
  `MoveTo { id, x, y, z }`, `Rotate { id, delta_deg }`, `Scale { id, scale }`,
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
- `scene_value_parse(text)` — parse one property value.

## Check and repairs (`scene_check.blood`)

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

## Runtime plan and resources (`scene_runtime.blood`)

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
- `SceneModelResource { alias, path, resource_id }`,
  `SceneLoadedModels { aliases, paths, model_ids, tex_ids }`.
- `scene_plan(scene)` — resolve groups, prefab instances (with named
  overrides) and `row` rules into world-space plans.
- `scene_expand_rows(scene)` — materialize rows into ordinary instance blocks.
- Conversions: `scene_instance_transform(inst)` -> `ModelTransform`,
  `scene_light_gpu(light)` -> `GpuLight`, `scene_halo_sprite(halo)` ->
  `FxSprite`, `scene_camera_ortho(cam)` -> `OrthoCamera`,
  `scene_camera_perspective(cam)` -> `Camera`.
- `scene_resolve_path(base_dir, rel)` and `scene_models_files(scene,
  base_dir)` — relative model paths.
- Resource registry integration: `scene_models_request(scene, base_dir, mut
  registry, request_channel)` returns async handles through the existing
  `resource_request`; `scene_models_gpu_id(registry, handle)` reads the active
  GPU id; `scene_load_models_sync(scene, base_dir)` loads and materializes
  through `resource_load_sync`; `scene_loaded_model_id(loaded, alias)`;
  `scene_loaded_models_free(loaded)`; `scene_submit_static(plan, loaded)`
  submits every planned static instance.

## Shared scene render path (`scene_render.blood`)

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
