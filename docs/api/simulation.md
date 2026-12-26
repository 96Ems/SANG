# Simulation

Deterministic fixed-timestep simulation, clock, collisions, and terrain
generation.

## Fixed timestep — `engine.blood`

The simulation advances only in `tick()`, by fixed steps of 1/60 s.
`apply_input()` modifies state without advancing time, preserving
bit-exact replays (`same_state()` compares bits).

| Item | Signature |
|---|---|
| Constants | `TICKS_PER_SECOND = 60`, `FRAME_NS = 16_666_667`, `FIXED_DT = 0.016666667f32` |
| `Input` | enum Copy: `Idle Left Right Up Down Reset` |
| `EngineState` | `{ tick, yaw, pitch, turn, tilt, paused, generation, debug: DebugState }` |
| `apply_input` | `(mut s: EngineState, input: Input) -> EngineState` — without advancing time |
| `tick` | `(mut s: EngineState) -> EngineState` — exactly one fixed step (unless paused) |
| `toggle_pause` | `(mut s: EngineState) -> EngineState` — increments `generation` |
| `same_state` | `(a, b: EngineState) -> bool` — compares **bits** (replays) |

Call pattern: `s = tick(mut s)`.

## Fixed clock — `fixed_clock.blood`

Independent of UI timers. The game loop calls `advance_fixed` each frame,
executes `game_tick` `steps` times, then renders — **without a timer chain**.

| Item | Signature |
|---|---|
| `FixedClock` | struct Copy `{ last_ns, accumulator_ns, max_steps }` |
| `FixedAdvance` | struct Copy `{ steps, dropped_ns }` |
| `fixed_clock` | `(now_ns: u64, max_steps: u64) -> FixedClock` — `max_steps` 0 clamped to 1 |
| `fixed_reset` | `(clock: FixedClock, now_ns: u64) -> FixedClock` — pause/restart without debt |
| `advance_fixed` | `(mut clock: FixedClock, now_ns: u64) -> (FixedClock, FixedAdvance)` |

`advance_fixed` contract: `elapsed = now - last` (0 if `now < last`, backward
clock: no tick, new base accepted without burst); catch-up bounded to
`max_steps * FRAME_NS` per call, excess counted in `dropped_ns`;
`steps = capped / FRAME_NS` (<= `max_steps`); remainder `< FRAME_NS` kept in
`accumulator_ns`.

```blood
let next = advance_fixed(mut clock, now_ns)
for _ in 0..next.1.steps { state = game_tick(mut state) }
render(state)                          // then render
clock = next.0
```

## 2D collisions on the XZ plane — `collision.blood`

Circle vs circle, circle vs axis-aligned box (AABB), ray casts, and spatial
hashing for broad-phase. All computation on the XZ plane (Y is height).

Key types: `CollisionCircle { center: Vec3, radius: f32 }`,
`CollisionAabb { min_x, min_z, max_x, max_z }`, `CollisionWorld` (spatial
hash grid).

Key functions:

| Item | Signature |
|---|---|
| `circle_vs_circle` | `(a: CollisionCircle, b: CollisionCircle) -> bool` |
| `circle_vs_aabb` | `(c: CollisionCircle, box: CollisionAabb) -> bool` |
| `aabb_contains_circle` | `(box: CollisionAabb, c: CollisionCircle) -> bool` |
| `ray_vs_circle` | `(origin: Vec3, dir: Vec3, c: CollisionCircle) -> Option<f32>` — distance along ray |
| `ray_vs_aabb` | `(origin: Vec3, dir: Vec3, box: CollisionAabb) -> Option<f32>` |
| `collision_world_new` | `(cell_size: f32) -> CollisionWorld` |
| `add_circle` / `add_box` | `(mut world, shape) -> u64` — returns entity id |
| `remove_entity` | `(mut world, id: u64) -> bool` |
| `world_clear` | `(mut world: CollisionWorld)` |
| `query_near` | `(world, center: Vec3, radius: f32) -> Vec<u64>` — broad-phase |
| `resolve_circle_vs_world` | `(mut world, c: CollisionCircle, iterations: u32) -> Vec3` — push-out |

Constants: `COLLISION_GRID_CELLS`, `COLLISION_GRID_MAX_CELLS`,
`COLLISION_MOVE_ITERATIONS`, `COLLISION_RESOLVE_ITERATIONS`,
`COLLISION_TOUCH_EPS`.

## Procedural terrain — `procgen.blood`

Deterministic height maps from integer seeds. Same seed always produces
the same terrain.

| Item | Signature |
|---|---|
| `ProcTerrainConfig` | struct `{ size: f32 = 200.0, ... }` — terrain square side in meters |
| `proc_hash_u32` | `(x: u32) -> u32` — deterministic hash |
| `proc_value_noise` | `(x: f32, z: f32, seed: u32) -> f32` — value noise in [0,1] |
| `proc_fbm` | `(x: f32, z: f32, seed: u32, octaves: u32) -> f32` — fractal Brownian motion |
| `proc_height_at` | `(config, x: f32, z: f32) -> f32` — terrain height at world position |
| `proc_generate_mesh` | `(config) -> ProcTerrainMesh` — vertex/index buffers |

Units: `size` in meters, heights in meters. Default `size = 200.0`.