# GPU HDR Deferred Pipeline

Offscreen HDR rendering with G-buffer, deferred PBR lighting, tonemapping,
and HDR loop helpers.

## HDR offscreen + G-buffer deferred + direct PBR — `gpu_hdr.blood`, `hdr_math.blood`

Viewer flag `--hdr-pbr` (never replaces the forward/skinning paths;
disabled by default, the forward path is strictly unchanged, including
the 0.5 linear -> 188 probe). When activated, the pre-pass 3D pass chains
**THREE explicit passes** on the same `WGPUDevice`/queue/target as the
ui host, BEFORE the UI pass (loadOp Load on top, unchanged); headless
uses this same path:

1. **geometry -> G-buffer** offscreen owned by SANG, 12 bytes per
   pixel: GB0 RGB10A2Unorm (octahedral world normal .xy, roughness .z,
   .w flags on the 2-bit alpha: 0 = no normal, 1/3 = plain, 2/3 = world-space
   materials, 1 = materials + normal map (lighting then rebuilds the geometric
   normal from the depth derivatives for the surface mask)), GB1 RGBA8UnormSrgb (base color .rgb,
   metallic .a), GB2 RG11B10Ufloat (linear HDR emissive, > 1 preserved),
   + Depth32Float (RenderAttachment|TextureBinding). Base color is clamped
   to 0..1; normals are accurate to about 0.1 degree. GB2 uses the
   `hdr_color` format on adapters without `rg11b10ufloat-renderable`.
   Failure: explicit error + fail-closed (clear), never disguised forward. 4 attachments (default
   limit 8). GPU skinning/instancing works in this pass.
2. **deferred lighting -> `hdr_color`** offscreen RGBA16Float (fallback
   RGBA32Float), usage RenderAttachment|TextureBinding|CopySrc: final
   **LINEAR HDR** color (ambient + sum of lights + emissive), **WITHOUT
   exposure or tonemap**. The background (depth >= 1) writes linear
   `clear_color` there — the composite tonemaps the WHOLE image,
   background included (documented choice, revised in review). Never
   bound as texture AND attachment in the same pass.
3. **composite fullscreen -> host target view**: exposure + tonemap
   **ACES fitted (Narkowicz)** per channel, **linear** output to the
   host's sRGB view (hardware encoding exactly once). Debug views read
   the G-buffer directly and **bypass** tonemap.

G-buffer + `hdr_color` recreated on resize (counter
`gpu_hdr_info.recreations`), freed in `release_hdr` including failure
paths. Draw calls: +2 fullscreen per HDR frame (lighting + composite) —
documented, not hidden.

**sRGB clarification**: the 0.5 linear -> byte **188** probe applies to
forward paths; HDR final = sRGB(ACES(0.5)) ~= **206**.

### Requirements

- **Multi-primitive rigged scene** required (e.g. `cyborg-rig.glb`).
  Single-primitive models use the forward path instead.
- Device must support RGBA16Float render attachments (RGBA32Float
  fallback).

### Key functions

| Item | Signature |
|---|---|
| `gpu_hdr_set_enabled` | `(bool)` — enable/disable the HDR path |
| `gpu_hdr_set_inv_view_proj` | `(math.Mat4)` — inverse view-projection |
| `gpu_hdr_set_lights` | `([GpuLight])` — up to 64 lights |
| `gpu_light_directional` | `(dir: Vec3, color: Vec3, intensity: f32) -> GpuLight` |
| `gpu_light_point` | `(pos: Vec3, color: Vec3, intensity: f32, range: f32) -> GpuLight` |
| `gpu_light_spot` | `(pos: Vec3, dir: Vec3, color: Vec3, intensity: f32, range: f32, angle: f32) -> GpuLight` |
| `gpu_hdr_set_ambient` | `(Vec3)` — diffuse ambient only |
| `gpu_hdr_set_light_radius` | `(radius: f32)` — opt-in world-space radius (m) of the spherical source assumed for point/spot direct specular; 0 (default) keeps the historical point-light path, <= 0 or non-finite restores 0; directional lights are unchanged |
| `gpu_hdr_set_exposure` | `(f32)` — tonemap exposure (default 1.0) |
| `gpu_hdr_set_clip_planes` | `(near: f32, far: f32)` — for debug depth views |
| `gpu_hdr_set_debug_view` | `(view: u32)` — FINAL/NORMAL/ALBEDO/DEPTH/EMISSIVE/METALLIC/ROUGHNESS (tonemap bypass) + DEPTH_ORTHO (7) |
| `gpu_hdr_debug_read_hdr_color` | `(x, y) -> Vec4` — reads a pre-tonemap texel after present (HDR > 1 proof, half decoding) |
| `gpu_hdr_info` | `() -> GpuHdrInfo` — ready/format/dimensions/recreations/hdr_color_ready |

### Finite light source radius (opt-in)

`gpu_hdr_set_light_radius(radius)` widens the direct specular GGX lobe of
point and spot lights to account for a spherical source of world radius
`radius` at distance `d`: `theta = atan(radius / max(d, 1e-4))`,
`alpha_eff = clamp(sqrt(alpha² + theta²), 1e-4, 1)` where
`alpha = clamp(roughness,0,1)²`. Diffuse lighting, attenuation, cones and
directional lights are unchanged. With radius 0 (the default and after
`gpu_reset`) the shader takes the exact historical path, so scenes that never
call it render as before; on smooth puddles a small positive radius spreads
and dims a single-pixel burnt highlight into a soft source reflection.
GPU test in `gpu_hdr_tests.blood`: a point light mirrored into the centre of a
smooth plane peaks above 4.0 HDR with radius 0 and below 1.5 HDR (less than
20 % of the peak) at radius 0.5 m; returning to 0 restores the same HDR values
and the LDR capture within software-rasterizer rounding bounds (byte-identical
on hardware); negative radius also restores 0. Pure
mirror: `hdr_alpha_for_source` in `hdr_math.blood`.

### Measured proofs

Pre-tonemap `hdr_color` readback: emissive (0, 2.0, 4.0) survives in HDR
(b = 4.0 > 3) even with 0 lights; exposure bracket 1.0 vs 0.25:
`hdr_color` **bit-identical**, final pixel different (exposure acts only
at composite); physical inequalities: key on/off (ground_front 122 vs 6),
bounded spot pool (rim lights ground_front 45, not ground_back 6),
rim->rim_moved move **swaps pools** (front 45->6, left 6->39);
`hdr.srgb` = 206 = sRGB(ACES(0.5)) Python; resize
640x480->800x600->640x480->**24x16** (<32 texels: bounded readback reads
the clear (0.02, 0.025, 0.04) in half, out-of-dimensions fail-closed)->
640x480, recreations 1/2/3/4, final probes identical; debug views
normal/albedo/depth/emissive/metallic/roughness captured; HDR lineup
draws = 6 (4 geometry + lighting + composite), bytes_frame = 16736 + 144
+ 3x64 = 17072; native `--hdr-pbr` presents == attempts (~1390/3 s) and
HDR lineup (~1334/3 s). HDR bytes_frame formula: 128 (VP) + forward +
skinning + **144** (deferred uniform) + lights x 64 — demo scene: 3872 +
lights x 64 (4064 at 3 lights).

### Honest limits

- No bloom/glow (separate module), no LTC area lights, no
  GI/reflections/environment (metals reflect only direct highlights, no
  IBL).
- Diffuse ambient only.
- Single tonemap (ACES).
- 64 lights maximum.
- Real UVs read but baseColor sampling opt-in via the texture flag
  (outside the flag, behavior unchanged, proven bit-identical by A/B
  SHA-256).
- Alpha/transparency out of scope.
- Resize: VP + inv_view_proj + clip planes must be re-submitted by caller.
- Background tonemapped like the rest (documented choice).
- Debug depth views: two explicit formulas (perspective/ortho) chosen by
  the caller, never deduced.
- wgpu validates format/binding errors in panic (SIGABRT) — formats are
  validated at creation.
- Directional shadows added separately (see gpu-shadows.md); point/spot
  shadows remain out of scope.

## HDR loop helpers — `hdr_loop.blood`

Windowed HDR loop integration. `run_hdr_window` (windowed `--hdr-pbr`):
**run_ms=0 = loop until Esc/close** (no more implicit 5 s budget — fixes
"Application not responding"), events **polled each iteration**
(`ui.Window.poll`), clip animated by `sang.core.time.fixed_clock`/`advance_fixed`.

Wired controls on this path only: Esc/close (exit 0), Space
(pause/resume without debt via `sang.core.time.fixed_reset`), N/P (clip +/-1 wrap from
`--clip`); arrows/A/E/T/R/F/F12 **not** wired here. Pure tested
transitions: `sang.render.hdr_loop_keys_initial(clip)` /
`hdr_loop_apply_key(st, clip_count, code)` / `hdr_loop_request_quit(st)`
(struct `HdrLoopKeys` Copy; codes unified by the caller: EV_KEY `a` for
named keys, **EV_TEXT `b` for letters** — under Linux 'n'/'p' do not
arrive as EV_KEY).

`--clip` is resolved on **all** HDR paths (windowed/headless/resize,
explicit error if invalid); `--hdr-self-test-keys` proves the
post_event->poll->scanner chain end-to-end (asserted in scripts/verify).