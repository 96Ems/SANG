# Visual physics

Deterministic 3D volumes and visual body contact for animated characters
(pure CPU: no GPU, no service, no clock, no global randomness). Visual IK and
mesh contact live in `sang.anim.ik` (`sang/anim/ik/`: `body_contact.blood`,
`weapon_contact.blood`, `rig_points.blood`); visual debris and corpse slide
live in `sang.physics.visual` (`sang/physics/visual/`). These modules only
read and write poses; they never touch the 2D simulation API of the
`sang.collision` package. Same inputs give the same f32 bits.

## 3D queries on the unified world — `sang.collision` (`solids.blood`)

The static world is the single `sang.collision.CollisionWorld` from the
`sang.collision` package (folder `sang/collision/`, namespace
`sang.collision`, `caps: []`, dep `math`; one collider Vec, one bounded
dense XZ grid, per-layer cell chains). `solids.blood` keeps the
deterministic 3D queries on the same data and the
reusable SolidsScratch; the historical solid block API (SolidBox,
solid_box, solid_ground_height, sphere_solid_contact,
capsule_solid_contact, sweep_sphere_solid, ray_solid) still works on
one SolidBox. World queries default to the **visual** layer
(COLLIDER_LAYER_VISUAL); the *_layer variants take a layer mask and
return the stable global collider id (Collider.id). Aligned boxes use exact
min/max arithmetic (no sin/cos of a zero yaw); circles act as vertical
cylinders with min_y..max_y. Yaw-oriented boxes keep the historical
sin/cos-based solids arithmetic and tolerances. Nonfinite inputs are
cleaned or refused; iteration counts are bounded; multi-cell world queries
take a reusable scratch buffer (pass with mut) so hot paths allocate nothing.
Same inputs give the same f32 bits.

| Item | Signature |
|---|---|
| Constants | SOLIDS_GRID_CELLS = 128, SOLIDS_GRID_MAX_CELLS = 256, SOLIDS_TOUCH_EPS = 0.00001, SOLIDS_SWEEP_ITERATIONS = 32 |
| SolidBox | struct Copy { center_x, center_z, half_x, half_z, min_y, max_y, yaw } — yaw around Y, same convention as Mat3.from_rotation_y |
| SolidContact | struct Copy { depth, normal: Vec3, index } — deepest contact; normal is unit, from the solid toward the query shape |
| SolidHit | struct Copy { t, normal: Vec3, index } — first contact, t in [0, 1] along the displacement |
| SolidsScratch | reusable candidate buffer for the multi-cell world queries |
| solid_box | (center_x, center_z, half_x, half_z, min_y, max_y, yaw) -> SolidBox — cleaned constructor (absolute halves, swapped y, nonfinite -> 0) |
| solid_ground_height | (box, x, z, from_y) -> Option<f32> — box top under the point, never above from_y + SOLIDS_TOUCH_EPS |
| sphere_solid_contact | (box, center, radius) -> Option<(f32, Vec3)> — (depth, normal); touching included |
| capsule_solid_contact | (box, a, b, radius) -> Option<(f32, Vec3)> — exact segment-box closest point |
| sweep_sphere_solid | (box, from, delta, radius) -> Option<(f32, Vec3)> — conservative advancement, bounded, never tunnels; grazing does not block |
| ray_solid | (box, origin, dir) -> Option<(f32, Vec3)> — slab method; origin inside gives t = 0 |
| GroundField | struct { origin_x, origin_z, cell_size, cells_x, cells_z, base_y; priv heights, max_y } — optional bilinear height grid, empty when either cell count is 0 |
| ground_field_new | (origin_x, origin_z, cell_size, cells_x, cells_z, base_y) -> GroundField — bounded to 512x512 cells, vertices at grid points start at base_y, nonfinite values cleaned |
| ground_field_set | (mut field, ix, iz, y) -> () — sets one vertex height (out-of-range indices ignored, nonfinite y becomes 0), updates max_y |
| ground_field_covers | (field, x, z) -> bool — true inside the active grid footprint |
| ground_field_at | (field, x, z) -> f32 — bilinear height inside the grid, base_y outside or for an empty field |
| solid_world_set_ground | (mut world, field) -> () — attaches a copy of a GroundField to a CollisionWorld |
| solid_world_clear_ground | (mut world) -> () — detaches the GroundField (flat ground_y again) |
| ground_upper_bound | (world) -> f32 — max of world ground_y and the attached field max_y for fast-reject paths |
| solids_world_new | (cell_size) -> CollisionWorld — 128x128 grid centered on the origin, ground_y = 0, empty GroundField |
| solids_world_new_bounds | (cell_size, origin_x, origin_z, cells_x, cells_z) -> CollisionWorld — explicit grid, 1..=256 cells per side |
| solids_scratch | () -> SolidsScratch |
| add_solid | (mut world, box) -> u64 — adds a yaw-oriented box on the visual layer, returns the visual-layer index |
| solid_at | (world, index) -> Option<SolidBox> — visual-layer box by visual-layer index |
| solids_count | (world) -> u64 — number of visual-layer colliders |
| clear_solids | (mut world) -> () — clears colliders (keeps grid dimensions, ground_y and attached GroundField) |
| ground_height_at | (world, x, z, from_y) -> f32 — highest visual-layer top not above from_y whose footprint contains the point, over the attached GroundField where it covers the point, else ground_y; single-cell walk |
| ground_height_at_layer | (world, mask, x, z, from_y) -> f32 — layer-mask variant; the attached GroundField remains the base terrain |
| sphere_contact_world | (world, mut scratch, center, radius) -> Option<SolidContact> — deepest visual contact, ties by ascending index |
| sphere_contact_world_layer | (world, mask, mut scratch, center, radius) -> Option<SolidContact> — layer-mask variant (global id) |
| sphere_contact_world_above | (world, mut scratch, center, radius, min_top) -> Option<SolidContact> — same, skipping colliders whose top stays under min_top (support surfaces, handled by ground_height_at) |
| sphere_contact_world_above_layer | (world, mask, mut scratch, center, radius, min_top) -> Option<SolidContact> — layer-mask variant |
| capsule_contact_world | (world, mut scratch, a, b, radius) -> Option<SolidContact> — deepest visual capsule contact, ties by ascending index |
| capsule_contact_world_layer | (world, mask, mut scratch, a, b, radius) -> Option<SolidContact> — layer-mask variant |
| push_sphere_out | (world, mut scratch, center, radius) -> Option<Vec3> — center moved along the deepest normal by depth + eps |
| sweep_sphere_world | (world, mut scratch, from, delta, radius) -> Option<SolidHit> — smallest t against the visual layer, ties by ascending index |
| sweep_sphere_world_layer | (world, mask, mut scratch, from, delta, radius) -> Option<SolidHit> — layer-mask variant |
| sweep_sphere_world_above | (world, mut scratch, from, delta, radius, min_top) -> Option<SolidHit> — same top filter for swept spheres |
| sweep_sphere_world_above_layer | (world, mask, mut scratch, from, delta, radius, min_top) -> Option<SolidHit> — layer-mask variant |
| raycast_world | (world, mut scratch, origin, dir) -> Option<SolidHit> — smallest t against the visual layer, ties by ascending index |
| raycast_world_layer | (world, mask, mut scratch, origin, dir) -> Option<SolidHit> — layer-mask variant (global id) |

Contracts: contacts include touching (depth 0); sweeps report strict
penetration only; normals are unit and point from the solid toward the
query shape; ties break by ascending index; ground_height_at never returns
a top above from_y + SOLIDS_TOUCH_EPS (no roof climbing); an active
GroundField replaces the flat base ground only inside its XZ grid and never
changes worlds that do not attach one; the grid clamps
out-of-bounds coordinates to the edge cells, so far boxes stay reachable.
Every world query is validated against a brute-force linear scan on fixed-
seed cases (`sang/collision/solids_tests.blood`, `sang/collision/collision_mixed_tests.blood`), and the
historical XZ collision world is checked bit-for-bit against the unified
world in differential tests with mixed layers.

## Limb IK and body contact — body_contact.blood

Visual posing of rigged scenes: two-bone IK transposed from the validated
asset-pipeline solver, feet planted on the ground, hands pushed out of
walls. Pure CPU: reads a GlbPose, writes a GlbPose; never touches the
simulation. The hinge axis cross(u, pole) is common to both bones; the
reach is clamped to [|len_a - len_b| + BODY_REACH_MARGIN, BODY_REACH_SAFE *
(len_a + len_b)]; degenerate inputs (zero-length bone, target on the root,
pole parallel to the reach) take deterministic fallbacks — no NaN.
Pose writes apply world-space deltas to whole subtrees, so every
descendant (half nodes included) follows, and the joint palette is
recomputed for the affected joints only. Hot paths take reusable
scratch buffers (pass with mut): no allocation per call.

| Item | Signature |
|---|---|
| Constants | BODY_REACH_MARGIN = 0.03, BODY_REACH_SAFE = 0.995, BODY_EPS = 1e-6, BODY_MAX_SOLE_PITCH = 30 degrees |
| BodyStatus | enum Copy: Ok, Clamped, Degenerate |
| BodyError | enum Copy: IndexOutOfRange, PoseSizeMismatch, MultiParent |
| Limb | struct Copy { upper, mid, end: u64, rest_pole: Vec3 } — node indices + model-space rest hinge reference |
| LimbSolution | struct Copy { status, end, mid: Vec3, upper_rotation, mid_rotation: Quat, bend_rad: f32 } |
| BodyRig | cached hierarchy + bind pose, built once per scene |
| BodyScratch | reusable buffers for the pose writes |
| FootContact | struct Copy { limb, sole_local, heel_local, toe_local: Vec3, pole: Vec3, weight: f32 } |
| FeetSolution | struct Copy { pelvis_drop: f32, planted: u64, residual: f32 } |
| HandSolution | struct Copy { status, pushed: bool, correction: Vec3, residual: f32 } |
| body_rig | (scene: GlbRiggedScene, bind: GlbPose) -> BodyRig fails { BodyError } |
| body_scratch | (rig: BodyRig) -> BodyScratch |
| limb_lengths | (rig, limb) -> (f32, f32) fails { BodyError } — rest lengths from the bind pose |
| limb_ik | (rig, pose, limb, target: Vec3, pole: Vec3) -> LimbSolution fails { BodyError } — read-only solve |
| limb_solve | (rig, mut scratch, mut pose, limb, target, pole, end_rotation: Option<Quat>) -> LimbSolution fails { BodyError } — writes the pose, updates descendants |
| limb_solve_weighted | (rig, mut scratch, mut pose, limb, target, pole, end_rotation: Option<Quat>, weight: f32) -> LimbSolution fails { BodyError } — blended pose write: weight 0 leaves the pose strictly untouched, 1 delegates to limb_solve bit for bit, positions lerp and rotations slerp per node through the same subtree-delta path; non-finite weights clamp to 0 explicitly |
| feet_solve | (rig, mut scratch, mut pose, world: CollisionWorld, feet: [FootContact], pelvis: u64, max_drop, step_up, aerial_height, smooth, prev_drop: f32) -> FeetSolution fails { BodyError } |
| FootLock | struct Copy { locked: bool, pos: Vec3, blend: f32 } — per-foot plant state kept by the caller across frames |
| FootLockParams | struct Copy { fade_rate, max_drop, drop_rate, reach_safe, step_up: f32 } |
| foot_lock_new | () -> FootLock — unlocked, zero blend |
| foot_lock_params_default | () -> FootLockParams — 12/s fade (~80 ms), 0.25 m drop bound, 3 m/s drop speed |
| foot_lock_step | (state: FootLock, support: bool, sole_w, ground_y, root_w: Vec3, max_reach, dt, fade_rate: f32) -> FootLockStep — pure deterministic state step |
| foot_lock_solve | (rig, mut scratch, mut pose, world, feet: [FootContact], states: [FootLock], support: [bool], pelvis: u64, params: FootLockParams, prev_drop, dt: f32) -> FootLockOutcome fails { BodyError } — steps the states, lowers the pelvis, solves the limbs |
| hand_solve | (rig, mut scratch, mut pose, world, mut solids_scratch, limb, hand_local: Vec3, radius: f32, pole: Vec3) -> HandSolution fails { BodyError } |
| body_set_node_world | (rig, mut scratch, mut pose, node: u64, new_world: Mat4) -> () fails { BodyError } — writes one node world transform and updates the whole subtree (used by corpse_apply) |

feet_solve plants each weighted foot on the ground under it, lowers the
pelvis by the shortfall of the lowest foot (bounded by max_drop, smoothed
from prev_drop), and pitches the sole along the ground slope (bounded to
BODY_MAX_SOLE_PITCH). The plant weight fades to 0 with the foot height
above the ground (aerial_height): a foot in aerial phase is never glued.
On flat ground with feet already planted and no drop, the pose is left
strictly unchanged (bit for bit).

foot_lock_step / foot_lock_solve lock the support foot GIVEN by the caller
(the walk phase of sang.anim.graph, never guessed from heights): the foot
plants at its sole position projected on the ground and keeps a fixed world
plant, so the sole does not slide while the lock holds. The lock releases at
toe-off or when the plant stays out of reach even with the pelvis drop
allowance, and the return is a short fade that glides the solve target
(bones stay rigid — limb_solve_weighted lerps positions and would stretch
bones at intermediate weights). The solve never drives the sole below the
ground under the plant. The pelvis is lowered so the lowest plant stays
reachable, bounded by max_drop and speed-limited by drop_rate. planted and
residual count only fully engaged locks (blend >= 0.99): fade transients are
deliberate motion, not float. hand_solve moves the limb target out
along the contact normal when the hand sphere penetrates a solid, and
leaves a clear hand untouched. The IK is validated against the Python
reference solver on 500 exported cases (max deviation 4e-7) and against
5000 seeded random cases for bone lengths (1e-4), bend side and
continuity (1 cm target move rotates no bone more than 12 degrees).

## Weapon contact — weapon_contact.blood

Visual weapon contact for two-handed poses. Input: the weapon capsule in
the right-hand local frame, the solids, the pose. Output: both arms
re-posed so the capsule no longer crosses a wall — the weapon raises
(barrel up) when the clearing pitch is within raise_pref_rad, otherwise
it retracts along the contact normal. The two-hand grip is kept (the
left hand follows the right hand through the grip offset) and the elbows
stay on their pole side.

| Item | Signature |
|---|---|
| Constants | WEAPON_SEARCH_STEPS = 16, WEAPON_CLEAR_MARGIN = 0.002, WEAPON_REFINE_STEPS = 4 |
| WeaponMode | enum Copy: None, Raise, Retract |
| WeaponRig | struct Copy { right_arm, left_arm: Limb, capsule_a, capsule_b: Vec3, radius: f32, grip_offset: Vec3, grip_rotation: Quat, right_pole, left_pole: Vec3, max_raise_rad, raise_pref_rad: f32 } |
| WeaponState | struct Copy { blend: f32, hand_delta_rot: Quat, hand_delta_pos: Vec3, target_blend: f32, mode: WeaponMode } — caller-owned smoothed state |
| WeaponSolution | struct Copy { mode, engaged: bool, target_blend, residual, raise_rad: f32 } |
| weapon_state_new | () -> WeaponState — disengaged initial state |
| weapon_state_step | (state, engage_rate, release_rate) -> WeaponState — ramps blend toward target_blend (release < engage gives hysteresis) |
| weapon_solve | (rig, mut scratch, mut pose, world, mut solids_scratch, wr: WeaponRig, state: WeaponState) -> (WeaponSolution, WeaponState) fails { BodyError } |

The engagement state is owned by the caller: blend ramps toward
target_blend with weapon_state_step (fast engage, slow release — no
jitter when walking along a wall), and the return is progressive (while
blend decays, the last correction keeps being applied scaled by blend).
All searches are bounded (WEAPON_SEARCH_STEPS) and read-only; the clearing pitch is then refined by WEAPON_REFINE_STEPS bisection steps so the correction is continuous instead of quantized. Measured
worst residual penetration over 293 engaged seeded wall scenarios: 0.0
(requirement: at most 1 cm).

## Visual debris — debris.blood

Visual rigid box debris on top of solids.blood (pure CPU, deterministic,
fixed step DEBRIS_DT = 1/60 s). Each body is a box (position, quaternion
orientation, linear and angular velocities) simulated against the ground
and the CollisionWorld through its 8 corners: sequential impulses with
restitution (applied only above DEBRIS_RESTITUTION_MIN impact speed, so
resting contacts do not micro-bounce) and Coulomb friction, bounded
position correction, and bounded substepping against tunneling (substeps only
when the speed requires them). A fast reject skips the corner queries while
the body is far from everything: one broadphase sphere query (body center,
radius r_max + skin) and a ground-plane check replace the 8 corner queries.
A body
that settles (in contact, shallow, slow) is frozen exactly, so it never
jitters, and falls asleep after DEBRIS_SLEEP_TIME; a sleeping body only
ages and costs nothing. The lifetime DEBRIS_LIFE then frees the slot and
the caller reads a fade factor for the disappearance. No debris-debris
contact. Fixed reserve DEBRIS_CAP = 128; when full, the oldest slot
yields its place.

| Item | Signature |
|---|---|
| Constants | DEBRIS_CAP = 128, DEBRIS_DT = 0.016666667, DEBRIS_RESTITUTION = 0.22, DEBRIS_RESTITUTION_MIN = 0.8, DEBRIS_FRICTION = 0.55, DEBRIS_CORNER_RADIUS = 0.01, DEBRIS_MAX_CORRECTION = 0.02, DEBRIS_CORRECTION_SLOP = 0.004, DEBRIS_SLEEP_TIME = 0.4, DEBRIS_REST_LIN = 0.05, DEBRIS_REST_ANG = 0.25, DEBRIS_REST_DEPTH = 0.012, DEBRIS_SETTLE_LIN = 0.15, DEBRIS_SETTLE_ANG = 0.6, DEBRIS_SETTLE_DAMP = 0.5, DEBRIS_LIFE = 6.0, DEBRIS_FADE_TIME = 1.5, DEBRIS_DENSITY = 350, DEBRIS_SPAWN_SPIN = 5, DEBRIS_SUBSTEP_MAX = 8, DEBRIS_SUBSTEP_LEN = 0.04, DEBRIS_CONTACT_ITER = 2 |
| DebrisBody | struct Copy { pos, vel, ang, half: Vec3, rot: Quat, inv_mass, inv_inertia, sleep_timer, age: f32, asleep, resting, active: bool, seed: u64 } — fields public for rendering; advance only through debris_step |
| DebrisWorld | struct { bodies: Vec<DebrisBody>, cursor: u64, gravity: f32, time: f32 } — fixed reserve pre-filled at creation |
| debris_world_new | () -> DebrisWorld — fixed reserve, gravity -9.81 |
| debris_spawn | (mut world, half, pos, rot, vel, seed) -> u64 — ring cursor, deterministic initial spin from the seed, returns the slot |
| debris_step | (mut world, solids, mut scratch) -> () — one fixed step for every active body |
| debris_active_count | (world) -> u64 — spawned, not yet expired bodies |
| debris_body | (world, slot) -> Option<DebrisBody> — None when out of range |
| debris_matrix | (body) -> Mat4 — rotation + translation, unit scale, for rendering |
| debris_fade | (body) -> f32 — 1 while young, ramps to 0 over the last DEBRIS_FADE_TIME seconds, 0 when inactive |

Measured in release (examples/physics debris mode, this machine): 128
awake bodies cost 53 microseconds per step with the fast reject (worst
case, all in free fall; 609 microseconds before it), 128 sleeping bodies
cost 1.4 microseconds per step for the whole world. 1000 seeded throws
all fall asleep within 5 s with no corner more than 1 cm inside a solid
once settled. A GPU headless board (examples/debris_proof) renders 12
debris of different sizes projected against a wall and a step, 8 frames
from launch to rest, orthographic camera.

## Example and benchmark

`examples/physics` (package `physics`, entry `physics.main`) is a
CPU-only demo built on the delivered `assets/models/cyborg-rig.glb`:

- `physics-demo render [without.png] [with.png]` poses the rig on a small
  scenery (ground slab, stair step, wall), writes both PNGs (clip pose only,
  then the full pipeline: feet, weapon, hands) with an orange proxy prism for
  the weapon capsule, and prints measured penetration depths (weapon capsule
  and hand spheres) before and after the solve, and the chosen weapon mode
  and the feet solution.
- `physics-demo bench [reps]` times each pipeline phase over 100 characters
  in release after a warm-up, in two worlds: engaged (500 solids with a wall
  in contact) and open (one ground slab, no contact).
- `physics-demo door` runs a headless hinged door (`sang_physics`): a
  motor opens it at 1 rad/s, the 1.2 rad upper limit stops it, and it prints
  the angle each second. No window, no GPU.
- `physics-demo debris [reps]` times one fixed step of the debris reserve
  (128 bodies) in two phases, awake (falling) then asleep, and prints both
  per-step costs and the settle time.

Build and run from the workspace root:

```sh
./scripts/blood build physics.main --release -o out/physics-demo
./out/physics-demo render out/without.png out/with.png
./out/physics-demo bench 20
```


## Measured rig points — rig_points.blood

Real contact points measured on the mesh skinned to a bone, instead of
estimated offsets. A vertex belongs to a bone when that bone is its
dominant skin joint (argmax of the four skin weights). Points are returned
in the bone local frame of the given pose. These are setup-time queries
(each call skins the scene once); hot paths call them once and reuse the
returned locals.

| Item | Signature |
|---|---|
| Constants | RP_SOLE_BAND = 0.02, RP_EDGE_BAND = 0.01, RP_SOLE_SCAN_MAX = 256 |
| FootMeshPoints | struct Copy { sole_local, heel_local, toe_local: Vec3, count: u64 } — count 0 when the bone owns no vertex |
| PalmMeshPoint | struct Copy { center_local: Vec3, count: u64 } |
| foot_mesh_points | (scene, pose, foot_node) -> FootMeshPoints fails { GlbError } — sole is the centroid of the vertices within RP_SOLE_BAND of the lowest bone vertex; heel and toe are the endpoints of the longest chord of that sole cluster, the toe farthest from the bone origin (the ankle) |
| palm_mesh_point | (scene, pose, hand_node) -> PalmMeshPoint fails { GlbError } — centroid of the dominated vertices, usable as the hand sphere center |

