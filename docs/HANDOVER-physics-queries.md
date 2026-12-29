# Handover — physics-queries branch (lot QRY)

Mission: ROADMAP V2.7 lot QRY — new pure-Blood package `sang_physics.queries`
(raycast, shape cast, overlap, closest point, shape distance with
layer/mask filters over `sang_physics.World`), sibling tests, a public
parity example, docs, commits on `physics-queries`, clean tree.

## Commits

- `2efb252` feat(queries): sang_physics.queries package — raycast, shape cast, overlap, closest point, filters (workspace member, read-only World accessors, package sources + tests)
- `b6b6c2a` fix(queries): align cast contact semantics and hit tie-breaks with the sang sweeps (strict/grazing/stall contact rules, 128-iteration march cap, first-slot tie-breaks, `CastHit.iterations`)
- `37b7b05` feat(examples): physics_queries parity example — 1 000 seeded cases vs sang.collision/solids (example package, workspace member)
- docs commit (last batch on the branch, see `git log`): API reference, README, skill, changelog, architecture, examples index and this handover

## Files

New package `sang_physics/queries/`: `package.blood` (caps: [], deps math +
sang_physics), `queries.blood` (errors, filter, hit structs, raycast,
raycast_all, analytic rays), `terrain.blood` (trimesh/heightfield/hull/
compound rays and closest points), `overlap.blood` (overlap_all,
closest_point, point-shape analytics), `cast.blood` (shape_cast,
shape_distance), `queries_tests.blood` (8 tests), `queries_shape_tests.blood`
(7 tests).

Modified outside the new package:

- `workspace.blood` — members `sang_physics/queries` and `examples/physics_queries`
- `sang_physics/world.blood` — strictly additive read-only query accessors
  (appended section): `World.body`, `World.collider`, `World.body_id_at`,
  `World.collider_id_at`, `World.body_slot_count`, `World.collider_slot_count`,
  `World.collider_pose`, `World.shape_valid`, `World.shape_support`,
  `World.shape_local_aabb`, `World.shape_world_aabb`, `World.shape_gjk_distance`,
  `World.collide_shapes_scratch`, `World.hull_points`, `World.hull_faces`,
  `World.hull_info`, `World.compound_parts`, `World.mesh_vertices`,
  `World.mesh_indices`, `World.heightfield_heights`, `World.heightfield_dims`.
  No existing behavior changed; the 122 core tests and the zero-alloc step
  budget still pass.
- `examples/physics_queries/` — new example package (parity suite).
- Docs: `docs/api/physics-queries.md` (new), `docs/api/index.md`,
  `docs/api/physics3d.md` (known-gaps line), `README.md`,
  `skills/sang/SKILL.md`, `docs/CHANGELOG.md`, `docs/ARCHITECTURE.md`
  (29 members, 14 examples), `examples/README.md`, this handover.

## Commands and results (reference machine, Blood 0.0.25, release)

- `lourd (host load wrapper) ./scripts/blood check` → ok (whole workspace)
- `lourd (host load wrapper) ./scripts/blood test --release sang_physics.queries` → 15/15 pass
- `lourd (host load wrapper) ./scripts/blood test --release physics_queries` → 3/3 pass
- `lourd (host load wrapper) ./scripts/blood test --release sang_physics` → 122/122 pass (no regression)
- `lourd (host load wrapper) ./scripts/blood lint sang_physics.queries` → 0 findings
- `lourd (host load wrapper) ./scripts/blood lint physics_queries` → 0 findings
- `lourd (host load wrapper) ./scripts/blood build physics_queries.main --release -o out/physics-queries` → ok
- `env -u LD_LIBRARY_PATH ./out/physics-queries` → exit 0, summary: 1000 seeded cases, 95 skipped, 0 mismatches, 1 divergence
- `env -u LD_LIBRARY_PATH ./out/physics-queries --json` → valid JSON (jq-parsed), exit 0; `--help` exit 0; bad flag exit 2

## Parity methodology

Mirrored scenes (the same seeded RNG draws build the sang.collision world,
the sang.solids world, the GroundField and their sang_physics
counterparts): 2D circles/boxes, 3D yaw-rotated boxes, 8x8 heightfield.
1 000 seeded cases cycle ray2d / sweep2d / ray3d / sweep3d / overlap3d /
field. Comparisons: hit/miss agreement, distance within 0.02*len + 0.005
(sweeps) or 1e-3 (rays/overlaps), normal dot >= 0.98. Cases starting within
radius + 0.01 of a target are skipped (95/1000): start-overlap conventions
differ by design between the engines. Fixed edge cases: compound nearest
part, compound cast, trimesh ramp, sensor filtering, layer masks,
outside-grid heightfield, cast from inside.

Documented divergence (1 case in the seeded run): the sang 3D sphere sweep
(`sweep_sphere_solid`) gives up after `SOLIDS_SWEEP_ITERATIONS = 32` march
iterations on shallow approaches; `shape_cast` persists to 128 iterations
and reports the contact (case 244 needed 119 iterations). One-sided sweep3d
results are counted as divergences (not mismatches) only when the queries
march used >= 32 iterations (`CastHit.iterations`), which proves the sang
cap is the cause; any other one-sided result is a mismatch.

## Known limits

- Linear scan over colliders (no broadphase in queries).
- Trimesh rays iterate triangles linearly; heightfield rays march half-cell
  steps + 40-iteration bisection.
- Non-sphere casts vs trimesh/heightfield: refused (`UnsupportedPair`).
- Non-sphere cast normals: GJK/EPA manifold approximation.
- Sphere cast march capped at 128 iterations (sang 3D sweeps: 32).
- Inside-start semantics: distance 0 + outward least-penetration normal.

## Integration notes

- The package is a nested workspace member `sang_physics/queries`; Blood
  accepts nested members (verified with `blood check`).
- Core `sang_physics` received only additive read-only accessors; if a query
  needs more world internals later, extend that section rather than
  duplicating logic in the queries package.
- Do not merge or push without an explicit request; `wt/sang-water` and the
  CIN/MOV mission files are off-limits for this branch.
