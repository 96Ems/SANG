# Handover — MOV: package `sang.move.controller` + `examples/move_probe`

Branch `move-controller` (from `develop` `d58cb41`), worktree
`wt/sang-move`. Status: package, tests, example, docs done; tree clean.
Nothing pushed, merged, consolidated or published.

## Commits

- `f37e5a0` `feat(move): sang.move.controller deterministic capsule controller with query adapter`
  — package `sang/move/controller/` (adapter, controller, 11 tests) and
  `workspace.blood` member `sang/move/controller`.
- `315cf5d` `feat(move_probe): move_probe example, scripted course and determinism tests`
  — `examples/move_probe/` (package, probe, 2 tests) and `workspace.blood`
  member `examples/move_probe`.
- Documentation commit on the same branch: `README.md`, `skills/sang/SKILL.md`,
  `docs/api/move-controller.md`, `docs/api/index.md`, `docs/CHANGELOG.md`,
  `docs/ARCHITECTURE.md`, `examples/README.md`, this handover.

## Naming and layout

- Package manifest name: `sang.move.controller`. Folder:
  `sang/move/controller/` (nested workspace member accepted by Blood
  0.0.25; package member added explicitly to `workspace.blood`).
- `move` is a Blood keyword, so source files declare
  `namespace sang.r#move.controller` and consumers write
  `sang.r#move.controller.<item>`. This is the only naming deviation from
  the mission wording; the manifest name stays `sang.move.controller`.
- Dependencies: `sang`, `math`. Caps: `.Fs, .Process` (required by the
  `sang` monolith manifest; the package itself uses no service, clock, file,
  FFI or GPU).
- Example `examples/move_probe` is a separate package (`move_probe`),
  CPU-only headless, deps `sang`, `sang.move.controller`, `math`.

## Files

- `sang/move/controller/package.blood`
- `sang/move/controller/query_adapter.blood` — **only file touching
  `sang.collision` / `sang.solids`**; owns `MoveWorld` (wrapped
  `sang.CollisionWorld` + reusable `SolidsScratch` + height-field copy),
  builders (`move_world_new`, `move_world_new_bounds`,
  `move_world_add_box`, `move_world_add_solid`, `move_world_set_ground_y`,
  `move_world_set_heightfield`) and private `qa_*` queries.
- `sang/move/controller/controller.blood` — public API, simulation step,
  hash, penetration query.
- `sang/move/controller/controller_tests.blood` — 11 tests.
- `examples/move_probe/package.blood`
- `examples/move_probe/move_probe.blood` — scripted course, reports, exit
  codes 0/4/2/1.
- `examples/move_probe/move_probe_tests.blood` — 2 tests.
- Docs: `docs/api/move-controller.md`, `docs/api/index.md`,
  `docs/CHANGELOG.md`, `docs/ARCHITECTURE.md` (29 members, 14 examples),
  `README.md`, `skills/sang/SKILL.md`, `examples/README.md`,
  `docs/HANDOVER-move-controller.md`.

## Public API summary

- Types: `MoveConfig`, `MoveInput`, `MoveState` (position = feet bottom
  center), `MoveContact`, `MoveStep` (not Copy: 4 contacts + flags),
  `MoveSurface` (Air/Ground/Slope), `MoveContactKind`
  (Ground/Slope/Steep/Wall/Ceiling), `MoveError`
  (InvalidConfig/InvalidInput/InvalidState/InvalidDelta), `MoveWorld`.
- Constants: `MOVE_FIXED_DT`, `MOVE_SKIN`, `MOVE_MAX_CONTACTS`,
  `MOVE_TERRAIN_INDEX`, `MOVE_TOUCH_EPS`.
- Functions: `move_step(state, input, config, mut world, dt) -> MoveStep
  fails { MoveError }`, `move_penetration(mut world, state, config) -> f32
  fails { MoveError }`, `move_state_hash(state) -> u64`,
  `move_config_valid(config) -> bool`; world builders listed above.
- Controller features: move-and-slide, five-sphere continuous capsule
  sweep over five samples along the axis, exact capsule depenetration last,
  custom vertical gravity, jump (grounded only), walkable slopes from
  height-field gradient with `max_slope_deg`, stairs/step-up, landing on
  boxes/platforms, ground snap, air control, normalized XZ multi-DOF input,
  typed errors, bounded per-step contacts/iterations.

## Adapter and migration point to `sang_physics.queries`

The controller calls only `qa_cast_capsule`, `qa_capsule_touch`,
`qa_ground_height`, `qa_terrain_height` and the world builders in
`query_adapter.blood`. To migrate:

1. Reimplement `MoveWorld` internals and those four `qa_*` queries (and the
   builders) on `sang_physics.queries` in `query_adapter.blood`; keep the
   same signatures/return shapes (`MoveCastHit`, `MoveTouch` are private to
   the package).
2. Swap the package dependency from the `sang` monolith to the queries
   package (and adjust caps) in `sang/move/controller/package.blood`.
3. Run the unchanged controller tests and `examples/move_probe`; no edit to
   `controller.blood` or its public API should be needed.

## Commands and results (all release, targeted, foreground)

Run from the worktree root (commands were prefixed with the host's load
wrapper, "lourd").

- `blood check` — `ok: check` (workspace).
- `blood lint sang.move.controller` — `ok: 0 lint findings`.
- `blood lint move_probe` — `ok: 0 lint findings`.
- `blood test --release sang.move.controller --show-output` —
  `picked=13 executed=13 passed=13 failed=0 skipped=0 refused=0`
  (11 tests in `controller_tests.blood`, 2 in `move_probe_tests.blood`).
  Covers: idle/rest stability + hash, wall block/slide + 4 cm thin wall
  anti-tunneling at 50 m/s + zero penetration, 14-degree ramp smooth climb
  and rest stability, 56-degree steep slope blocked, stairs and platform
  step-up/drop, landing on raised platform then walking off, jump/air
  jump refusal/custom gravity (-5 vs -20)/air control, diagonal input
  normalization, typed errors, repeated scripted per-step hashes, ceiling,
  ground_y base, yaw solid and hash sensitivity, jump on raised platform.
- `blood test --release move_probe --show-output` —
  `picked=2 executed=2 passed=2 failed=0 skipped=0 refused=0`.
- `blood build move_probe.main --release -o out/move_probe` — built.
- `env -u LD_LIBRARY_PATH ./out/move_probe` twice — exit 0 both times,
  outputs byte-identical (human report); JSON run twice — exit 0,
  outputs byte-identical, valid JSON.
- `./out/move_probe --help` — exit 0; unknown flag `--bogus` — exit 2.
- `./scripts/check_docs` — OK (1298 public items, no French text, no local paths, all links resolve).

## Probe result (measured, 2026-12-29)

- Result: pass, all 9 checks OK, 337 steps/ticks, two in-process course
  runs identical.
- State hash: `11349505139765872912`.
- Proof chain hash: `13177793759599129219` (seed `20261229`).
- Final position: `(10.623994, 0.8, 0.062337372)`, grounded, surface
  `Ground`, velocity zero; final contact kind `Ground`, normal
  `(0, 1, 0)`, index `MOVE_TERRAIN_INDEX`.
- Max penetration over both runs: `2.9802322e-8` m (limit `1e-4`).
- Phases: stairs/platform 37 ticks (end x 3.4055855, y 0.6), descent+ramp
  52 ticks (end x 7.7389255, y 0.7303801, max ramp rise 0.0222), plateau
  10 ticks (x 8.522676, y 0.8), wall block 60 ticks (max x 8.648999, limit
  8.679999), bypass 68 ticks, jump/landing on plateau (y 0.8), goal/rest
  72 ticks (x 10.623994, 60-tick rest bit-identical).

## Design notes and limits

- Step-up is a bounded kinematic lift + probe: when grounded horizontal
  slide is blocked, lift by at most `step_height`, probe forward by at most
  `max(move delta length, radius + MOVE_SKIN)`, then accept a walkable
  support with rise in `(0, step_height]`. This may advance forward by up
  to one capsule radius onto a low step; documented in API docs/README.
- Flat ground and height-field terrain are not solid colliders; landing
  uses merged `ground_height_at` plus height-field gradient for slope
  normals. Height-field terrain is point-sampled under the capsule center;
  the capsule rim can overlap a steep height-field edge. Solid tops are
  flat (no sloped solid boxes; yaw boxes are vertical prisms).
- After final depenetration no ground snap runs, so a low step corner can
  push the capsule slightly above point-sampled ground at ramp/plateau
  transition (state stays clear of solids; max penetration ~3e-8 m).
- Scope boundaries: static world only; no moving platforms, rigid-body
  coupling, trimesh obstacles, arbitrary-direction gravity, animation
  hooks, genre rules (no wall run/crouch/combat), or cross-platform
  bit-exactness claim for the hash.
- Query scratch capacity starts at 64 candidates; growth beyond that is
  bounded by collider count in queried cells (no unbounded per-step
  allocation).
- Docs/check_docs: `docs/api/move-controller.md` is not yet listed in
  `scripts/check_docs` `ALL_DOCS` (shared script reserved for the
  integration mission); its English/links were checked manually.
