# Water

Water for the HDR deferred path, with two open starting points: `Stylized`
and `Realistic`. `Realistic` is an art-direction preset, not a photorealistic rendering mode. Design and comparison: [../design/WATER.md](../design/WATER.md).
The example renders a basin, a river with a readable current, a large expanse,
real rocks/posts/a bridge, and a neon night variant. Animation:
[Stylized](../images/water-stylized.gif) and
[Realistic](../images/water-realistic.gif).

## How it works

Each zone is a horizontal plane at `level` over a rect or a disc. Water is
opt-in: while disabled, or while the zone list is empty, the pass creates no
pipelines, uploads and draws. The HDR deferred path is required.

- **Stylized** uses the fullscreen water target, two scrolling normal layers or
  a flipbook, flow-map advection, directional swell, Fresnel environment
  reflection, a localized sun trail, legacy screen-space refraction, continuous
  shore foam and current-aligned streaks.
- **Realistic** adds a mirrored-camera planar reflection, an oblique-clipped
  below-water refraction target, a displaced procedural Gerstner grid, two-phase
  Vlachos flow blending, irregular foam and open absorption/reflection gains.
  The planar targets have independent depth buffers and frame uniforms. Alpha
  marks valid texels; empty reflection texels fall back to the environment map,
  and empty refraction texels fall back to the water body rather than the sky.

The displaced mesh keeps the main depth buffer unchanged. Coverage and
thickness are evaluated at the zone reference plane; vertex displacement changes
the actual surface silhouette. Above-water scene points are not painted over.
This is a real displaced surface, not a fluid simulation.

## API — `sang/render/gpu_water.blood`, `sang/render/gpu_water_pass.blood`

| Item | Signature / meaning |
|---|---|
| `WaterZone` | shape, rect/disc, level, shallow/deep/foam colors, depth/foam widths, waves, swell, current, reflection/refraction, mode, and open `current_gain` |
| `WaterStyle`, `WaterPlanarSettings`, `GerstnerWave` | style tag, open planar settings and the single directional wave |
| `WATER_SHAPE_RECT`, `WATER_SHAPE_DISC` | zone shape constants |
| `WATER_MODE_LAYERS`, `WATER_MODE_FLIPBOOK` | normal-layer and flipbook mode constants |
| `WATER_NORMAL_SIZE`, `WATER_QUALITY_FLOATS` | generated map size and the 28-float quality layout |
| `WaterQuality.stylized()` | cartoon starting point; every field remains editable |
| `WaterQuality.realistic()` | planar reflection/refraction, Gerstner grid, two-phase flow and realistic gains; reference values include reflection_gain=1.0, emissive_gain=2.0 and distortion=0.10, all editable |
| `WaterQuality` | style, planar scale/level/clip depth/distortion/instance limit/merged switch, Gerstner wave/grid, flow phases, foam irregularity, absorption, reflection/specular/foam/refraction/emissive gains |
| `gpu_water_set_quality(q)` | validates and stores the global quality; no GPU resource is created by the setter |
| `gpu_water_quality()` | reads the current quality |
| `GpuWaterInfo`, `gpu_water_info()` | read-back of enabled state, zone count, mode, readiness and time |
| `gpu_water_set_enabled(on)` | default off |
| `gpu_water_set_zones(zones)` | maximum `WATER_ZONES_MAX` (8), validated |
| `gpu_water_set_time(t)` | seconds, drives waves, currents and flipbook |
| `gpu_water_set_sun(dir, color, intensity)` | sun direction/color/intensity |
| `gpu_water_set_trail_anchor(x, z)` | pins the sun trail to a fixed world XZ point instead of following the camera; refuses non-finite values; global to the pass, survives `gpu_water_set_zones` |
| `gpu_water_clear_trail_anchor()` | removes the anchor; the trail follows the camera eye again, bit-identical to the behavior before this API existed |
| `gpu_water_set_params(...)` | mode, normal strength, flow scale/speed and refraction pixels |
| `gpu_water_set_flipbook(...)` | seeded flipbook upload, frames >= 2 |
| `gpu_model_set_planar_reflection(id, on)` | per-model reflection opt-out; refraction is not filtered |
| `water_fresnel`, `water_depth_mix`, `water_foam_factor` | pure Fresnel, depth and foam equations mirrored by WGSL |
| `water_trail_center` | pure CPU mirror of the WGSL sun-trail center: world anchor when set, eye-projected point otherwise |
| `water_height`, `water_normal_at` | pure cyclic wave height and normal sampling |
| `water_pack_zone`, `water_zone_valid` | 32-float zone packing and zone validation |
| `water_mirror_matrix`, `water_mirror_point`, `water_mirror_view_projection`, `water_orthographic_vp` | pure mirror and orthographic VP math for the shared plane |
| `water_oblique_orthographic` | oblique near/far clipping for the orthographic path |
| `water_pack_quality`, `water_unpack_quality`, `water_quality_valid` | 28-float quality packing, read-back and validation |
| `water_gerstner`, `water_gerstner_normal` | pure CPU mirror of the displaced wave and analytic normal |
| Generators | `water_normal_map`, `water_flow_map`, `water_flipbook` — seeded, tileable RGBA8 |

Normal maps are generated in pure Blood and uploaded as RGBA8; BC5 is not
exposed by the SANG format table. The environment map remains the fallback when
planar reflection is disabled, unavailable, or the zone is at another level.

## Example and GPU measurement

```sh
./scripts/blood build water.main --release -o out/water
env -u LD_LIBRARY_PATH ./out/water --out out/water-stylized
env -u LD_LIBRARY_PATH ./out/water --realistic --out out/water-realistic
env -u LD_LIBRARY_PATH ./out/water --bench
```

`--bench` uses the same expanse, props, camera and time inputs at 2560x1440,
with 8 warmup frames and 40 measured frames per state. It reports disabled,
`Stylized` and `Realistic` cases using `gpu_timing_pass_ns().total_ns` only;
unavailable timestamps are an explicit error, never CPU/wall-time substitutes.
The final reference run on the GTX 960 used the same expanse, props,
camera and time inputs at 2560x1440, with 8 warmups and 40 measured frames per
case. Values are whole-frame GPU timestamps, not CPU estimates:

| Case | GPU p50 | GPU p95 | Draws | Bytes/frame |
|---|---:|---:|---:|---:|
| Disabled | 4.361472 ms | 5.192704 ms | 4 | 1,488 |
| Stylized | 7.161024 ms | 8.026944 ms | 6 | 4,672 |
| Realistic | 7.429056 ms | 8.283360 ms | 9 | 4,928 |

The benchmark printed full_target_bytes=29,491,200 and
planar_extra_bytes=22,118,400 at scale 0.5; these are allocation arithmetic,
not a driver heap reading. Final artifacts are 640x360, 16-frame GIFs:
`docs/images/water-stylized.gif` (839,974 bytes, SHA-256
`9e26a27e534476922ada0a229aac8686507ea67a6acecc5923b92e20ac62b1c5`) and
`docs/images/water-realistic.gif` (847,715 bytes, SHA-256
`f4fb4190f758aeeee12c07cce5688d6858d01da77a456101d34854fd60706383`).
The labeled 1312x1744 comparison board is `docs/images/water-comparison.png`
(1,656,910 bytes, SHA-256
`864643a0bca83e029416edf98b3ec8a30e53e65b079b655b47d16e42b4ce5ac3`).
The same measurements and proof are recorded in `docs/CHANGELOG.md`.

## Memory budget (allocation arithmetic, not a driver heap reading)

- Layers mode: three 256x256 RGBA8 maps, one level each = 786,432 bytes.
- Flipbook option: 24 x 256x256 RGBA8 layers, one level = 6,291,456 bytes.
- Water zone uniform: 272 floats = 1,088 bytes per enabled frame.
- Open extension uniform: 64 floats = 256 bytes per enabled frame; quality host
  storage is 28 floats = 112 bytes and is not a GPU allocation.
- The fullscreen water target follows the HDR G-buffer format. On the reference
  RGBA16F path it is 8 bytes/pixel: 29,491,200 bytes (28.125 MiB) at 2560x1440.
- At planar scale 0.5, the two RGBA16F scene targets and two Depth32F targets
  add 22,118,400 bytes (21.09375 MiB) at 2560x1440. The procedural mesh needs no
  vertex buffer. Driver-side pipeline and bind-group heap usage is not included.

## No-water identity proof

The final A/B used the same terrain and props with water disabled versus a
temporary variant with `g.water_planar_pass(...)` and `g.water_pass()?`
removed. Both `00_no_water.png` files compare equal with `cmp` and have SHA-256
`158fae76448cfab932e8c940e3b188a981e30ac666bbd0c01a426e596fb16ab1`.
The temporary source edit was restored immediately and was never committed.

## Honest limits

- One shared planar level is rendered per frame. Zones at another level use the
  environment fallback; multiple independent mirror planes are not implemented.
- Oblique clipping currently accepts the engine's orthographic VP. A perspective
  VP refuses the helper and uses the fallback rather than an incorrect clip.
- Planar reflection is half-resolution by default and adjustable. Instance count,
  merged geometry and per-model inclusion are explicit limits, not automatic
  mirror-frustum culling.
- Refraction is a clipped below-water render followed by screen-space UV
  distortion; silhouette disocclusion is not a full physical refraction solve.
- Gerstner support is one open directional wave and a procedural grid per zone,
  not a multi-wave ocean or a fluid solver. Coverage/thickness uses the reference
  plane, while the rendered vertices carry the displacement.
- Zones are rects/discs, maximum 8. The opaque forward path is unsupported.
- Caustics and rain-ring integration are not implemented.
