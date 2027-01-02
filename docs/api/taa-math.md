# TAA math

Pure temporal anti-aliasing mathematics (`sang/render/taa_math.blood`), the
CPU mirror of the formulas the TAA pass implements in WGSL. No GPU is
involved; `sang/render/taa_math_tests.blood` and
`sang/render/taa_jitter_tests.blood` check the functions against reference
values computed by an independent Python (f64) implementation, never against
themselves.

Sources (ideas and formulas only, no copied code): Karis, "High-Quality
Temporal Supersampling", SIGGRAPH 2014; Salvi, "An Excursion in Temporal
Supersampling", GDC 2016; Yang, Liu, Salvi, "A Survey of Temporal
Antialiasing Techniques", CGF 2020.

## Conventions

- **Jitter**: Halton (2,3) radical inverse; the sample index is
  `(image % count) + 1` (the pixel-corner sample 0 is skipped), driven by the
  rendered-image number, never the wall clock, so replays are deterministic.
  Two rendered images can share a simulation tick: the offset still advances,
  because the index is the image number. Pixel offset in `[-0.5, 0.5)`, NDC
  offset `2 * offset / size`, applied to the projection as
  `clip.xy += offset_ndc * clip.w`; `taa_jittered_vp` composes the three.
  Culling, SSR grid anchoring, shadow/AO snapping, mouse picking and the UI
  projection must keep using the **unjittered** camera matrices, otherwise
  they rescintillate.
- **UV**: `u = ndc.x * 0.5 + 0.5`, `v = ndc.y * 0.5 + 0.5` (Y up, NDC-like).
- **Motion vector**: previous UV minus current UV; the history is sampled at
  `curr_uv + motion`. No previous UV (first frame of an object, identifier
  reused after a removal, point behind the camera) gives a zero vector: no
  false motion, no trail.
- **History clip**: neighborhood AABB then variance clipping in YCoCg (lift
  scheme), `gamma` parameterizable; history weight `base / (1 + luma)` so
  bright pixels (neons) keep less history; accumulation in linear color; an
  emptied history (camera cut, resize, restart) gives weight 0 and the blend
  returns the current frame bit-exact.

## Items

Public API:

| Item | Signature |
|---|---|
| `taa_jitter_pixels` | `(image: u64, count: u32) -> math.Vec2` — sub-pixel jitter in [-0.5, 0.5)^2, period `count`, indexed by the rendered-image number; count 0 -> (0,0) |
| `taa_jitter_ndc` | `(jitter_px, width, height) -> math.Vec2` — `2 * jitter / size`; non-positive size -> (0,0) |
| `taa_jitter_projection` | `(p: math.Mat4, offset_ndc) -> math.Mat4` — adds `clip.xy += offset * clip.w` (exact for orthographic projections) |
| `taa_jittered_vp` | `(vp: math.Mat4, image: u64, count: u32, width: u32, height: u32) -> math.Mat4` — view-projection with the jitter of rendered image `image` applied; count 0 or zero size -> `vp` unchanged |
| `taa_history_base_weight` | `(history_valid: bool, base) -> f32` — 0 when the history was emptied (camera cut, resize, restart); the C3 resolve reads the per-frame base weight on CPU |

Package-private helpers (mirrored in WGSL by the C3 resolve pass; kept
unit-tested in `taa_math_tests.blood`):

| Item | Signature |
|---|---|
| `TaaNeighborhood` | struct Copy `{ mean, sigma, lo, hi }` — YCoCg statistics of a neighborhood |
| `taa_radical_inverse` | `(index: u32, base: u32) -> f32` — Van der Corput radical inverse; index 0 -> 0, base < 2 -> 0 |
| `taa_halton23` | `(index: u32) -> math.Vec2` — Halton (2,3) sample in [0,1)^2 |
| `taa_reproject_uv` | `(prev_vp, world) -> Option<math.Vec2>` — previous-frame UV; `.None` when |clip.w| ~ 0 |
| `taa_motion_uv` | `(curr_uv, prev_uv: Option<math.Vec2>) -> math.Vec2` — previous minus current; `.None` -> zero vector |
| `taa_rgb_to_ycocg` | `(c: math.Vec3) -> math.Vec3` — linear RGB -> YCoCg (lift scheme), HDR input allowed |
| `taa_ycocg_to_rgb` | `(c: math.Vec3) -> math.Vec3` — exact inverse of `taa_rgb_to_ycocg` |
| `taa_clip_aabb` | `(hist, lo, hi) -> math.Vec3` — per-channel clamp to the neighborhood AABB (YCoCg) |
| `taa_clip_variance` | `(hist, mean, sigma, gamma) -> math.Vec3` — clip to mean +/- gamma*sigma per channel; gamma <= 0 -> mean |
| `taa_neighborhood_stats` | `(samples: [math.Vec3]) -> Option<TaaNeighborhood>` — YCoCg mean, population sigma, min, max; `.None` if empty |
| `taa_luma` | `(c: math.Vec3) -> f32` — Rec.709 luma of a linear RGB color |
| `taa_history_weight` | `(luma, base) -> f32` — `base / (1 + luma)` clamped to [0,1]; bright pixels keep less history |
| `taa_blend` | `(current, history, w) -> math.Vec3` — linear accumulation; w <= 0 -> current bit-exact, w >= 1 -> history bit-exact |

The GPU option (`gpu_taa_set_enabled`, default off) applies the jitter to the
rasterization copy of the view-projection (C2c); the resolve pass that
consumes the motion target and the histories lands in C3.
