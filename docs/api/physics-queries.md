# Physics queries — package `sang_physics.queries`

Deterministic, allocation-free physics queries over a `sang_physics.World`:
raycast, shape cast (sweep), overlap, closest point and shape distance, with
layer/mask/sensor filters. Pure Blood: no FFI, no GPU, no clock, no global
randomness; dependencies are `math` and `sang_physics` only (`caps: []`).
Namespace `sang_physics.queries`, workspace member `sang_physics/queries`.

## Conventions

- **Read-only**: queries never mutate the world; they compute fresh AABBs
  from the current poses instead of relying on the broadphase cache.
- **Determinism**: colliders are visited in storage-slot order and exact
  distance ties keep the first slot, so the same world and inputs always
  give the same f32 bits.
- **Directions** are normalized internally; `distance` is meters along the
  normalized direction and `fraction = distance / max_distance`.
- **Normals** are unit and point from the hit surface back toward the query
  (against the ray or motion direction, out of the target).
- **Inside semantics**: a ray or cast starting inside a target reports
  distance 0 with the outward least-penetration normal; a point inside a
  shape reports distance 0 with the query point itself.
- **Filters**: a collider matches `QueryFilter { layer, mask, sensors }`
  when `(filter.mask & c.layer) != 0 && (c.mask & filter.layer) != 0` and
  the sensor flag agrees (`sensors: false` skips sensor colliders).
  `QueryFilter.DEFAULT` is `{ layer: 1, mask: 0xFFFFFFFF, sensors: false }`,
  `QueryFilter.ALL` matches everything including sensors.
- **Errors**: invalid input (non-finite values, zero direction, negative
  max distance, invalid pose) fails with `QueryError.InvalidInput`; a
  caller buffer that reaches its explicit `cap` fails with
  `QueryError.CapacityFull`; unsupported query shapes fail with
  `QueryError.UnsupportedShape`; shape pairs with no handler fail with
  `QueryError.UnsupportedPair` (explicit, never silent).

## API

### Raycast — `queries.blood`

| Item | Signature |
|---|---|
| `raycast` | `(w, origin: math.Vec3, dir: math.Vec3, max_distance: f32, filter: QueryFilter) -> Option<RayHit> fails { QueryError }` — first hit along the ray |
| `raycast_all` | `(w, origin, dir, max_distance, filter, mut out: Vec<RayHit>, cap: u64) -> u64 fails { QueryError }` — all hits appended to `out` (up to `cap`), sorted by distance, ties keep slot order |

Analytics per target shape: sphere, box (slab method in the box-local
frame), capsule and cylinder (segment distance), convex hull (face planes),
compound (nearest part), trimesh (Möller–Trumbore per triangle, two-sided),
heightfield (half-cell march + bisection, bilinear cell height with
analytic gradient).

### Shape cast and distance — `cast.blood`

| Item | Signature |
|---|---|
| `shape_cast` | `(w, shape, pose: ShapePose, dir, max_distance, filter, mut scratch: Vec<ContactPoint>) -> Option<CastHit> fails { QueryError }` — first contact along the motion; `scratch` capacity >= 8 |
| `shape_distance` | `(w, shape, pose, max_distance, filter) -> Option<DistanceHit> fails { QueryError }` — closest collider within range |

- Sphere query shapes march the analytic point distance against every
  target (exact normals from the closest-point analytics).
- Other convex query shapes march the core GJK distance against convex
  targets; contact details come from the core dispatch with a speculative
  margin, so the normal is an approximation.
- Non-sphere query shapes against trimesh/heightfield targets fail with
  `QueryError.UnsupportedPair`; trimesh/heightfield query shapes fail with
  `QueryError.UnsupportedShape`.
- Contact semantics mirror the sang sweeps: a strict contact (overlap)
  blocks, a grazing touch within 1e-4 blocks only when moving into the
  surface, and a stalled march reports a miss. The march is capped at 128
  iterations (`CastHit.iterations` reports how many were used); the sang 3D
  sweeps cap at 32 (`SOLIDS_SWEEP_ITERATIONS`), which the parity example
  classifies as a documented divergence.

### Overlap and closest point — `overlap.blood`

| Item | Signature |
|---|---|
| `overlap_all` | `(w, shape, pose, filter, mut out: Vec<OverlapHit>, cap: u64, mut scratch: Vec<ContactPoint>) -> u64 fails { QueryError }` — all overlapping colliders appended to `out` (up to `cap`) |
| `closest_point` | `(w, point: math.Vec3, max_distance: f32, filter) -> Option<ClosestHit> fails { QueryError }` — closest surface point within range |

### Hit structs — `queries.blood`

| Struct | Fields |
|---|---|
| `RayHit` | `collider`, `body`, `point`, `normal`, `distance`, `fraction` |
| `CastHit` | `collider`, `body`, `point`, `normal`, `distance`, `fraction`, `iterations` |
| `OverlapHit` | `collider`, `body`, `point`, `normal`, `depth` |
| `ClosestHit` | `collider`, `body`, `point`, `normal`, `distance` |
| `DistanceHit` | `collider`, `body`, `distance` |

## Zero-allocation model

Queries allocate no heap: collection queries append to caller-provided
`Vec` buffers with an explicit `cap` (`raycast_all`, `overlap_all`), and
`shape_cast` reuses a caller `scratch` (`Vec<ContactPoint>`, capacity >= 8)
for the core dispatch. A `@budget(max_heap_allocs: 0)` test pins the
terrain paths.

## Read-only World accessors (added to sang_physics)

The package needs read-only views of the world; they were added to
`sang_physics/world.blood` as a strictly additive, read-only section (no
existing behavior changed, the 122 core tests still pass):

| Accessor | Returns |
|---|---|
| `World.body`, `World.collider` | the body / collider record, `.None` if stale |
| `World.body_id_at`, `World.collider_id_at` | id at a storage slot |
| `World.body_slot_count`, `World.collider_slot_count` | slot counts |
| `World.collider_pose` | `Option<ShapePose>` of a collider |
| `World.shape_valid`, `World.shape_support` | validity / support point of a shape |
| `World.shape_local_aabb`, `World.shape_world_aabb` | fresh AABBs (local / world) |
| `World.shape_gjk_distance` | `Option<GjkDistance>` (allocation-free core GJK) |
| `World.collide_shapes_scratch` | core dispatch into a caller scratch |
| `World.hull_points`, `World.hull_faces`, `World.hull_info` | hull views |
| `World.compound_parts` | compound part views |
| `World.mesh_vertices`, `World.mesh_indices` | trimesh views |
| `World.heightfield_heights`, `World.heightfield_dims` | heightfield views |

All return views (`Option<[T]>`) or `Copy` structs — zero-copy.

## Known limits

- Queries scan colliders linearly (no broadphase acceleration); fine for
  hundreds of colliders, to be indexed later if needed.
- Trimesh rays iterate triangles linearly; heightfield rays march in
  half-cell steps with a 40-iteration bisection (`Q_HF_MAX_SAMPLES`
  bounds the walk).
- Non-sphere cast normals come from the GJK/EPA manifold (approximation);
  sphere casts use exact analytic normals.
- Non-sphere casts against trimesh/heightfield are refused
  (`UnsupportedPair`) rather than approximated silently.

## Parity example

`examples/physics_queries` compares the package against `sang.collision`
and `sang.solids` on mirrored scenes: 1 000 seeded cases (ray2d, sweep2d,
ray3d, sweep3d, overlap3d, heightfield) and fixed edge cases (compound,
trimesh ramp, sensors, layers, outside-grid field, cast from inside).
Human report by default, one JSON object with `--json`, exit codes
0 (all pass) / 4 (mismatch) / 2 (usage) / 1 (runtime error). Cases that
start within `radius + 0.01` of a target are skipped (start-overlap
conventions differ by design). One documented divergence: the sang 3D
sphere sweep gives up after 32 march iterations where this package
persists to 128; one-sided sweep3d results with >= 32 query iterations
are counted as divergences, not mismatches.

## Tests

```sh
./scripts/blood test --release sang_physics.queries   # 15 tests
./scripts/blood test --release physics_queries         # 3 example tests
./scripts/blood lint sang_physics.queries
```
