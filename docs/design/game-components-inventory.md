# Game components inventory (roadmap point 10, step 1)

Scope: what each existing game writes on its own for events, triggers,
objectives and identifiers, and what the new `sang.game` package generalizes.
Rule applied throughout: generalize only what at least two games use; no ECS,
no script engine (see research note 08, section 3).

## What each game writes today

### minimal (examples/minimal/minimal.blood)

- State: `EngineState` (tick, yaw, pitch, turn, tilt, paused, generation).
- Input: an `Input` enum; `apply_input` then `tick` per fixed step.
- Events: none. Triggers: none. Objectives: none. Identifiers: none.
- Fingerprint: `engine_state_hash` in examples/minimal/engine_replay.blood.

### Courier (examples/proofs/proofs.blood, `pf_courier`)

- Turn-based command game: each move word drives 20 walk ticks.
- Objectives inline: a `parcel` bool set by a proximity check at each turn
  boundary, a delivery check (parcel + proximity to the goal), a timeout at
  turn 12; the status is a returned string ("playing", "delivered",
  "timeout", "invalid").
- Events: none. Triggers: the proximity checks are inline code, not data.
- Identifiers: none. Replay: none (no log, no fingerprints).
- Constants (speed, radius, goal, turn limit) are file constants.

### Missions (sang/env/procgen/procgen_mission.blood)

- Objectives as data: `MissionLayout` (key, door, objective cells, time
  limit, closed streets).
- State machine inline: `MissionState` (key_taken, door_open, goal_reached,
  failed, ticks) advanced by `mission_state_step` with inline cell checks.
- Triggers: the key/door/objective checks are inline code on cells.
- Identifiers: world ids (`world_id`, u64 with kind bits, mission kind 9).
- Events: none.

### Corridor proofs game (examples/proofs/proofs.blood, `Runner`)

- Per-tick step, `ReplayLog`, fingerprint chain, hazard rule inline.
- No events, triggers, objectives or identifiers beyond position and tick.

## What sang.game generalizes (two users each)

| Component | Users | Shape |
|---|---|---|
| Persistent ids | Courier (converted), waves | `IdBook`: monotonic, retired ids tombstoned, travels with the state |
| Event queue | Courier (converted), waves | `EventQueue`: FIFO, fixed capacity, overflow refused and counted |
| Zone triggers | Courier (converted), waves | `ZoneTrigger`: strict radius zone, enter/exit edges, once, tick delay |
| Objectives + rules | Courier (converted), waves | `ObjectiveBook` (ordered, Pending/Done/Failed) + `GameRule` data |
| Prefabs with variants | Courier (converted), waves | `Prefab`/`PrefabSet`: named fields, variant overrides, typed errors |

Not generalized (single user or out of scope): the mission grid overlay, the
walk bot, nav links, any save-file format, any ECS or script layer.

## Fingerprint contract

Each component exposes a `*_hash` built on the deterministic
`sang.core.base` mixer, folding every field that influences the future one at
a time, in a fixed documented order, lengths included; a game folds them
into its `ProofHasher` the same way and hands the resulting
`fn(S) -> u64` to `sang.proofs.replay_run`. Courier keeps two separate
fingerprints: `courier_hash` hashes exactly its legacy fields with the
pre-conversion formula so pre/post conversion fingerprints compare equal
(the equivalence proof), and `courier_full_hash` hashes its full state —
every field that influences the future, one per round; the rules, constant
per run, are folded once at the start, the collision world is folded once
at state creation through `collision_world_hash`, and the build constants
(constant per build) are documented as not folded — and is what `replay_run`
chains; waves hashes its full state the same way.
