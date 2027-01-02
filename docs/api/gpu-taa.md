# TAA option (gpu_taa.blood)

Temporal anti-aliasing option of `sang.render` (issue #3, point 17). The
option is **off by default**: while it is off, no TAA GPU object exists, a
rendered frame is byte-identical to a run without TAA and the live-byte
counter (`GpuHost.live_bytes`) is unchanged.

- `gpu_taa_set_enabled(on: bool)` — turns the option on or off. Enabling
  allocates the resources lazily, on the next rendered frame: the
  motion-vector target (RG16F, `GPU_FMT_RG16F`) and two history targets
  (RGBA16F). Disabling releases them at once.
- `gpu_taa_enabled() -> bool` — whether the option is on.
- `gpu_taa_reset()` — forgets the history (camera cut, restart): the next
  frame reprojects nothing. The option flag and the allocated resources are
  kept.
- `gpu_debug_read_motion(x, y, width, height)` — reads a region of the
  motion-vector target back as UV motion pairs (2 f32 per texel).
- `gpu_debug_read_history(which, x, y, width, height)` — reads a region
  of a history target (which = 0 or 1) back as RGBA f32 (4 f32 per texel).

A render-size change recreates the resources at the new size, `gpu_reset()`
returns to the default off state and releases them, and a device change
forgets the handles so the next frame recreates them.

## Motion vectors

While the option is on, each rendered frame also runs a motion-vector
pass that writes previous minus current UV into the RG16F target, in two
steps:

- a fullscreen pass computes the **camera vector** of every texel from
  the frame depth: the world point the depth belongs to is reconstructed
  through the current **unjittered** view-projection (texel-center NDC
  minus the sub-pixel jitter of the image, the stored depth as NDC z) and
  projected with the previous unjittered VP, through reproj = prev VP x
  inverse(curr VP) uploaded in the TAA uniform. The static merged
  geometry is not resubmitted. Cleared background (depth 1.0, the clear
  value) and the first frame after a reset keep the zero vector; a
  singular current VP zeroes the vectors for that frame;
- the mobile and animated **instances** are then drawn on top, keeping
  the target content and the depth (GpuCommands.begin_keep_color_depth),
  depth tested less-equal with no write: previous model matrix and
  previous joint palette when the instance identifier (model slot +
  palette base) matches the previous frame, otherwise the current world
  position, so a new object or a reused identifier gets the camera vector
  only, never a false jump.

Both projections use the **unjittered** view-projections: a fixed camera
and object produce an exactly zero vector at every image, and an object
advanced by N pixels writes exactly N. Only the rasterization position
(out.clip) carries the sub-pixel jitter. The fullscreen reconstruction
matches the previous geometry method within the reconstruction tolerance
— host tests: exact on the orthographic translation scenes (constant
flow, the sub-texel gap between the fragment position and the texel
center cancels), within 2^-14 UV on the perspective scenes (f16 storage
of the RG16F target plus f32 rounding of the inverse and the multiplies);
the new tests compare the fullscreen read against the unchanged geometry
shader read and cover mobile and articulated objects in perspective.
Surfaces without their own motion vector (statics submitted as merged
geometry, transparents) keep the camera vector of the surface the depth
buffer holds, bounded by the reactive mask in the resolve.

## Sub-pixel jitter

While the option is on, each rendered image also applies a sub-pixel camera
jitter to the rasterization copy of the view-projection: Halton (2,3) offsets
in [-0.5, 0.5) px, 8 per cycle, indexed by the rendered-image number
(`taa_jittered_vp`; the counter lives in the TAA state words and advances
only while the option is on, so frames stay byte-identical when off). The
scene camera itself is never modified: culling, the SSR grid anchor
(`ssr_grid_parity` reads `g.scene.frame.view_proj`), shadow and AO snapping,
mouse picking and the UI projection all keep the unjittered matrix. The
previous VP stored for the motion pass is the previous **unjittered** VP.

## Resolve pass (C3)

On the deferred HDR path, a fullscreen resolve pass runs after the lighting
(and water, reflections, effects) and before bloom and the final composite,
in linear color. Per output pixel on the unjittered grid:

- current color: a point sample of the jittered HDR raster at the
  pixel — the jitter phase rides in the rasterization itself, so each image
  contributes one sub-pixel sample and the accumulation supersamples;
- motion vector: previous minus current unjittered UV, read at the
  nearest-depth neighbor of the 3x3 neighborhood;
- history: the previous resolve output, sampled at curr_uv + motion with a
  Catmull-Rom filter evaluated in five bilinear reads (corner texels
  dropped, weights renormalized, result clamped to the range of the reads);
- clip: the history is clipped to the 3x3 neighborhood AABB, then to the
  YCoCg variance (gamma = 1.0);
- reject: off-screen reprojection forces the history weight to zero (a
  previous-depth disocclusion rejection was measured to change no pixel
  test outcome — the clips and the reactive mask already bound the trails —
  and was removed);
- reactive mask: where the current color disagrees with the reprojected
  history beyond the neighborhood noise (water, rain, particles — no own
  motion vector), the history weight is reduced so nothing trails;
- weight: base (0.9) * reactive;
- blend: current * (1 - w) + history * w; w = 0 returns the current frame
  bit-exact (first frame, camera cut, resize, restart).

The result is written to the idle history buffer (ping-pong) with the
current depth in its alpha channel (debug reads only), and copied back over the HDR color
target (alpha forced to 1) so the downstream passes see the resolved image. The WGSL lives in `gpu_wgsl_taa_resolve.blood`; the pure mirror
formulas are in `taa_math.blood`.

The resolve runs only on the deferred HDR path; the forward path is
unchanged. UI and text are composited after, never touched. Transparent
objects, particles, rain and water have no motion vectors of their own:
they get the camera vector only (reactive mask), which limits trailing.

## Measured in Directive (real conditions)

Judged in the actual game (Directive app 562ebfc, GTX 960 4 GiB, 1920x1080,
Blood 0.0.30) with the option wired as `--taa` and `gpu_taa_reset()` called on
zone change, cinematic cut and render-scale change, against a build of the
same game vendored on `origin/main` (engine without the branch):

- **Off is inert**: 7/7 capture configurations byte-identical to the engine
  without the branch (zones 1/5/9, HUD on/off, several camera offsets).
- **Scintillation** (16-image camera glides, percent of flickering pixels,
  analyzer-artifact witness subtracted): with FXAA kept on, TAA removes 13-28%
  of the remaining flicker at fractional steps (0.25-6.53 px/frame, zones
  1/5/9); with 16 accumulated frames (two full jitter cycles) the gain reaches
  16-35% (z1 0.5 px: 3.39% -> 2.42%; z5 6.53 px: 5.60% -> 3.99%). At exactly
  1 px/frame the current game is already stable (0.03-0.06%) and TAA changes
  nothing. **TAA with FXAA disabled is worse than no TAA at all** (z1 0.5 px:
  3.69% vs 3.39% base) — FXAA must stay on.
- **Sharpness** vs the 4x-sample reference (3840x2160 reduced 50%): mean error
  +3-4% with TAA at 4 accumulated frames (slight edge softening, visible only
  at 300% zoom), temporal variation of the error -4 to -12%. 300% crops
  (neons, windows, streetlamps, characters, puddles; base | TAA | 4x reference)
  show TAA visibly reducing neon aliasing toward the reference, no visible
  blur at 1x, no ghosting in motion.
- **UI and text**: opaque elements byte-identical (orbs, tab bars, buttons,
  glyph cores; text pixel-sharp at 300%). Residual differences (+/-1-3 levels
  on ~14% of panel pixels) come from semi-transparent panels composited over
  the TAA-modified world and from the 3D character portrait, which is a world
  render and is legitimately antialiased.
- **Ticket cases** (sequences inspected at 300%): animated characters,
  disocclusion, cinematic camera cut (first post-cut frame clean), rain, water
  and puddles, interior, explosions and flipbook debris, very bright neons and
  flashes: no trailing, no ghosting, no bleeding on bright pixels (flat
  history weight, no luma attenuation, contained by the reactive mask and the
  clips).
- **Cost (GTX 960, 1080p, zone 1, A B B A pairs, p50 of GPU total)**: base
  9.09-9.11 ms, TAA 13.07-13.08 ms, i.e. **+3.98 ms — over the +0.6 ms
  budget**. The delta appears in the pass intervals that follow the TAA passes
  (the timing markers do not name them): bloom interval +3.17 ms, ssao
  interval +0.82 ms, all other passes unchanged; draws 75 -> 124 (the motion
  pass resubmits geometry). Same delta with a moving camera (--bot control).
  At 60 fps (16.67 ms) base leaves 7.6 ms headroom, TAA ~3.6 ms (p95 ~14.0 ms):
  60 fps holds on zone 1 but the margin is thin. **Memory**: +39.5 MiB analytic
  at 1080p (RG16F motion target 7.9 MiB + two RGBA16F histories 31.6 MiB),
  allocated lazily, released when disabled (host test pins `live_bytes`
  unchanged when off); nvidia-smi per-process sampling cannot resolve it
  (driver pool granularity: 453 MiB both ways).
- **Limits**: deferred HDR path only (forward unchanged); transparents, rain
  and water have no own motion vectors (camera vector + reactive mask);
  headless captures with `--frames 4` accumulate only 4 of the 8 jitter phases
  (base weight 0.9 front-loads the first frame) — real gameplay at 60 fps
  converges continuously, hence the 16-frame variant; the in-game zone
  transition could not be exercised via `--transition-zone` (refused by
  campaign logic) — the same reset path is exercised by the cinematic cut and
  proven bit-exact by the host tests (camera cut 0.0000).
