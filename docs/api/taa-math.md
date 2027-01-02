# TAA math

Pure temporal anti-aliasing mathematics (`sang/render/taa_math.blood`), the
CPU mirror of the formulas the TAA passes implement in WGSL
(`sang/render/gpu_wgsl_taa.blood` for the motion vectors,
`sang/render/gpu_wgsl_taa_resolve.blood` for the resolve). No GPU is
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
  `curr_uv + motion`. On the CPU helper, no previous UV (point behind the
  camera, degenerate w) gives a zero vector. In the WGSL motion pass, no
  previous frame or a degenerate w gives a zero vector, and an instance whose
  identifier (model slot + palette base + stable key) changed at its index
  reprojects from its **current** world position: the camera vector only,
  never a false jump. Without a stable key, two instances that share the model
  slot and the palette base are indistinguishable and a swap between frames
  can still exchange their previous matrices — submit a key
  (`gpu_submit_static_instance_keyed`, `gpu_submit_instance_keyed`; the scene
  glue submits the hash of the instance id).
- **History clip**: neighborhood AABB then variance clipping in YCoCg (lift
  scheme), `gamma` parameterizable; **flat history weight** — a luma-based
  reduction was tried and removed: it capped the accumulation window below
  the 8-phase jitter cycle and measurably prevented edge convergence.
  Accumulation in linear color; an emptied history (camera cut, resize,
  restart, unsupported frame path) gives base weight 0 and the blend returns
  the current frame bit-exact. The resolve additionally reduces the weight
  with a reactive mask where the current frame disagrees with the reprojected
  history beyond the neighborhood noise (water, rain, transparents have no
  motion vector of their own) — that mask lives in
  `gpu_wgsl_taa_resolve.blood`, not in this module.

## Items

Public API:

| Item | Signature |
|---|---|
| `taa_jitter_pixels` | `(image: u64, count: u32) -> math.Vec2` — sub-pixel jitter in [-0.5, 0.5)^2, period `count`, indexed by the rendered-image number; count 0 -> (0,0) |
| `taa_jitter_ndc` | `(jitter_px: math.Vec2, width: f32, height: f32) -> math.Vec2` — `2 * jitter / size`; non-positive size -> (0,0) |
| `taa_jitter_projection` | `(p: math.Mat4, offset_ndc: math.Vec2) -> math.Mat4` — adds `clip.xy += offset * clip.w` (exact for orthographic projections, correct for perspective ones) |
| `taa_jittered_vp` | `(vp: math.Mat4, image: u64, count: u32, width: u32, height: u32) -> math.Mat4` — view-projection with the jitter of rendered image `image` applied; count 0 or zero size -> `vp` unchanged |
| `taa_history_base_weight` | `(history_valid: bool, base: f32) -> f32` — `base` while the history is valid, 0 when it was emptied (camera cut, resize, restart); the resolve reads this per-frame base weight on CPU and uploads it in the resolve uniform |

Package-private helpers (mirrored in WGSL by the motion and resolve passes;
kept unit-tested in `taa_math_tests.blood`):

| Item | Signature |
|---|---|
| `TaaNeighborhood` | struct Copy `{ mean, sigma, lo, hi }` — YCoCg statistics of a neighborhood |
| `taa_radical_inverse` | `(index: u32, base: u32) -> f32` — Van der Corput radical inverse; index 0 -> 0, base < 2 -> 0 |
| `taa_halton23` | `(index: u32) -> math.Vec2` — Halton (2,3) sample in [0,1)^2; index 0 is the pixel corner |
| `taa_reproject_uv` | `(prev_vp, world) -> Option<math.Vec2>` — previous-frame UV; `.None` when abs(clip.w) < 1e-6 |
| `taa_motion_uv` | `(curr_uv, prev_uv: Option<math.Vec2>) -> math.Vec2` — previous minus current; `.None` -> zero vector |
| `taa_rgb_to_ycocg` | `(c: math.Vec3) -> math.Vec3` — linear RGB -> YCoCg (lift scheme), HDR input allowed |
| `taa_ycocg_to_rgb` | `(c: math.Vec3) -> math.Vec3` — exact inverse of `taa_rgb_to_ycocg` |
| `taa_clip_aabb` | `(hist, lo, hi) -> math.Vec3` — per-channel clamp to the neighborhood AABB (YCoCg) |
| `taa_clip_variance` | `(hist, mean, sigma, gamma) -> math.Vec3` — clip to mean +/- gamma*sigma per channel; gamma <= 0 -> mean |
| `taa_neighborhood_stats` | `(samples: [math.Vec3]) -> Option<TaaNeighborhood>` — YCoCg mean, population sigma, min, max; `.None` if empty |
| `taa_blend` | `(current, history, w) -> math.Vec3` — linear accumulation; w <= 0 -> current bit-exact, w >= 1 -> history bit-exact |

The GPU option (`gpu_taa_set_enabled`, default off) runs only on the
deferred HDR path: it applies the jitter to the rasterization copy of the
view-projection, writes the motion vectors with `gpu_wgsl_taa.blood`, and
resolves with `gpu_wgsl_taa_resolve.blood` (`GpuGraph.resolve_pass` in
`sang/render/gpu_taa.blood`). On the forward path the option stays requested
but inactive — `gpu_taa_state()` reports `.ForwardPath`, the image stays
byte-identical to the option off and the history is cut.
`gpu_debug_read_history` and `gpu_debug_read_motion` read the targets back
for tests. See `gpu-taa.md` for the option, the passes and the measured cost.
