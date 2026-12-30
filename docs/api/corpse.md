# Corpses

Visual death slide for animated characters — package `sang.physics.visual`
(`sang/physics/visual/corpse.blood`). The caller
keeps its death animation; this module moves only the root: slide with
friction and a definitive stop, yaw alignment along walls, ground height
and tilt (pitch and roll) from the ground under the witness nodes.
Pure CPU, deterministic, fixed step, zero allocation per frame, fixed
reserve of 48 bodies; a settled body costs nothing. Visual only: never
reads or writes the game simulation.

## Witnesses and spawn

| Item | Signature |
|---|---|
| CorpseWitness | struct Copy { node: u64, radius: f32 } — one witness node read from the pose each frame, collided as a sphere |
| CorpseHit | struct Copy { dir: Vec3, speed: f32 } — hit at spawn; speed clamped to [CORPSE_MIN_SPEED, CORPSE_MAX_SPEED], speed <= 0 means no slide |
| CorpseDef | struct { witnesses: Vec<CorpseWitness>, final_root: Vec3, final_witnesses: Vec<Vec3> } — caller definition at spawn; final pose witnesses in the same order as witnesses, used to anticipate wall corrections |
| Corpse | struct — one body, fixed arrays filled at world creation |
| CorpseWorld | struct { bodies: Vec<Corpse>, cursor: u64 } — fixed reserve and ring cursor |
| corpse_def_new | () -> CorpseDef — empty definition with pre-allocated capacity |
| corpse_world_new | () -> CorpseWorld — fixed reserve of CORPSE_CAP slots, all inactive |
| corpse_spawn | (mut world, def, hit, seed) -> u64 — spawns a corpse and returns the slot; when the reserve is full the oldest slot yields |

## Stepping and read-back

| Item | Signature |
|---|---|
| corpse_step | (mut world, slot, solids, mut scratch, clip_root, wclip, wcount) -> () — advances one corpse by one fixed step from the current clip pose (clip space) |
| corpse_apply | (rig, mut bscratch, mut pose, mut world, slot, solids, mut sscratch, root_node) -> () fails { BodyError } — reads the witnesses from the pose, steps, and applies the root transform to the pose root (the whole subtree follows) |
| corpse_body_active | (world, slot) -> bool |
| corpse_body_settled | (world, slot) -> bool |
| corpse_root_offset | (world, slot) -> Vec3 — root offset added to the clip root position (world space) |
| corpse_rotation | (world, slot) -> Mat4 — clip space to world space |
| corpse_yaw | (world, slot) -> f32 |
| corpse_tilt | (world, slot) -> (f32, f32) — pitch and roll in radians |
| corpse_speed | (world, slot) -> f32 — horizontal slide speed (m/s) |
| corpse_witness_count | (world, slot) -> u64 |

## Constants

| Constant | Value | Meaning |
|---|---|---|
| CORPSE_CAP | 48 | fixed reserve of bodies |
| CORPSE_MAX_WITNESS | 8 | witnesses per body (2 to 8, caller-given nodes) |
| CORPSE_DT | 1/60 s | fixed step |
| CORPSE_FRICTION | 3.6 | slide deceleration (m/s^2) |
| CORPSE_MIN_SPEED | 1.5 | hit speed clamp low bound |
| CORPSE_MAX_SPEED | 3.4 | hit speed clamp high bound; with CORPSE_FRICTION the total slide stays within about 0.3 to 1.8 m |
| CORPSE_STOP_SPEED | 0.08 | below this speed the slide stops definitively |
| CORPSE_MAX_TILT | 20 degrees | tilt limit (pitch and roll) |
| CORPSE_MAX_FRAME_MOVE | 0.06 m | per-frame root move clamp |
| CORPSE_MAX_FRAME_YAW | 6 degrees | per-frame yaw rate clamp |
| CORPSE_MAX_FRAME_TILT | 3 degrees | per-frame tilt rate clamp |
| CORPSE_SETTLE_TIME | 0.25 s | quiet time before the body freezes |
| CORPSE_EPS | 1e-6 | general epsilon |

## Behavior notes

- Wall contacts are swept from the previous witness position each frame,
  so a thin wall crossed between two frames is caught on its entry face;
  final-pose witnesses are queried every frame to anticipate the
  correction while the clip still extends.
- The body axis is computed in clip space: in world space the tilt breaks
  near-ties between symmetric witnesses differently every frame, which
  made the tilt target oscillate forever and blocked settling.
- A body never settles while its clip still moves, and never freezes with
  a witness more than 1 cm inside a solid (current and final poses are
  both checked at settle time).
- Ground heights are queried from the top of each witness sphere, from the
  attached GroundField when present (flat ground_y otherwise); a query
  hovering near the witness center flips between a step top and the base
  ground under small tilts. The slope target fits a full plane over the
  witness heights (with a 1D regression fallback for collinear witnesses),
  so pitch and roll stay independent on a cross slope.
- Contact and sweep queries use the top-filtered solids variants with
  the local ground height as min_top: support surfaces (a ground slab)
  stay out of the hot path, which brought 48 active bodies from 354 to
  30 microseconds per frame in release.
- Witnesses (2 to 8 nodes with radii) are read from the current pose by
  the caller, so any skeleton works: biped, quadruped, spider.
