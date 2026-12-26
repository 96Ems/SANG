# Camera

Perspective, isometric orthographic, and dynamic orbit cameras.

## Perspective camera — `camera.blood`

| Item | Signature |
|---|---|
| `Camera` | struct Copy `{ eye, target, up, fov_y_rad, z_near, z_far }` |
| `Projected` | struct Copy `{ x, y, z, visible }` (logical pixels, Y down) |
| `default_camera` | `() -> Camera` |
| `view_projection` | `(camera, width, height) -> math.Mat4` |
| `project_point` | `(vp, point, width, height) -> Projected` — works with **any** view-projection, including orthographic |

`visible` signals a vertex inside the frustum; triangle clipping is not
done here.

## Isometric orthographic camera — `ortho_camera.blood`

The ground is the **XZ** plane, **Y** is height (GLB convention). Separate
type from `Camera` (perspective unchanged).

| Item | Signature |
|---|---|
| `OrthoCamera` | struct Copy `{ eye, target, up, half_height, z_near, z_far }` |
| `GroundBase` | struct Copy `{ right, forward }` — normalized world XZ directions |
| `iso_camera` | `(target, distance, half_height) -> OrthoCamera` — `eye = target + normalize(1,1,1) * distance` (azimuth 45 deg, elevation ~35.264 deg) |
| `ortho_camera` | `(eye, target, up, half_height, z_near, z_far) -> OrthoCamera` |
| `ortho_view_projection` | `(cam, width, height) -> math.Mat4` |
| `ground_base` | `(cam) -> GroundBase` |
| `ground_move` | `(base, right, forward) -> math.Vec3` — screen input -> normalized XZ displacement (`(0,0)` -> `ZERO`) |
| `ground_input_vector` | `(cam, right, forward) -> math.Vec3` — shortcut |
| `ortho_follow` | `(cam, new_target) -> OrthoCamera` — preserves `eye - target` offset |

Formulas:

- `ortho_view_projection`: `view = look_at_rh(eye, target, up)`;
  `proj = orthographic_rh_zo(+-half_width, +-half_height, near, far)` with
  `half_width = half_height * width / height`. `half_height` is the **zoom**:
  doubling it halves the apparent size. `project_point` reuses it.
- `ground_base`: `view_dir = normalize(target - eye)`;
  `right = normalize_XZ(cross(view_dir, up))` (screen-right);
  `forward = normalize_XZ(view_dir)` (screen-up = away). For classic iso:
  `right ~= (1,0,-1)/sqrt(2)`, `forward ~= (-1,0,-1)/sqrt(2)`,
  `cross(right, forward) = +Y`.
- `ground_move`: `normalize(right * input_right + forward * input_forward)` —
  arrow/WASD keys stay visually consistent at any orientation.

## Dynamic orbit camera — `orbit_camera.blood`

Game-driven orbit camera, frame by frame: target, yaw, pitch, distance and
zoom are read and changed every frame, with smoothed advancement (dt, speed)
toward the requested value — yaw by the shortest angular path. **Limits are
game parameters** (`OrbitLimits`); the engine enforces only its
mathematical guardrails (horizon and vertical), with clear errors
(`OrbitError`). No game values in the engine.

| Item | Signature |
|---|---|
| `OrbitError` | enum Copy Eq: `NonFinite PitchBelowGuard PitchAboveGuard ZoomNotPositive DistanceNotPositive HalfHeightNotPositive LimitsInvalid` |
| `OrbitLimits` | struct Copy `{ pitch_min_rad, pitch_max_rad, zoom_min, zoom_max, yaw_bounded, yaw_min_rad, yaw_max_rad }` — limits given by the game |
| `OrbitCamera` | struct Copy `{ target, yaw_rad, pitch_rad, distance, half_height, zoom, want_yaw_rad, want_pitch_rad, want_zoom, z_near, z_far }` — current + requested; effective half-height = `half_height / zoom` |
| `ORBIT_PITCH_GUARD_MIN_RAD / MAX_RAD` | engine guardrails (horizon / vertical), ~1 deg / ~89 deg |
| `ORBIT_SNAP_EPS` | snap threshold for smoothed advancement |
| `orbit_dir` | `(yaw_rad, pitch_rad) -> Vec3` — eye direction |
| `orbit_yaw_delta_shortest` | `(from, to) -> f32` — delta in [-pi, pi[ (shortest path) |
| `orbit_wrap_yaw` | `(yaw_rad) -> f32` — wraps into [0, 2pi[ |
| `orbit_camera` | `(target, yaw, pitch, distance, half_height, zoom, z_near, z_far) -> OrbitCamera fails { OrbitError }` — validated constructor |
| `orbit_to_ortho` | `(cam) -> OrthoCamera` — pure conversion (current values) |
| `orbit_set_target` | `(cam, target) -> OrbitCamera fails { OrbitError }` |
| `orbit_request_yaw / pitch / zoom` | `(cam, v) -> OrbitCamera fails { OrbitError }` — requested value (want_*) |
| `orbit_set_distance / half_height` | `(cam, v) -> OrbitCamera fails { OrbitError }` |
| `orbit_clamp_to_limits` | `(cam, limits) -> OrbitCamera fails { OrbitError }` — clamps current + requested within game limits; `LimitsInvalid` if limits violate guardrails |
| `orbit_step` | `(cam, dt, speed) -> OrbitCamera` — smoothed advance `k = 1 - exp(-speed*dt)`, yaw by shortest path, snap under `ORBIT_SNAP_EPS`; `speed <= 0` -> snap, `dt <= 0` -> nothing |

Example (limits and values are game-owned, never in the engine):

```blood
let limits = OrbitLimits {
    pitch_min_rad: 0.4363323f32, pitch_max_rad: 0.8726646f32, // 25..50 deg (game)
    zoom_min: 1.0f32, zoom_max: 1.5f32,                       // game
    yaw_bounded: false, yaw_min_rad: 0.0f32, yaw_max_rad: 0.0f32,
}
let cam = orbit_camera(player_pos, 0.7853982f32, 0.6154797f32, 60.0f32, 7.8f32, 1.0f32, 0.1f32, 260.0f32)?
// each frame:
cam = orbit_set_target(mut cam, player_pos)?
cam = orbit_request_yaw(mut cam, wanted_yaw)?
cam = orbit_clamp_to_limits(mut cam, limits)?
cam = orbit_step(mut cam, dt, 14.0f32)
let ortho = orbit_to_ortho(cam) // -> gpu_set_camera_ortho, picking, HUD projections
```

`iso_camera` (ortho_camera.blood) remains the convenience constructor for
classic iso (direction (1,1,1)); the dynamic path is `orbit_camera`.
Everything that assumed a fixed angle already derives from the current
camera: ground basis and picking (current VP), billboards via
`gpu_fx_set_camera(view_dir, ...)`, fog via `gpu_env_set_view_dir`, shadow
via `gpu_shadow_light_vp(target, dir, ...)`, SSAO via depth + inverse VP.
`render_rigged_scene_png` (glb_render.blood) keeps its own iso preview
camera (headless utility, outside gameplay).