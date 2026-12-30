# Render package (sang.render)

Package `sang.render` (folder `sang/render/`, namespace `sang.render`,
`caps: []`, no FFI) gathers the pure renderer extracted from the transitional
`sang` package in V1.6. It depends only on `sang.core.render_api` (GPU host
contract), `sang.assets.gltf`, `sang.assets.textures`, `math` and `ui` (for
`ui.Color` values in public tint parameters); it never depends on
`sang.platform.gpu`. Host GPU tests (`gpu_tests`, `gpu_graph_tests`,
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
- The C pre-pass hook and the attach wrappers stay in the top-level
  transitional `sang` package (`sang/platform_bridge.blood`): `sang.gpu_attach`,
  `sang.gpu_detach`, `sang.gpu_attached` and the `@export("sang_gpu_frame")`
  hook wrap `sang.render.*` and provide `sang.platform.gpu.GpuHostLive`.
  Tests inside `sang.render` are pure (`hdr_math_tests`,
  `hdr_loop_tests`, `camera_tests`, `ortho_camera_tests`,
  `model_transform_tests`, 31 tests).

## Test and adapter helpers public in sang.render

`gpu_id`, `gpu_id_slot`, `gpu_next_generation`, `gpu_model_material_none`,
`gpu_skin_vertex_none`, `gpu_read_instances`, `gpu_read_palettes`,
`gpu_scene` and `mat4_cols` are pure helpers made public so the GPU tests
kept in `sang` and the renderer adapters use the same implementation.
