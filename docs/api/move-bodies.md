# Bodies coupling — package `sang.move.bodies`

Couples `sang.move.controller` characters to `sang_physics` bodies: riding
kinematic platforms and elevators, and pushing light dynamic crates. The
package depends on both; neither of them depends on it (`sang_physics` is
optional and stays independent of the controller).

- **Package**: `sang.move.bodies` (workspace member `sang/move/bodies/`).
- **Dependencies**: `math`, `sang.move.controller`, `sang_physics`.
- **Caps**: `caps: []`.
- **Namespace**: `sang.r#move.bodies`.

## Frame order (the caller owns it)

1. `phys.step(dt)`: platforms and crates move.
2. `r = move_ride(state, base, phys, others, support, config, dt)`:
   carries a grounded character with `support`. `others` lists every listed
   body except `support`; the sweep runs against them only.
   If `r.crushed` or `r.blocked`, handle it before step 3 (see "Crushed").
3. `mw = move_world_with_bodies(base, phys, all)` (support included, so the
   ground snap lands on it), then `step = move_step(r.state, input, config, mut mw, dt)`.
4. `move_push_bodies(mut phys, base, all, step, input, config, PushConfig {})`.

`base` is the static `MoveWorld`; it is borrowed and never changed.

## API

| Item | Signature | Meaning |
|---|---|---|
| `move_world_with_bodies` | `(base, phys, bodies: [BodyId]) -> MoveWorld fails { PhysicsError }` | Copy of `base` plus one box per collider of every listed body, at the current pose. Solids are in body order, then collider order. `InvalidInput` when a body has no collider |
| `move_solid_body` | `(phys, bodies, base_count, index) -> Option<BodyId> fails { PhysicsError }` | Body that owns a solid index of `move_world_with_bodies` |
| `move_support_body` | `(phys, bodies, feet, tol) -> Option<BodyId> fails { PhysicsError }` | Listed body whose top is under `feet` (footprint contains x, z; top within `tol` of `feet.y`). Use it to pick the support for `move_ride` |
| `move_collider_count` / `move_collider_aabb` | `(phys, body)` / `(phys, body, k)` | Collider count of a body; world AABB of one collider at its current pose |
| `move_body_bounds` | `(phys, body) -> Option<math.Aabb> fails { PhysicsError }` | Union of the body's collider AABBs |
| `move_support_velocity` | `(phys, body) -> math.Vec3` | Linear velocity of the body (zero when unknown) |
| `move_ride` | `(state, base, phys, others, support, config, dt) -> MoveCarry fails { PhysicsError, MoveError }` | Carry for one step (see the controller's `move_carry`) |
| `move_push_bodies` | `(mut phys, base, bodies, step, input, config, cfg: PushConfig) -> () fails { PhysicsError }` | At most one impulse per step, for the first `Wall` contact on a listed body. `InvalidInput` if `cfg` is invalid |
| `PushConfig` | `character_mass = 80`, `max_push_mass = 80`, `max_impulse = 2` | Push policy, all fields finite and `>= 0` |

## Push rules

- A body with several colliders touched in the same step gets one impulse
  (its first wall contact). Each listed body gets at most one impulse per step.
- Only `BodyKind.Dynamic` bodies with mass `<= max_push_mass` are pushed.
  Heavier, static and kinematic bodies stay solid and block the character
  (tested with 500 kg and static crates).
- Impulse magnitude `min(character_mass * speed_in, max_impulse)`, applied
  opposite to the contact normal at the body's center. `speed_in` is the
  wish's speed into the wall times `max_speed`, not the post-contact
  velocity (the controller zeroes that against a wall).
- The character's velocity is never changed by the crate: no recoil.
- `PushConfig` with a NaN, infinite or negative field is refused with
  `PhysicsError.InvalidInput` before any impulse (a NaN `max_impulse` would
  otherwise remove the bound).

## Crushed: what the game must do

`r.crushed` means a ceiling blocks a rising support and no position keeps
the character on it. `move_ride` has not moved the character through the
ceiling: `r.state` is the last valid sweep position. The game must then do
one of the following before calling `move_step` again:

1. **Stop the support**: set its velocity to zero. The character stays where
   it is, with the head against the ceiling.
2. **Reverse the support**: set the velocity downward. The next rides carry the
   character down; the snap then lands it on the lowered top.
3. **Inflict damage or eject** the character, and skip `move_step` for that
   frame.

If the game keeps the support moving up and calls `move_step` on the returned
state, the feet are snapped up with the lift and the head goes into the
ceiling: the penetration grows to 0.3 to 0.7 m (measured in
`examples/move_probe`, test "ignoring crushed penetrates the ceiling").
`move_penetration` reports it, but nothing corrects it automatically.

The example `examples/move_probe/body_probe.blood` (`body_probe_crush`)
does option 2: on `crushed` it reverses the lift for 30 steps, then stops it.
The character ends on the lift with penetration <= 1.5 mm.

## Riding rules

- The carry happens only while grounded at entry; a jump or a walk-off keeps
  the character's own velocity (the support's velocity is not added).
- A rising support under a ceiling yields `crushed`; a support pushing into a
  wall yields `blocked`. Both are tested at 1 m/s and 20 m/s (ceiling) and
  against a wall.
- A character standing at a joint between two boxes of one body, or on either
  box, stays on it; the whole body is the support and is excluded from the
  carry sweep.
- Vertical following at ordinary speeds is also done by the ground snap
  (`snap_distance` = 0.25 m per step); the carry keeps the character on a
  support faster than that (above 15 m/s at 60 Hz).

## Limits

- Crates are their world AABB at the current pose: rotated crates are
  approximated by their bounds.
- `collider_world_aabb` lags the body by up to one sub-step after
  `World.step`; the package computes AABBs from the pose (`move_collider_aabb`).
- The world is rebuilt per step (`base` cloned): cost grows with the number of
  listed bodies. Fine for a few crates and platforms.

## Tests and example

- `./scripts/blood test --release sang.move.bodies`: push, bounds, bounded
  impulse, invalid config, platform, lifts, ceiling, wall, leaving, jump,
  determinism.
- `examples/move_probe` calls it (`body_probe.blood`: a pushed crate and a
  1 m/s lift); its test checks both.
