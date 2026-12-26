# Input and Debug

Native mouse handling, screen-to-XZ picking, interaction helpers, reference
meshes, and debug metrics.

## Native mouse and screen-to-XZ picking — `mouse.blood`

Mouse state derived from the raw `ui.engine.HostEvent` stream (EV_MOVE=3 /
EV_DOWN=4 / EV_UP=5, fixed-point coordinates x16 (1/16 pt) in `a`/`b`,
button in `mods`: 0=left, 1=right, 2=middle). **No vendored host change**:
the viewer calls `mouse_handle_event` for each raw event; tests inject
synthetic events via `mouse_event_*`.

| Item | Signature |
|---|---|
| `MouseButton` | enum Copy Eq: `Left Right Middle` |
| `MouseState` | struct Copy `{ x, y, left_down, right_down, middle_down, inside }` — logical pixels, origin top-left |
| `mouse_state_init` | `() -> MouseState` — outside window, no button |
| `mouse_handle_event` | `(state, ev: ui.engine.HostEvent) -> MouseState` — processes one raw event |
| `mouse_handle_events` | `(state, events: [ui.engine.HostEvent], count: u64) -> MouseState` — full slice |
| `mouse_event_move` | `(x, y, t_ns) -> ui.engine.HostEvent` — headless EV_MOVE injection |
| `mouse_event_down` | `(x, y, button, t_ns) -> ui.engine.HostEvent` — headless EV_DOWN injection |
| `mouse_event_up` | `(x, y, button, t_ns) -> ui.engine.HostEvent` — headless EV_UP injection |
| `pick_ray_ortho` | `(cam: OrthoCamera, sx, sy, width, height) -> (Vec3, Vec3)` — (origin, direction) of world ray |
| `pick_xz` | `(cam, sx, sy, width, height) -> Option<Vec3>` — intersection with XZ plane (y=0) |
| `pick_dash_direction` | `(cam, sx, sy, width, height, from: Vec3) -> Vec3` — normalized XZ direction toward picked point |

**Ortho picking**: all rays are parallel to the view direction.
`pick_ray_ortho` unprojects two NDC points (near z=0, far z=1) via the
inverse of `ortho_view_projection`. `pick_xz` solves
`origin.y + t * dir.y = 0`; returns `None` if the ray is parallel to the
plane (`|dir.y| <= 1e-6`) or if the intersection is behind (`t < 0`).
`pick_dash_direction` projects the vector `hit - from` onto XZ and
normalizes (`ZERO` if picking fails or points coincide).

```blood
// In the viewer loop: scan raw events before UI routing.
let mouse = mouse_handle_events(mouse, into, n)
// Picking for the crosshair:
let aim = pick_xz(cam, mouse.x, mouse.y, width, height)
// Dash toward cursor:
let dash_dir = pick_dash_direction(cam, mouse.x, mouse.y, width, height, state.position)
```

## Reference mesh — `mesh.blood`

`CubeTri`, `CUBE_VERTICES` (8), `CUBE_TRIANGLES` (12, outward winding),
`cube_mesh(yaw, pitch, camera, width, height) -> Vec<ui.engine.TriInst>`
(backface culling + flat shading; submit via `View.tris` on the game side).

## Debug metrics — `debug.blood`

`DebugState` (ring of 128 presents, 1 s sliding-window FPS, CPU submit,
ticks/s, process CPU, RSS, GPU `nvidia-smi` every 2 s if visible);
`decimal_1`, `refresh_fps(mut d, now_ns)`,
`record_present(mut d, now_ns, submit_us, triangles)` (only accepted
presents with `submit_us > 0` count), `sample_process(mut d, now_ns, tick)`
(needs `std.sys.Fs`), `sample_gpu(mut d, now_ns)` (needs `std.sys.Process`).

Constants: `DEBUG_RING_CAP = 128`, `DEBUG_SAMPLE_NS = 500 ms`,
`DEBUG_GPU_SAMPLE_NS = 2 s`.

**FPS contract**: only `present()` calls whose return is strictly greater
than zero count — never draw calls or ticks.

## Interaction helpers — `interaction.blood`

Input state aggregation helpers for game loops. 24 public items; see
source for the complete list.