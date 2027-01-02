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
pass that draws the frame geometry into the RG16F target, depth tested
(less-equal, no write) against the frame depth, and writes previous minus
current UV per pixel. Both projections use the **unjittered**
view-projections: a fixed camera and object produce an exactly zero vector
at every image, and an object advanced by N pixels writes exactly N. Only
the rasterization position (out.clip) carries the sub-pixel jitter.

- merged static geometry: previous VP x world position (camera vector);
- instances: previous model matrix and previous joint palette when the
  instance identifier (model slot + palette base) matches the previous
  frame, otherwise the current world position, so a new object or a
  reused identifier gets the camera vector only, never a false jump;
- no previous frame (option just enabled, reset, resize): zero vector.

The pass reuses the frame bind groups plus one TAA group (previous
palettes, previous model matrices, previous identifiers, previous and
current unjittered VP uniform).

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
- reject: disocclusion — the current depth must fall within the range of
  the depths stored in the history alpha over the bilinear footprint of the
  reprojected position (the footprint collapses to one texel when the
  reprojection lands on a texel center), within the projection tolerance
  (absolute orthographic, relative perspective); off-screen reprojection
  forces the history weight to zero;
- reactive mask: where the current color disagrees with the reprojected
  history beyond the neighborhood noise (water, rain, particles — no own
  motion vector), the history weight is reduced so nothing trails;
- weight: base (0.9) * reactive / (1 + luma) — bright pixels keep less
  history;
- blend: current * (1 - w) + history * w; w = 0 returns the current frame
  bit-exact (first frame, camera cut, resize, restart).

The result is written to the idle history buffer (ping-pong) with the
current depth in its alpha channel, and copied back over the HDR color
target (alpha forced to 1) so the downstream passes see the resolved image. The WGSL lives in `gpu_wgsl_taa_resolve.blood`; the pure mirror
formulas are in `taa_math.blood`.

The resolve runs only on the deferred HDR path; the forward path is
unchanged. UI and text are composited after, never touched. Transparent
objects, particles, rain and water have no motion vectors of their own:
they get the camera vector only (reactive mask), which limits trailing.