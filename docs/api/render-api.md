# Render API and platform GPU/window contracts

V1.5 split the GPU host contracts and the native GPU/window layer out of the `sang` package (removed in V1.I):

- `sang.core.render_api` (`sang/core/render_api/`, `caps: []`, deps `sang.core.platform_api` and `math`): pure contracts, no FFI and no wgpu dependency. It owns the `GpuHost` service, descriptors, state/uniform layout structs, `GpuCommands`, format/buffer constants and the `GpuBounds`/`GpuPipelineDesc` helpers.
- `sang.platform.gpu` (`sang/platform/gpu/`, `caps: []`, deps `sang.core.platform_api`, `sang.core.render_api` and `math`; FFI `sang_gpu_*`): the wgpu-native execution layer `gpu_rhi.c`, the extern service `GpuHostC` and the layer `GpuHostLive` implementing `sang.core.render_api.GpuHost`.
- `sang.platform.window` (`sang/platform/window/`, `caps: []`, dep `ui` with `allow_ffi`; FFI `sang_window_*`): the window pre-pass hook C files `gpu_window.h`, `gpu_window_linux.c`, `gpu_window_win.c`, `gpu_window_none.c` and `WINDOW_PREPASS_ABI`.
- `sang.platform.input` (`sang/platform/input/`, `caps: []`, deps `sang.core.input` and `ui`; FFI `sang_gamepad_*`): the gamepad C host `gamepad_host.c`, `gamepad_linux.c`, `gamepad_win.c`, `gamepad_none.c`, `gamepad.h`; extern `GamepadHost` service and host input adapters.

Provide the GPU layer in tests and games: `provide { sang.platform.gpu.GpuHostLive }`. The `@export("sang_gpu_frame")` hook in `sang/scene/render/gpu_hook.blood` (package `sang.scene.render`) wraps its renderer call in that provide block; `sang/scene/render/gpu_bridge.blood` keeps the `gpu_attach`/`gpu_detach`/`gpu_attached` wrappers. The renderer modules live in the pure `sang.render` package (`sang/render/`, `docs/api/render.md`). Only `sang.platform.gpu` carries GPU FFI; `sang.render` depends only on the contracts, assets, math and `ui`.

## `GpuHost` contract

`sang.core.render_api.GpuHost` declares its host methods: window attach/detach/`dxc_ready` (1 when the shader compiler the backend needs is loadable, 0 when attaching would render incomplete frames), numbered host arrays (set/push/write/read of typed layouts, `array_live`), `rejection_to` (text of the last rejected creation), GPU object creation (buffers, textures, views, samplers, shaders, bind groups, pipelines, timestamps), uploads, command record/run and readback. `sang.platform.gpu.GpuHostC` maps every method to its `sang_gpu_*` C symbol; `GpuHostLive` forwards the contract to `GpuHostC`. No renderer decision is taken in the native layer.

## `GpuCommands`

`GpuCommands` builds the flat u32 command stream per frame: `begin`, `begin_over`, `begin_many`, `begin_keep_color_depth`, `end`, `pipeline`, `bind`, `vertices`, `indices`, `draw`, `draw_indexed`, `timestamp`, `resolve`, `compute` and `fullscreen`.

## Contract layout structs

Uniform, host-array, descriptor and renderer state layouts exposed by the contract (`@repr(C)` unless noted): `GpuBloomPass`, `GpuBloomPyramid`, `GpuBloomSettings`, `GpuBounds`, `GpuBox`, `GpuCommands`, `GpuCore`, `GpuCutoutPass`, `GpuCutoutSettings`, `GpuDeferred`, `GpuDepthTarget`, `GpuDevice`, `GpuEnv`, `GpuEnvBake`, `GpuEnvPass`, `GpuEnvSettings`, `GpuFrame`, `GpuFxPass`, `GpuFxSettings`, `GpuGbuffer`, `GpuInstance`, `GpuLight`, `GpuLighting`, `GpuMaterial`, `GpuModel`, `GpuModelMaterial`, `GpuPipelineDesc`, `GpuPostPass`, `GpuPostSettings`, `GpuReflections`, `GpuRenderer`, `GpuSamplerDesc`, `GpuScaling`, `GpuScene`, `GpuSession`, `GpuShadowPass`, `GpuShadowSettings`, `GpuShadowUniform`, `GpuSkinVertex`, `GpuSkinning`, `GpuStats`, `GpuTexture`, `GpuTextureDesc`, `GpuTexturing`, `GpuTiming`, `GpuU32x4`, `GpuVertex`, `GpuVolume`, `GpuVolumeBake`.

## Format and host constants

`GPU_BIND_DEPTH`, `GPU_BIND_SAMPLER`, `GPU_BIND_SAMPLER_COMPARE`, `GPU_BIND_SAMPLER_NEAREST`, `GPU_BIND_STORAGE`, `GPU_BIND_STORAGE_RW`, `GPU_BIND_TEXTURE`, `GPU_BIND_TEXTURE_ARRAY`, `GPU_BIND_TEXTURE_RAW`, `GPU_BIND_UNIFORM`, `GPU_BLEND_ADD`, `GPU_BLEND_ADD_BY_TARGET_ALPHA`, `GPU_BLEND_OVER_KEEP_ALPHA`, `GPU_BLEND_PREMULTIPLIED`, `GPU_BUF_COPY_SRC`, `GPU_BUF_INDEX`, `GPU_BUF_RESOLVE`, `GPU_BUF_STORAGE`, `GPU_BUF_UNIFORM`, `GPU_BUF_VERTEX`, `GPU_DEPTH_BEHIND`, `GPU_DEPTH_NONE`, `GPU_DEPTH_TEST`, `GPU_DEPTH_WRITE`, `GPU_FMT_DEPTH32F`, `GPU_FMT_RG11B10F`, `GPU_FMT_RG16F`, `GPU_FMT_RGB10A2`, `GPU_FMT_RGBA16F`, `GPU_FMT_RGBA32F`, `GPU_FMT_RGBA8`, `GPU_FMT_RGBA8_SRGB`, `GPU_IN_COMPUTE`, `GPU_IN_FRAGMENT`, `GPU_IN_VERTEX`, `GPU_TARGET`, `GPU_TEX_BINDING`, `GPU_TEX_COPY_DST`, `GPU_TEX_COPY_SRC`, `GPU_TEX_TARGET`, `GPU_VERTEX_F32`, `GPU_VERTEX_F32X2`, `GPU_VERTEX_F32X3`, `GPU_VERTEX_U32`, `GPU_WRAP_CLAMP`, `GPU_WRAP_MIRROR`, `GPU_WRAP_REPEAT`.

## Window hook

`sang.platform.window.WINDOW_PREPASS_ABI` is the pre-pass hook ABI version (1). `sang/scene/render/gpu_bridge.blood` references it from `gpu_attach` so the window hook C object links together with `sang/platform/gpu/gpu_rhi.c`; the two platform packages do not depend on each other.
