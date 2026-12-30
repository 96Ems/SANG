# Render package (sang.render)

Package `sang.render` (folder `sang/render/`, namespace `sang.render`,
`caps: []`, no FFI) gathers the pure renderer extracted from the transitional
`sang` package in V1.6. It depends only on `sang.core.base`,
`sang.core.render_api` (GPU host contract), `sang.assets.gltf`,
`sang.assets.textures`, `math` and `ui` (for `ui.Color` values in public tint
parameters); it never depends on `sang.platform.gpu`. Host GPU tests (`gpu_tests`, `gpu_graph_tests`,
`gpu_*_tests`) stay in `sang` and provide `sang.platform.gpu.GpuHostLive`.

## Renderer modules

- `gpu.blood`, `gpu_state.blood`, `gpu_graph.blood`, `gpu_frame.blood`,
  `gpu_models.blood`, `gpu_skin.blood`, `gpu_tex.blood`, `gpu_textures.blood`,
  `gpu_geometry.blood`, `gpu_lighting.blood`, `gpu_shadows.blood` (via
  `gpu_shadow.blood` / `gpu_pcss.blood`), `gpu_env.blood`, `gpu_bloom.blood`,
  `gpu_post.blood`, `gpu_effects.blood`, `gpu_fx.blood`, `gpu_hdr.blood`,
  `gpu_timing.blood`, `gpu_clip.blood`, `gpu_surface.blood`,
  `gpu_values.blood`, `gpu_water*.blood`, `gpu_wgsl_*.blood`, `hdr_math.blood`
  and `hdr_loop.blood` keep their public names with the `sang.render.`
  namespace.
- Cameras and instance transforms moved with the renderer:
  `camera.blood`, `ortho_camera.blood`, `orbit_camera.blood` and
  `model_transform.blood` (types `Camera`, `OrthoCamera`, `OrbitCamera`,
  `ModelTransform` and their helpers).
- `resource_loader.blood` holds the synchronous model load pipeline moved from
  `resources.blood` in V1.7: constants `RES_REQ_STOP`, `RES_REQ_MODEL`,
  `RES_REQUESTED`, `RES_READY`, `RES_SENDING`, `RES_ACTIVE`, `RES_ERROR`,
  `RES_RELEASED`, `RES_ERR_NONE`, `RES_ERR_IO`, `RES_ERR_GLB`,
  `RES_ERR_DECODE`, `RES_ERR_GPU`, `RES_ERR_CANCELLED`, `RES_NO_CUR`; structs
  `ResourceRequest`, `PendingTexture`, `ResourceResult`, `SyncLoad`; functions
  `resource_load_one(request)`, `resource_load_sync(path, id)` and
  `res_assign_slots(move data)`. The async `ResourceRegistry` in top-level
  `sang` drives the same loader.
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
  the top-level `sang/platform_bridge.blood` keeps the historical
  `sang.gpu_attach`, `sang.gpu_detach`, `sang.gpu_attached` wrappers and the
  `WINDOW_PREPASS_ABI` / `GPU_HOOK_ABI` link anchors. Tests inside `sang.render`
  are pure (`hdr_math_tests`, `hdr_loop_tests`, `camera_tests`,
  `ortho_camera_tests`, `model_transform_tests`, 31 tests); the moved engine
  conversion test lives in `sang.scene.render`.

## Test and adapter helpers public in sang.render

`gpu_id`, `gpu_id_slot`, `gpu_next_generation`, `gpu_model_material_none`,
`gpu_skin_vertex_none`, `gpu_read_instances`, `gpu_read_palettes`,
`gpu_scene` and `mat4_cols` are pure helpers made public so the GPU tests
kept in `sang` and the renderer adapters use the same implementation.
