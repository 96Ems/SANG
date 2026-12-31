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
   If `r.crushed` or `r.blocked`, handle it (the state is not teleported).
3. `mw = move_world_with_bodies(base, phys, all)` (support included, so the
   ground snap lands on it), then `step = move_step(r.state, input, config, mut mw, dt)`.
4. `move_push_bodies(mut phys, base, all, step, input, config, PushConfig {})`.

`base` is the static `MoveWorld`; it is borrowed and never changed.

## API

| Item | Signature | Meaning |
|---|---|---|
| `move_world_with_bodies` | `(base, phys, bodies: [BodyId]) -> MoveWorld fails { PhysicsError }` | Copy of `base` plus one box per body at its current pose; solid index of `bodies[k]` is `base_count + k`. `InvalidInput` when a body has no collider |
| `move_body_aabb` | `(phys, body) -> Option<math.Aabb>` | World AABB from shape and current pose |
| `move_support_velocity` | `(phys, body) -> math.Vec3` | Linear velocity of the body (zero when unknown) |
| `move_ride` | `(state, base, phys, others, support, config, dt) -> MoveCarry fails { PhysicsError, MoveError }` | Carry for one step (see the controller's `move_carry`) |
| `move_push_bodies` | `(mut phys, base, bodies, step, input, config, cfg: PushConfig) -> () fails { PhysicsError }` | At most one impulse per step, for the first `Wall` contact on a listed body. `InvalidInput` if `cfg` is invalid |
| `PushConfig` | `character_mass = 80`, `max_push_mass = 80`, `max_impulse = 2` | Push policy, all fields finite and `>= 0` |

## Push rules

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

## Riding rules

- The carry happens only while grounded at entry; a jump or a walk-off keeps
  the character's own velocity (the support's velocity is not added).
- A rising support under a ceiling yields `crushed`; a support pushing into a
  wall yields `blocked`. Both are tested at 1 m/s and 20 m/s (ceiling) and
  against a wall.
- Vertical following at ordinary speeds is also done by the ground snap
  (`snap_distance` = 0.25 m per step); the carry keeps the character on a
  support faster than that (above 15 m/s at 60 Hz).

## Limits

- Crates are their world AABB at the current pose: rotated crates are
  approximated by their bounds.
- `collider_world_aabb` lags the body by up to one sub-step after
  `World.step`; the package uses `move_body_aabb` instead.
- The world is rebuilt per step (`base` cloned): cost grows with the number of
  listed bodies. Fine for a few crates and platforms.

## Tests and example

- `./scripts/blood test --release sang.move.bodies`: push, bounds, bounded
  impulse, invalid config, platform, lifts, ceiling, wall, leaving, jump,
  determinism.
- `examples/move_probe` calls it (`body_probe.blood`: a pushed crate and a
  1 m/s lift); its test checks both.
