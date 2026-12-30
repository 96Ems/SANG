# SANG Package Map

SANG is a Blood workspace. Each package is a workspace member with its own
folder, `package.blood`, namespace, and sibling `*_tests.blood` files. This
page tracks the V1 package rework: packages leave the `sang` library one
family at a time, with no behavior change.

## Packages

| Package | Folder | Namespace | Layer | Dependencies | caps / FFI | State |
| --- | --- | --- | --- | --- | --- | --- |
| `sang` | `sang/` | `sang` | library (transitional monolith) | image, math, sang.assets.audio, sang.assets.gltf, sang.assets.textures, sang.collision, sang.core.input, sang.core.time, sang.platform.audio, ui | `.Fs`, `.Process`; FFI GPU/gamepad symbols (`gpu_rhi.c`, `gpu_window_*.c`, `gamepad_*.c`) | holds remaining modules and host adapters until V1.I (439 tests) |
| `sang.collision` | `sang/collision/` | `sang.collision` | collision primitive | math | `caps: []`; no FFI | extracted in V1.1 (45 tests) |
| `sang.assets.gltf` | `sang/assets/gltf/` | `sang.assets.gltf` | assets | math, sang.assets.textures | `caps: []`; no FFI | extracted in V1.3 (33 tests in package; GPU glb tests stay in sang) |
| `sang.assets.textures` | `sang/assets/textures/` | `sang.assets.textures` | assets | image, math | `caps: []`; no FFI | extracted in V1.3 (8 tangent tests in package; image/normal tests stay in sang for GpuHost) |
| `sang.assets.audio` | `sang/assets/audio/` | `sang.assets.audio` | assets | sang.core.platform_api | `caps: []`; no FFI | extracted in V1.3; Ogg FFI moved to `sang.platform.audio` in V1.4 (11 WAV tests in package) |
| `sang.core.platform_api` | `sang/core/platform_api/` | `sang.core.platform_api` | core contracts | none | `caps: []`; no FFI | extracted in V1.4 (AudioHost/OggHost contracts; 0 tests) |
| `sang.core.time` | `sang/core/time/` | `sang.core.time` | core | none | `caps: []`; no FFI | extracted in V1.2 (6 tests) |
| `sang.core.serialize` | `sang/core/serialize/` | `sang.core.serialize` | core | none | `caps: []`; no FFI | extracted in V1.2 (3 codec tests) |
| `sang.core.io` | `sang/core/io/` | `sang.core.io` | core I/O | sang.core.serialize | `caps: [.Fs]`; no FFI | extracted in V1.2 (7 file tests) |
| `sang.core.input` | `sang/core/input/` | `sang.core.input` | core | none (test dep math) | `caps: []`; no FFI | extracted in V1.2 (25 tests) |
| `sang.core.tasks` | `sang/core/tasks/` | `sang.core.tasks` | core | none | `caps: []`; no FFI | existing (3 tests) |
| `sang.audio.core` | `sang/audio/core/` | `sang.audio.core` | audio | sang.assets.audio, sang.core.platform_api | `caps: []`; no FFI | extracted in V1.4 (11 tests: 8 reverb + 3 real-time core) |
| `sang.audio.procedural` | `sang/audio/procedural/` | `sang.audio.procedural` | audio | sang.assets.audio, sang.audio.core | `caps: []`; no FFI | extracted in V1.4 (9 tests) |
| `sang.audio.spatial` | `sang/audio/spatial/` | `sang.audio.spatial` | audio | sang.audio.core, sang.collision (test deps sang.audio.procedural, sang.assets.audio) | `caps: []`; no FFI | extracted in V1.4 (10 tests) |
| `sang.platform.audio` | `sang/platform/audio/` | `sang.platform.audio` | platform | sang.core.platform_api, sang.audio.core (test dep sang.assets.audio) | `caps: []`; test_caps `.Fs`; FFI `sang_audio_*`/`sang_ogg_*` (`audio_host.c`, `audio_alsa.c`, `audio_device_wasapi.c`, `audio_device_none.c`, `audio_device.h`, `ogg_vorbis.c`, temporary `cpu_scope.c/.h`, vendored libogg/libvorbis) | extracted in V1.4 (7 tests: 4 host integration + 3 Ogg) |
| `sang.move.controller` | `sang/move/controller/` | `sang.r#move.controller` | movement primitive | math, sang.collision | `caps: []`; no FFI | existing (11 tests), depends on sang.collision |
| `sang.film` | `sang/film/` | `sang.film` | filming and capture | sang.assets.audio, sang.audio.procedural | `caps: [.Fs]`; no FFI | added in V1.5 (11 tests) |
| `sang_physics` | `sang_physics/` | `sang_physics` | physics primitive | math | `caps: []`; no FFI | preserved unchanged (includes grid_sort) |
| `sang_physics.queries` | `sang_physics/queries/` | `sang_physics.queries` | physics queries | math, sang_physics | `caps: []`; no FFI | preserved unchanged |
| `sang_cli` | `cli/` | `sang_cli` | tool (program) | sang, sang.film, math, ui, ui.tokens | `.Fs`, `.Process`, `.Stdio`, `.Clock`, `.Scheduler`, `.Env`; FFI via deps | existing |
| `sang_viewer` | `viewer/` | `sang_viewer` | tool (program) | sang, math, ui, ui.tokens | FFI via deps | existing |
| `sang_editor` | `editor/` | `sang_editor` | tool (program) | sang, math, ui, ui.tokens | `.Fs`, `.Process`, `.Stdio`, `.Clock`, `.Scheduler`, `.Env`; FFI via deps | existing |

Examples live under `examples/<name>/` as workspace members. Vendor
packages (`math`, `image`, `ui`, `ui.*`, `abi`, `verify`) stay under
`vendor/`.

## Layer rules

- Core packages depend on nothing except `std`, `math`, and other core
  packages (`sang.core.io` depends on `sang.core.serialize`); only
  `sang.core.io` declares the `.Fs` capability. `sang.core.platform_api`
  holds pure host contracts (`AudioHost`, `OggHost`). Host-event adapters,
  UI types, camera picking and FFI services stay in `sang` until later V1 lots.
- Audio packages (`sang.audio.core`, `sang.audio.procedural`,
  `sang.audio.spatial`) carry `caps: []` and no FFI; none depends on
  `sang.platform.audio`. The audio FFI block (device backends, Ogg decoder,
  ABI export wrappers and layers) lives in `sang.platform.audio`.
- Collision and movement primitives depend on `math` and lower primitives
  (`sang.collision`); they carry no FFI, UI, GPU, or platform dependency.
- Filming (`sang.film`) declares only the `.Fs` capability and depends on
  `sang.assets.audio` and `sang.audio.procedural`; it carries no FFI, GPU,
  audio device or game logic. A game or `sang_cli` drives the session with
  its own PNG bytes and offline audio blocks.
- Physics (`sang_physics`) depends on `math` only; its extensions and queries
  are separate packages.
- The target dependency matrix is the project roadmap; the current layers
  and layout are described in `docs/ARCHITECTURE.md`.
- During V1 the `sang` package still depends on extracted packages until
  V1.I removes the monolith.

## Tests

Run tests with `--release` and target a package. `blood test --release sang`
selects all 639 tests under `sang/` (including extracted packages inside it);
target one package directly with its name, for example
`blood test --release sang.collision` (45 tests),
`blood test --release sang.assets.gltf` (33 tests),
`blood test --release sang.assets.textures` (8 tests),
`blood test --release sang.assets.audio` (11 tests),
`blood test --release sang.audio.core` (11 tests),
`blood test --release sang.audio.procedural` (9 tests),
`blood test --release sang.audio.spatial` (10 tests),
`blood test --release sang.platform.audio` (7 tests),
`blood test --release sang.core.time` (6 tests),
`blood test --release sang.core.serialize` (3 tests),
`blood test --release sang.core.io` (7 tests),
`blood test --release sang.core.input` (25 tests),
`blood test --release sang.core.tasks` (3 tests), or
`blood test --release sang.move.controller` (11 tests), or
`blood test --release sang.film` (11 tests).
