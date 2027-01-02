# Render package (sang.render)

Package `sang.render` (folder `sang/render/`, namespace `sang.render`,
`caps: []`, test_caps `.Fs`, no FFI) gathers the pure renderer extracted from
the transitional `sang` package in V1.6. It depends on `sang.core.base`,
`sang.core.input`, `sang.core.render_api` (GPU host contract),
`sang.assets.gltf`, `sang.assets.textures`, `math` and `ui` (for `ui.Color`
values in public tint parameters); it never depends on `sang.platform.gpu`.
Host GPU/glTF/texture tests live in `sang.host_tests` and provide
`sang.platform.gpu.GpuHostLive`.

## Renderer modules

- `gpu.blood`, `gpu_state.blood`, `gpu_graph.blood`, `gpu_frame.blood`,
  `gpu_models.blood`, `gpu_skin.blood`, `gpu_tex.blood`, `gpu_textures.blood`,
  `gpu_geometry.blood`, `gpu_lighting.blood`, `gpu_shadow.blood` /
  `gpu_pcss.blood`, `gpu_env.blood`, `gpu_bloom.blood`,
  `gpu_post.blood`, `gpu_effects.blood`, `gpu_fx.blood`, `gpu_hdr.blood`,
  `gpu_timing.blood`, `gpu_clip.blood`, `gpu_surface.blood`,
  `gpu_values.blood`, `gpu_water*.blood`, `gpu_wgsl_*.blood`, `hdr_math.blood`
  and `hdr_loop.blood` keep their public names with the `sang.render.`
  namespace.
- Cameras and instance transforms moved with the renderer:
  `camera.blood`, `ortho_camera.blood`, `orbit_camera.blood` and
  `model_transform.blood` (types `Camera`, `OrthoCamera`, `OrbitCamera`,
  `ModelTransform` and their helpers).
- `lod.blood` holds the screen-size LOD selection core (pure, no GPU):
  `lod_px_per_meter_ortho`, `lod_px_per_meter_perspective`, `lod_projected_px`
  and `lod_select`. The level choice is driven by the projected height on
  screen with hysteresis; under an orthographic camera (isometric games) the
  projected size does not depend on the distance, only on the world size and
  the zoom. Refs #3 point 18.
- Screen-size LOD submission integration (sang.scene.render,
  scene_render_glue.blood): model blocks declare levels with the lod property
  (list of [below_px, path] pairs, thresholds strictly decreasing, empty path
  = draw-nothing level), validated by sang.scene.check (rules lod_schema,
  lod_thresholds, lod_missing, lod_invalid, lod_skeleton, plus the lod_bounds_differ
  warning when a level box differs from the base box by more than 10 % on an axis).
  scene_submit_static_lod and scene_render_submit_decor_lod choose the level
  per instance from its projected height before submission, so the shadow pass
  and the color pass draw the same level (the choice precedes GpuGraph.gather).
  The caller owns the per-instance hysteresis state (SceneLodState, built with
  scene_lod_fresh_state and synced at each submission: BadLodState on a count
  mismatch, reset to the sentinel SCENE_LOD_FRESH = immediate choice on camera
  cut when the instance list changed), chooses with
  scene_lod_choose, applies the draw-nothing skip rule with scene_lod_skip_ok (flags struct SceneLodSkipFlags)
  (skip only when no shadow is cast, no emissive material and no attached
  light; a directional light has no position and attaches nothing) and the
  coarsest-drawn fallback with scene_lod_level_model. A projected
  size that is not strictly positive (empty or invalid bounds, degenerate
  camera, NaN) keeps the most detailed level, so an instance is never coarsened
  or removed on a bad bound.
  gpu_model_casts_shadow snapshots the no-shadow flag for the skip rule, and
  SyncLoad carries bounds_rest, bounds_joints and has_emissive: the projected
  height and the skip-rule box come from gpu_model_posed_bounds, the union of
  the rest box and the joint boxes posed by the palette, so a fully articulated
  model (empty rest box) still gets a finite height. Option off by default:
  without the lod submission path the image is byte-identical. Refs #3 point 18.
- V1.I additions: `glb_gpu.blood` (`glb_upload_material_textures` GPU upload
  adapter over `GpuHost`), `glb_render.blood` (GLB triangle submission,
  software rasterizer `rasterize_triangles_rgb`, `render_rigged_scene_png`,
  `load_model_result*`, `model_camera`), `mesh.blood` (`CubeTri`, `CUBE_*`,
  `cube_mesh`) and `mouse_host.blood` (host mouse adapters, window polling and
  orthographic picking).
- `resource_loader.blood` holds the synchronous model load pipeline moved from
  `resources.blood` in V1.7: constants `RES_REQ_STOP`, `RES_REQ_MODEL`,
  `RES_REQUESTED`, `RES_READY`, `RES_SENDING`, `RES_ACTIVE`, `RES_ERROR`,
  `RES_RELEASED`, `RES_ERR_NONE`, `RES_ERR_IO`, `RES_ERR_GLB`,
  `RES_ERR_DECODE`, `RES_ERR_GPU`, `RES_ERR_CANCELLED`, `RES_NO_CUR`; structs
  `ResourceRequest`, `PendingTexture`, `ResourceResult`, `SyncLoad`; functions
  `resource_load_one(request)`, `resource_load_sync(path, id, base_level)` and
  `res_assign_slots(move data)`. `ResourceRequest` and `ResourceResult` carry a
  `generation` field: the registry stamps each emission, the worker echoes it,
  and the accept path drops results of superseded emissions.
  `ResourceRequest` also carries `base_level` (0 = full quality, the default):
  the loader skips the first mip levels of every texture, bounded by each
  chain, and the staged chain is the exact byte tail of the full one, so level 0
  stays bit-identical. `PendingTexture` also keeps the source dimensions of
  the full chain (`src_width`, `src_height`, `src_levels`, set before the
  truncation, 0 when unknown): the residency quality policy projects the exact
  chain size of every level from them (review B4). The async
  `ResourceRegistry` in `sang.core.resources` drives the same loader.
- `proc_batch.blood` holds the CPU triangle batcher moved from
  `procgen_surface.blood`: `ProcBucket`, `ProcBatch`, `proc_batch_new`,
  `proc_batch_material`, `proc_batch_quad`, `proc_frame_point`,
  `proc_batch_rect`, `proc_batch_box`, `proc_batch_beam`, `proc_batch_disc`,
  `proc_batch_blob`, `proc_batch_ring`, `proc_batch_cylinder`,
  `proc_batch_dashes`, `proc_batch_vertex_count`, `proc_batch_triangle_count`,
  `proc_batch_scene` and `proc_batch_split`. Hash helpers live in
  `sang.core.base`.
- The C pre-pass hook export moved to `sang.scene.render`
  (`sang/scene/render/gpu_hook.blood`, `GPU_HOOK_ABI`, `gpu_render_window`);
  the `sang/scene/render/gpu_bridge.blood` file (package `sang.scene.render`)
  keeps the historical `gpu_attach`, `gpu_detach`, `gpu_attached` wrappers and
  the `WINDOW_PREPASS_ABI` / `GPU_HOOK_ABI` link anchors. Tests inside
  `sang.render` are pure or file-backed (`hdr_math_tests`, `hdr_loop_tests`,
  `camera_tests`, `ortho_camera_tests`, `model_transform_tests`,
  `glb_render_tests`, `orbit_camera_tests`, `mouse_pick_tests`, 51 tests); the
  moved engine conversion test lives in `sang.scene.render`.

## Test and adapter helpers public in sang.render

`gpu_id`, `gpu_id_slot`, `gpu_next_generation`, `gpu_model_material_none`,
`gpu_skin_vertex_none`, `gpu_read_instances`, `gpu_read_palettes`,
`gpu_scene` and `mat4_cols` are pure helpers made public so the host GPU tests
in `sang.host_tests` and the renderer adapters use the same implementation.
