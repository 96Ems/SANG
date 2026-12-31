# Movement controller — package `sang.move.controller`

Generic deterministic kinematic character controller: one upright capsule
moves in a static world of solid boxes and an optional bilinear height field
(ramps). It covers move-and-slide, custom gravity, jumping, walkable slopes,
stairs/curb step-up, ground/obstacle/ceiling contacts, surface
classification, landing, ground snapping and air control. It has no genre
rules: no wall run, no crouch, no combat, no stamina.

- **Package**: `sang.move.controller` (workspace member
  `sang/move/controller/`).
- **Dependencies**: `sang.collision` (only through `query_adapter.blood`) and
  `math`; `sang_physics` only in `body_bridge.blood` (`sang_physics` never
  depends on this package).
- **Caps**: `caps: []` — the controller uses no service, clock, file, GPU or
  FFI.
- **Namespace**: Blood reserves `move` as a keyword, so source files declare
  `namespace sang.r#move.controller` and consumers write
  `sang.r#move.controller.<item>`. The manifest name stays
  `sang.move.controller`.

## Guarantees

- **Determinism**: `move_step(state, input, config, world, dt)` is a pure
  transition. Same state bits + same input + same config + same world + same
  `dt` produce the same state bits and the same `move_state_hash` on the same
  build and platform. Cross-platform bit-exactness is not claimed.
- **No penetration**: five swept spheres along the capsule axis use the
  engine's continuous sphere sweeps, and an exact capsule depenetration pass
  (bounded iterations) runs last. `move_penetration` reports the remaining
  overlap (0 when clear or touching).
- **No thin-wall tunneling**: sweeps are continuous over the whole step
  displacement; a fast body is clamped at the first contact.
- **No rest jitter**: idle ground friction reaches exact zero velocity;
  grounded ground snapping is exact and bit-stable over time, including on
  walkable slopes (the character does not slide at rest).
- **Smooth walkable slopes**: height-field normals come from the terrain
  gradient; surfaces above `max_slope_deg` are classified `.Steep` and are
  not walkable. Resting on a walkable ramp is stable.
- **Stairs/platforms**: a blocked grounded horizontal move attempts a
  step-up: lift by at most `step_height`, probe forward at most
  `max(move delta length, radius + MOVE_SKIN)`, then accept a walkable
  support whose rise is positive and at most `step_height`. Landing from
  above and walking off a platform are handled.
- **Moving supports**: while grounded at step entry, the feet are carried by
  `MoveInput.support_velocity * dt` (kinematic platform, elevator), then the
  ground snap lands on the support's post-motion top. Leaving the support or
  jumping keeps only the character's own `velocity`: the support's velocity is
  not added to it.
- **Bounded per-step work**: contact log is a fixed array of four entries;
  slide and depenetration iterations are bounded constants (6 each); the
  only heap use is the reusable query scratch owned by `MoveWorld`, bounded
  by the collider count in the queried cells.

## Composition and the adapter boundary

`query_adapter.blood` is the **single internal file** that names
`sang.collision` package types and functions. It wraps one
`sang.collision.CollisionWorld` (visual solid layer, plus an attached height field) in
`MoveWorld` and exposes private `qa_*` queries to the controller:

- `qa_cast_capsule`: five-sphere continuous sweep, first hit, ignores
  non-blocking initial contacts moving away from the surface;
- `qa_capsule_touch`: exact capsule overlap against the solid layer;
- `qa_ground_height`: merged support height (height field or flat base
  ground, plus solid tops not above the query ceiling);
- `qa_terrain_height`: height-field-only sample when the field covers the
  point, used for slope normals.

Migrating to `sang_physics.queries` later means replacing the `MoveWorld`
internals, the world builders and these four `qa_*` functions (plus the
package dependency) inside `query_adapter.blood`; `controller.blood` and its
public API stay unchanged.

## Constants

| Item | Value | Meaning |
|---|---|---|
| `MOVE_FIXED_DT` | `0.016_666_667f32` | Recommended 60 Hz fixed step (same as `sang.core.time.FIXED_DT`); `move_step` accepts any finite positive `dt` |
| `MOVE_SKIN` | `0.001f32` | Separation kept from solid surfaces after sweeps/depenetration |
| `MOVE_MAX_CONTACTS` | `4u64` | Capacity of `MoveStep.contacts` |
| `MOVE_TERRAIN_INDEX` | `0xffffffffffffffffu64` | Contact index used for ground/height-field support |
| `MOVE_TOUCH_EPS` | `0.00001f32` | Depth treated as touching (no depenetration, no penetration report) |

## World — `query_adapter.blood`

`MoveWorld` owns the wrapped static world and the reusable query scratch. It
is not `Copy`; pass it with `mut` to `move_step`, `move_penetration` and the
builder functions.

| Item | Signature |
|---|---|
| `MoveWorld` | opaque world wrapper (not `Copy`) |
| `move_world_new` | `(cell_size: f32) -> MoveWorld` — centered dense grid, same defaults as `sang.collision.solids_world_new` |
| `move_world_new_bounds` | `(cell_size, origin_x, origin_z, cells_x, cells_z) -> MoveWorld` — explicit grid bounds (cells capped at 256 per side) |
| `move_world_add_box` | `(mut w, min_x, min_z, max_x, max_z, min_y, max_y) -> u64` — axis-aligned static solid box, returns its stable solid index |
| `move_world_add_solid` | `(mut w, center_x, center_z, half_x, half_z, min_y, max_y, yaw) -> u64` — yaw-oriented static solid box |
| `move_world_set_ground_y` | `(mut w, y: f32)` — flat ground height (non-finite becomes 0) |
| `move_world_set_heightfield` | `(mut w, origin_x, origin_z, cell_size, cells_x, cells_z, base_y, heights: [f32])` — bilinear height field (ramps/terrain), row-major `j * (cells_x + 1) + i`, cells capped at 512 per side, missing heights stay `base_y`; outside the grid the flat ground height applies |

Inverted box bounds and non-finite values are normalized by the wrapped
engine builders, like `sang.collision.collision_aabb` / `sang.collision.solid_box`.

## Types — `controller.blood`

### `MoveSurface` (Copy enum)

What the character stands on: `.Air`, `.Ground`, `.Slope`.

### `MoveContactKind` (Copy enum)

Classification of a contact normal: `.Ground`, `.Slope`, `.Steep`, `.Wall`,
`.Ceiling`. `.Steep` is an upward normal above `max_slope_deg`; it is not
walkable.

### `MoveError` (Copy enum)

Typed refusal: `.InvalidConfig`, `.InvalidInput`, `.InvalidState`,
`.InvalidDelta`. `move_step` and `move_penetration` declare
`fails { MoveError }`.

### `MoveConfig` (Copy struct)

| Field | Default | Meaning |
|---|---|---|
| `radius` | `0.35f32` | Capsule radius (must be > 0) |
| `height` | `1.7f32` | Total capsule height including both caps (must be >= `2 * radius`) |
| `gravity` | `-20.0f32` | Vertical Y acceleration (negative downward, 0 disables gravity) |
| `max_speed` | `5.0f32` | Horizontal target speed (m/s) |
| `ground_accel` | `50.0f32` | Ground acceleration (m/s^2) |
| `air_accel` | `12.0f32` | Air control acceleration (m/s^2) |
| `ground_friction` | `40.0f32` | Idle ground deceleration (m/s^2), reaches exact zero |
| `jump_speed` | `6.5f32` | Upward speed applied on a grounded jump request (0 disables) |
| `max_slope_deg` | `45.0f32` | Walkable slope limit in degrees, in `(0, 90)` |
| `step_height` | `0.35f32` | Maximum step-up rise |
| `snap_distance` | `0.25f32` | Maximum downward ground snap while grounded |
| `max_fall_speed` | `40.0f32` | Terminal fall speed cap |

### `MoveInput` (Copy struct)

| Field | Default | Meaning |
|---|---|---|
| `wish_dir` | `math.Vec3.ZERO` | World-space wish direction; the XZ length is clamped to 1, Y is ignored |
| `jump` | `false` | Jump request; applied only when grounded (level input, not edge-detected) |
| `support_velocity` | `math.Vec3.ZERO` | Velocity of the support under the feet (m/s), carried only while grounded; zero is a no-op. Non-finite is refused with `InvalidInput` |

### `MoveState` (Copy struct)

| Field | Default | Meaning |
|---|---|---|
| `position` | `math.Vec3.ZERO` | Feet point (bottom center of the capsule) |
| `velocity` | `math.Vec3.ZERO` | Linear velocity (m/s) |
| `grounded` | `false` | Grounded flag |
| `surface` | `MoveSurface.Air` | Ground/Slope while grounded, Air otherwise |
| `ground_normal` | `math.Vec3.Y` | Support normal while grounded, Y otherwise |

### `MoveContact` (Copy struct)

| Field | Meaning |
|---|---|
| `kind` | `MoveContactKind` |
| `normal` | Unit normal from the obstacle toward the capsule |
| `index` | Stable solid index, or `MOVE_TERRAIN_INDEX` for ground support |

### `MoveStep` (struct, not Copy)

| Field | Meaning |
|---|---|
| `state` | Next `MoveState` |
| `contacts` | Fixed `[MoveContact; 4]` array, first contacts in encounter order |
| `contact_count` | Number of valid entries in `contacts` (`<= 4`) |
| `jumped` | A jump was applied this step |
| `landed` | The character transitioned to grounded from a downward fall this step |
| `hit_wall` | A wall or steep blocking contact occurred |
| `hit_ceiling` | A ceiling contact occurred |
| `stepped_up` | A step-up was accepted this step |

## Functions — `controller.blood`

| Item | Signature |
|---|---|
| `move_config_valid` | `(config: MoveConfig) -> bool` |
| `move_state_hash` | `(state: MoveState) -> u64` — FNV-1a 64 over raw bits in fixed field order (position, velocity, grounded, surface, ground_normal) |
| `move_penetration` | `(mut world: MoveWorld, state: MoveState, config: MoveConfig) -> f32 fails { MoveError }` — deepest overlap (solid capsule contact or ground above the feet); 0 when clear or merely touching |
| `move_step` | `(state: MoveState, input: MoveInput, config: MoveConfig, mut world: MoveWorld, dt: f32) -> MoveStep fails { MoveError }` |

### Step order

1. Validate config, input, state and `dt`; run initial capsule depenetration.
2. Apply the grounded jump request (if any) and reset vertical velocity when
   grounded; accelerate/friction the horizontal velocity with ground or air
   acceleration; apply gravity and the fall-speed cap while airborne.
3. Horizontal move-and-slide with the capsule sweep (bounded slide
   iterations, `MOVE_SKIN` separation); project horizontal velocity out of
   blocking wall normals.
4. If grounded and blocked, attempt the bounded step-up.
5. While grounded, sample the support (height field gradient or flat solid
   top), follow walkable rises within `step_height`, snap down within
   `snap_distance`, become airborne when the drop exceeds it, and refuse an
   unwalkable/too-high rise by keeping the previous XZ position.
6. While airborne, move vertically with move-and-slide; a downward floor hit
   or merged ground contact on a walkable normal lands and sets `landed`;
   ceilings stop upward velocity; steep ground clamps without grounding.
7. Final exact capsule depenetration (last, so a point-sampled ground snap
   never re-enters a step corner). Contacts and flags are returned in
   `MoveStep`.

## Physics bridge — `body_bridge.blood`

`body_bridge.blood` is the only file of this package that depends on
`sang_physics`. `sang_physics` never depends on it. The caller owns the
frame order:

1. `phys.step(dt)` (moves kinematic platforms and dynamic crates);
2. `mw = move_world_with_bodies(base, phys, [ids])` — `base` is the static
   `MoveWorld` (borrowed, not changed); each listed body becomes one solid box
   at its current pose, index `base_count + k` for `ids[k]`;
3. `step = move_step(state, input, config, mut mw, dt)` with
   `input.support_velocity = move_support_velocity(phys, platform_id)`;
4. `move_push_bodies(mut phys, base, [ids], step, input, config, PushConfig {})`.

| Item | Signature / value | Meaning |
|---|---|---|
| `move_world_with_bodies` | `(base: MoveWorld, phys: sang_physics.World, bodies: [BodyId]) -> MoveWorld fails { PhysicsError }` | Copy of `base` plus one box per body (first collider's AABB at the current pose). Fails with `InvalidInput` when a body has no collider |
| `move_body_aabb` | `(phys, body) -> Option<math.Aabb>` | World AABB from the collider's shape and current pose |
| `move_support_velocity` | `(phys, body) -> math.Vec3` | Linear velocity of the body (zero when unknown) |
| `move_push_bodies` | `(mut phys, base, bodies, step, input, config, cfg: PushConfig) -> () fails { PhysicsError }` | At most one impulse per step, for the first `Wall` contact on a listed body |
| `PushConfig` | `character_mass = 80`, `max_push_mass = 80`, `max_impulse = 2` (kg, kg·m/s per step) | Push policy |

Push rules:

- Only `BodyKind.Dynamic` bodies with mass `<= max_push_mass` are pushed.
  Heavier, static and kinematic bodies stay solid: the character is blocked
  and the body does not move (tested with 500 kg and static crates).
- Impulse magnitude `min(character_mass * speed_in, max_impulse)`, applied
  opposite to the contact normal at the body's center. `speed_in` is the
  wish direction's speed into the wall times `max_speed`, not the
  post-contact velocity (the controller zeroes that against a wall).
- The character's velocity is never changed by the crate: no recoil.

Limits:

- Crates are boxes of their AABB at the current pose: a rotated crate is
  approximated by its bounds, and it is only as exact as that box.
- `collider_world_aabb` lags the body by up to one sub-step after
  `World.step`; use `move_body_aabb` (this is why the bridge computes it
  from the pose).
- The world is rebuilt per step (`base` cloned); cost grows with the number
  of listed bodies and the base world, which is fine for a few crates and
  platforms, not for crowds.
- Riding: the carry happens only while grounded at step entry. A jump or a
  walk-off keeps the character's own velocity; the support's velocity is not
  added (a jump from a rising lift starts at the character's own
  `jump_speed`; the lift's speed is not added).
- Vertical following at ordinary speeds is also done by the ground snap
  (`snap_distance` = 0.25 m per step). The carry is what keeps the character
  on a support that moves more than `snap_distance` in one step (`> 15 m/s`
  at 60 Hz), and it keeps the match exact without relying on the snap.

## Example and proof — `examples/move_probe`

`examples/move_probe` runs a scripted capsule on a static course (three
stairs to a platform, a drop, a height-field ramp, a plateau, a wall with a
side opening, a bypass, a jump in place, a goal and a 60-tick rest check).
It runs the course twice in-process and compares the final state hash and
proof chain.

```sh
./scripts/blood build move_probe.main --release -o out/move_probe
env -u LD_LIBRARY_PATH ./out/move_probe
env -u LD_LIBRARY_PATH ./out/move_probe --json
./scripts/blood test --release move_probe --show-output
./scripts/blood test --release sang.move.controller --show-output
```

Human report lists every check with OK/FAIL and detail, the final position,
state hash, proof chain hash and contacts. `--json` prints one object with
`schema_version`, `result`, `all_ok`, `steps`, `ticks`, `state_hash`,
`chain_hash`, `max_penetration`, `position`, `velocity`, `grounded`,
`surface`, `contacts`, `phases` and `checks`. Exit codes: `0` all checks
pass, `4` a check failed, `2` usage error, `1` controller/runtime error.

Measured scripted run: `337` steps, state hash `11349505139765872912`,
chain hash `13177793759599129219`, max penetration `2.98e-8` m; two
independent executions produce byte-identical human and JSON reports.

## Limits

- Kinematic, capsule-only controller over a **static** world: solid boxes
  (axis-aligned or yaw-oriented) and one bilinear height field (Y heights);
  no arbitrary sloped solid boxes, no trimesh. Moving bodies enter the world
  only through `body_bridge.blood`, as AABB boxes rebuilt by the caller each
  step (see below).
- Gravity is vertical Y only (custom strength sign/zero allowed); sideways
  or arbitrary-direction gravity is not supported.
- Step-up may advance forward by up to `max(move delta, radius +
  MOVE_SKIN)` when it lands on a low step; it is a bounded kinematic lift
  and probe, not a continuous capsule cast around edges.
- Height-field terrain is point-sampled under the capsule center; the
  capsule rim can overlap a steep height-field edge.
- `jump` is a level request, not an edge: holding it re-jumps on landing.
- Orientation/rotation, ladders, wall run, crouch, combat
  and animation hooks are out of scope (`sang.move.locomotion` later).
- Hash determinism is same-build/platform only.