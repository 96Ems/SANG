# 3D rigid-body physics — package `sang_physics`

Deterministic, CPU-only 3D rigid-body engine. Pure Blood: no FFI, no GPU,
no clock, no global randomness; the only dependency is `math`. Units are
meters, kilograms, seconds; Y is up. All storage has fixed capacity chosen
at world creation; `step` performs zero heap allocations (proven by a
`@budget(max_heap_allocs: 0)` test).

## Guarantees

- **Determinism**: canonical ordering by creation sequence, sorted pairs and
  contacts, no addresses/clocks/randomness. Same inputs give the same f32
  bits; `World.checksum` pins a 10,000-step mixed world for CI.
- **Generational ids**: `BodyId`, `ColliderId`, `HullId`, `CompoundId`,
  `MeshId`, `HeightfieldId`, `JointId` carry a generation; a stale id returns
  `.None` from getters or `PhysicsError.StaleId` from mutations.
- **Capacity**: every buffer is reserved at creation; exhaustion returns
  `PhysicsError.CapacityFull`, never a silent drop (except contact events,
  counted in `World.events_dropped`).
- **Input validation**: non-finite or degenerate geometry is refused at the
  boundary (`InvalidShape`, `InvalidMass`, `InvalidInput`).

## World — `world.blood`, `solver.blood`

| Item | Signature |
|---|---|
| `World.new` | `(config: WorldConfig) -> World` — reserves all buffers |
| `World.add_hull` | `(mut w, points: [math.Vec3]) -> HullId fails { PhysicsError }` |
| `World.add_compound` | `(mut w, parts: [CompoundPart]) -> CompoundId fails { PhysicsError }` |
| `World.add_mesh` | `(mut w, vertices: [math.Vec3], indices: [u32]) -> MeshId fails { PhysicsError }` |
| `World.add_heightfield` | `(mut w, heights: [f32], cols: u32, rows: u32, cell_size: f32) -> HeightfieldId fails { PhysicsError }` |
| `World.add_body` | `(mut w, def: BodyDef, collider_defs: [ColliderDef]) -> BodyId fails { PhysicsError }` |
| `World.add_static` | `(mut w, imp: StaticImport) -> BodyId fails { PhysicsError }` — narrow static import (terrain, walls) |
| `World.remove_body` | `(mut w, id: BodyId) fails { PhysicsError }` — also removes its colliders |
| `World.step` | `(mut w, dt: f32) fails { PhysicsError }` — advances the simulation (see below) |
| `World.contact_events` | `(w) -> [ContactEvent]` — events of the last step |
| `World.events_dropped` | `(w) -> u64` |
| `World.step_count` | `(w) -> u64` |
| `World.contact_count` | `(w) -> u64` — contacts of the last sub-step |
| `World.checksum` | `(w) -> u64` — order-independent hash of all body states |
| counts | `body_count`, `collider_count`, `gravity`, `set_gravity` |

Getters (all `(w, id) -> Option<T>`, `.None` on a stale id): `body_position`,
`body_rotation`, `body_linear_velocity`, `body_angular_velocity`, `body_kind`,
`body_sleeping`, `body_user_data`, `body_mass`, `body_center_local`,
`body_world_center`, `body_collider_count`, `body_collider`, `collider_shape`,
`collider_world_aabb`.

Mutations (all `fails { PhysicsError }`): `set_body_position`,
`set_body_rotation`, `set_body_linear_velocity`, `set_body_angular_velocity`,
`wake_body`, `apply_force`, `apply_torque`, `apply_impulse`.

### Stepping

`World.step(dt)` validates `dt` (finite, `0 < dt <= 0.1`), then runs
`SP_SUB_STEPS = 4` sub-steps of `h = dt/4`. Each sub-step: force integration,
broadphase sync with **swept AABBs** (union of the current AABB and
AABB + v·h plus an angular bound) for awake non-static bodies, contact
collection (narrowphase dispatch with the velocity-aware speculative margin
`0.02 + |vrel|·h` threaded to the terrain contact paths, plus speculative GJK
hint contacts for convex-convex pairs when the manifold is empty), warm starting, 16 velocity
iterations (alternating forward/backward sweeps, soft bias, coupled 2-axis
friction cone), restitution pass, rolling/torsion resistance pass
(|sp_rolling|, clamped angular impulse proportional to the accumulated
normal impulse; no-op with the default zero coefficients), position
integration (`ccd` bodies clamped at their first contact by conservative
advancement on the shape distance), positional relaxation, sleep update,
warm-start rebuild, step-key accumulation, event emission, force clear.
A sleeping body wakes on a new contact or on a persisting contact closed
faster than 1 m/s by an active side; resting contacts never wake it.

When no body is awake (no awake dynamic, no moving kinematic), the sub-steps
are skipped entirely: carried contacts are reclassified, the warm start is
rebuilt and events are still emitted — measured 9.8 µs/step at 64 sleeping
bodies and 164 µs/step at 1024 (see `docs/design/physics3d.md`).

### Contact events

`ContactEvent { a: ColliderId, b: ColliderId, kind: ContactEventKind, impulse: f32 }`
with `ContactEventKind { Begin, Stay, End }`. `impulse` is the normal impulse
summed over the whole step for `Begin`, of the last sub-step for `Stay`
(0 for `End`). A pair that begins and ends within the same step (a hard
bounce) emits both `Begin` (with the summed impulse) and `End`. Sleeping
pairs keep generating `Stay` events through the carry list and produce `End`
when the support is removed. Emission merges three sorted key sets — pairs
seen at any sub-step, the previous step's end keys and this step's end
keys — in O(n) per step.

## Bodies and colliders — `body.blood`

- `BodyKind { Static, Kinematic, Dynamic }`.
- `BodyDef`: `kind`, `position`, `rotation`, `linear_velocity`,
  `angular_velocity`, `mass`, `linear_damping`, `angular_damping`,
  `gravity_scale`, `translation_locks`, `rotation_locks` (`AxisMask`),
  `can_sleep`, `ccd` (linear motion clamped at the first contact by
  conservative advancement on the shape distance), `user_data`.
- `ColliderDef`: `shape`, `offset`, `rotation`, `material`, `is_sensor`,
  `layer`, `mask`. Two colliders interact when `(a.layer & b.mask) != 0` and
  `(b.layer & a.mask) != 0`. `MAX_COLLIDERS_PER_BODY = 8`.
  `ColliderDef.new(shape)` builds a default definition.
- `Body` (runtime, `@derive(Copy)`): pose, velocities, mass properties, sleep
  state; `Body.world_center`, `Body.inv_inertia_world`.

## Shapes — `shape.blood`, `store.blood`, `hull.blood`

`Shape` variants: `Sphere { radius }`, `Capsule { radius, half_height }`,
`Box { half_extents }`, `Cylinder { radius, half_height }`,
`ConvexHull { hull: HullId }`, `Compound { compound: CompoundId }`,
`TriMesh { mesh: MeshId }`, `Heightfield { field: HeightfieldId }`.
`TriMesh` and `Heightfield` are static-only (`shape_is_static_only`, refused
on dynamic bodies with `StaticShapeOnDynamicBody`).
`TriMeshShape` also carries `bvh`, the static per-mesh acceleration
BVH built once by `ShapeStore.add_mesh` (one leaf per triangle, item =
triangle index, tight bounds, tree margin 0), and `vstart`/`vtris`, the
vertex -> incident triangles adjacency (CSR, ascending lists) used by
`tc_edge_planes` for neighbor lookup. Added memory: 2 `BvhNode` per triangle
(136 bytes) plus 3 u32 per triangle and 4 bytes per vertex for the adjacency.

`WorldConfig` fixes every capacity (`max_bodies`, `max_colliders`, `max_hulls`,
`max_compounds`, `max_meshes`, `max_heightfields`, `max_hull_points`,
`max_compound_parts`, `max_mesh_indices`, `max_heightfield_cells`, `max_pairs`,
`max_contacts`, `broadphase_margin`); `WorldConfig.DEFAULT` sizes a mid-size
scene: `max_mesh_indices` defaults to 300 000 indices (100 000 triangles
per mesh); larger meshes fail with `CapacityFull` at `add_mesh`.

Queries: `validate_shape`, `shape_local_aabb`, `shape_world_aabb`,
`shape_support_local`, `shape_volume`. `build_convex_hull(points)`
(deterministic quickhull). `ShapeStore.add_*` mirror the `World.add_*` shape
register.

## Materials — `material.blood`

`Material { friction, restitution, friction_combine, restitution_combine,
rolling_friction, torsional_friction }` (the last two default to 0),
`CombineRule { Average, Min, Max, Multiply }`, `Material.DEFAULT` (medium
friction, no bounce, average, no spin resistance). `Material.new(friction, restitution)`,
`Material.contact(a, b)` returns the combined
`ContactMaterial { friction, restitution, rolling, torsional }` (rolling and
torsional combine with the friction rule); `clean_friction` /
`clean_restitution` clamp non-finite inputs.

## Mass properties — `mass.blood`

`mass_sphere`, `mass_box`, `mass_cylinder`, `mass_capsule`, `mass_hull`
(exact closed forms; capsule and hull by deterministic numerical integration),
`combine_part_masses` (compounds), `mass_properties_shape` (dispatch on
`Shape`). All `fails { PhysicsError }` on invalid input.

## Narrowphase — `narrowphase.blood`, `box_box.blood`, `gjk.blood`, `terrain_contact.blood`, `box_field.blood`, `convex_mesh.blood`, `dispatch.blood`

- `ContactPoint { point, normal, penetration, feature }` — `normal` points
  from A to B; `feature` is a persistent id used for warm starting.
- `Manifold` (up to 4 points), `ShapePose { position, rotation }`.
- Analytical pairs: sphere-sphere, sphere/capsule/box vs sphere, capsule, box,
  cylinder, `collide_box_box` (SAT + clipping, up to 4 points), sphere and
  capsule vs `TriMesh` and vs `Heightfield` (`terrain_contact.blood`,
  anti-ghost seam handling).
- Convex vs heightfield (`box_field.blood`): `collide_heightfield_convex` /
  `collide_convex_heightfield` — sample-point contacts (box corners, cylinder
  rims + centers, hull vertices) against the bilinear height and analytic cell
  gradient, up to 4 points kept deepest; the `margin` parameter emits
  speculative contacts (negative penetration = negated gap, like `gjk_hint`).
  Sphere and capsule vs heightfield use margin-aware cores with the same
  semantics (`terrain_contact.blood`).
- Convex vs trimesh (`convex_mesh.blood`): `collide_trimesh_convex` /
  `collide_convex_trimesh` — sample-point contacts (box corners, cylinder
  rims + centers, hull vertices) against the candidate triangles. A sample
  whose projection falls inside a triangle resolves on the face plane at any
  depth behind it (point samples carry no radius, heightfield semantics) or
  speculatively within `margin` above it (negative penetration); a sample in
  an edge/vertex region resolves only within the margin of the feature,
  through the planes of the triangle and its vertex-sharing neighbors, the
  minimum signed distance winning (deepest behind-plane = concave pushout,
  else closest plane below = anti-ghost on coplanar seams, mirroring
  `tc_resolve`). Feature kinds match `terrain_contact.blood` (0 face within
  margin, 1 edge/vertex closest plane, 2 behind-plane). One-sided plane
  semantics: the winding normal marks the solid side. Sampling limits: a pair
  with no sample within the margin gives an empty manifold (a large box
  straddling a thin wall can be missed); the reported depth is the deepest
  sample penetration, not the true shape depth.
- Candidate triangles for convex, sphere and capsule vs `TriMesh` come from
  the static per-mesh `bvh` (`BvhTree.query_fixed`, zero-heap fixed buffer,
  `BVH_FIXED_CAP = 256`): the query box is the accept region padded by a few
  ulps of the coordinate scale, the exact accept test is re-applied per queried
  triangle and survivors are sorted ascending, so contacts are bit-identical to
  the full scan in the same order (proven on 2000 seeded random poses x 6
  meshes against a reference full scan kept in `convex_mesh_tests.blood`).
  A query buffer overflow, or more than 128 accepted triangles (convex path),
  falls back to the full scan. Edge-plane neighbor lookup (`tc_edge_planes`)
  uses the vertex adjacency built in `add_mesh` (CSR `vstart`/`vtris")
  instead of scanning every triangle, with the full scan as fallback — also
  bit-identical. Measured on the 100-crates / 9800-triangle bench (240 moving
  steps, release, shared machine — indicative): 10.9 ms per step before,
  5.43 ms per step after the bvh, 0.64 ms per step after the adjacency.
- Generic convex path: `gjk_distance` (f64 GJK, `GjkDistance { Separated { distance }, Contact }`),
  `collide_convex` (GJK + EPA, `EpaResult { Touching { normal }, Overlap { normal, depth }, Degenerate }`),
  `gjk_hint` (speculative contact within a margin). Both `collide_convex`
  and `gjk_hint` place the contact point on the support point with the
  smaller lever arm relative to its own shape origin.
- `collide_shapes(store, a_shape, a_pose, b_shape, b_pose) -> ShapeManifold
  fails { PhysicsError }` — canonical dispatch by shape rank; pair order is
  normalized by creation sequence so results do not depend on argument order.
  Every dynamic pair now has a handler; `UnsupportedPair` is no longer
  raised by the dispatch (the variant remains defined).

## Broadphase — `broadphase.blood`, `pairs.blood`

`BvhTree` (AVL AABB tree with margins: `insert` / `remove` / `update` /
`query_into`, `BVH_STACK_CAP = 128`), plus `query_fixed` (zero-heap variant
appending item ids into a fixed `[u32; 256]` buffer, `BVH_FIXED_CAP = 256`,
used by the per-mesh static trees in `TriMeshShape.bvh`), a static tree for
static geometry, and a canonical sorted pair list (`max_pairs`); brute-force
parity is tested.

## Errors — `ids.blood`

`PhysicsError { CapacityFull, InvalidShape, InvalidMass, InvalidInput, StaleId, StaticShapeOnDynamicBody, UnsupportedShape, UnsupportedPair }` — `UnsupportedPair` is retained for API compatibility but no pair raises it since convex vs trimesh gained a handler (`convex_mesh.blood`).

## Hinge joints — `joint.blood`

`World.add_hinge(def: HingeDef) -> JointId fails { PhysicsError }` joins two
bodies (at least one dynamic) at a world anchor, with a world axis taken at
creation. The anchor is kept coincident (3 rows), the two axes stay parallel
(2 rows), and the optional `HingeLimits { min, max }` (radians, from the pose at
creation, both within [-pi, pi]) and `HingeMotor { speed, max_torque }` (rad/s,
N·m) act about the axis. Contacts between the two bodies are off unless
`collide_connected: true`. Invalid input fails with `PhysicsError.InvalidInput`:
same body twice, no dynamic body, non-finite or zero axis, min > max, a limit
outside [-pi, pi] or non-finite, a negative or non-finite motor value.

- `World.joint_angle(id) -> Option<f32>`: relative angle, positive about the
  axis, zero at creation, wrapped to [-pi, pi]; `.None` on a stale id. Limits
  act on an unwrapped angle, so the arm remains at the stop. Only the value
  read from `joint_angle` can be +pi or -pi; both designate the same position.
  A game that compares angles near +pi or -pi must account for this wrapping.
- `World.joint_anchor_error(id) -> Option<f32>`: distance between the two anchor
  points at the current poses, in metres; `.None` on a stale id. It is the
  position error the hinge leaves: near zero when the hinge holds. Read it to
  detect a chain that has come apart.
- `World.joint_count()`, `World.remove_joint(id)` (`StaleId` when stale).
- A body still referenced by a hinge cannot be removed: `remove_body` fails
  with `PhysicsError.JointAttached`. Remove the hinge first.
- Solver: each sub-step runs 16 Gauss-Seidel iterations over the hinges in slot
  order (point, axis, motor, limits: limits last, so a bound is not left
  violated by the motor). Geometry and the point inverse are computed once per
  hinge and iteration, not once per row. Then up to 16 position passes move the
  bodies so the anchors coincide; a pass that leaves every anchor error below
  1e-5 m (JT_POS_TOL, 100 times below the chain bounds) ends the projection, so
  a resting or light hinge pays for one pass. There is no warm starting across
  sub-steps: in our measurements, re-applying the previous sub-step's impulses
  did not converge (a 3-link chain drifted by more than 1 m in one variant).
  The cause was not established. Limits are speculative; the motor impulse is
  clamped to `max_torque * h` per sub-step, so it stalls under a heavier load.
- Sleep: a sleeping body linked to an awake one wakes up; a body linked to an
  awake one does not fall asleep.
- Cost: with no hinge in the world, every hinge function returns at once. The
  `collide_connected` filter is a scan over the hinges for each broadphase pair
  (a binary-search index was measured and gave no gain). Measured costs are in
  the "Cost" table below.
- Validated by `sang_physics/joint_tests.blood` on known answers: pendulum
  period (within 2 %), energy (not above +1 %), anchor error (under 1 mm over
  600 pendulum steps), vertical-axis door unmoved by gravity, limit stop and
  hold, the angle wrapping through pi, motor speed and stall, chain bounds
  (below), collide filter and removal rules.

### Chain accuracy (measured, this solver, 60 Hz, 3000 steps, release)

Links are 1 m apart, the pivot is static, the chain falls from horizontal. The
value is the largest anchor error over the run and all hinges. "Before" is
the previous revision (3 position passes), "after" is the current one (16).
The test bounds are these values plus a margin: known limits, not goals.

| Chain | Before (3 passes) | After (16 passes) | Test bound |
|---|---|---|---|
| 3 sphere links, 1 kg (radius 0.05 m) | 3.5 cm | 1.8 cm | < 3 cm |
| 10 sphere links, 1 kg | 9.3 cm | 4.8 cm | < 8 cm |
| 10 sphere links, last link 10 kg | 5.15 m | 0.29 m | < 45 cm |
| 10 rod links, 1 kg (1 m long) | 1.0 cm | 0.76 cm | < 1.2 cm |
| 3 rod links, 600 steps | 0.069 cm | 0.0007 cm | < 1 mm |

Limit of use: the solver was measured on chains of up to 10 links with a mass
ratio up to 10:1 (the 10 kg tip). Beyond that, and for longer chains, nothing
was measured. Warm starting, a bias-free relax pass (soft step) and a
symmetric sweep were tried and not kept: see the `joint.blood` header.

A small mass at the end of a long lever can oscillate even when the stop is
not crossed. In a measured trial with a 0.05 m radius sphere at the end of a
1 m lever, limits of +/-3.1 rad, a motor speed of -3 rad/s and a 50 N·m
torque limit, with gravity, the stop was never crossed, but the arm oscillated
between about -2.0 and -3.0 rad instead of staying still. The same trial with
a 1 m box-shaped lever held the arm at the stop. Give a lever an elongated
body (a box).

Cost, per simulation step in milliseconds. Indicative: Intel Core i5-6600K
3.5 GHz, 4 cores, x86_64, release build, one run per row (240 steps after 60
warm-up steps). Expect noise of a few per cent and a different figure on other
machines.

| Scene (same probe, same session) | Before (af81a96) | After |
|---|---|---|
| 1 door, moving (motor, limit) | 0.031 | 0.013 |
| 10 doors, moving | 0.32 | 0.12 |
| 100 doors, moving | 3.15 | 1.21 |
| 1 door, at rest (asleep) | 0.00004 | 0.00004 |
| 10 doors, at rest | 0.00013 | 0.00014 |
| 100 doors, at rest | 0.0012 | 0.0013 |
| 10 sphere links, last link 10 kg (loaded chain) | 1.34 | 1.07 |
| 100 hinges between overlapping sphere pairs | 12.95 | 6.56 |
| same 100 pairs, no hinge (baseline) | 0.92 | 0.96 |

"Before" is commit af81a96: geometry recomputed for each row, and the 16 passes
always run. The 100 overlapping-pair scene costs about 56 µs per hinge and step
on top of its 0.96 ms baseline. Ablation of that scene (not a sampling profiler): the
velocity iterations account for about 4.9 ms of the 5.4 ms added by the
hinges; disabling the 16 position passes changed nothing (the anchors were
already coincident there, so the projection stopped after one pass); disabling
the `collide_connected` filter also creates contacts, so its cost is not
isolated. The remaining cost is the per-row reads and writes of the bodies
(a Body is 248 bytes, copied on each read): going further needs keeping the
velocities local to a hinge, a change of the solver that is not done here.

Hinge budget for 2 ms per step: about 100 moving doors in a scene without
contacts (1.21 ms for 100, roughly linear); about 18 hinges between overlapping
bodies (0.96 ms baseline plus about 56 µs per hinge). Keep long loaded chains
short: a 10-link chain with a 10 kg tip is 1.07 ms per step, but its anchor
error is 0.29 m.

Advised: doors, levers and hinged props, and short light chains (up to 3 links
of 1 kg). Not advised: long chains (10 links or more) carrying a heavy load,
where the anchor error reaches tens of centimetres. Check
`joint_anchor_error` if the chain must stay connected.

Not covered: CCD on a hinged body (the linear clamp can move it off its
anchor), axis alignment at velocity level only, and joint types other than
hinges. The formulas were derived in `joint.blood`, not checked line by line
against Box2D or Jolt.

## Ball joints — `joint.blood`

`World.add_ball(def: BallDef) -> JointId fails { PhysicsError }` joins two
bodies (at least one dynamic) at a world anchor taken at creation. The anchor
is kept coincident (3 linear rows); all three rotations stay free. There is no
axis, no angle limit and no motor. Contacts between the two bodies are off
unless `collide_connected: true`. Invalid input fails with
`PhysicsError.InvalidInput`: same body twice, no dynamic body, non-finite
anchor.

- `World.joint_angle(id)` returns `.None` for a ball joint (a ball has no
  single angle).
- `World.joint_anchor_error(id)`, `World.joint_count()` and
  `World.remove_joint(id)` work as for hinges.
- A body still referenced by a ball cannot be removed: `remove_body` fails
  with `PhysicsError.JointAttached`. Remove the ball first.
- Solver: the same sub-step as hinges, but a ball runs only the point row
  (anchor coincidence); the axis, motor and limit rows are skipped. The
  position projection is shared with hinges.
- Sleep and cost: same rules as hinges (a sleeping body linked to an awake one
  wakes up; with no joint in the world every joint function returns at once).
- Known limits: no cone limit (the relative orientation is unconstrained), no
  motor, no angle readout. Slider and weld joints are not implemented.
- Validated by `sang_physics/joint_tests.blood`: spherical pendulum period
  (within 2 %), energy (not above +1 %), anchor drift (under 1 mm over 10000
  steps), a five-body chain that stays connected and falls asleep, very
  different masses (100 kg vs 0.01 kg), removal rules, invalid definitions,
  collide filter and determinism (same scenario, same checksum).
- Real user: `examples/physics/main.blood` `sign` command — a shop sign
  suspended by a ball joint swings like a spherical pendulum with the anchor
  error at ~0.

## Known gaps (later lots)

- Convex vs trimesh uses sample points (`convex_mesh.blood`): a pair with no
  sample within the margin gives an empty manifold (a large box straddling a
  thin wall can be missed), and the reported depth is the deepest sample
  penetration. One-sided plane semantics: the winding normal marks the solid
  side, so thin walls must be wound (or duplicated) toward the approaching side.
- Sphere and capsule vs `TriMesh` have no speculative margin (a fast body can
  sink one sub-step before the contact fires); heightfield pairs have one.
  The `ccd` clamp skips pairs without a distance query (trimesh, heightfield
  targets), so it does not close that gap.
- Hinge and ball joints (see above). No slider, weld or distance joint,
  no cone limit on balls, no character controller, ragdoll, cloth or
  snapshots yet.
  Ray/sweep/overlap/closest-point/distance queries live in the separate
  `sang_physics.queries` package (see
  [physics-queries.md](physics-queries.md)); the read-only `World`
  accessors it relies on are listed there.
