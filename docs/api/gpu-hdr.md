# GPU HDR Deferred Pipeline

Offscreen HDR rendering with G-buffer, deferred PBR lighting, and
tonemapping.

## HDR offscreen + G-buffer deferred + direct PBR — `gpu_hdr.blood`, `hdr_math.blood`

For coherent PBR lighting (key/rim/fill, distinct metal/roughness
materials, HDR emissive): enable `sang.gpu_hdr_set_enabled(true)` then
per frame submit VP + `math.Mat4.try_inverse(vp)` via
`gpu_hdr_set_inv_view_proj`, lights via `gpu_hdr_set_lights`
(constructors `gpu_light_directional/point/spot`), ambient
(`gpu_hdr_set_ambient`), exposure (`gpu_hdr_set_exposure`), and camera
near/far (`gpu_hdr_set_clip_planes`, for debug depth views).

The 3D pass then chains **3 passes**: geometry -> offscreen G-buffer
(GB0 normal+roughness, GB1 baseColor+metallic, GB2 HDR emissive+flags,
all RGBA16Float with RGBA32Float fallback, + Depth32Float), deferred
lighting -> `hdr_color` RGBA16Float (**linear HDR, emissive > 1, no
tonemap**), composite -> host target (exposure + ACES, linear to sRGB
view). The HUD/ui composites after, unchanged.

### Requirements

- **Multi-primitive rigged scene** required (e.g. `cyborg-rig.glb`).
  Single-primitive models use the forward path instead.
- Device must support RGBA16Float render attachments.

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
| `gpu_hdr_set_exposure` | `(f32)` — tonemap exposure (default 1.0) |
| `gpu_hdr_set_clip_planes` | `(near: f32, far: f32)` — for debug depth views |
| `gpu_hdr_set_debug_view` | `(view: u32)` — FINAL/NORMAL/ALBEDO/DEPTH/EMISSIVE/METALLIC/ROUGHNESS (tonemap bypass) + DEPTH_ORTHO |
| `gpu_hdr_debug_read_hdr_color` | `(x, y) -> Vec4` — reads a pre-tonemap texel after present |
| `gpu_hdr_info` | `() -> GpuHdrInfo` — ready/format/dimensions/recreations/hdr_color_ready |

### sRGB and tonemapping

- Forward paths: 0.5 linear -> 188 sRGB.
- HDR final: sRGB(ACES(0.5)) ~= **206**.
- Single tonemap: ACES.

### Honest limits

- No bloom/glow (separate module), no area lights LTC, no GI/reflections/
  environment (metals reflect only direct highlights, no IBL).
- Diffuse ambient only.
- 64 lights maximum.
- Alpha/transparency out of scope.
- Resize: VP + inv_view_proj + clip planes must be re-submitted by caller.
- Background tonemapped like the rest (documented choice).
- Debug depth views: two explicit formulas (perspective/ortho) chosen by
  the caller, never deduced.

## HDR loop helpers — `hdr_loop.blood`

Windowed HDR loop integration. `run_hdr_window`: **run_ms=0 = loop until
Esc/close** (no implicit 5 s budget), events **polled each iteration**
(`ui.Window.poll`), clip animated by `fixed_clock`/`advance_fixed`.

Wired controls on this path only: Esc/close (exit 0), Space
(pause/resume without debt via `fixed_reset`), N/P (clip +/-1 wrap from
`--clip`). Arrows/A/E/T/R/F/F12 **not** wired here.

Pure tested transitions: `sang.hdr_loop_keys_initial(clip)` /
`hdr_loop_apply_key(st, clip_count, code)` / `hdr_loop_request_quit(st)`
(struct `HdrLoopKeys` Copy).