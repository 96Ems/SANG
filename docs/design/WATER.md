# Water — design, comparison and choice

> **Current update (2026-12-29):** sections 1–10 record the original stylized
> v1 design. Section 11 describes the implemented Stylized/Realistic presets,
> planar scene targets and displaced mesh; it supersedes the v1 limits where they
> conflict.

Date: 2026-12-29. Original design notes for the water feature: beautiful and
very cheap water for lakes, sea, rivers and basins; no physical simulation —
shaders and animated textures; target GPU GTX 960.

## 1. Verified platform facts

Every claim below was checked in the source, not assumed.

| Question | Answer | Evidence |
|---|---|---|
| Compressed formats (BC5...) | Not exposed by SANG. The native format table maps exactly 8 codes: Undefined, RGBA8Unorm, RGBA8UnormSrgb, RGBA16Float, RGBA32Float, RGB10A2Unorm, RG11B10Ufloat, Depth32Float. No BC1/BC5, no RG8, no R8. | sang/platform/gpu/gpu_rhi.c:304-309 |
| Does wgpu-native support BC5? | Yes at API level: WGPUTextureFormat_BC5RGUnorm = 0x3A, BC5RGSnorm = 0x3B (and BC1...). But SANG never maps these codes and its upload path decodes PNG/JPEG to RGBA8 on the CPU; no CPU BC encoder exists. Using BC5 would mean extending the native table and writing a BC5 encoder — out of scope here. | wgpu-native webgpu.h:1075-1084, sang/platform/gpu/gpu_rhi.c:304 |
| Texture arrays | Supported and already used. GpuTextureDesc.layers, level_view(texture, layer, level), upload_texture_array(...) exist on the host service; the engine binds mat_tex: texture_2d_array<f32> (material layers) and volume textures. | sang/core/render_api/gpu_host.blood:159, sang/render/gpu_wgsl_env.blood:542, sang/render/gpu_lighting.blood:319 |
| Scene depth in a post-lighting (transparent) pass | Yes. The FX pass binds scene_depth: texture_depth_2d; the lighting pass binds gb_depth and reads it with textureLoad; the SSR pass ray-marches ssr_depth + ssr_hdr. hdr_color is RenderAttachment|TextureBinding|CopySrc. | sang/render/gpu_wgsl_fx.blood:41, sang/render/gpu_wgsl_lighting.blood:220,349, sang/render/gpu_wgsl_env.blood:725-726, docs/api/gpu-hdr.md |
| Environment reflections | Octahedral env map (env_oct_uv/env_oct_dir, seam below horizon), baked once per roughness level (6 mips), sampled by env_map_at(dir, rough); env_map_reflect adds ceiling parallax for flat ground. The module doc says the map gives metal, glass and water something to reflect. | sang/render/gpu_wgsl_env.blood (WGSL_ENV_OCT, WGSL_ENV_BAKE, WGSL_SURFACE), sang/render/gpu_surface.blood:1-16 |
| Screen-space reflections | Existing half-resolution ray march of the depth buffer, documented for water only (HDR alpha), orthographic view, added into hdr_color by fs_ssr_add with GPU_BLEND_ADD_BY_TARGET_ALPHA. Enabled by gpu_env_set_reflections(strength). | sang/render/gpu_wgsl_env.blood:711-793, sang/render/gpu_surface.blood:174 |
| Rain rings on water | rain_rings(p) WGSL fn (slope + crest) driven by gpu_env_set_rain(time, strength). | sang/render/gpu_wgsl_env.blood (WGSL_SURFACE), sang/render/gpu_surface.blood:164 |
| Existing water | Puddles only: ground map channel 0 = water level of the hollows, limited to below 0.3 m, w,h <= 2048; puddle mask from geometric normal + noise + wetness. | sang/render/gpu_surface.blood:125-147 |
| CPU ground height | ground_height_at(world, x, z, from_y) -> f32 (plus layer variant and GroundField). | sang/collision/solids.blood:1248-1254 |
| Opt-in pass precedent | Bloom: separate WGSL module + pipelines, disabled by default; without activation the deferred/shadow paths are strictly unchanged — same WGSL modules, pipelines, bind groups, uploads — proven byte-for-byte by SHA-256 in scripts/verify. | docs/api/gpu-effects.md |
| Fullscreen pass pattern | GpuGraph.screen_pipeline(layout, shader, entry, format, blend) + GpuCommands.fullscreen(target, color, pipeline, groups); blend modes GPU_BLEND_ADD, GPU_BLEND_PREMULTIPLIED, GPU_BLEND_OVER_KEEP_ALPHA, GPU_BLEND_ADD_BY_TARGET_ALPHA. | sang/render/gpu_graph.blood:259, sang/core/render_api/gpu_host.blood:251-256,360 |
| Frame chain (deferred) | shadow -> G-buffer -> occlusion -> lighting -> reflections -> FX -> bloom -> composite -> FXAA -> window. | sang/render/gpu_frame.blood:158-215 |

## 2. Options compared

Memory for a 256x256 RGBA8 texel set (4 B/texel). Water uploads currently use one level (levels: 1), so no mip chain is included:

| Option | Textures | Memory (256^2) | Fetches/px | Animation | Repetition |
|---|---|---|---|---|---|
| A. Flipbook 24 frames | 24 x 256^2 RGBA8 (2D array) | 6.0 MiB (one level) | 2 (array) + lerp | 12-24 fps stepped, lerped | low if frames differ, but cyclic |
| B. Two scrolling layers + flow map | 2 x 256^2 + 1 x 256^2 flow | 0.75 MiB (one level) | 3 + math | continuous, any fps | broken by 2 scales/speeds/directions + flow advection |
| C. Same as B in BC5 | — | 0.19 MB | 3 | continuous | same as B |
| D. Flipbook in BC5 | — | 1.5 MB | 2 | stepped | same as A |

C and D are not implementable today (fact table above): no BC5 in the SANG format
table, no CPU encoder. They are listed as future work only.

GPU cost per covered pixel: A is about 2 texture fetches + 1 lerp; B is about
3 fetches plus blending, Fresnel and flow advection. The implemented example uses
layers mode; flipbook remains an option, not a second measured mode in this pass.
The original v1 2560x1440 A/B measured 4.214 ms p95 with the pass disabled and 6.837 ms
with it enabled (+2.622 ms), using engine GPU timestamps on the reference GTX 960.
See docs/api/water.md for the method, repeat-run variation and memory budget.

## 3. Chosen combination

B as default, A as an option mode, plus:

- two normal-map layers scrolling at different scales, speeds and directions (breaks tiling);
- flow map (RG = direction, B = speed) advecting the sample UVs — localized currents, rivers;
- Fresnel (Schlick, F0 = 0.02) mixing refraction and reflection;
- reflection = octahedral env map at roughness-driven mip (env_map_at) + a localized, stylized sun trail with advected glitter;
- refraction = hdr_color sampled at UV offset by the perturbed normal, scaled by 1/thickness;
- color by depth: thickness = water level - scene surface height (reconstructed from gb_depth), shallow->deep color mix with absorption;
- shore foam: a thin continuous band where thickness < foam width; noise modulates intensity without breaking the line;
- current-aligned advected streaks make river direction readable in motion (stylized, not fluid simulation);
- caustics and rain-ring integration are not wired in v1 (honest limit);
- flipbook mode: 2D array texture, two adjacent frames lerped (option for cyclic authored frames; not benchmarked in this pass).

## 4. Architecture — screen-space water plane, opt-in pass

No water geometry: each zone is a horizontal plane at level over a rect (or disc).
A pixel is covered when the scene surface under it lies below level inside the
zone — exact for a horizontal plane under the engine's orthographic downward
camera (the SSR pass already assumes water is flat and the view orthographic).

```
G-buffer + depth -> lighting -> hdr_color --+--> water pass (reads hdr_color, gb_depth,
                                             |     env_map, normal maps, flow map, water uniform)
                                             |     -> water_tex (rgb, a = coverage)
                                             +--> water_add (fullscreen, GPU_BLEND_OVER_KEEP_ALPHA)
                                                    -> hdr_color (water composited)
reflections -> FX -> bloom -> composite -> FXAA -> window   (unchanged; they see water in hdr_color)
```

- Inserted in GpuGraph.deferred (`sang/render/gpu_frame.blood`) right after g.lighting_pass(...), before reflection_pass.
- Opt-in: gpu_water_set_enabled(true) + at least one zone. When off: no water pipelines, no water uploads, no water draws — the frame is byte-identical (same guarantee mechanism as bloom, verified by A/B SHA-256 captures in step 5).
- New code lives in `sang/render/gpu_water*.blood` (API, pure math, generators, GpuGraph.need_water/water_pass, tests) and `sang/render/gpu_wgsl_water.blood` (WGSL chunks). Shared files get small additive edits only: `sang/render/gpu_state.blood` (staged settings struct, renderer pass struct, scope/array/error constants), `sang/render/gpu_graph.blood` (graph field read/write), `sang/render/gpu_frame.blood` (one conditional call in the chain). `sang/platform/gpu/gpu_rhi.c` is not touched (all needed formats and commands exist).
- Water textures are created through the existing host service (GpuHost.texture/view/sampler/upload_texture) — no change to `sang/render/gpu_tex.blood`.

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
    pub swell_x: f32, pub swell_z: f32, pub swell_strength: f32
    pub current_x: f32, pub current_z: f32               // flow direction * speed (m/s)
    pub reflection: f32, pub refraction: f32
    pub mode: u32              // WATER_MODE_LAYERS / WATER_MODE_FLIPBOOK
}
pub fn gpu_water_set_enabled(on: bool) needs { GpuHost }
pub fn gpu_water_set_zones(zones: [WaterZone]) -> bool needs { GpuHost }   // max WATER_ZONES_MAX
pub fn gpu_water_set_time(t: f32) needs { GpuHost }
pub fn gpu_water_info() -> GpuWaterInfo needs { GpuHost }
// generators (pure, no GPU): reproducible (seed) and cyclic (tileable)
pub fn water_normal_map(size: u64, seed: u32, strength: f32) -> Vec<u8>   // RGBA8, tileable
pub fn water_flow_map(size: u64, seed: u32, base_speed: f32) -> Vec<u8>
pub fn water_flipbook(frames: u64, size: u64, seed: u32, strength: f32) -> Vec<u8>       // frames x size^2 x 4
// pure mirrors of the WGSL math, unit-tested
pub fn water_fresnel(n_dot_v: f32, f0: f32) -> f32
pub fn water_depth_mix(thickness: f32, deep_distance: f32) -> f32
pub fn water_foam_factor(thickness: f32, foam_width: f32, noise: f32) -> f32
```

## 6. Normal maps: reproducible and cyclic

Generated in pure Blood from a fixed seed: sum of integer-frequency sinusoids plus
value-noise fbm whose lattice wraps on the texture (same wrapping hash as the
engine's mh/vnoise in WGSL_MAT_BAKE); heights are differentiated by wrapped central
differences into slopes, then encoded as RGBA8 normals (rgb = normalized normal, a = 255). Integer
frequencies make the map exactly tileable (cyclic); the seed makes it reproducible
(same bytes on every machine, pinned by a SHA-256 test). 256^2 default, 512^2
option. Two maps with different seeds/scales for the two layers; the flow map is
RG direction + B speed, also tileable; the flipbook is N phases of the same
generator (cyclic in time by construction).

## 7. Budget

- Textures (default mode B, 256^2, one level): 786,432 bytes. Flipbook option (24 frames): 6,291,456 bytes.
- Fullscreen target: follows the HDR G-buffer format; RGBA16F on the reference path = 8 bytes/pixel, 29,491,200 bytes at 2560x1440. It is created on the first active frame and reused on resize.
- Per frame when on: +2 fullscreen draws (water + add), one 1,088-byte uniform upload, 0 CPU simulation.
- Per covered pixel: ~6-9 texture fetches (hdr_color, depth, env_map, 2 normals, flow, optional extras) + ~40 ALU.
- When off: 0 water draws, 0 new water uploads, byte-identical frame.

## 8. Original v1 measurements and proofs (historical)

- examples/water renders the basin, river, expanse and neon night variant headless.
  The river GIF has 16 frames at 640x360 and is 661,592 bytes (< 3 MB).
- `./out/water --bench` measures the same expanse scene at 2560x1440, 8 warmup +
  40 frames per state, disabled then enabled. Final GPU total: p50 3.789 / 5.940 ms,
  p95 4.214 / 6.837 ms (off / on), 3 / 5 draws, period_ns = 1. The p95 delta is
  +2.622 ms; a repeat run gave 4.360 / 6.846 ms p95. No wall/CPU time is substituted.
- Byte-identity without water: the final `00_no_water.png` with the pass present but
  disabled and with `g.water_pass()?` temporarily removed both SHA-256 hash to
  `23702c204e10e4557711047e9af55269b4c92d57f9a05ce578be46a3262c99a7`; `cmp` returned 0.
- Memory numbers are allocation arithmetic from the actual descriptors (one level),
  not a driver heap reading; see docs/api/water.md.

## 9. Honest limits (v1)

- Horizontal plane per zone: no geometric wave displacement, no vertex animation; waves are normal-map shading only.
- Orthographic downward view assumed (the engine's iso camera); perspective or grazing angles show screen-space artifacts at silhouettes.
- Screen-space refraction: objects intersecting the surface show the classic depth-discontinuity artifacts; foam hides most of it.
- Reflections: env map, neon and sun only in v1; SSR scene reflections on water are an option (the SSR texture can be bound later).
- Caustics and rain-ring integration are not implemented in this pass.
- Zones are rects/discs, bounded count; no arbitrary polygons, no flowing mesh.
- HDR deferred path only; the forward path stays opaque and unchanged.
- BC5/RG8 formats: not available (see fact table); RGBA8 is the format.
- The fullscreen water target is a real memory cost (28.125 MiB at 1440p on RGBA16F).

## 10. Steps (one commit each)

1. This document. 2. `sang/render/gpu_water.blood`: API, pure math, generators + tests.
3. GPU pass: `sang/render/gpu_wgsl_water.blood`, GpuGraph.need_water/water_pass, minimal
shared edits + tests. 4. examples/water + captures + GIF. 5. Docs (api, README,
skill, CHANGELOG), limits, byte-identity, p95 GPU 1440p, memory.

## 11. Current update — open Stylized and Realistic presets

`WaterQuality.stylized()` retains the fullscreen cartoon path.
`WaterQuality.realistic()` enables a shared-plane planar reflection and a
separate below-water refraction render, a procedural displaced Gerstner grid,
two-phase Vlachos flow blending, irregular foam and open absorption/gain
controls. Every numeric field remains editable; the presets are constructors,
not shader constants. `Realistic` is an art-direction preset, not a photorealistic rendering mode; its current limits are listed below.

```
G-buffer + depth -> lighting -> planar reflection (mirrored VP, oblique clip,
                                      half-resolution color + depth, limited models)
                           -> planar refraction (main VP, below-water clip,
                                      independent color + depth)
                           -> water target (fullscreen Stylized shader, or
                                      procedural displaced Realistic mesh)
                           -> water_add -> hdr_color -> post/composite
```

The planar passes have dedicated frame uniforms and depth targets, so recorded
uploads cannot overwrite one another. Reflection UVs are projected with the
mirrored VP and distorted by the water normal. Invalid/empty reflection texels
use the environment map; empty refraction texels use the water body, never the
above-water sky. `gpu_model_set_planar_reflection(id, false)` excludes enclosing
terrain from the mirror without removing it from refraction.

The mesh is generated in the vertex shader from zone bounds and
`gerstner_grid`; no vertex buffer is required. It displaces X/Y/Z with the open
Gerstner wave and uses the analytic normal plus detail maps. The main depth is
not overwritten: coverage/thickness is evaluated at the zone reference plane,
and above-water scene points are rejected. This is real geometric displacement,
but not a fluid simulation or a multi-wave ocean.

Current limits: one shared planar level per frame, orthographic oblique
clipping, adjustable but limited reflection geometry, screen-space
disocclusion artifacts, and no caustics/rain rings. The example uses real
procedural rocks, posts, a bridge and emissive night panels; environment neon
cards are disabled for the night proof so the colored planar reflections, not
striped environment cards, carry the night lighting.

Final reference results (2026-12-29) are in [the water API](../api/water.md)
and [the changelog](../CHANGELOG.md): p95 is 5.192704 ms disabled, 8.026944 ms
Stylized and 8.283360 ms Realistic at 2560x1440 on the GTX 960. The current
no-water SHA-256 is `158fae76448cfab932e8c940e3b188a981e30ac666bbd0c01a426e596fb16ab1`;
the v1 hash in section 8 is historical. See the
[labeled comparison board](../images/water-comparison.png) and the two final
GIFs linked from the API.
