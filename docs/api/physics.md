# Visual physics

Deterministic 3D volumes and visual body contact for animated characters
(pure CPU: no GPU, no service, no clock, no global randomness). These
modules only read and write poses; they never touch the 2D simulation API
of collision.blood. Same inputs give the same f32 bits.

## 3D volumes — solids.blood

Yaw-oriented boxes with a vertical extent (min_y..max_y). The top face of a
box is walkable ground (floors, steps); the sides are walls. An XZ grid
(same bounded dense pattern as collision.blood) accelerates the world
queries. Nonfinite inputs are cleaned or refused; iteration counts are
bounded; multi-cell queries take a reusable SolidsScratch (pass with mut)
so hot paths allocate nothing.

| Item | Signature |
|---|---|
| Constants | SOLIDS_GRID_CELLS = 128, SOLIDS_GRID_MAX_CELLS = 256, SOLIDS_TOUCH_EPS = 0.00001, SOLIDS_SWEEP_ITERATIONS = 32 |
| SolidBox | struct Copy { center_x, center_z, half_x, half_z, min_y, max_y, yaw } — yaw around Y, same convention as Mat3.from_rotation_y |
| SolidContact | struct Copy { depth, normal: Vec3, index } — deepest contact; normal is unit, from the solid toward the query shape |
| SolidHit | struct Copy { t, normal: Vec3, index } — first contact, t in [0, 1] along the displacement |
| SolidWorld | struct: boxes with stable index + bounded XZ grid + base ground_y |
| SolidsScratch | reusable candidate buffer for the multi-cell world queries |
| solid_box | (center_x, center_z, half_x, half_z, min_y, max_y, yaw) -> SolidBox — cleaned constructor (absolute halves, swapped y, nonfinite -> 0) |
| solid_ground_height | (box, x, z, from_y) -> Option<f32> — box top under the point, never above from_y + SOLIDS_TOUCH_EPS |
| sphere_solid_contact | (box, center, radius) -> Option<(f32, Vec3)> — (depth, normal); touching included |
| capsule_solid_contact | (box, a, b, radius) -> Option<(f32, Vec3)> — exact segment-box closest point |
| sweep_sphere_solid | (box, from, delta, radius) -> Option<(f32, Vec3)> — conservative advancement, bounded, never tunnels; grazing does not block |
| ray_solid | (box, origin, dir) -> Option<(f32, Vec3)> — slab method; origin inside gives t = 0 |
| solids_world_new | (cell_size) -> SolidWorld — 128x128 grid centered on the origin, ground_y = 0 |
| solids_world_new_bounds | (cell_size, origin_x, origin_z, cells_x, cells_z) -> SolidWorld — explicit grid, 1..=256 cells per side |
| solids_scratch | () -> SolidsScratch |
| add_solid | (mut world, box) -> u64 — stable increasing index |
| solid_at | (world, index) -> Option<SolidBox> |
| solids_count | (world) -> u64 |
| clear_solids | (mut world) -> () — keeps grid dimensions and ground_y |
| ground_height_at | (world, x, z, from_y) -> f32 — highest box top not above from_y whose footprint contains the point, else ground_y; single-cell walk, no scratch |
| sphere_contact_world | (world, mut scratch, center, radius) -> Option<SolidContact> — deepest contact, ties by ascending index |
| capsule_contact_world | (world, mut scratch, a, b, radius) -> Option<SolidContact> — deepest contact, ties by ascending index |
| push_sphere_out | (world, mut scratch, center, radius) -> Option<Vec3> — center moved along the deepest normal by depth + eps |
| sweep_sphere_world | (world, mut scratch, from, delta, radius) -> Option<SolidHit> — smallest t, ties by ascending index |
| raycast_world | (world, mut scratch, origin, dir) -> Option<SolidHit> — smallest t, ties by ascending index |

Contracts: contacts include touching (depth 0); sweeps report strict
penetration only; normals are unit and point from the solid toward the
query shape; ties break by ascending box index; ground_height_at never
returns a top above from_y + SOLIDS_TOUCH_EPS (no roof climbing); the grid
clamps out-of-bounds coordinates to the edge cells, so far boxes stay
reachable. Every world query is validated against a brute-force linear
scan on 2000 fixed-seed cases (sang/solids_tests.blood).
