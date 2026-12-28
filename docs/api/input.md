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

## Gamepad `gamepad.blood` (C layer: `gamepad_host.c`, `gamepad_linux.c`, `gamepad_win.c`)

Raw gamepad polling through the FFI C layer: evdev on Linux
(`/dev/input/event*`, hot-plug by periodic rescan, FF_RUMBLE vibration) and
XInput on Windows (loaded at runtime). Up to `GAMEPAD_MAX_SLOTS` slots. No view
crosses the FFI: each slot is read back as 3 packed u64 words through
`GamepadHost.slot_word`. Dead zones are applied in Blood, so tests see exactly
what a game sees, and `gamepads_inject` injects raw states without hardware or
any C call. Mutating helpers take a `mut` parameter and work in place.

| Item | Signature / contract |
|---|---|
| `GAMEPAD_MAX_SLOTS` | `u64 = 4` — polled slots |
| `PAD_BTN_A`, `PAD_BTN_B`, `PAD_BTN_X`, `PAD_BTN_Y`, `PAD_BTN_LB`, `PAD_BTN_RB`, `PAD_BTN_BACK`, `PAD_BTN_START`, `PAD_BTN_LS`, `PAD_BTN_RS`, `PAD_BTN_DPAD_UP`, `PAD_BTN_DPAD_DOWN`, `PAD_BTN_DPAD_LEFT`, `PAD_BTN_DPAD_RIGHT` | `u64` button bit masks, XInput order, identical on every system |
| `GamepadRaw` | struct Copy Eq — raw slot state: `connected`, `buttons`, sticks `left_x`/`left_y`/`right_x`/`right_y` in -32768..32767 (up/right positive), `trigger_left`/`trigger_right` in 0..65535 |
| `gamepad_raw_zero()` | `-> GamepadRaw` — disconnected slot, centered axes |
| `GamepadState` | struct Copy — slot state after dead zones: sticks in -1..1, triggers in 0..1 |
| `Gamepads` | struct — `states` (Vec of `GAMEPAD_MAX_SLOTS` `GamepadState`), `generation`, `stick_deadzone`, `trigger_deadzone` |
| `gamepads_new()` | `-> Gamepads` — disconnected slots, generation 1, dead zones 0.20 (stick) / 0.05 (trigger) |
| `GamepadHost` | `pub extern service` (`sang_gamepad_*` symbols): `poll()`, `slot_word(slot, word)`, `generation()`, `rumble(index, low, high)`; provide at the root with `provide { sang.GamepadHost } { .. }` |
| `apply_stick_deadzone(x, y, deadzone)` | `-> (f32, f32)` — radial dead zone with rescale; `deadzone` clamped to 0..0.95 |
| `apply_trigger_deadzone(v, deadzone)` | `-> f32` — linear dead zone with rescale; input clamped to 0..1 |
| `gamepad_button_down(s, mask)` | `-> bool` — connected and every bit of `mask` down |
| `gamepads_connected_count(g)` | `-> u64` — connected slots |
| `gamepads_poll(mut g)` | in place; needs `GamepadHost`; decodes all slots, applies dead zones, bumps `generation` on connect/disconnect (hot-plug) |
| `gamepads_inject(mut g, index, raw)` | in place; no C call; same dead zones and generation rule; out-of-range `index` ignored |
| `gamepads_rumble(g, index, low, high)` | `-> bool`; needs `GamepadHost`; `low`/`high` in 0..1 (low-frequency/strong and high-frequency/weak motors, (0, 0) stops); false when the slot is empty or rumble is unsupported |

```blood
// Each frame, at the game root (provide { sang.GamepadHost } { .. }):
gamepads_poll(mut pads)
let stick = pads.states[0u64]
if gamepad_button_down(stick, PAD_BTN_A) { jump() }
let move_x = stick.left_x
// Tests and bots, no hardware, no C call:
gamepads_inject(mut pads, 0u64, GamepadRaw { connected: true, left_x: 16384i64 })
```

Linux: devices are opened non-blocking, `O_RDWR` when possible (rumble needs
write access) and `O_RDONLY` otherwise (no rumble then); a rescan of
`/dev/input` runs every 64 polls; opening needs read permission on the node
(usually group `input`) — without it the game simply sees zero gamepads.
Devices are never grabbed. Windows: XInput is loaded at runtime
(`xinput1_4`/`xinput1_3`/`xinput9_1_0.dll`), so no import library is needed
and hot-plug is native. The Windows backend is compiled and
its tests run in CI; **it has not been tried with a real gamepad.**

## Named actions `actions.blood`

Named actions ("move_left", "attack") bound to keyboard keys, mouse buttons
and gamepad inputs, reconfigurable at runtime and saveable to a versioned
text file. Pure Blood; mutating helpers take a `mut` parameter and work in
place. Key codes are the host codes of `interaction.blood`: named keys arrive
as EV_KEY, characters as EV_TEXT, releases as EV_KEY_UP.

| Item | Signature / contract |
|---|---|
| `ACTIONS_FILE_HEADER` | `str = "sang-actions 1"` — header written by `actions_save` |
| `PadAxis` | enum Copy Eq: `LeftX LeftY RightX RightY TriggerLeft TriggerRight` |
| `ActionBinding` | enum Copy Eq: `Key { code }`, `Mouse { button }`, `PadButton { pad, mask }`, `PadAxis { pad, axis, negate }` |
| `Action` | struct Eq: `name: str`, `bindings: Vec<ActionBinding>` |
| `ActionSet` | struct Eq: `actions: Vec<Action>` |
| `action_set_new()` | `-> ActionSet` — empty set |
| `action_index(set, name)` | `-> Option<u64>` |
| `action_bind(mut set, name, bindings)` | upsert in place (pass `move name` / `move bindings`) |
| `KeysState` | struct — pressed-key tracker fed by raw host events |
| `keys_new()` | `-> KeysState` |
| `keys_handle_event(mut k, ev)` | in place; EV_KEY/EV_TEXT press, EV_KEY_UP releases, other events ignored |
| `keys_down(k, code)` | `-> bool` |
| `keys_pressed_count(k)` | `-> u64` |
| `action_value(set, name, keys, mouse, pads)` | `-> f32` in -1..1 — the binding with the largest absolute value wins (first on ties); digital bindings give 0.0/1.0, axis bindings their dead-zoned value (negated when `negate`); unknown action 0.0 |
| `action_down(set, name, keys, mouse, pads)` | `-> bool` — value != 0 |
| `ActionsLoadError` | enum Copy Eq Show: `BadHeader`, `BadVersion { found }`, `BadLine { line }`, `UnknownAction { line }` (`line` is 0-based) |
| `actions_save(set, path)` | needs `std.sys.Fs`, fails `std.sys.IoError` — writes the versioned text format |
| `actions_load(path, mut set)` | needs `std.sys.Fs`, fails `std.sys.IoError, ActionsLoadError` — each `action <name>` block replaces that action's bindings, which must exist in `set` |

File format: the header line, then per action one `action <name>` line
followed by one binding line per binding: `key <code>`,
`mouse left|right|middle`, `padbutton <pad> <mask>`, `padaxis <pad> <axis> [negate]`
with axes `leftx lefty rightx righty triggerleft triggerright`.

```blood
let set = action_set_new()
let attack: Vec<ActionBinding> = []
attack.push(.Key { code: 32i32 })                       // Space
attack.push(.PadButton { pad: 0u64, mask: PAD_BTN_A })
action_bind(mut set, move "attack", move attack)
// Each frame, for each raw host event then once per frame:
keys_handle_event(mut keys, ev)
gamepads_poll(mut pads)
if action_down(set, "attack", keys, mouse, pads) { fire() }
// Persist and restore (needs std.sys.Fs):
actions_save(set, "controls.txt")?
actions_load("controls.txt", mut set)?
```
