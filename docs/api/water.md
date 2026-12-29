# Water

Cheap screen-space water for the HDR deferred path. Design and comparison:
[../design/WATER.md](../design/WATER.md). The example renders a basin, a river
with a readable current, a large expanse and a neon night variant; its 16-frame
GIF is [../images/water.gif](../images/water.gif).

## How it works

Each zone is a horizontal plane at level over a rect or a disc. The water pass
runs after deferred lighting: for every pixel whose scene surface lies below
the plane inside the zone, it shades water and blends it into the lit image,
keeping alpha. While disabled it is a strict no-op — no pipelines, uploads or
draws.

Shading per covered pixel: two scrolling normal-map layers plus flow-map
advection (or a flipbook array in WATER_MODE_FLIPBOOK), a directional swell,
Fresnel, environment/neon reflection, a localized sun trail with advected
scintillation, refraction of the lit image offset by the normal, shallow-to-deep
color by thickness, continuous shore foam and current-aligned advected streaks.
The streaks are a stylized direction cue, not a physical fluid simulation.

## API — sang/gpu_water.blood, sang/gpu_water_pass.blood

| Item | Signature |
|---|---|
| WaterZone | struct: shape, rect/disc, level, shallow/deep/foam colors, deep_distance, foam_width, wave_scale/speed/strength, swell_x/z/strength, current_x/z, reflection, refraction, mode |
| Constants | WATER_SHAPE_RECT, WATER_SHAPE_DISC, WATER_MODE_LAYERS, WATER_MODE_FLIPBOOK, WATER_NORMAL_SIZE, WATER_ZONES_MAX |
| Validation | water_zone_valid(z: WaterZone) -> bool — finite, range and shape validation |
| gpu_water_set_enabled | (on: bool) — default off |
| gpu_water_set_zones | ([WaterZone]) -> bool — max WATER_ZONES_MAX (8), validated |
| gpu_water_set_time | (t: f32) — seconds, drives waves, currents and flipbook |
| gpu_water_set_sun | (dir, color, intensity) |
| gpu_water_set_params | (mode, normal_strength, flow_scale, flow_speed, refract_px) |
| gpu_water_set_flipbook | (frames, size, seed, strength) -> bool — frames >= 2 |
| gpu_water_info | () -> GpuWaterInfo |
| Generators | water_normal_map, water_flow_map, water_flipbook — seeded, tileable RGBA8 |
| Pure math | water_fresnel, water_depth_mix, water_foam_factor, water_height, water_normal_at, water_pack_zone |

Requires the HDR deferred path and the environment map for reflections
(gpu_env_set_map_enabled(true) + gpu_env_set_colors). Normal maps are generated
in pure Blood (seeded, exactly tileable) and uploaded as RGBA8 — BC5 is not
exposed by the SANG format table (see the design doc).

## Example and GPU measurement

```sh
./scripts/blood build water.main --release -o out/water
env -u LD_LIBRARY_PATH ./out/water --out out/water-captures
env -u LD_LIBRARY_PATH ./out/water --bench
```

`--bench` uses the same expanse scene, camera and time inputs for both states,
at 2560x1440, with 8 warmup frames and 40 measured frames per state (disabled
first, then enabled). It reports `gpu_timing_pass_ns().total_ns` only;
unavailable timestamps are an explicit error, never CPU/wall-time substitutes.

Final run on the reference GTX 960, `period_ns=1`:

| Water pass | GPU total p50 | GPU total p95 | Draws |
|---|---:|---:|---:|
| Disabled | 3.789 ms | 4.214 ms | 3 |
| Enabled | 5.940 ms | 6.837 ms | 5 |

The enabled p95 delta is +2.622 ms. A repeat run measured 4.360 ms disabled and
6.846 ms enabled; the disabled case varies with machine load, so these are
measurements, not guaranteed frame rates. The total covers the 3D pre-pass,
without UI or present; water has no separate timestamp tick.

## Memory budget (allocation arithmetic, not a driver heap reading)

- Layers mode: three 256x256 RGBA8 maps, one level each = 786,432 bytes.
- Flipbook option: 24 x 256x256 RGBA8 layers, one level = 6,291,456 bytes.
- Water uniform: 272 floats = 1,088 bytes per enabled frame.
- The fullscreen water target follows the HDR G-buffer format. On the reference
  RGBA16F path it is 8 bytes/pixel: 1,843,200 bytes at 640x360 and 29,491,200
  bytes (28.125 MiB) at 2560x1440. It is created on the first active frame and reused on resize.

## No-water identity proof

On the final tree, `00_no_water.png` with the pass present but disabled and
with `g.water_pass()?` temporarily removed both hash to
`23702c204e10e4557711047e9af55269b4c92d57f9a05ce578be46a3262c99a7`;
`cmp` returned 0. The temporary source variant was restored and is not committed.

## Honest limits

- Horizontal plane per zone: waves are normal-map shading, no geometric displacement.
- Orthographic downward view assumed; screen-space refraction shows
  depth-discontinuity artifacts at silhouettes (foam hides most of it).
- Reflections: env map, neon and sun only; SSR scene reflections on water are not wired in v1.
- Caustics and rain-ring integration are not implemented in this pass.
- Zones: rects/discs, max 8; the forward path is unsupported (opaque).
- The fullscreen target and two extra draws are real costs; see the measurements above.
