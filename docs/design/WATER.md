# Water — design, comparison and choice

Date: 2026-12-29. Branch water (worktree ~/Work/wt/sang-water), base develop @ b28c2d3.
Player notebook: ~/Work/blood-tmp/eau/CAHIER.md (2026-12-29): beautiful and very cheap
water for lakes, sea, rivers and basins; no physical simulation — shaders and animated
textures; target GPU GTX 960.

## 1. Verified platform facts

Every claim below was checked in the source at develop @ b28c2d3, not assumed.

| Question | Answer | Evidence |
|---|---|---|
| Compressed formats (BC5...) | Not exposed by SANG. The native format table maps exactly 8 codes: Undefined, RGBA8Unorm, RGBA8UnormSrgb, RGBA16Float, RGBA32Float, RGB10A2Unorm, RG11B10Ufloat, Depth32Float. No BC1/BC5, no RG8, no R8. | sang/gpu_rhi.c:304-309 |
| Does wgpu-native support BC5? | Yes at API level: WGPUTextureFormat_BC5RGUnorm = 0x3A, BC5RGSnorm = 0x3B (and BC1...). But SANG never maps these codes and its upload path decodes PNG/JPEG to RGBA8 on the CPU; no CPU BC encoder exists. Using BC5 would mean extending the native table and writing a BC5 encoder — out of scope here. | ~/.local/wgpu-native/include/webgpu/webgpu.h:1075-1084, sang/gpu_rhi.c:304 |
| Texture arrays | Supported and already used. GpuTextureDesc.layers, level_view(texture, layer, level), upload_texture_array(...) exist on the host service; the engine binds mat_tex: texture_2d_array<f32> (material layers) and volume textures. | sang/gpu_host.blood:159, sang/gpu_wgsl_env.blood:542, sang/gpu_lighting.blood:319 |
| Scene depth in a post-lighting (transparent) pass | Yes. The FX pass binds scene_depth: texture_depth_2d; the lighting pass binds gb_depth and reads it with textureLoad; the SSR pass ray-marches ssr_depth + ssr_hdr. hdr_color is RenderAttachment|TextureBinding|CopySrc. | sang/gpu_wgsl_fx.blood:41, sang/gpu_wgsl_lighting.blood:220,349, sang/gpu_wgsl_env.blood:725-726, docs/api/gpu-hdr.md |
| Environment reflections | Octahedral env map (env_oct_uv/env_oct_dir, seam below horizon), baked once per roughness level (6 mips), sampled by env_map_at(dir, rough); env_map_reflect adds ceiling parallax for flat ground. The module doc says the map gives metal, glass and water something to reflect. | sang/gpu_wgsl_env.blood (WGSL_ENV_OCT, WGSL_ENV_BAKE, WGSL_SURFACE), sang/gpu_surface.blood:1-16 |
| Screen-space reflections | Existing half-resolution ray march of the depth buffer, documented for water only (HDR alpha), orthographic view, added into hdr_color by fs_ssr_add with GPU_BLEND_ADD_BY_TARGET_ALPHA. Enabled by gpu_env_set_reflections(strength). | sang/gpu_wgsl_env.blood:711-793, sang/gpu_surface.blood:174 |
| Rain rings on water | rain_rings(p) WGSL fn (slope + crest) driven by gpu_env_set_rain(time, strength). | sang/gpu_wgsl_env.blood (WGSL_SURFACE), sang/gpu_surface.blood:164 |
| Existing water | Puddles only: ground map channel 0 = water level of the hollows, limited to below 0.3 m, w,h <= 2048; puddle mask from geometric normal + noise + wetness. | sang/gpu_surface.blood:125-147 |
| CPU ground height | ground_height_at(world, x, z, from_y) -> f32 (plus layer variant and GroundField). | sang/solids.blood:1248-1254 |
| Opt-in pass precedent | Bloom: separate WGSL module + pipelines, disabled by default; without activation the deferred/shadow paths are strictly unchanged — same WGSL modules, pipelines, bind groups, uploads — proven byte-for-byte by SHA-256 in scripts/verify. | docs/api/gpu-effects.md |
| Fullscreen pass pattern | GpuGraph.screen_pipeline(layout, shader, entry, format, blend) + GpuCommands.fullscreen(target, color, pipeline, groups); blend modes GPU_BLEND_ADD, GPU_BLEND_PREMULTIPLIED, GPU_BLEND_OVER_KEEP_ALPHA, GPU_BLEND_ADD_BY_TARGET_ALPHA. | sang/gpu_graph.blood:259, sang/gpu_host.blood:251-256,360 |
| Frame chain (deferred) | shadow -> G-buffer -> occlusion -> lighting -> reflections -> FX -> bloom -> composite -> FXAA -> window. | sang/gpu_frame.blood:158-215 |

## 2. Options compared

Memory for a 256x256 RGBA8 texel set (4 B/texel, +33% with a full mip chain):

| Option | Textures | Memory (256^2) | Fetches/px | Animation | Repetition |
|---|---|---|---|---|---|
| A. Flipbook 24 frames | 24 x 256^2 RGBA8 (2D array) | 6.0 MB (8.0 MB with mips) | 2 (array) + lerp | 12-24 fps stepped, lerped | low if frames differ, but cyclic |
| B. Two scrolling layers + flow map | 2 x 256^2 + 1 x 256^2 flow | 0.75 MB (1.0 MB with mips) | 3 + math | continuous, any fps | broken by 2 scales/speeds/directions + flow advection |
| C. Same as B in BC5 | — | 0.19 MB | 3 | continuous | same as B |
| D. Flipbook in BC5 | — | 1.5 MB | 2 | stepped | same as A |

C and D are not implementable today (fact table above): no BC5 in the SANG format
table, no CPU encoder. They are listed as future work only.

GPU cost per covered pixel (estimates, to be measured in step 5): A is about
2 texture fetches + 1 lerp; B is about 3 fetches + ~20 ALU (blend, Fresnel, flow
advect). On a GTX 960 at 2560x1440 both are a few ms at most for a fullscreen
pass; B wins on memory by 8x and animates continuously; A wins slightly on fetch
count. The memory hypothesis is confirmed by arithmetic; the GPU delta is small
and will be measured with both modes implemented (the shader takes a mode flag;
the example renders both and the GPU timestamps are compared).

## 3. Chosen combination

B as default, A as an option mode, plus:

- two normal-map layers scrolling at different scales, speeds and directions (breaks tiling);
- flow map (RG = direction, B = speed) advecting the sample UVs — localized currents, rivers;
- Fresnel (Schlick, F0 = 0.02) mixing refraction and reflection;
- reflection = octahedral env map at roughness-driven mip (env_map_at) + sun specular (GGX, directional light);
- refraction = hdr_color sampled at UV offset by the perturbed normal, scaled by 1/thickness;
- color by depth: thickness = water level - scene surface height (reconstructed from gb_depth), shallow->deep color mix with absorption;
- shore foam: band where thickness < foam width, modulated by noise and wave crests;
- rain rings reused on the water surface (existing rain_rings);
- caustics: option, fake screen-space pattern added to the refracted sample (honest limit: not a light-transport caustic);
- flipbook mode: 2D array texture, two adjacent frames lerped (option, for the A/B measurement).

## 4. Architecture — screen-space water plane, opt-in pass

No water geometry: each zone is a horizontal plane at level over a rect (or disc).
A pixel is covered when the scene surface under it lies below level inside the
zone — exact for a horizontal plane under the engine's orthographic downward
camera (the SSR pass already assumes water is flat and the view orthographic).

```
G-buffer + depth -> lighting -> hdr_color --+--> water pass (reads hdr_color, gb_depth,
                                             |     env_map, normal maps, flow map, water uniform)
                                             |     -> water_tex (premultiplied rgb, a = coverage)
                                             +--> water_add (fullscreen, GPU_BLEND_PREMULTIPLIED)
                                                    -> hdr_color (water composited)
reflections -> FX -> bloom -> composite -> FXAA -> window   (unchanged; they see water in hdr_color)
```

- Inserted in GpuGraph.deferred (sang/gpu_frame.blood:158) right after g.lighting_pass(...), before reflection_pass.
- Opt-in: gpu_water_set_enabled(true) + at least one zone. When off: no water pipelines, no water uploads, no water draws — the frame is byte-identical (same guarantee mechanism as bloom, verified by A/B SHA-256 captures in step 5).
- New code lives in sang/gpu_water*.blood (API, pure math, generators, GpuGraph.need_water/water_pass, tests) and sang/gpu_wgsl_water.blood (WGSL chunks). Shared files get small additive edits only: gpu_state.blood (staged settings struct, renderer pass struct, scope/array/error constants), gpu_graph.blood (graph field read/write), gpu_frame.blood (one conditional call in the chain). gpu_rhi.c is not touched (all needed formats and commands exist).
- Water textures are created through the existing host service (GpuHost.texture/view/sampler/upload_texture) — no change to gpu_tex.blood.

## 5. Public API sketch (step 2)

```blood
pub struct WaterZone {          // one horizontal water plane
    pub shape: u32             // WATER_SHAPE_RECT / WATER_SHAPE_DISC
    pub x0: f32, pub z0: f32, pub x1: f32, pub z1: f32   // rect, or center+radius in x0,z0,x1
    pub level: f32             // water surface height (m)
    pub shallow: math.Vec3     // color at thickness 0
    pub deep: math.Vec3        // color at thickness >= deep_distance
    pub deep_distance: f32
    pub foam: math.Vec3, pub foam_width: f32
    pub wave_scale: f32, pub wave_speed: f32, pub wave_strength: f32
    pub current_x: f32, pub current_z: f32               // flow direction * speed (m/s)
    pub normal_strength: f32, pub reflection: f32, pub refraction: f32
    pub mode: u32              // WATER_MODE_LAYERS / WATER_MODE_FLIPBOOK
}
pub fn gpu_water_set_enabled(on: bool) needs { GpuHost }
pub fn gpu_water_set_zones(zones: [WaterZone]) -> bool needs { GpuHost }   // max WATER_ZONES_MAX
pub fn gpu_water_set_time(t: f32) needs { GpuHost }
pub fn gpu_water_info() -> GpuWaterInfo needs { GpuHost }
// generators (pure, no GPU): reproducible (seed) and cyclic (tileable)
pub fn water_normal_map(size: u64, seed: u32, strength: f32) -> Vec<u8>   // RGBA8, tileable
pub fn water_flow_map(size: u64, seed: u32) -> Vec<u8>
pub fn water_flipbook(frames: u64, size: u64, seed: u32) -> Vec<u8>       // frames x size^2 x 4
// pure mirrors of the WGSL math, unit-tested
pub fn water_fresnel(n_dot_v: f32, f0: f32) -> f32
pub fn water_depth_mix(thickness: f32, deep_distance: f32) -> f32
pub fn water_foam_factor(thickness: f32, foam_width: f32, noise: f32) -> f32
```

## 6. Normal maps: reproducible and cyclic

Generated in pure Blood from a fixed seed: sum of integer-frequency sinusoids plus
value-noise fbm whose lattice wraps on the texture (same wrapping hash as the
engine's mh/vnoise in WGSL_MAT_BAKE); heights are differentiated analytically into
slopes, then encoded as RGBA8 normals (xy = slope, z rebuilt, w = 255). Integer
frequencies make the map exactly tileable (cyclic); the seed makes it reproducible
(same bytes on every machine, pinned by a SHA-256 test). 256^2 default, 512^2
option. Two maps with different seeds/scales for the two layers; the flow map is
RG direction + B speed, also tileable; the flipbook is N phases of the same
generator (cyclic in time by construction).

## 7. Budget

- Textures (default mode B, 256^2, with mips): ~1.0 MB GPU. Flipbook option (24 frames): ~8.0 MB.
- Per frame when on: +2 fullscreen draws (water + add), one uniform upload (< 1 KB), 0 CPU simulation.
- Per covered pixel: ~6-9 texture fetches (hdr_color, depth, env_map, 2 normals, flow, optional extras) + ~40 ALU.
- When off: 0 draws, 0 bytes, byte-identical frame.

## 8. Measurement plan (steps 4-5)

- examples/water renders three scenes (basin with relief bottom, river with current,
  large expanse) headless, in both modes (layers / flipbook), captures PNGs and
  prints GPU timestamps; p95 GPU at 2560x1440 with water on/off compared on the
  same scene; texture memory counted from the uploaded byte counts.
- Byte-identity without water: A/B SHA-256 of captures with the flag off vs develop
  (same mechanism as scripts/verify for bloom/textures).
- GIF ~640 px, < 3 MB, assembled with magick from the captures, stored in docs/images/.

## 9. Honest limits (v1)

- Horizontal plane per zone: no geometric wave displacement, no vertex animation; waves are normal-map shading only.
- Orthographic downward view assumed (the engine's iso camera); perspective or grazing angles show screen-space artifacts at silhouettes.
- Screen-space refraction: objects intersecting the surface show the classic depth-discontinuity artifacts; foam hides most of it.
- Reflections: env map + sun only in v1; SSR scene reflections on water are an option (the SSR texture can be bound later).
- Caustics are a fake screen-space pattern, not light transport.
- Zones are rects/discs, bounded count; no arbitrary polygons, no flowing mesh.
- HDR deferred path only; the forward path stays opaque and unchanged.
- BC5/RG8 formats: not available (see fact table); RGBA8 is the format.

## 10. Steps (one commit each)

1. This document. 2. sang/gpu_water.blood: API, pure math, generators + tests.
3. GPU pass: sang/gpu_wgsl_water.blood, GpuGraph.need_water/water_pass, minimal
shared edits + tests. 4. examples/water + captures + GIF. 5. Docs (api, README,
skill, CHANGELOG), limits, byte-identity, p95 GPU 1440p, memory.
