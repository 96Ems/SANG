# Simulation

Deterministic fixed-timestep simulation, clock, collisions, and terrain
generation.

## Fixed timestep — witness package `minimal` (`examples/minimal/minimal.blood`)

The simulation advances only in `tick()`, by fixed steps of 1/60 s.
`apply_input()` modifies state without advancing time, preserving
bit-exact replays (`same_state()` compares bits). The 60 Hz constants
`TICKS_PER_SECOND = 60`, `FRAME_NS = 16_666_667`, `FIXED_DT = 0.016666667f32`
live in the core package `sang.core.time`. The demo `EngineState`, `Input` and
fixed-step functions live in the pure witness package `minimal`
(`examples/minimal/`, no UI/GPU/audio/render dependency; 8 tests: 2 pure witness tests, the isometric camera test using test_deps sang.render/math, and 5 base-engine replay adapter tests; the adapter depends on `sang.proofs`).

| Item | Signature |
|---|---|
| Constants | in `sang.core.time`: `TICKS_PER_SECOND = 60`, `FRAME_NS = 16_666_667`, `FIXED_DT = 0.016666667f32` |
| `minimal.Input` | enum Copy: `Idle Left Right Up Down Reset` |
| `minimal.EngineState` | `{ tick, yaw, pitch, turn, tilt, paused, generation, debug: DebugState }` |
| `apply_input` | `(mut s: minimal.EngineState, input: minimal.Input) -> EngineState` — without advancing time |
| `tick` | `(mut s: minimal.EngineState) -> minimal.EngineState` — exactly one fixed step (unless paused) |
| `toggle_pause` | `(mut s: minimal.EngineState) -> minimal.EngineState` — increments `generation` |
| `same_state` | `(a, b: minimal.EngineState) -> bool` — compares **bits** (replays) |
| `engine_state_hash` | `(s: minimal.EngineState) -> u64` — base-state fingerprint, adapter in `engine_replay.blood` |
| `replay_input_default` | `(word: u32) -> minimal.Input` — log word mapping, adapter |
| `replay_run_engine` | `(log, move initial, map) -> EngineReplay` — replays a log through `sang.proofs.replay_run`, adapter |

Call pattern: `s = minimal.tick(mut s)`.

## Fixed clock — package `sang.core.time` (`fixed_clock.blood`)

Pure core package (`sang/core/time/`, namespace `sang.core.time`, `caps: []`, no deps,
no UI dependency). Independent of UI timers. The game loop calls
`advance_fixed` each frame, executes `game_tick` `steps` times, then renders —
**without a timer chain**.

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
let next = sang.core.time.advance_fixed(mut clock, now_ns)
for _ in 0..next.1.steps { state = game_tick(mut state) }
render(state)                          // then render
clock = next.0
```

## Unified static geometry world — package `sang.collision`

Pure code package `sang.collision` (folder `sang/collision/`, namespace
`sang.collision`, `caps: []`, dep `math`; no GPU/UI dependency, no service,
no clock). Sources: `collision.blood` (2D XZ) and `solids.blood` (3D). One static
`CollisionWorld` stores every collider in one `Vec` (stable id) and one
bounded dense XZ grid (per-layer chained cell heads). A collider carries a
shape (circle / vertical cylinder, exact XZ-aligned box, or yaw-oriented box),
a vertical extent (`min_y..max_y`), a layer bit (`COLLIDER_LAYER_SIMULATION`
or `COLLIDER_LAYER_VISUAL`) and a stable id. Two query families read the same
storage: XZ queries in `collision.blood` (simulation layer by default, the
game path) and 3D queries in `solids.blood` (sphere, capsule, ray, ground;
visual layer by default). Layer-mask variants query any mask and return the
global collider id.

The 2D XZ path is **bit-for-bit identical** to the historical collision world:
same formulas, grid cell size, cell traversal and tie-break (smallest `t`,
then ascending layer index, then circle before box). Layers never renumber
each other: XZ queries return simulation-layer indices (0, 1, ...), 3D queries
return visual-layer indices (0, 1, ...), and `collider_count` /
`collider_at` enumerate all colliders with their global stable id. An aligned
box uses exact `min_x/min_z/max_x/max_z` arithmetic and never passes through
`sin/cos` of a zero yaw.

```blood
@derive(Copy)
pub struct CollisionCircle { pub x: f32, pub z: f32, pub radius: f32 }

@derive(Copy)
pub struct CollisionAabb { pub min_x: f32, pub min_z: f32, pub max_x: f32, pub max_z: f32 }

@derive(Copy)
pub struct CollisionHit {
    pub t: f32              // [0, 1] along the sweep/segment
    pub index: u64          // layer index (legacy XZ/3D) or global id (layer variants)
    pub is_box: bool
    pub normal_x: f32       // push normal (unit)
    pub normal_z: f32
}

@derive(Copy)
pub enum CollisionShape {
    Circle { circle: CollisionCircle }
    Box { box: CollisionAabb }
}

@derive(Copy)
pub enum ColliderShape {
    Circle { circle: CollisionCircle }
    AlignedBox { box: CollisionAabb }
    OrientedBox { center_x: f32, center_z: f32, half_x: f32, half_z: f32, yaw: f32 }
}

@derive(Copy)
pub struct Collider {
    pub shape: ColliderShape
    pub min_y: f32
    pub max_y: f32
    pub layer: u32
    pub id: u64
}

pub struct CollisionWorld { /* one Vec<Collider> + one bounded dense grid */ }

pub const COLLISION_GRID_CELLS: u64 = 128u64
pub const COLLISION_GRID_MAX_CELLS: u64 = 256u64
pub const COLLISION_RESOLVE_ITERATIONS: u64 = 8u64
pub const COLLISION_MOVE_ITERATIONS: u64 = 8u64
pub const COLLISION_TOUCH_EPS: f32 = 0.00001f32
pub const COLLIDER_LAYER_SIMULATION: u32 = 1u32
pub const COLLIDER_LAYER_VISUAL: u32 = 2u32
pub const COLLIDER_LAYER_ALL: u32 = 3u32

// Constructors / normalization
pub fn collision_circle(x: f32, z: f32, radius: f32) -> CollisionCircle
pub fn collision_aabb(min_x: f32, min_z: f32, max_x: f32, max_z: f32) -> CollisionAabb
pub fn collision_aabb_normalize(box: CollisionAabb) -> CollisionAabb

// Overlaps, containment, closest point, normals
pub fn circles_overlap(a: CollisionCircle, b: CollisionCircle) -> bool
pub fn circle_aabb_overlap(circle: CollisionCircle, box: CollisionAabb) -> bool
pub fn aabb_overlap(a: CollisionAabb, b: CollisionAabb) -> bool
pub fn circle_contains_point(circle: CollisionCircle, x: f32, z: f32) -> bool
pub fn circle_contains_circle(outer: CollisionCircle, inner: CollisionCircle) -> bool
pub fn aabb_contains_point(box: CollisionAabb, x: f32, z: f32) -> bool
pub fn aabb_contains_aabb(outer: CollisionAabb, inner: CollisionAabb) -> bool
pub fn aabb_contains_circle(box: CollisionAabb, circle: CollisionCircle) -> bool
pub fn closest_point_aabb(x: f32, z: f32, box: CollisionAabb) -> (f32, f32)
pub fn circle_circle_normal(moving: CollisionCircle, obstacle: CollisionCircle) -> (f32, f32)
pub fn circle_aabb_normal(circle: CollisionCircle, box: CollisionAabb) -> (f32, f32)

// Anti-tunneling sweeps (t in [0, 1]) and raycast/segment
pub fn sweep_circle_circle(from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32, obstacle: CollisionCircle) -> Option<CollisionHit>
pub fn sweep_circle_aabb(from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32, box: CollisionAabb) -> Option<CollisionHit>
pub fn ray_circle(origin_x: f32, origin_z: f32, dx: f32, dz: f32, circle: CollisionCircle) -> Option<CollisionHit>
pub fn ray_aabb(origin_x: f32, origin_z: f32, dx: f32, dz: f32, box: CollisionAabb) -> Option<CollisionHit>
pub fn segment_aabb(ax: f32, az: f32, bx: f32, bz: f32, box: CollisionAabb) -> Option<CollisionHit>

// Local resolution and bounds
pub fn resolve_circle_circle(x: f32, z: f32, radius: f32, obstacle: CollisionCircle) -> (f32, f32)
pub fn resolve_circle_aabb(x: f32, z: f32, radius: f32, box: CollisionAabb) -> (f32, f32)
pub fn clamp_circle_to_aabb(x: f32, z: f32, radius: f32, bounds: CollisionAabb) -> (f32, f32)

// Static world + bounded dense spatial grid + layers
pub fn collision_world_new(cell_size: f32) -> CollisionWorld
pub fn collision_world_new_bounds(cell_size: f32, origin_x: f32, origin_z: f32, cells_x: u64, cells_z: u64) -> CollisionWorld
pub fn add_circle(mut world: CollisionWorld, circle: CollisionCircle) -> u64
pub fn add_box(mut world: CollisionWorld, box: CollisionAabb) -> u64
pub fn add_collider(mut world: CollisionWorld, layer: u32, shape: ColliderShape, min_y: f32, max_y: f32) -> u64
pub fn world_clear(mut world: CollisionWorld) -> ()
pub fn world_count(world: CollisionWorld) -> u64
pub fn collision_world_count(world: CollisionWorld) -> u64
pub fn collider_count(world: CollisionWorld) -> u64
pub fn collider_at(world: CollisionWorld, index: u64) -> Option<Collider>
pub fn world_collider(world: CollisionWorld, index: u64) -> Option<CollisionShape>
pub fn world_set_bounds(mut world: CollisionWorld, bounds: CollisionAabb) -> ()
pub fn world_clear_bounds(mut world: CollisionWorld) -> ()
pub fn query_circle(world: CollisionWorld, x: f32, z: f32, radius: f32) -> Vec<u64>
pub fn query_circle_layer(world: CollisionWorld, mask: u32, x: f32, z: f32, radius: f32) -> Vec<u64>
pub fn sweep_circle(world: CollisionWorld, from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32) -> Option<CollisionHit>
pub fn sweep_circle_world(world: CollisionWorld, from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32) -> Option<CollisionHit>
pub fn sweep_circle_layer(world: CollisionWorld, mask: u32, from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32) -> Option<CollisionHit>
pub fn raycast(world: CollisionWorld, origin_x: f32, origin_z: f32, dx: f32, dz: f32) -> Option<CollisionHit>
pub fn raycast_layer(world: CollisionWorld, mask: u32, origin_x: f32, origin_z: f32, dx: f32, dz: f32) -> Option<CollisionHit>
pub fn resolve_circle_world(world: CollisionWorld, x: f32, z: f32, radius: f32) -> (f32, f32)
pub fn resolve_circle_world_layer(world: CollisionWorld, mask: u32, x: f32, z: f32, radius: f32) -> (f32, f32)
pub fn move_circle(world: CollisionWorld, x: f32, z: f32, dx: f32, dz: f32, radius: f32) -> (f32, f32, bool)
pub fn move_circle_layer(world: CollisionWorld, mask: u32, x: f32, z: f32, dx: f32, dz: f32, radius: f32) -> (f32, f32, bool)
```

Example: world + buildings/rocks + entity movement + swept projectile +
3D read API:

```blood
let world = sang.collision.collision_world_new(4.0f32) // 128x128 centered grid, [-256, 256)
sang.collision.world_set_bounds(mut world, sang.collision.collision_aabb(-100.0f32, -100.0f32, 100.0f32, 100.0f32))
let building = sang.collision.add_box(mut world, sang.collision.collision_aabb(10.0f32, -4.0f32, 20.0f32, 4.0f32))
let rock = sang.collision.add_circle(mut world, sang.collision.collision_circle(-6.0f32, 8.0f32, 1.5f32))

// Circle entity: slides along walls, bounded to world, anti-tunneling.
let moved = sang.collision.move_circle(world, 0.0f32, 0.0f32, 4.0f32, 1.0f32, 0.5f32)
let next_x = moved.0
let next_z = moved.1
let hit_something = moved.2

// Projectile: first hit over the whole movement (t in [0, 1]).
let shot = sang.collision.sweep_circle(world, 0.0f32, 0.0f32, 30.0f32, 0.0f32, 0.25f32)
match shot {
    .Some(h) => {
        // h.t, h.index (building or rock), h.is_box, h.normal_x/z
        let impact_x = 0.0f32 + 30.0f32 * h.t
        let impact_z = 0.0f32
    },
    .None => (), // no obstacle on the segment
}

// Sorted duplicate-free local candidates for a game radius/zone.
let near = sang.collision.query_circle(world, 0.0f32, 0.0f32, 6.0f32)

// 3D consumer read API: count, then shape / pose / extent / layer / id.
let total = sang.collision.collider_count(world)
let i = 0u64
while i < total {
    match sang.collision.collider_at(world, i) {
        .Some(c) => { let _ = c.id; let _ = c.layer; let _ = c.shape; let _ = c.min_y; let _ = c.max_y },
        .None => {},
    }
    i += 1u64
}
```

- **Grid**: bounded dense `cells_x * cells_z` (default 128x128, max 256x256
  per side), integer cells, chained lists stored in `Vec`s (no HashMap).
  Each layer has its own cell head chain inside the same grid; `add_circle`
  and `add_box` add simulation-layer colliders (vertical extent defaults to
  0..0), `add_solid` / `add_collider(..., COLLIDER_LAYER_VISUAL, ...)` add
  visual-layer colliders with explicit extent. Each insertion adds O(covered
  cells) nodes, memory size bounded by collider count x covered cells.
  `query_circle` returns the increasing-sorted duplicate-free simulation
  indices; `query_circle_layer` returns global ids for any mask. Out-of-grid
  coordinates are clamped to edge cells.
- **Movement**: `move_circle` first de-penetrates via `resolve_circle_world`
  (iterative bounded to 8 iterations, clamped to bounds if
  `world_set_bounds`), then performs a continuous sweep of the remaining
  movement, removes the incoming component along the normal (sliding) and
  repeats at most 8 times. `move_circle(...).2` is `true` if there was
  contact, de-penetration or clamp. `resolve_circle_world` also pushes out
  of obstacles but without swept sliding. The `_layer` variants take a
  layer mask.
- **Degenerate cases**: radius <= 0 or non-finite cleaned to 0; inverted
  box normalized; `dx = dz = 0` without overlap => `.None`, with overlap =>
  `t = 0`; initially penetrating contact => `t = 0`; tangential/grazing
  sweep touch => `.None` (sliding is not blocked); ray/segment with origin
  inside or on the shape => `t = 0`. `circle_aabb_normal` and
  `resolve_circle_aabb` choose the closest face with fixed tie order min_x,
  max_x, min_z, max_z.
- **Costs/limits**: queries O(overlapped cells + candidate colliders)
  instead of O(N); grid initialized in O(cells_x * cells_z) (128x128 by
  default); movement bounded to 8 sweep iterations and 8 de-penetration
  iterations; no rotating box or Y slope (pure XZ). For a world larger
  than the default grid, use `collision_world_new_bounds` with an adapted
  `cell_size`.

## Procedural terrain generation — `sang.env.procgen` (`sang/env/procgen/procgen.blood`)

Pure and deterministic module (no service, no clock) to produce an indexed
heightfield terrain, mixable with GLB assets.

```blood
@derive(Copy)
pub struct ProcTerrainConfig {
    pub size: f32 = 200.0f32       // side of the square centered on origin
    pub cells: u64 = 96u64         // 1..=160
    pub seed: u64 = 1u64
    pub flat_radius: f32 = 18.0f32 // central flat disk at y = base_y
    pub blend: f32 = 24.0f32       // transition width (smooth)
    pub height: f32 = 14.0f32      // max relief above base_y
    pub base_y: f32 = 0.0f32
    pub ridge: f32 = 0.5f32        // 0 soft, 1 ridges
    pub roughness: f32 = 0.5f32
}

@derive(Copy, Eq)
pub enum ProcGenError {
    NonFiniteConfig, BadSize, BadCells, BadBlend, BadHeight,
}

pub const PROC_TERRAIN_MAX_CELLS: u64 = 160u64

pub fn procgen_error_message(err: ProcGenError) -> str
pub fn proc_terrain_validate(cfg: ProcTerrainConfig) -> () fails { ProcGenError }
pub fn proc_terrain_vertex_count(cfg: ProcTerrainConfig) -> u64
pub fn proc_terrain_triangle_count(cfg: ProcTerrainConfig) -> u64

pub fn proc_hash_u64(x: u64) -> u64
pub fn proc_hash_u32(x: u32) -> u32
pub fn proc_value_noise2(seed: u64, x: f32, z: f32) -> f32 // [-1, 1]
pub fn proc_fbm2(seed: u64, x: f32, z: f32, octaves: u64) -> f32 // [-1, 1]

pub fn proc_terrain_height(cfg: ProcTerrainConfig, x: f32, z: f32) -> f32
pub fn proc_terrain_material() -> GlbMaterial
pub fn proc_terrain_scene(cfg: ProcTerrainConfig) -> GlbStaticScene fails { ProcGenError }
```

Call example:

```blood
let cfg = sang.env.procgen.ProcTerrainConfig { seed: 42u64, cells: 96u64, size: 200.0f32 }
let y = sang.env.procgen.proc_terrain_height(cfg, 35.0f32, -20.0f32) // same input => same f32 bits
let scene = sang.env.procgen.proc_terrain_scene(cfg)?
let (lo, hi) = sang.assets.gltf.glb_scene_bounds(scene)?
// scene.primitives[0].material.name == "proc_terrain" (light base_color,
// roughness 0.92, metallic 0, double_sided false); UVs at zero at render.
```

- **Determinism**: f32 hash/grid + `@overflow(wrap)` for u64/u32 mixes;
  same `cfg` + coordinates => same bits. `proc_terrain_height` is exactly
  `base_y` within `r <= flat_radius`, rises smoothly over `blend`, then
  forms hills/ridges growing toward the edge (ring) bounded within
  `[base_y, base_y + height]`.
- **Scene**: Y-up world positions, normals smoothed by normalized central
  finite differences, indices with outward winding (+Y), coherent
  `GlbInfo` (`indexed = true`, vertex/index/triangle counts, 1 mesh /
  1 primitive / 1 material). Suitable for `gpu_submit_static_scene` /
  `gpu_submit_mesh`.
- **Limits/budgets**: `cells <= 160` (default 96 => 9409 vertices, 18432
  triangles); `cells = 1` gives 4 vertices / 2 triangles. Typed validation
  refuses size <= 0, flat_radius outside `[0, size/2)`, blend <= 0,
  height < 0 and non-finite floats. Non-finite noise/height inputs => safe
  fallback (0 or `base_y`). No texture; `normals_generated = false` because
  normals are explicitly provided.

## District world — `sang.env.procgen` (`sang/env/procgen/procgen_world.blood`)

One description per district, read by the open-cell grid (navigation) and the solid
boxes (collision). Geometry is built from the same boxes by `sang.env.procgen_geometry`
(section below). Each element has a stable id: a hash chain of its parent id, its kind
and a position key, never an index in a list. District (dx, dz) starts at world
position (36 dx, 36 dz).

```text
pub fn world_id(parent: u64, kind: u64, key: u64) -> u64
pub fn world_district(seed: u64, dx: i64, dz: i64, variant: u64) -> WorldDistrict
pub fn world_boxes(d: WorldDistrict) -> Vec<WorldBox>
pub fn world_distances(g: ProcGrid, from: u64) -> Vec<u64>
pub fn world_route(g: ProcGrid, from: u64, to: u64) -> Vec<u64>
pub const WORLD_UNREACHED: u64 = 999u64
pub fn world_apply_retouches(mut d: WorldDistrict, layer: WorldRetouchLayer) -> WorldRetouchReport
pub fn world_has_detour(d: WorldDistrict) -> bool
pub fn world_is_exit(c: u64) -> bool
pub fn world_access(e: u64) -> u64
pub fn world_lot_of(c: u64) -> u64
```

- **Layout** (seed and position only): biome, the street network, the goal, lots,
  yards and the prop of each yard. Only the four mid-edge exits (`WORLD_EXIT_WEST` 36,
  `WORLD_EXIT_EAST` 44, `WORLD_EXIT_NORTH` 4, `WORLD_EXIT_SOUTH` 76) are fixed. Arteries join
  them through two to four crossroads by L-shaped legs with jogs; in 60 per cent of the
  seeds a second link joins two exits. Dead ends and 2 x 2 squares grow from the arteries.
  A new cell is placed only with exactly one open neighbour, so every open cell is
  reachable from the start. A yard is an open cell whose only open neighbour is a street,
  so every yard is accessible.
- **Goal**: a reachable street cell at least half the furthest distance from the start (and
  at least 8 steps); an exit is the goal in about 15 per cent of the seeds.
- **Route**: the shortest path of open cells from the west exit (36) to the goal,
  breadth-first with west, east, north, south neighbour order; `world_distances` marks
  unreachable cells with the `WORLD_UNREACHED` sentinel (999). The gate counts distinct
  routes as distinct cell sequences of that route, not floating positions; two districts
  with the same streets but different goals count as different routes.
- **Detour** (`world_has_detour`): some cell of the route (not the start's access nor the
  goal) can be closed while the goal stays reachable. Measured over 60000 seeds, 96.3 per
  cent of districts have one; of those, 54.6 per cent keep an alternative route of the same
  length (a bypass through open cells) and 45.4 per cent a strictly longer second itinerary
  (2 to 16 cells longer).
- **Decor** (seed, position and variant): building heights, room counts, door sides and
  prop kinds. A variant never changes the layout.
- **Ids**: a prop's id is a hash of (its building, kind, lot index), so it is the same in
  every variant; a building keeps its id from its lot.
- **Retouches**: `WorldRetouchLayer` holds `Remove`, `Shift(WorldOffset)` or
  `Replace(kind)` entries keyed by id. A removed element keeps its slot with `live`
  false. A target that is gone is listed in `orphans`; it is never applied to another
  element. `refused` counts ops that do not fit (shift or replace a building) and shifts
with a non-finite offset (NaN or infinity), which leave the prop unchanged.
- **Coordinates**: district indices are limited to |dx|, |dz| <= `WORLD_COORD_MAX`
  (200000). Beyond it the f32 world position (36 m per district) can no longer represent
  the 4 m cells and the prop offsets - the first zero-width prop box was measured at
  |dx| = 233017 - so `world_district` refuses with an empty district (no goal, no boxes)
  instead of emitting degenerate boxes. Prop box widths drift by up to 0.2 m from
  |dx| = 100000.

```text
let d = sang.env.procgen.world_district(42u64, 0i64, 0i64, 0u64)
let layer = WorldRetouchLayer { entries: [] }
layer.entries.push(WorldRetouch { target: d.objects[0u64].id, op: .Shift(WorldOffset { dx: 0.5f32, dz: 0.0f32 }) })
let report = world_apply_retouches(mut d, layer)  // report.applied, report.orphans
```

Public items: `WorldBiome` (`Dense`, `Garden`, `Works`), `world_biome_name`, `WorldInterior`,
`WorldBuilding`, `WorldObject`, `WorldBox`, `WorldOffset`, `WorldRetouch`, `WorldRetouchOp`
(`Remove`, `Shift`, `Replace`), `WorldRetouchLayer`, `WorldRetouchReport`, `WORLD_NONE`, `WORLD_COORD_MAX`,
`world_district_id`, `world_step`, `world_building_index`, `world_object_index`; kinds
`WORLD_KIND_DISTRICT`, `WORLD_KIND_LAYOUT`, `WORLD_KIND_BIOME`, `WORLD_KIND_STREET`,
`WORLD_KIND_LOT`, `WORLD_KIND_BUILDING`, `WORLD_KIND_INTERIOR`, `WORLD_KIND_OBJECT`,
`WORLD_KIND_DECOR`; box kinds `WORLD_BOX_BUILDING`, `WORLD_BOX_CRATE`, `WORLD_BOX_DRUM`.

Not built: interior geometry (interiors are described only).

## District geometry — `sang.env.procgen_geometry` (`sang/env/procgen_geometry/procgen_geometry.blood`)

```text
pub fn world_geometry(d: sang.env.procgen.WorldDistrict) -> sang.render.ProcBatch
pub fn mission_geometry(d: sang.env.procgen.WorldDistrict, m: sang.env.procgen.MissionLayout, st: sang.env.procgen.MissionState) -> sang.render.ProcBatch
pub fn mission_markers(d: sang.env.procgen.WorldDistrict, m: sang.env.procgen.MissionLayout) -> sang.render.ProcBatch
pub fn world_render_cost(d: sang.env.procgen.WorldDistrict) -> sang.render.ProcBatchCost
pub fn mission_render_cost(d: sang.env.procgen.WorldDistrict, m: sang.env.procgen.MissionLayout, st: sang.env.procgen.MissionState) -> sang.render.ProcBatchCost
```

One box per `world_boxes` box, batched by `sang.render.proc_batch`, no GLB. This package
depends on `sang.render`; `sang.env.procgen` does not. The same-boxes invariant is
tested here: ten triangles per live box, and collision and geometry keep exactly the same
boxes after a refused non-finite retouch. The district gate (examples/proofs) depends on
this package too and checks the render cost of every seed with it (see below). The same package batches the mission
overlay: `mission_geometry(d, m, st)` emits one box per solid box of
`mission_boxes(d, m, st)` — door panel, street barriers and jump shortcut in
their own colours, distinct from each other and from the district — so mission
geometry and mission collision cannot disagree in any state; when the door
opens, its panel box leaves both lists and the passage becomes visible and
free. `mission_markers(d, m)` adds flat key and objective pads that carry no
collision box.

The render cost of a scene is measured without a GPU by the same builders the upload path
uses: `world_render_cost(d)` and `mission_render_cost(d, m, st)` run the batch through
`sang.render.proc_batch_cost`, which goes through `proc_batch_scene` and
`gpu_model_build_static` and counts what is actually submitted — models, instances, color
and shadow draws, primitives (lots), triangles, vertices, deduplicated materials, lights
(always 0: a batch submits none), the one-time static bytes (vertices + indices +
materials) and the per-frame instance bytes (`gpu_instance_stride` each). Two scenes
add up with `proc_batch_cost_add` (a mission scene is its geometry plus its markers). The
district gate uses these counts as its render budget: a seed whose heaviest scene (the district
alone or, in each mission variant that generates, the mission scene in the initial state)
exceeds the limit is rejected with the typed `render_budget` cause.

## Missions — `sang.env.procgen` (`sang/env/procgen/procgen_mission.blood`)

A stateful mission overlay on a district: a key, a locked door and, for an
infiltration, a jump shortcut, plus barrier cells that close secondary streets
so the door becomes an obligatory passage. The world itself (streets,
buildings, props, ids, retouches) is never changed: the overlay only adds
collision boxes and derives a mission grid from the district grid, so
retouches keyed by id survive a change of mission. Generation is bounded and
deterministic, and a layout is checked by an independent search that knows
nothing of the generator.

```text
pub fn mission_generate(d: WorldDistrict, seed: u64, kind: MissionKind, no_jump: bool) -> MissionGen
pub fn mission_verify(d: WorldDistrict, m: MissionLayout) -> MissionFault
pub fn mission_boxes(d: WorldDistrict, m: MissionLayout, st: MissionState) -> Vec<WorldBox>
pub fn mission_state_new() -> MissionState
pub fn mission_state_step(st: MissionState, m: MissionLayout, bot_cell: u64, door_touched: bool) -> MissionState
pub fn mission_with_time_limit(d: WorldDistrict, m: MissionLayout, measured_ticks: u64) -> MissionLayout
pub fn mission_ideal_ticks(d: WorldDistrict, m: MissionLayout) -> u64
pub fn mission_complete_route(d: WorldDistrict, m: MissionLayout) -> Vec<u64>
pub fn mission_shortcut_gain(d: WorldDistrict, m: MissionLayout) -> u64
pub fn mission_start_pocket(d: WorldDistrict, m: MissionLayout) -> u64
pub fn mission_retype(d: WorldDistrict, seed: u64, old: MissionLayout, kind: MissionKind) -> Option<MissionChange>
pub fn mission_closed(m: MissionLayout, c: u64) -> bool
pub fn mission_closed_cells(m: MissionLayout) -> Vec<u64>
pub fn mission_adjacent(a: u64, b: u64) -> bool
pub fn mission_fault_name(f: MissionFault) -> str
pub fn mission_refusal_name(r: MissionRefusal) -> str
```

- **Generation**: every cell of the start-to-goal route is tried as the door,
  from a hashed offset without repetition. A bounded number of secondary
  streets (never an exit or its access, never a prop cell, the start, the
  goal or the door) are closed until the goal is unreachable with the door
  closed, while with the door open the goal and the four exits stay
  reachable from the start and the start still reaches a cell next to the
  door. The key sits on the start side, not on a prop. Among the door
  candidates the layout with the largest start pocket wins (`mission_start_pocket`,
  5 cells or more targeted), then one carrying a useful shortcut, then the
  largest pocket and gain, ties broken by the hashed order. When no door
  candidate works, the generation returns `MissionGen { layout: .None, reason }`
  with a typed `MissionRefusal` (`NoGoal`, `RouteTooShort`, `NoLock`, `NoKey`,
  `SpawnBlocked`, `ObjectiveBlocked`; `NoShortcut` is kept for compatibility
  but no longer produced: a mission without a useful shortcut is proposed
  without one).
- **State**: `mission_state_step` advances with the player cell — standing on
  the key cell takes the key, touching the door with the key opens it,
  standing on the objective with the door open wins, and a chase past its
  `time_limit` fails. The state acts on collisions and navigation through
  `mission_boxes`: the door panel and the street barriers are solid until the
  door opens.
- **Infiltration shortcut**: a low box (`MISSION_SHORTCUT_HEIGHT` = 0.8 m)
  proposed only when it measurably shortens the complete route (start, key,
  door, objective): `mission_shortcut_gain` compares the route length with
  the shortcut closed and open on the mission grid, and generation keeps the
  best positive gain, ties broken by the hashed order. Candidates are
  building cells whose open neighbours all sit on the same side of the door
  (so the shortcut never bypasses the lock) and closed streets, which then
  carry the low box instead of the high barrier. Without a positive gain
  there is no shortcut. The height sits between the controller step height
  (`MISSION_STEP_HEIGHT` = 0.35 m) and its jump apex (`MISSION_JUMP_APEX` =
  1.05 m): walking blocks, jumping passes — both checked against the real
  `sang.move.controller` in the proofs tests. A no-jump mission and a chase
  carry no shortcut, and `mission_verify` refuses one that does
  (`JumpRequired`), one on the door or an exit (`ShortcutNotBypass`), and one
  that shortens nothing (`ShortcutUseless`).
- **Chase**: no shortcut; `mission_with_time_limit` sets the limit from the
  bot-measured ticks of the complete route with the documented margin
  (`MISSION_TIME_MARGIN_PERMILLE` = 1500 per mille), floored at the ideal
  ticks of the route: the bot's own measure with its margin always makes
  the limit, and so does a player walking the complete route at full
  speed, while a player who dawdles past the limit fails. `mission_verify`
  refuses a limit below the ideal ticks (`TimeImpossible`).
- **Verifier**: `mission_verify` recomputes the start (`WORLD_EXIT_WEST`) and
  the objective (`d.goal`) from the district and checks the layout by search
  on the mission grid: `Valid`, or the first fault among `OutOfRange`,
  `StartMismatch`, `ObjectiveMismatch`, `DoorNotStreet`, `CellClosed`,
  `KeyUnreachable`, `ObjectiveUnreachable`, `NoLock`, `Connectivity`,
  `PropEntombed`, `TimeImpossible`, `SpawnBlocked`, `ObjectiveBlocked`,
  `DoorBlocked`, `JumpRequired`, `ShortcutNotBypass`, `ShortcutUseless`.
- **Type change**: `mission_retype` regenerates the layout for another kind
  and reports how many of its cells changed; the world and its retouches are
  untouched. A chase gets its time limit from the ideal ticks with the
  documented margin, so the returned layout verifies; `mission_with_time_limit`
  refines it from a bot measurement. A raw generated chase keeps
  `time_limit` 0 and the verifier refuses it with `TimeImpossible` until
  `mission_with_time_limit` is called.
- **Overlay**: `mission_boxes` drops the shortcut building box and adds a
  barrier on each closed street except the shortcut cell (`MISSION_BOX_BARRIER`,
  height `MISSION_PANEL_HEIGHT`; a closed street chosen as shortcut carries
  the low box instead), the door panel while the door is closed
  (`MISSION_BOX_DOOR`) and the low shortcut box (`MISSION_BOX_SHORTCUT`);
  the key is data only, not a box. `mission_ideal_ticks` prices the complete
  route (start to key to door to objective) at `MISSION_TICKS_PER_CELL` ticks
  per cell; `mission_complete_route` returns its cell sequence.

Traps: the closed streets are bitmask fields (`closed_lo`/`closed_hi`: cell c
is bit c of `closed_lo` for c < 64, bit c - 64 of `closed_hi` above);
`MISSION_NONE` (81) marks an absent door, key or shortcut. A route shorter
than five cells cannot hold a door and a key (`RouteTooShort`). Exploration
over raw input words (`explore_run`) was measured not to solve missions within
budget (1500 runs, burst 50: the archive stays at one cell, random bursts
diffuse inside a 4 m cell), so playability is proven by the deterministic bot
plus bit-for-bit replay plus this verifier. 0.34 per cent of seeds get no
mission (`NoLock`). The rain and daybreak variants of the issue #3 point 22
demo are not implemented.

Public items: `MISSION_BOX_DOOR`, `MISSION_BOX_BARRIER`, `MISSION_BOX_SHORTCUT`,
`MISSION_NONE`, `MISSION_STEP_HEIGHT`, `MISSION_JUMP_APEX`,
`MISSION_SHORTCUT_HEIGHT`, `MISSION_PANEL_HEIGHT`, `MISSION_TIME_MARGIN_PERMILLE`,
`MISSION_TICKS_PER_CELL`, `MissionKind` (`Infiltration`, `Chase`), `MissionRefusal`,
`MissionLayout`, `MissionGen`, `MissionState`, `MissionFault`, `MissionChange`.

## Procedural surfaces — `sang.env.procgen` (`sang/env/procgen/procgen_surface.blood`)

Pure and deterministic module (no service, no clock) for ground and building
detail: hashes, a triangle batcher bucketed by material, and a street grid
with the queries needed to lay detail out according to the place. The batch
becomes a regular `GlbStaticScene`, ready for `gpu_model_build_static`: one
upload per area, one instance per frame.

Conventions: Y is up, the ground is XZ, quads are wound counter-clockwise seen
from their front face, and yaw follows `model_matrix`. Colors are linear.

```blood
pub fn proc_hash4(seed: u64, a: u64, b: u64, c: u64) -> u64
pub fn proc_unit(h: u64, lane: u64) -> f32 // [0, 1), lane 0..7
pub fn proc_span(h: u64, lane: u64, lo: f32, hi: f32) -> f32

pub struct ProcBucket { material, positions, normals, indices }
pub struct ProcBatch { pub buckets: Vec<ProcBucket> = [] }

pub fn proc_batch_new() -> ProcBatch
pub fn proc_batch_material(mut b: ProcBatch, name: str, color: math.Vec3, emissive: math.Vec3, metallic: f32, roughness: f32) -> u64
pub fn proc_frame_point(x: f32, z: f32, yaw: f32, lx: f32, y: f32, lz: f32) -> math.Vec3

// Surfaces; `material` is the handle returned by proc_batch_material.
pub fn proc_batch_quad(mut b, material, p0, p1, p2, p3)
pub fn proc_batch_rect(mut b, material, x, z, hx, hz, y, yaw)
pub fn proc_batch_box(mut b, material, x, z, hx, hz, y0, y1, yaw)      // no bottom
pub fn proc_batch_beam(mut b, material, from, to, half)
pub fn proc_batch_disc(mut b, material, x, z, radius, y, segments)
pub fn proc_batch_blob(mut b, material, x, z, rx, rz, y, seed, segments)
pub fn proc_batch_ring(mut b, material, x, z, inner, outer, y, segments)
pub fn proc_batch_cylinder(mut b, material, x, z, radius, y0, y1, segments)
pub fn proc_batch_dashes(mut b, material, x0, z0, x1, z1, width, dash, gap, y, wear, seed)

pub fn proc_batch_vertex_count(b: ProcBatch) -> u64
pub fn proc_batch_triangle_count(b: ProcBatch) -> u64
pub fn proc_batch_scene(b: ProcBatch) -> GlbStaticScene
pub fn proc_batch_split(b: ProcBatch, x0: f32, z0: f32, size: f32, n: u64) -> Vec<ProcBatch>

pub const PROC_SIDE_NEG_Z: u32 = 1u32  // also POS_X = 2, POS_Z = 4, NEG_X = 8

pub struct ProcGrid { cols, rows, cell, min_x, min_z, open: Vec<bool> }

pub fn proc_district(seed: u64, x: i64, z: i64) -> ProcGrid
pub fn proc_grid_new(cols: u32, rows: u32, cell: f32, min_x: f32, min_z: f32) -> ProcGrid
pub fn proc_grid_open_at(mut g: ProcGrid, x: f32, z: f32)
pub fn proc_grid_is_open(g: ProcGrid, col: i64, row: i64) -> bool
pub fn proc_grid_center(g: ProcGrid, col: i64, row: i64) -> math.Vec3
pub fn proc_grid_wall_mask(g: ProcGrid, col: i64, row: i64) -> u32
pub fn proc_grid_run(g: ProcGrid, col: i64, row: i64, along_x: bool) -> u32
pub fn proc_grid_variants(g: ProcGrid, count: u32, seed: u64) -> Vec<u32>
```

- **Refused input**: an unknown material or a degenerate surface adds nothing;
  points outside the grid and non-finite points are ignored and count as solid; a
  non-finite or non-positive cell becomes 1 m and a non-finite origin becomes 0 in
  `proc_grid_new`.
- **Districts**: each signed district index addresses a 36 m square. A fixed
  cross connects all four neighbours; two interior streets give 36 layouts.
  Generate in any order. Use `proc_grid_is_open` for traversal and
  `proc_grid_center` for placement. No model files are required.
- **Variants**: two cells touching by a side or a corner never share one
  (guaranteed for `count >= 5`).
- **Cost**: draw order inside a model follows material declaration order;
  declare the upper layers first so depth testing rejects covered fragments.
  `proc_batch_split` does it by itself, and its `n` × `n` tiles are culled one by
  one once uploaded as separate models.
- **Empty batch**: gives a scene without primitives, which
  `gpu_model_build_static` refuses; check `proc_batch_triangle_count` first.

```blood
let b = sang.render.proc_batch_new()
let road = sang.render.proc_batch_material(mut b, "road", math.Vec3 { x: 0.04f32, y: 0.05f32, z: 0.07f32 }, math.Vec3.ZERO, 0.0f32, 0.8f32)
sang.render.proc_batch_rect(mut b, road, 0.0f32, 0.0f32, 8.0f32, 8.0f32, 0.0f32, 0.0f32)
let scene = sang.render.proc_batch_scene(b)
```

## Procedural splines and tubes — `sang.env.procgen` (`procgen_spline.blood`, `procgen_tube.blood`)

Pure deterministic 3D cubic splines with arc-length resampling, and a tube
generator that sweeps a circular cross-section along a spline. Ported from
bloodshot (MIT, (c) 2026 Anomaly, commit a4ad832); see `vendor/NOTICE.md`.

```blood
// Splines: natural C2 cubic with centripetal knots, open or closed (periodic).
pub struct ProcSpline { knots, knots64, coeffs, lut_u, lut_s, total_len, is_closed, single, non_empty }
pub struct ProcCurveSample { p: math.Vec3, tangent: math.Vec3, s: f32, t: f32 }

pub fn proc_spline_centripetal(pts: [math.Vec3]) -> ProcSpline   // open
pub fn proc_spline_closed(pts: [math.Vec3]) -> ProcSpline          // closed loop
pub fn proc_spline_eval(sp: ProcSpline, u: f32) -> math.Vec3       // u in [0,1]
pub fn proc_spline_tangent(sp: ProcSpline, u: f32) -> math.Vec3    // unit tangent
pub fn proc_spline_length(sp: ProcSpline) -> f32                   // arc length
pub fn proc_spline_sample_arclen(sp: ProcSpline, n: u64) -> Vec<ProcCurveSample>

// Tube: sweep a circle along a spline with parallel-transport frames.
@derive(Copy)
pub struct ProcTubeConfig {
    pub radius: f32 = 0.05f32
    pub rings: u64 = 64u64     // 2..=4096 segments along the curve
    pub sides: u64 = 12u64     // 3..=64 vertices around
    pub capped: bool = true    // end caps
}

@derive(Copy, Eq)
pub enum ProcTubeError { NonFiniteRadius, BadRadius, BadRings, BadSides, EmptySpline }

pub const PROC_TUBE_MAX_RINGS: u64 = 4096u64  // ring segments along the tube
pub const PROC_TUBE_MAX_SIDES: u64 = 64u64    // vertices around the circumference
pub fn proc_tube_error_message(err: ProcTubeError) -> str
pub fn proc_tube_validate(cfg: ProcTubeConfig, sp: ProcSpline) -> () fails { ProcTubeError }
pub fn proc_tube_vertex_count(cfg: ProcTubeConfig, sp: ProcSpline) -> u64
pub fn proc_tube_triangle_count(cfg: ProcTubeConfig, sp: ProcSpline) -> u64
pub fn proc_tube_material() -> GlbMaterial
pub fn proc_tube_scene(sp: ProcSpline, cfg: ProcTubeConfig) -> GlbStaticScene fails { ProcTubeError }
```

Call example (a cable between two points):

```blood
let pts = [math.Vec3.new(0.0f32, 3.0f32, 0.0f32), math.Vec3.new(5.0f32, 1.0f32, 2.0f32), math.Vec3.new(10.0f32, 3.0f32, 0.0f32)]
let sp = sang.env.procgen.proc_spline_centripetal(pts)
let cfg = sang.env.procgen.ProcTubeConfig { radius: 0.03f32, rings: 32u64, sides: 8u64, capped: true }
let scene = sang.env.procgen.proc_tube_scene(sp, cfg)?
```

## Grid navigation — `sang.nav.grid` (`sang/nav/grid/navgrid.blood`)

Walkability grid built from a `CollisionWorld` read-only, deterministic A*
with smoothing and nearest-reachable fallback, and a shared flow field for
crowds. Pure Blood; searches reuse a `NavScratch` and never reallocate
(bounded heap), `flow_step` and the grid queries allocate nothing. A caller standing in contact with a collider, or inside one, still gets a path: the first segment follows the start rule described on `nav_find_path`.

| Item | Signature / contract |
|---|---|
| `NAV_NONE` | `u64` sentinel — no cell / no predecessor |
| `NAV_FAR` | `u32` sentinel — unreachable cell in a flow field |
| `NavGrid` | struct — `cell`, `origin_x`, `origin_z`, `w`, `h`, `radius`; cell (cx, cz) has index cz * w + cx |
| `navgrid_build(world, cell, origin_x, origin_z, w, h, radius)` | `-> NavGrid` — samples the world read-only; a cell is blocked when a circle of `radius` at its center overlaps a collider, or when bounded world bounds do not contain it; an edge between two open neighbors is kept only when a circle of `radius` can follow the straight segment between their centers without touching a collider or leaving the bounds; blocked cells and the per-cell shape lists come from per-collider broad phases (each collider visits only the cells its grown bounds cover), identical to testing every cell against every shape; cell <= 0 becomes 1 |
| `navgrid_index(g, x, z)` | `-> Option<u64>` — cell of a world position, None outside |
| `navgrid_center(g, i)` | `-> (f32, f32)` — cell center |
| `navgrid_blocked(g, i)` | `-> bool` — out-of-range reads as blocked |
| `navgrid_line_clear(g, ax, az, bx, bz)` | `-> bool` — true when a circle of the grid radius can move on the straight segment without touching a collider or leaving the bounds (exact segment-to-shape distance, not the cells it crosses); false when an end is outside the grid |
| `NavScratch` | struct — reusable search buffers (g_score, came, state, heap, queue) |
| `nav_scratch_new(g)` | `-> NavScratch` — preallocated for the grid |
| `NavPath` | struct — `points: Vec<(f32, f32)>` smoothed waypoints, `reached: bool` |
| `nav_find_path(g, mut s, from_x, from_z, to_x, to_z)` | `-> NavPath` — deterministic A* (8 directions, octile heuristic, no corner cutting, ties on lower index); the goal snaps to the nearest open cell; the start cell is the nearest open cell whose segment from `from` passes the start rule — a collider within the 0.0001 m epsilon of `radius` at `from` is no refusal when the segment does not come closer to it than `from` does (float32 cannot distinguish touching from a hair outside), and a centre inside a collider leaves by the nearest open cell, never through a thin wall to its far side, within 8 cells + 5 radii (12 rings, 6.0 m at radius 0.4 and cell 0.5); beyond that distance, such as deep inside a very large obstacle, the start is treated as enclosed and the call fails cleanly; unreachable target gives the path to the nearest reachable cell with `reached = false`; greedy string-pulling smoothing over `navgrid_line_clear`; every returned segment but the first is clear for the radius, the first follows the start rule; exact target appended when reached and visible |
| `FlowField` | struct — `target` cell + distance field |
| `flow_field_build(g, mut s, to_x, to_z)` | `-> FlowField` — BFS distance field from the (snapped) target, 8 directions, same corner rule; allocates its dist Vec once per build |
| `flow_field_dist(f, i)` | `-> u32` — steps to the target, `NAV_FAR` when unreachable |
| `flow_step(f, g, x, z)` | `-> (f32, f32)` — steering direction whose step segment passes the same start rule: open neighbors with a smaller field value are tried lowest-first (from an exact cell centre the edge test already guarantees the step), then the current cell centre, then the open reachable cells, nearest ring first within 6 cells + 3 radii (8 rings, 4.0 m at radius 0.4 and cell 0.5), so a centre inside a collider leaves by the nearest open cell whose segment passes without crossing a thin wall; beyond that distance the centre is treated as enclosed; (0, 0) at the target, outside the grid, or when no candidate passes; no allocation |

```blood
// One-time: build the grid from the collision world (read-only).
let nav = navgrid_build(world, 1.0f32, 0.0f32, 0.0f32, 64u64, 64u64, 0.4f32)
let scratch = nav_scratch_new(nav)
// Occasional path request (reuses the scratch):
let path = nav_find_path(nav, mut scratch, from_x, from_z, to_x, to_z)
if path.reached { follow(path.points) }
// Crowd: one shared field per target, steered every frame, no allocation:
let field = flow_field_build(nav, mut scratch, target_x, target_z)
for agent in agents {
    let dir = flow_step(field, nav, agent.x, agent.z)
    agent.x += dir.0 * speed * dt
    agent.z += dir.1 * speed * dt
}
```

Doorways: a cell is blocked when a circle of `radius` at its center overlaps a
collider, so a doorway can be refused even when the circle physically fits.
Measured with a 1 m door at radius 0.4 m (start below the wall, goal above,
eight alignments of the opening against the cell grid): reached at cell 0.25 in
7 of 8 alignments, refused only when the opening falls between cell centres
(a 0.12 m offset), and reached in 8 of 8 at cell 0.2, 0.15 and 0.1; a 0.75 m
control door is never reached. Choose a cell size well under opening - 2 x
radius, half of it to keep a margin.

Measured on the reference machine (release, shared machine under load): one
shared field steers 200 agents x 600 steps (120000 `flow_step` calls) in 22 to
39 ms depending on load, i.e. ~190 to 330 ns per call; a call at an exact cell
centre is cheaper (the build-time edge test already guarantees the step), an
off-centre call pays an exact segment test. CPU timings stay noisy while the
machine is loaded.

