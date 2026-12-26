# GPU Effects

Bloom, environment lighting, post-processing, transparent effects, and
textures.

## Bloom — `gpu_bloom.blood`

HDR bloom in the pre-pass. Classic or pyramid (5-level) quality.

| Item | Signature |
|---|---|
| `gpu_bloom_set_enabled` | `(bool)` |
| `gpu_bloom_set_params` | `(threshold, knee, intensity)` — defaults 1.0 / 0.5 / 1.0 |
| `gpu_bloom_set_quality` | `(classic \| pyramid)` |
| `gpu_bloom_set_radius` | `(f32)` — pyramid tap radius [0.25, 4], default 1.0 |

Constants: `BLOOM_QUALITY_CLASSIC`, `BLOOM_QUALITY_PYRAMID`,
`BLOOM_RADIUS_MIN`, `BLOOM_RADIUS_MAX`, `BLOOM_PYR_RADIUS_MIN`,
`BLOOM_PYR_RADIUS_MAX`, `BLOOM_W0`..`BLOOM_W4` (pyramid weights).

## Environment lighting — `gpu_env.blood`

Analytical IBL (sky/horizon/ground), procedural triplanar detail,
distance and height fog.

| Item | Signature |
|---|---|
| `gpu_env_set_enabled` | `(bool)` |
| `gpu_env_set_sky` | `(top_color, horizon_color, ground_color: Vec3, intensity: f32)` |
| `gpu_env_set_neon` | `(color: Vec3, intensity: f32)` — analytical neon band |
| `gpu_env_set_detail` | `(scale: f32)` — procedural triplanar detail |
| `gpu_env_set_wetness` | `(f32)` — puddles on up-facing surfaces |
| `gpu_env_set_fog` | `(color: Vec3, density: f32, height_falloff: f32)` |
| `gpu_env_set_view_dir` | `(Vec3)` — for fog focus |

## Post-processing — `gpu_post.blood`

| Item | Signature |
|---|---|
| `gpu_post_set_ssao` | `(enabled: bool, radius: f32, intensity: f32, bias: f32)` — half-resolution SSAO |
| `gpu_post_set_fxaa` | `(enabled: bool, threshold: f32, subpix: f32)` |
| `gpu_post_set_grade` | `(enabled: bool, contrast: f32, saturation: f32, vignette: f32)` |
| `gpu_post_set_dither` | `(enabled: bool, strength: f32)` — anti-banding |

SSAO affects ambient/IBL only. FXAA runs after tonemap before UI.

## Transparent effects — `gpu_fx.blood`

Transparent decals, ribbons, sprites, occlusion cutout (see-through
walls), and X-ray silhouettes.

| Item | Signature |
|---|---|
| `gpu_fx_set_cutout` | `(center: Vec3, radius_px: f32, softness_px: f32)` — occlusion cutout |
| `gpu_fx_set_cutout_material` | `(material_index: u32, enabled: bool)` — opt-in per material |
| `gpu_fx_set_cutout_enabled` | `(bool)` — per frame |
| `gpu_fx_set_silhouette` | `(center: Vec3, inner: f32, outer: f32, color: Vec3, alpha: f32)` — X-ray ring |
| `gpu_fx_set_silhouette_enabled` | `(bool)` — per frame |
| `gpu_fx_submit_sprites` | `([FxSprite], additive: bool) -> bool` |
| `gpu_fx_submit_ribbons` | `([FxRibbon], additive: bool) -> bool` |
| `gpu_fx_submit_decals` | `([FxDecal], additive: bool) -> bool` |
| `gpu_fx_set_orthographic` | `(bool)` |
| `gpu_fx_set_soft_distance` | `(f32)` — soft particle fade distance |
| `gpu_fx_set_decal_offset` | `(f32)` — decal depth offset |
| `gpu_fx_set_camera` | `(view_dir: Vec3)` — for billboards |

Fixed order in the FX pass: premultiplied (decals -> ribbons -> sprites)
then additive (decals -> ribbons -> sprites) then silhouette.

Cutout: static geometry only, never skinned, never shadow pass, ground
never cut by default. Ordered Bayer 4x4 dithering, radius/softness in
pixels, single focus, fragments in front of focus only. Silhouette =
additive billboard ring visible only on occluded areas.

Strict validation: non-finite/out-of-bounds -> entire batch rejected
(`BAD_ARG`); budget exceeded -> entire batch rejected + `FX_CAPACITY` +
`overflow++`.

7 WGSL shapes without texture; `fbm2` 2 octaves, 1D noise for
flame/lightning; fast deterministic hash (exact CPU Blood mirror).

### Per-instance effects on static models

`gpu_submit_static_instance_fx` — per-instance effects (tint, emissive
boost) on static models without re-uploading.

### Specular antialiasing

Specular antialiasing by normal variation — reduces specular aliasing on
high-frequency normal maps by filtering the specular lobe based on
normal variance.

## Textures — `glb_texture.blood`, `gpu_tex.blood`, `gpu_textures.c`

Opt-in, disabled by default: samples embedded GLB `baseColorTexture`
(PNG/JPEG decoded by `gpu_textures.c` via libpng/libjpeg, full mipmaps
in linear space, `RGBA8UnormSrgb`) with real `TEXCOORD_0` UVs.

| Item | Signature |
|---|---|
| `gpu_set_textures_enabled` | `(bool)` — default false |
| `gpu_texture_count` | `() -> u64` |
| `gpu_texture_info` | `(index) -> Option<GpuTextureInfo>` |

Explicit fallback 1x1 (slot NONE, factor only) for models without
UV/texture. Explicit errors: missing UV, invalid image, external uri.

### X-ray silhouette (fx mode 7)

Hidden silhouette XRAY mode — renders occluded geometry as a colored
silhouette visible through walls. Part of the FX system.