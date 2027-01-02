# SANG 3D Physics — Design (lot 0)

> **Historical design record (lot 0).** The lot counts, feature lists and test totals below are the ones stated when the lots were written; current state and API live in [docs/PACKAGES.md](../PACKAGES.md) (`sang_physics`: 125 tests; `sang_physics.queries`: 15 tests) and [docs/api/physics3d.md](../api/physics3d.md).
> **Update note (point 15):** convex vs trimesh now has a sample-point handler
> (`convex_mesh.blood`, BVH-accelerated) and ball joints were added alongside
> hinges. The lot-0 statements below describing their absence are historical.

Status: design approved for lots 1-4. Package `sang_physics` (`caps: []`, zero FFI, dep: `math` only).
Units: meters, kilograms, seconds. Y up. Quaternions and yaw conventions match `math` and `solids.blood`.

## Goals

A general-purpose deterministic 3D rigid-body engine for SANG, usable without a GPU:
static / kinematic / dynamic bodies, convex and compound shapes, static triangle
meshes and heightfields, TGS-style soft-constraint solver, islands and sleeping,
speculative contacts and bullet CCD, contact and sensor events, and (later lots)
joints, queries, a kinematic character, ragdolls, XPBD cables/cloth, snapshots,
a plane-lock mode for 2D/2.5D games, and a playable example.

Non-goals for lots 1-4: joints, character controller, ragdoll, cloth, snapshots,
parallel islands. No external library, no C: pure Blood.

## Determinism contract

- Same inputs -> same f32 bits, on one machine, across runs.
- Canonical order everywhere: bodies, pairs and islands are processed sorted by
  stable slot index; no address, clock, hash-order or randomness anywhere.
- Transcendentals only from `math`/`std.f32`; no fast-math, no FMA contraction
  differences (verified by the checksum test of lot 4; cross-platform equality
  is a CI job run by the maintainer, with the expected value committed).
- NaN/Inf inputs are refused at the API boundary (typed error) or cleaned;
  no NaN can enter the simulation state.
- Zero heap allocation inside `step` and inside queries: all buffers are
  reserved at world creation; proved by a `@budget(max_heap_allocs: 0)` test.
- Capacity full = explicit typed error, never silent loss.

## Contract with the static-geometry merge

Another branch merges `collision.blood` and `solids.blood` into one static
geometry world. `sang_physics` does not modify those files and does not create
a third isolated system: it exposes one narrow import entry
(`World.add_static`) taking (shape, pose, vertical extent, layer, material,
stable external id). The bridge is written after the merge. `debris` and
`corpse` will move onto this engine through that bridge.

## Prior art

- **Fletch** (`pkg/fletch_physics3d`, MIT/Apache-2.0, Blood 0.0.22 at the time of that study): architecture
  study only — generational ids, TGS softness, dynamic BVH, GJK/EPA, speculative
  contacts, island sleeping. No file or function is copied or line-translated.
  Its 28 adversarial reviews (`docs/ADVERSARIAL-REVIEW-*.md`) are our defect
  checklist, turned into tests here (see each lot).
- **Box2D v3.x** (MIT): determinism by construction (bit-array workers, canonical
  contact order, no fast-math/FMA, `-ffp-contract=off`), "Falling Hinges" CI
  checksum test, opaque generational ids.
- **Jolt Physics** (MIT): TGS sub-stepping, soft constraints, speculative
  contacts, `EAllowedDOFs::Plane2D` precedent for our plane-lock mode,
  cross-platform determinism option and its ~8% cost.
- **Rapier** (Apache-2.0): enhanced-determinism notes, 4-contact manifolds,
  parallel islands bit-identical to sequential.
- **Erin Catto's GDC papers** on TGS Soft and continuous collision; **Gilbert–Johnson–Keerthi**
  and **Expanding Polytope Algorithm** for convex distance/penetration;
  **Sutherland–Hodgman** clipping for contact manifolds.

## Brick by brick: Fletch, its known defects, our choice

### 1. Bodies and shapes (lot 1)
- Fletch: `Body3DId` generational, `Shape3D` enum (sphere, box, capsule,
  tapered capsule, cylinder, convex hull, compound), `Body3DDef` builders,
  DOF locks as masks, per-body gravity scale.
- Defects found by their reviews: subnormal/NaN/negative mass accepted
  (M23 R03: `inv_mass = +inf` or tunneling); `clear()` resurrecting retired
  slots and wrapping generations (M37 P01); huge-coordinate inertia overflowing
  to +Inf and freezing rotation (M45 H04); static bodies with non-zero velocity
  injecting phantom velocity into joints (M39 J09).
- Ours: generational ids with explicit retirement (generation never wraps to a
  live value; stale id -> typed error or `.None`, never another body's data);
  mass/geometry validated at creation (finite, positive, bounded magnitude);
  impossible states unrepresentable (`BodyKind` enum, not boolean soup);
  locks as per-axis enums; static import entry narrow and explicit.

### 2. Broad phase (lot 2)
- Fletch: SAP then dual-tree `QuadBvh3D` (4-wide SIMD SoA), statics separate.
- Defects: pair cap counting zero-contact overlaps and truncating pre-canonical
  order, breaking brute parity (M37 S01); static-static pairs flooding the cap
  and starving dynamic contacts (M25 A08); unsorted contact order causing
  Gauss-Seidel drift (M25 A09); kinematic-vs-sleeping pairs skipped (M90 A1-03);
  NaN AABBs poisoning sibling lanes (M90 A1-05); insertion sort O(N^2) (M37 S06).
- Ours: one dynamic BVH with fattened (margin) AABBs for moving bodies plus a
  separate static BVH built once per static change; pairs emitted in canonical
  sorted order; capacity full = explicit error; parity test vs brute force on
  seeded random worlds (same pair set, same order).

### 3. Narrow phase (lot 3)
- Fletch: analytical sphere/box/capsule pairs, SAT + face clipping for boxes,
  GJK+EPA for convexes, heightfield and trimesh contacts.
- Defects: unclipped incident corners instead of Sutherland-Hodgman (M37 P02);
  plane tolerance scaling with box size emitting hovering contacts (M37 P03);
  GJK/EPA false hits and tunneling from scale-dependent thresholds, missing
  progress checks, non-enclosing initial tetrahedron (M45 G01-G06, G10);
  capsule-capsule parallel branch skipping closest-segment computation (M45 G07);
  ghost collisions at internal edges (M91 A1-02/A1-06, M48 C2-07); trimesh
  emitting a single contact per mesh (M50 WS1-02); contact reduction
  order-sensitive (M83 P2).
- Ours: analytical cases first (sphere, capsule, box vs sphere/capsule/box),
  SAT box-box with proper face clipping, GJK (with Voronoi-region simplex
  update and progress checks) + EPA for convex-convex, manifolds capped at
  4 points with persistent feature ids, canonical reduction order, and
  internal-edge (ghost) handling for trimesh/heightfield via edge-adjacency
  (Voronoi region of the feature, not just the triangle plane).

### 4. Solver (lot 4)
- Fletch: sequential impulses then TGS with softness (hertz/zeta), warm
  starting, graph coloring, 8-wide SIMD AoSoA, islands and sleeping.
- Defects: multi-contact Baumgarte pushing each corner independently (1.8x
  depth, M37 S02); missing accumulated impulse clamping (M37 S03); friction
  ignoring off-diagonal coupling (M37 S09); warm-start cache looked up before
  stamp advance giving 0% hit rate (M90 A2-02); relaxation destroying
  restitution (M90 A2-04); contact recycling overwriting reference pose,
  unbounded drift (M90 A2-01); sensor-only contacts freezing positions
  (M91 A2-01); sleep/wake island integrity holes (M91 A2-11).
- Ours: TGS-style sub-stepped soft constraints (no Baumgarte velocity hacks;
  bias from softness parameters), accumulated normal + coupled 2-axis friction
  clamping, separate restitution pass (no energy added), warm starting keyed by
  persistent feature ids, islands built in canonical order, sleeping with
  correct wake rules (support removed, kinematic moved, touch by awake body),
  speculative contacts for fast bodies plus a conservative-advancement CCD
  clamp for `ccd` bodies, contact/sensor begin-stay-end events carrying the
  applied impulse (including impacts begun and ended within one step).

### 5-12. Later lots (after maintainer review of lots 1-4)
Joints (distance/spring/ball/hinge/slider/weld/wheel, breakable), queries
(ray/sweep/overlap, closest point), kinematic character (move-and-slide, steps,
slopes, moving platforms), ragdoll with partial blending, XPBD cables/cloth,
snapshots with per-step checksum, debug draw and per-phase timings, plane-lock
mode, and the `examples/physics_yard` scene. Fletch defects already catalogued
for these (M39 J01-J10, M41 ragdoll, M43/M50 cloth, M48 C3-22 mover) become
tests when we get there.

## Proof plan (lots 1-4)

- Analytical: free fall vs `y = y0 + v0 t - g t^2/2`; pendulum period vs formula;
  box on inclined plane holds below the friction threshold and slides above it;
  inertia tensors vs exact closed forms (sphere, box, cylinder) and vs
  deterministic numerical integration (capsule, convex hull); momentum
  conservation in a frictionless collision.
- Stacks: 10-crate stack and base-10 pyramid, 10 s simulated: standing, drift
  under 1 cm, asleep at the end; 1:100 mass ratio without explosion.
- CCD: 500 m/s ball vs 5 cm wall, never tunneled, over an angle sweep.
- Rolling: sphere and capsule on triangle-soup and box-grid ground, no bounce
  at seams (ghost-collision regression tests from Fletch M91/M48).
- Determinism: 10,000 steps of a mixed world, same checksum across two runs and
  after unrelated body insertion/removal; expected value committed for CI.
- Robustness: seeded random worlds, no NaN, no energy growth, no body out of
  bounds.
- Performance: 64/256/1024 moving bodies then asleep (near-zero cost), same
  scenes as Fletch `docs/BENCHMARKS.md` for order-of-magnitude comparison,
  stating that machines differ. No invented numbers; machine load noted.

## Lot 4 — solver: implementation and measured results

### Scheme (`solver.blood`)

`World.step(dt)` validates dt (finite, `0 < dt <= 0.1` s), clears events, then:

- all-asleep fast path: if no dynamic body is awake and no kinematic body
  moves, skip the sub-steps entirely (carry classification, warm rebuild,
  events and force clear still run);
- otherwise `SP_SUB_STEPS = 4` sub-steps of `h = dt/4`, each: integrate
  forces -> sync broadphase with **swept AABBs** (AABB union AABB+v·h plus
  angular bound r·|ω|·h) for awake non-static bodies -> collect contacts
  (dispatch + speculative `gjk_hint` when the manifold is empty, margin
  `SP_SPEC_BASE + |vrel|·h`) -> warm start (sorted merge join against the warm
  list; unmatched warm entries are carried when both sides exist and are
  frozen, otherwise they wake the remaining side; new contacts wake sleepers)
  -> `SP_VEL_ITERS = 16` velocity iterations, alternating forward/backward
  sweeps, soft bias `(β/h)·min(pen−slop, max_push)`, coupled 2-axis friction
  cone clamped to μ·ln -> restitution pass (threshold 1.0 m/s) -> integrate
  positions -> positional relaxation (`0.4·min(pen−slop, max_push)`) -> sleep
  update -> warm rebuild (contacts + carry, re-sorted) -> events (linear
  two-pointer merge over sorted contacts + sorted carry; each key carries its
  summed impulse and collider ids) -> clear forces.

### Constants

`SP_SUB_STEPS=4`, `SP_VEL_ITERS=16`, `SP_BETA=0.1`, `SP_SLOP=0.002`,
`SP_MAX_PUSH=0.2`, `SP_RELAX=0.4`, `SP_REST_THRESHOLD=1.0`, `SP_SPEC_BASE=0.02`,
`SP_SLEEP_LIN=0.05`, `SP_SLEEP_ANG=0.05`, `SP_SLEEP_DELAY=0.5`,
`SP_WAKE_IMPACT=1.0`.

### Bug lessons (regression-tested)

1. Frozen bodies must count as infinite mass in the effective mass matrix
   (fa/fb factors on inv_mass and inertia terms); otherwise a heavy body on a
   sleeping light body pumps energy.
2. Wake on NEW contacts and on persisting contacts closed faster than
   `SP_WAKE_IMPACT` (1 m/s) by an active side; waking on every persisting
   contact prevents any stack from sleeping, and never waking persisting
   contacts makes a sleeping body an infinite mass against fast impacts.
3. Speculative contact point: use the support point with the smaller lever arm
   relative to its own shape origin. Mid-of-supports and center-line projection
   both inflate the lever arm on large walls and weaken the impulse ~1000x
   (tunneling).
4. Swept AABBs are mandatory for fast bodies; without them a 500 m/s ball
   crosses a 5 cm wall between sub-steps.
5. Frozen-frozen pairs filtered by `pair_needed` must be carried in
   `warm_carry` so they keep emitting Stay/End and wake when the support is
   removed.
6. Event emission must be O(n): per-key scans over contacts/carry/colliders
   were quadratic (4.26 ms/step at 1024 sleeping -> 164 µs/step after the
   linear merge rewrite).
7. End-of-step key diffs miss impacts that begin and end within one step and
   report Begin with impulse 0; accumulate per-sub-step keys with the summed
   impulse and merge three key sets.
8. Endpoint overlap tests miss clean tunnels (no overlap at either end);
   conservative advancement on the shape distance finds the first contact.

### Proofs (all green, `blood test --release sang_physics`, 107 tests)

- free fall vs `y = y0 + v0·t − g·t²/2` (v within 1e-3, y within 0.09);
- resting sphere stable and asleep;
- friction threshold on a 30° slope (μ 0.5 slides downhill, μ 0.7 holds);
- elastic collision: momentum and energy conserved;
- stack of 10 crates: stands, lateral drift < 1 cm, all asleep;
- mass ratio 1:100 does not explode;
- 500 m/s ball vs 5 cm wall at 8 angles: never tunneled (`max_x < 0`);
- sphere rolling across mesh seams without bouncing (anti-ghost);
- pyramid base 10 (55 boxes): |dx| < 0.05, |z| < 0.05, all 55 asleep;
- determinism: 10,000 steps bit-identical across two runs and stable under
  unrelated insert/remove; pinned checksum `7414689684369113900` for CI;
- seeded random worlds (5 seeds × 40 spheres): finite, in bounds, no energy
  growth (`e1 <= e0·1.02 + 1.0`);
- zero-alloc step: `@budget(max_heap_allocs: 0)` on a 3-box stack;
- events: Begin/Stay/End with summed impulse, carry across sleep, End on
  support removal, dropped-event counting; impacts begun and ended within one
  step emit Begin (step-summed impulse) and End;
- fast impact wakes a sleeping stack and transfers momentum (a sleeping body
  is not an infinite mass);
- ccd: 50 m/s ball vs a thin compound plate — tunneled without `ccd` (compound
  pairs get no speculative hint), stopped at the surface with `ccd`, zero-alloc
  clamp (`@budget(max_heap_allocs: 0)` window covering the crossing).

### Benchmarks (shared machine, indicative; boxes he=0.25 on a 0.6 grid dropped from y=1.5, 240 steps per phase)

| bodies | moving | asleep | sleeping |
|---|---|---|---|
| 64 | 0.56 ms/step | 9.8 µs/step | 64/64 |
| 256 | 3.05 ms/step | 65 µs/step | 256/256 |
| 1024 | 9.76 ms/step | 164 µs/step | 1024/1024 |

Fletch reference (different machine, EPYC 4 vCPU): resting grid 128/256/512
active 1.622/3.175/6.792 ms/step vs sleeping 1.219/2.356/5.171;
`world_all_asleep` 512 boxes 63.5 ns/step. Our all-asleep fast path is slower
per step than Fletch’s (we still reclassify the carry list and emit Stay
events) but 25–59× cheaper than our own moving phase.


## Lot 5 — convex vs heightfield contacts (box_field) and explicit unsupported pairs

Date: 2026-12-28, branch `physics3d` (after merging `develop`, merge commit 4a687b9).

### What

- `box_field.blood`: sample-point contacts between a convex shape and a
  heightfield, generalized from the validated box_field algorithm. Samples:
  box 8 corners (bottom face first, perimeter order), cylinder 18 (two rims
  of 8 in spread order 0/180/90/270 degrees then the diagonals, plus both
  centers), hull up to 16 vertices. Each sample is tested against the
  bilinear height and the analytic cell gradient (`tc_hf_sample`):
  `sd = (y - h) * n.y`, contact when `sd <= margin`, `penetration = -sd`
  (negative down to `-margin` = speculative, same convention as
  `gjk_hint`), mid-surface point, `feature` = sample index. Keep the 16
  largest penetrations, then `sm_reduce` to the 4 deepest. The spread rim
  order keeps a symmetric support polygon for a resting cylinder after
  reduction. Unlike the sphere path, samples push out at any depth (a convex
  spawned inside the terrain is pushed out, not dropped through).
- `terrain_contact.blood`: margin-aware cores `tc_hf_sphere_core` /
  `tc_hf_capsule_core` (clamp flag); the pub wrappers keep the historical
  behavior (TC_MARGIN, penetration clamped >= 0).
- `dispatch.blood`: `margin` and `fails { PhysicsError }` threaded through
  `dp_collide_scratch_margin` / `dp_ordered` / `dp_compound`; box, cylinder
  and hull vs heightfield wired to `collide_convex_heightfield`; sphere and
  capsule vs heightfield routed through the margin cores; convex vs trimesh
  has no handler yet and fails with `PhysicsError.UnsupportedPair` when the
  tight world AABBs overlap (empty manifold when provably separated — the
  AABB gate avoids false positives on broadphase near-miss pairs).
- `solver.blood`: `sp_collect_contacts` computes the velocity-aware margin
  (`SP_SPEC_BASE + |vrel|*h`) per pair and passes it to the dispatch;
  `World.step` propagates `UnsupportedPair`. Convex-convex pairs keep the
  `gjk_hint` path when their manifold is empty.

### Lessons

- Blood: every call to a `fails` function needs `?` even in return/tail
  position (`return f()?`); the checker refuses unhandled failures per
  definition.
- Test materials: `ColliderDef.new(shape)` keeps `Material.DEFAULT`
  (medium friction); a slide test must set the low-friction material on
  BOTH colliders or the average combine holds the slope.

### Proofs (98/98 green, `blood test --release sang_physics`)

- box corners on a flat field: 4 contacts, penetration 0.01, normals +Y;
  flipped wrapper negates; zero margin above -> empty; margin 0.7 ->
  4 speculative contacts with penetration -0.5;
- cylinder rim samples: 4 contacts whose points surround the axis
  (symmetric support polygon survives reduction);
- hull vertices rest on the field (4 contacts);
- dropped box rests at he.y within 0.03 and falls asleep;
- 40 m/s box: stopped by the speculative margin, rests near the surface
  (no tunneling);
- cylinder dropped upright stays upright (axis.y > 0.99), rests, sleeps;
- box on a 0.1-slope ramp with mu 0.02 on both colliders slides downhill
  and stays above the surface;
- convex vs trimesh: `UnsupportedPair` when close, empty manifold when far;
- dispatch: box vs heightfield in both orders (counts equal, normals
  negated);
- two identical worlds (field + box + cylinder, 240 steps): bit-identical
  checksums;
- no regression: pinned checksum `7414689684369113900` and the zero-alloc
  budget test still pass; lint adds no new warning (6 pre-existing
  silent_catch warnings in old test helpers remain, tracked for a
  follow-up).


## Lot 6 — EPA contact point lever arm

- `g_make_contact` and `g_fallback_contact` (gjk.blood) now place the
  contact point on the support point with the smaller lever arm relative to
  its own shape origin, instead of the mid of the two supports. On a large
  wall vs a small ball the mid of the supports sat near (25, 25, 0.125) — a
  ~35 m lever arm on the ball and a near-zero effective mass; the support
  choice puts the point on the ball surface at (0, 0, 0.1).
- Proof: new gjk test (wall he=(50,50,0.25) vs ball r=0.5 overlapping 0.15):
  normal +Z, depth 0.15, point within 5e-3 of (0,0,0.1). Full suite 99/99
  green; the pinned determinism checksum is unchanged (that world has no EPA
  pair).


## Lot 7 — rolling resistance and torsional friction

- `Material` gains `rolling_friction` and `torsional_friction` (default 0);
  `ContactMaterial` carries the combined `rolling`/`torsional` (friction
  combine rule). Defaults keep every existing world bit-identical (pinned
  checksum unchanged).
- New sub-step pass `sp_rolling` (after restitution): per contact with
  accumulated normal impulse `ln > 0`, a clamped angular impulse
  `min(mu * ln * r_eff, spin / k)` opposes the relative spin — rolling
  component perpendicular to the normal, torsion component about it —
  applied through `sp_apply_torque` (respects rotation locks, frozen bodies
  ignored). `r_eff` = smaller lever arm of the dynamic sides. The clamp
  stops the spin exactly: never reverses, never adds energy.
- Proofs (rolling_tests.blood): a ball spinning at 10 rad/s on flat ground
  with rolling 0.1 stops (< 1.5 rad/s after 5 s) while the zero-coefficient
  control keeps pure rolling at the physical 2.857 rad/s
  (I/(I+m r^2) * w0); a spin about the normal (never slips) is stopped by
  torsional 0.1 while the control keeps > 5 rad/s; two zero-coefficient
  worlds stay bit-identical. Full suite 102/102, lint unchanged (6
  pre-existing warnings).
- Lesson: the control threshold must respect the physics — a spinning ball
  on flat ground settles to pure rolling at I/(I+m r^2)*w0, not at w0.


## Lot 8 — random worlds with boxes, cylinders and hulls (A.5)

- `fuzz_tests.blood`: 3 seeds x 24 bodies (8 boxes, 8 cylinders, 8 hulls
  from randomly scaled box corner clouds), random orientations, dropped on
  a flat 160x160 m heightfield — exercising the lot-5 sample contacts.
  Rejection sampling spawn (bounding spheres, no initial overlap).
- Proofs per seed: all positions/velocities finite, all bodies in bounds
  (|x|,|z| < 100, -20 < y < 50), total energy (KE + PE, scalar inertia
  approximation) never grows past e0 * 1.05 + 2.0 after 600 steps.
- Full suite 103/103 green; pinned checksum unchanged.

