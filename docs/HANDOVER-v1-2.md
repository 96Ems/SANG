# Handover V1.2 - core time, saves and input packages

Date: 2026-12-29. Branch: v1-packages. Base: develop ee9a6dc (Blood 0.0.26).

## Delivered

- `sang.core.time` (`sang/core/time/`, `caps: []`, no deps): `fixed_clock.blood` and
  `fixed_clock_tests.blood` (6 tests) moved with namespace `sang.core.time`; the 60 Hz
  constants `TICKS_PER_SECOND`, `FRAME_NS`, `FIXED_DT` moved here from
  `engine.blood`. The demo `EngineState`/`tick`/`apply_input` stay in the non-core
  `sang` package.
- `sang.core.serialize` (`sang/core/serialize/`, `caps: []`, no deps): pure save envelope
  codec (`saves.blood`, `SaveError`, `SaveData`, `save_encode`, `save_decode`),
  `saves_codec_tests.blood` (3 tests).
- `sang.core.io` (`sang/core/io/`, `caps: [.Fs]`, dep `sang.core.serialize`): `saves_io.blood`
  (`SaveRead`, `SaveLocation`, `save_read_file`, `save_read`, `save_write`, `save_location`,
  `SaveLocation.path`, `save_ensure_dir`) and `saves_tests.blood` (7 tests).
- `sang.core.input` (`sang/core/input/`, `caps: []`, no deps, test dep `math`): pure
  `InputEvent` and `actions.blood`, `interaction.blood`, `gamepad.blood`, `mouse.blood`
  (25 tests: 6 actions, 5 interaction, 4 pure gamepad, 10 pure mouse; new
  `gamepad_decode_words`). Host-event adapters for `ui.engine.HostEvent`, window
  polling, camera picking, keyboard/gamepad event constructors and the
  `GamepadHost` FFI service stay in the `sang` package (`sang/mouse_host.blood`,
  `sang/input_host.blood`), with `sang/gamepad_host_tests.blood` (1 test) and
  `sang/mouse_pick_tests.blood` (8 tests).
- Workspace: 41 members. `sang` depends on `sang.core.input` and `sang.core.time`;
  viewer, examples/crowd, examples/minimal, examples/street and examples/water
  add `sang.core.time`; viewer adds `sang.core.input`.
- Docs updated: README, SKILL.md, ARCHITECTURE, PACKAGES, CHANGELOG, API pages,
  this handover. `scripts/verify` lints the four new packages.

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang.core.time`: 6/6.
- `./scripts/blood test --release sang.core.serialize`: 3/3.
- `./scripts/blood test --release sang.core.io`: 7/7.
- `./scripts/blood test --release sang.core.input`: 25/25.
- `./scripts/blood test --release sang`: 628/628 (total under `sang/` unchanged).
- `minimal`: 3/3; `street`: 8/8.
- `./scripts/check_docs`: ok (1418 public items documented).
- Render fingerprints: collision/input/time changes do not touch rendering; the
  19 baseline PNGs in `out/verify` stayed byte-identical after V1.1 and
  `hdr-all.png` / `r4b-pcf.png` match `scripts/reference-hashes`.
