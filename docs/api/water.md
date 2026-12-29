# Water

Cheap screen-space water for the HDR deferred path. Design and quantified
comparison: [../design/WATER.md](../design/WATER.md). Proof: examples/water
(basin, river, expanse captures; GIF in docs/images/water.gif).

## How it works

Each zone is a horizontal plane at level over a rect or a disc. The water pass
runs after the deferred lighting (one line in GpuGraph.deferred): for every
pixel whose scene surface lies below the plane inside the zone, it shades
water and blends it into the lit image, keeping alpha. While disabled it is a
strict no-op — no pipelines, uploads or draws — so frames without water stay
byte-identical (proven by A/B sha256, see the examples/water commit).

Shading per covered pixel: two scrolling normal-map layers plus flow-map
advection (or a flipbook array in WATER_MODE_FLIPBOOK), Fresnel, environment
map reflection, sun specular, refraction of the lit image offset by the
normal, shallow-to-deep color by thickness, shore foam.

## API — sang/gpu_water.blood, sang/gpu_water_pass.blood

| Item | Signature |
|---|---|
| WaterZone | struct: shape, rect/disc, level, shallow/deep/foam colors, deep_distance, foam_width, wave_scale/speed/strength, current_x/z, reflection, refraction, mode |
| gpu_water_set_enabled | (on: bool) — default off |
| gpu_water_set_zones | ([WaterZone]) -> bool — max WATER_ZONES_MAX (8), validated |
| gpu_water_set_time | (t: f32) — seconds, drives waves and flipbook |
| gpu_water_set_sun | (dir, color, intensity) |
| gpu_water_set_params | (mode, normal_strength, flow_scale, flow_speed, refract_px) — 0 = default |
| gpu_water_set_flipbook | (frames, size, seed, strength) -> bool — frames >= 2 |
| gpu_water_info | () -> GpuWaterInfo |
| Generators | water_normal_map, water_flow_map, water_flipbook — seeded, tileable RGBA8 |
| Pure math | water_fresnel, water_depth_mix, water_foam_factor, water_height, water_normal_at, water_pack_zone |

Requires the HDR deferred path and the environment map for reflections
(gpu_env_set_map_enabled(true) + gpu_env_set_colors). Normal maps are
generated in pure Blood (seeded, exactly tileable) and uploaded as RGBA8 —
BC5 is not exposed by the SANG format table (see the design doc).

## Honest limits

- Horizontal plane per zone: waves are normal-map shading, no geometric displacement.
- Orthographic downward view assumed; screen-space refraction shows
  depth-discontinuity artifacts at silhouettes (foam hides most of it).
- Reflections: env map + sun only; SSR scene reflections on water not wired in v1.
- Caustics not implemented (option in the design doc).
- Zones: rects/discs, max 8; the forward path is unsupported (opaque).
- p95 GPU 1440p with/without: not measured yet.
