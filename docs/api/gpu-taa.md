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

A render-size change recreates the resources at the new size, `gpu_reset()`
returns to the default off state and releases them, and a device change
forgets the handles so the next frame recreates them.

## Motion vectors

While the option is on, each rendered frame also runs a motion-vector
pass that draws the frame geometry into the RG16F target, depth tested
(less-equal, no write) against the frame depth, and writes previous minus
current UV per pixel:

- merged static geometry: previous VP x world position (camera vector);
- instances: previous model matrix and previous joint palette when the
  instance identifier (model slot + palette base) matches the previous
  frame, otherwise the current world position, so a new object or a
  reused identifier gets the camera vector only, never a false jump;
- no previous frame (option just enabled, reset, resize): zero vector.

The pass reuses the frame bind groups plus one TAA group (previous
palettes, previous model matrices, previous identifiers, previous VP
uniform). `gpu_debug_read_motion(x, y, width, height)` reads a region of
the target back as UV motion pairs (2 f32 per texel) for tests and
debugging.

## Sub-pixel jitter

While the option is on, each rendered image also applies a sub-pixel camera
jitter to the rasterization copy of the view-projection: Halton (2,3) offsets
in [-0.5, 0.5) px, 8 per cycle, indexed by the rendered-image number
(`taa_jittered_vp`; the counter lives in the TAA state words and advances
only while the option is on, so frames stay byte-identical when off). The
scene camera itself is never modified: culling, the SSR grid anchor
(`ssr_grid_parity` reads `g.scene.frame.view_proj`), shadow and AO snapping,
mouse picking and the UI projection all keep the unjittered matrix. The
previous VP stored for the motion pass is the previous jittered VP, so
motion vectors stay consistent with the rasterized images.

The resolve pass that consumes the target lands in C3.
