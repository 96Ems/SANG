# Handover V1.I - final integration, monolith removed

Date: 2026-12-30. Branch: v1-packages. Base: develop (V1.9 consolidated, Blood 0.0.26).

## Delivered

- Deleted the root monolith package `sang` (`sang/package.blood` removed; the
  `sang/` folder now holds library packages only). Workspace: 72 members (71
  minus the root package, plus `sang/proofs` and `sang/platform/input`; the
  old `default: ["sang"]` workspace entry was removed).
- New `sang.proofs` (`sang/proofs/`, namespace `sang.proofs`, caps `[.Fs]`,
  test_caps `[.Clock, .Stdio, .Env, .Scheduler]`, deps `minimal`,
  `sang.collision`, `sang.nav.grid`, `sang.core.time`): `replay.blood` and
  `walk_bot.blood` moved out of the monolith; 18 tests (14 replay + 4 walk_bot).
- New `sang.platform.input` (`sang/platform/input/`, namespace
  `sang.platform.input`, caps `[]`, deps `sang.core.input`, `ui`): gamepad C
  sources (`gamepad_host.c`, `gamepad_linux.c`, `gamepad_win.c`,
  `gamepad_none.c`, `gamepad.h`), FFI `sang_gamepad_*`, extern `GamepadHost`,
  `gamepads_poll`/`gamepads_rumble`, and keyboard host-event adapters
  (`input_host.blood`); 1 C-host smoke test.
- `sang.render` absorbs `glb_gpu.blood`, `glb_render.blood`, `mesh.blood` and
  `mouse_host.blood`; adds `sang.core.input` dep and `test_caps [.Fs]`; 51
  tests (31 render + 4 glb_render + 8 orbit_camera + 8 mouse_pick). Still
  pure: caps `[]`, no FFI, no dependency on `sang.platform.gpu`.
- `sang.scene.render` absorbs `gpu_bridge.blood` (historical
  `gpu_attach`/`gpu_detach`/`gpu_attached` wrappers and `WINDOW_PREPASS_ABI` /
  `GPU_HOOK_ABI` anchors); `sang/platform_bridge.blood` deleted. Consumers
  call `sang.scene.render.gpu_attach`/`gpu_detach` and depend on
  `sang.scene.render` allow_ffi.
- `sang.host_tests` (program, caps Fs/Process/Stdio/Clock/Scheduler/Env)
  absorbs every remaining monolith test family: resources/reload (15),
  engine (3), glb material/normal/rigged/scene/texture + support (74),
  GPU host tests (135), tex image/normal (14), audio host cost (1) = 242
  tests. `sang.core.resources` keeps 0 tests in package. This keeps the 628
  tests under `sang/` and `blood test --release sang` selecting all 628
  (Blood matches the `sang.*` namespace prefix even without a root package).
- All 17 consumer packages (viewer, editor, 15 examples) drop `Dep { name:
  "sang" }` and declare explicit deps discovered from actual namespace usage:
  scene.render wrappers, `sang.proofs` (examples proofs/move_probe with caps
  `.Fs`), render GLB/mouse helpers and platform packages. `sang new` detects
  the repository via `sang/scene/package.blood` and vendors only the needed
  `sang.*` + `vendor/*` packages; its generated template still builds, runs
  and passes its test in both linked and vendored modes.
- No C FFI source or C link block lives outside `sang.platform.*`
  (`sang.platform.gpu`, `.window`, `.audio`, `.input`). `sang.scene.render`
  keeps only the Blood `@export("sang_gpu_frame")` hook and `GPU_HOOK_ABI`
  export (no C sources). `sang_physics` remains untouched.
- Docs updated: `docs/PACKAGES.md`, `docs/ARCHITECTURE.md` (72 members,
  layout, 628 tests), `README.md`, `skills/sang/SKILL.md`, `docs/api/input.md`,
  `render.md`, `render-api.md`, `assets.md`, `gpu-forward.md`, `scene.md`,
  `reference.md`, `game-proofs.md`, `docs/GETTING_STARTED.md`,
  `docs/SPATIAL-AUDIO.md`, `docs/CHANGELOG.md`, this handover;
  `scripts/verify` lints `sang.proofs` and `sang.platform.input`.

## Proof

- §./scripts/blood check§: ok.
- `./scripts/blood test --release sang --timeout 600`: 628 picked, 628 passed,
  0 failed/skipped/refused.
- `minimal`: 10 picked, 10 passed (3 minimal + dependency tests); `sang_cli`
  3/3; `street` 8/8; `sang_editor` 22/22; `sang_mcp` 14/14; `proofs` 4/4;
  `move_probe` 2/2.
- `scripts/check_docs`: OK (1523 public items documented, English, no local
  paths, links resolve).
- Lints: all workspace lints in `scripts/verify` exit 0 (advice only; new
  packages 0 findings).
- All 18 examples build (`minimal` is a library witness; 17 executables built
  to `out/verify/ex-*`): physics, weapon_proof, debris_proof, corpse_proof,
  crowd, street, scale, normal_map, puddle_normal, water, resload, spatial,
  proofs, move_probe, physics_queries, grid_sort, tasks_probe.
- Full local verify (`verify-v1i.sh` copy of `scripts/verify` with the same
  pre-existing stale-counter/regex tolerance patches as V1.9): RC=0; check,
  628 sang tests, CLI/street/editor/MCP tests, all lints, verify-scenes (21
  broken scenes, reversible fix, frozen street byte-identical), viewer smoke
  and GPU proof chain R1/R2/R2b/R3A/R4A/R4B/R5; 19/19 reference PNGs in
  `out/verify` match `verify-hashes.txt` byte-for-byte.
- `sang new` linked (`out/verify/new-project`) and vendored
  (a temporary directory outside the repository with `--sang-root`): build, run
  (`game: scene ok models=0 instances=0 lights=0 cameras=1`) and test 1/1.
- Windows CI: branch `V1.I-windows` (merge of v1-packages and V1.9-windows)
  runs the full headless suite, viewer build, WARP captures and ZIP packaging.

## Notes

- `sang.host_tests` is the single program package that owns the remaining
  host/GPU/glTF/texture/engine integration tests; `sang.core.resources` has
  no package-local tests by design (its 15 tests live there because they
  provide `GpuHostLive`).
- No `sang` root package exists; consumers import explicit namespaces only.
- `sang new` accepts the repository marker `sang/scene/package.blood` instead
  of the removed `sang/package.blood`.
