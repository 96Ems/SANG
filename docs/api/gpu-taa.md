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
- `gpu_taa_state() -> TaaState` — the state of the last rendered frame:
  `.Off`, `.Active` (option on, supported deferred HDR path) or
  `.ForwardPath` (option on but the forward path does not support TAA: no
  jitter, no motion pass, no resolve, no allocation, image byte-identical to
  the option off, history cut).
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

While the option is on and the frame takes the deferred HDR path (the only
path TAA supports), each rendered frame also runs a motion-vector
pass that draws the frame geometry into the RG16F target, depth tested
(less-equal, no write) against the frame depth, and writes previous minus
current UV per pixel. Both projections use the **unjittered**
view-projections: a fixed camera and object produce an exactly zero vector
at every image, and an object advanced by N pixels writes exactly N. Only
the rasterization position (out.clip) carries the sub-pixel jitter.

- merged static geometry: previous VP x world position (camera vector);
- instances: previous model matrix and previous joint palette when the
  instance identifier (model slot + palette base + stable key) matches the
  previous frame at the same index, otherwise the current world position,
  so a new object or an instance whose identifier changed at that index
  gets the camera vector only, never a false jump. Without a stable key,
  two instances that share the model slot and the palette base are
  indistinguishable and a swap between frames can still exchange their
  previous matrices — submit a key (`gpu_submit_static_instance_keyed`,
  `gpu_submit_instance_keyed`; the scene glue submits the instance id hash);
- no previous frame (option just enabled, reset, resize): zero vector.

The pass reuses the frame bind groups plus one TAA group (previous
palettes, previous model matrices, previous identifiers, previous and
current unjittered VP uniform).

## Sub-pixel jitter

While the option is on and the frame takes the deferred HDR path, each
rendered image also applies a sub-pixel camera jitter to the rasterization
copy of the view-projection: Halton (2,3) offsets in [-0.5, 0.5) px, 8 per
cycle, indexed by the rendered-image number (`taa_jittered_vp`; the counter
lives in the TAA state words and advances only on supported frames while the
option is on, so frames stay byte-identical when off or on the forward path). The
scene camera itself is never modified: culling, the SSR grid anchor
(`ssr_grid_parity` reads `g.scene.frame.view_proj`), shadow and AO snapping,
mouse picking and the UI projection all keep the unjittered matrix. The
previous VP stored for the motion pass is the previous **unjittered** VP.

## Resolve pass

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
- guard: non-finite values (NaN, infinite) never reach the history - a
  non-finite history sample or weight forces the weight to zero (the
  current frame is kept), a non-finite current color resolves to black
  with the current depth, and a non-finite blend output falls back to the
  current frame; the clips and the reactive mask would otherwise
  propagate NaN unpredictably.

The result is written to the idle history buffer (ping-pong) with the
current depth in its alpha channel (debug reads only), and copied back over the HDR color
target (alpha forced to 1) so the downstream passes see the resolved image. The WGSL lives in `gpu_wgsl_taa_resolve.blood`; the pure mirror
formulas are in `taa_math.blood`.

The whole option runs only on the deferred HDR path. On the forward path
the option stays requested but inactive: no jitter, no motion pass, no
resolve, no allocation, the image is byte-identical to the option off and
the history is cut, so an HDR toggle mid-route resumes like an explicit
`gpu_taa_reset()`; `gpu_taa_state()` reports `.ForwardPath`. UI and text
are composited after, never touched. Transparent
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
  were inspected: in those crops the neon aliasing sits closer to the
  reference with TAA; no blur or ghosting was visible at 1x in the
  inspected sequences.
- **UI and text**: opaque elements byte-identical (orbs, tab bars, buttons,
  glyph cores; text pixel-sharp at 300%). Residual differences (+/-1-3 levels
  on ~14% of panel pixels) come from semi-transparent panels composited over
  the TAA-modified world and from the 3D character portrait, which is a world
  render and is legitimately antialiased.
- **Ticket cases** (sequences inspected at 300%): animated characters,
  disocclusion, cinematic camera cut (first post-cut frame clean), rain, water
  and puddles, interior, explosions and flipbook debris, very bright neons and
  flashes: no trailing, ghosting or bleeding was visible in the inspected
  sequences (flat history weight, no luma attenuation, contained by the
  reactive mask and the clips).
- **Cost (GTX 960, 1080p, zone 1, A B0 B B A x3 pairs, p50 of the named GPU
  passes)** — per-pass breakdown, before and after the cost work:

  | pass | cc21457 (before) | final | delta |
  |---|---|---|---|
  | taa_motion | 0.820 ms | 0.820 ms | 0 (a fullscreen-from-depth variant measured 0.966 ms and was reverted) |
  | taa_resolve | 2.682 ms | 1.629 ms | -1.053 ms (-39%) |
  | taa_copy | 0.503 ms | 0.505 ms | +0.002 ms (structural, not touched) |
  | **total TAA** | **+3.987 ms** | **+2.951 ms** | **-1.036 ms** |

  A cross-neighborhood resolve variant (20 texture loads) measured 1.590 ms
  but raised the shimmer from 2.415% to 2.673% of flickering pixels, so it
  was reverted. The copy pass is structural: the resolve writes the idle
  history buffer and the result must also reach the HDR color target that
  bloom, composite, FXAA and upscale read; removing it means rebinding all
  of those passes to the ping-pong history views, so it was left untouched.
  At 60 fps (16.67 ms) base leaves ~7.6 ms headroom, TAA ~3.5 ms. **Memory**:
  +39.5 MiB analytic at 1080p (RG16F motion target 7.9 MiB + two RGBA16F
  histories 31.6 MiB), allocated lazily, released when disabled (host test
  pins `live_bytes` unchanged when off).

- **Recommendation**: at +2.95 ms the total stays far above the +0.6 ms
  budget on this card range. The option stays **off by default** and is
  **not recommended on a GTX 960-class card**; the remaining cost is
  bandwidth-bound fullscreen work that scales with resolution, so it should
  be re-measured on a wider-bandwidth GPU before being enabled there. The
  measured flicker gain (13-35% fewer flickering pixels depending on step
  and accumulation) does not justify the frame-time cost on this hardware.
- **Limits**: deferred HDR path only (on the forward path the option is
  requested but inactive, see above); transparents, rain
  and water have no own motion vectors (camera vector + reactive mask);
  headless captures with `--frames 4` accumulate only 4 of the 8 jitter phases
  (base weight 0.9 front-loads the first frame) — real gameplay at 60 fps
  converges continuously, hence the 16-frame variant; the in-game zone
  transition could not be exercised via `--transition-zone` (refused by
  campaign logic) — the same reset path is exercised by the cinematic cut and
  proven bit-exact by the host tests (camera cut 0.0000).
