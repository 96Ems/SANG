# SANG Package Map

SANG is a Blood workspace. Each package is a workspace member with its own
folder, `package.blood`, namespace, and sibling `*_tests.blood` files. This
page tracks the V1 package rework: packages leave the `sang` library one
family at a time, with no behavior change.

## Packages

| Package | Folder | Namespace | Layer | Dependencies | caps / FFI | State |
| --- | --- | --- | --- | --- | --- | --- |
| `sang` | `sang/` | `sang` | library (transitional monolith) | image, math, sang.assets.audio, sang.assets.gltf, sang.assets.textures, sang.collision, sang.core.input, sang.core.time, ui | `.Fs`, `.Process`; FFI GPU/audio/gamepad/cpu-scope | holds remaining modules and host adapters until V1.I |
| `sang.collision` | `sang/collision/` | `sang.collision` | collision primitive | math | `caps: []`; no FFI | extracted in V1.1 (45 tests) |
| `sang.assets.gltf` | `sang/assets/gltf/` | `sang.assets.gltf` | assets | math, sang.assets.textures | `caps: []`; no FFI | extracted in V1.3 (33 tests in package; GPU glb tests stay in sang) |
| `sang.assets.textures` | `sang/assets/textures/` | `sang.assets.textures` | assets | image, math | `caps: []`; no FFI | extracted in V1.3 (8 tangent tests in package; image/normal tests stay in sang for GpuHost) |
| `sang.assets.audio` | `sang/assets/audio/` | `sang.assets.audio` | assets | none | `caps: []`; Ogg FFI block (`sang_ogg_*`, `ogg_vorbis.c` + vendored libogg/libvorbis) | extracted in V1.3 (14 tests: 11 WAV + 3 Ogg) |
| `sang.core.time` | `sang/core/time/` | `sang.assets.gltf` | `sang/assets/gltf/` | `sang.assets.gltf` | assets | math, sang.assets.textures | `caps: []`; no FFI | extracted in V1.3 (33 tests in package; GPU glb tests stay in sang) |
| `sang.assets.textures` | `sang/assets/textures/` | `sang.assets.textures` | assets | image, math | `caps: []`; no FFI | extracted in V1.3 (8 tangent tests in package; image/normal tests stay in sang for GpuHost) |
| `sang.assets.audio` | `sang/assets/audio/` | `sang.assets.audio` | assets | none | `caps: []`; Ogg FFI block (`sang_ogg_*`, `ogg_vorbis.c` + vendored libogg/libvorbis) | extracted in V1.3 (14 tests: 11 WAV + 3 Ogg) |
| `sang.core.time` | core | none | `caps: []`; no FFI | extracted in V1.2 (6 tests) |
| `sang.core.serialize` | `sang/core/serialize/` | `sang.core.serialize` | core | none | `caps: []`; no FFI | extracted in V1.2 (3 codec tests) |
| `sang.core.io` | `sang/core/io/` | `sang.core.io` | core I/O | sang.core.serialize | `caps: [.Fs]`; no FFI | extracted in V1.2 (7 file tests) |
| `sang.core.input` | `sang/core/input/` | `sang.core.input` | core | none (test dep math) | `caps: []`; no FFI | extracted in V1.2 (25 tests) |
| `sang.core.tasks` | `sang/core/tasks/` | `sang.assets.gltf` | `sang/assets/gltf/` | `sang.assets.gltf` | assets | math, sang.assets.textures | `caps: []`; no FFI | extracted in V1.3 (33 tests in package; GPU glb tests stay in sang) |
| `sang.assets.textures` | `sang/assets/textures/` | `sang.assets.textures` | assets | image, math | `caps: []`; no FFI | extracted in V1.3 (8 tangent tests in package; image/normal tests stay in sang for GpuHost) |
| `sang.assets.audio` | `sang/assets/audio/` | `sang.assets.audio` | assets | none | `caps: []`; Ogg FFI block (`sang_ogg_*`, `ogg_vorbis.c` + vendored libogg/libvorbis) | extracted in V1.3 (14 tests: 11 WAV + 3 Ogg) |
| `sang.core.time` | `sang/core/time/` | `sang.assets.gltf` | `sang/assets/gltf/` | `sang.assets.gltf` | assets | math, sang.assets.textures | `caps: []`; no FFI | extracted in V1.3 (33 tests in package; GPU glb tests stay in sang) |
| `sang.assets.textures` | `sang/assets/textures/` | `sang.assets.textures` | assets | image, math | `caps: []`; no FFI | extracted in V1.3 (8 tangent tests in package; image/normal tests stay in sang for GpuHost) |
| `sang.assets.audio` | `sang/assets/audio/` | `sang.assets.audio` | assets | none | `caps: []`; Ogg FFI block (`sang_ogg_*`, `ogg_vorbis.c` + vendored libogg/libvorbis) | extracted in V1.3 (14 tests: 11 WAV + 3 Ogg) |
| `sang.core.time` | core | none | `caps: []`; no FFI | extracted in V1.2 (6 tests) |
| `sang.core.serialize` | `sang/core/serialize/` | `sang.core.serialize` | core | none | `caps: []`; no FFI | extracted in V1.2 (3 codec tests) |
| `sang.core.io` | `sang/core/io/` | `sang.core.io` | core I/O | sang.core.serialize | `caps: [.Fs]`; no FFI | extracted in V1.2 (7 file tests) |
| `sang.core.input` | `sang/core/input/` | `sang.core.input` | core | none (test dep math) | `caps: []`; no FFI | extracted in V1.2 (25 tests) |
| `sang.core.tasks` | core | none | `caps: []`; no FFI | existing (3 tests) |
| `sang.move.controller` | `sang/move/controller/` | `sang.r#move.controller` | movement primitive | math, sang.collision | `caps: []`; no FFI | existing (11 tests), now depends on sang.collision |
| `sang_physics` | `sang_physics/` | `sang_physics` | physics primitive | math | `caps: []`; no FFI | preserved unchanged (includes grid_sort) |
| `sang_physics.queries` | `sang_physics/queries/` | `sang_physics.queries` | physics queries | math, sang_physics | `caps: []`; no FFI | preserved unchanged |
| `sang_cli` | `cli/` | `sang_cli` | tool (program) | sang, math, ui, ui.tokens | `.Fs`, `.Process`, `.Stdio`, `.Clock`, `.Scheduler`, `.Env`; FFI via deps | existing |
| `sang_viewer` | `viewer/` | `sang_viewer` | tool (program) | sang, math, ui, ui.tokens | FFI via deps | existing |
| `sang_editor` | `editor/` | `sang_editor` | tool (program) | sang, math, ui, ui.tokens | `.Fs`, `.Process`, `.Stdio`, `.Clock`, `.Scheduler`, `.Env`; FFI via deps | existing |

Examples live under `examples/<name>/` as workspace members. Vendor
packages (`math`, `image`, `ui`, `ui.*`, `abi`, `verify`) stay under
`vendor/`.

## Layer rules

- Core packages depend on nothing except `std`, `math`, and other core
  packages (`sang.core.io` depends on `sang.core.serialize`); only
  `sang.core.io` declares the `.Fs` capability. Host-event adapters, UI types,
  camera picking and FFI services stay in `sang` until later V1 lots.
- Collision and movement primitives depend on `math` and lower primitives
  (`sang.collision`); they carry no FFI, UI, GPU, or platform dependency.
- Physics (`sang_physics`) depends on `math` only; its extensions and queries
  are separate packages.
- The target dependency matrix is the project roadmap; the current layers
  and layout are described in `docs/ARCHITECTURE.md`.
- During V1 the `sang` package still depends on extracted packages until
  V1.I removes the monolith.

## Tests

Run tests with `--release` and target a package. `blood test --release sang`
selects all 628 tests under `sang/` (including extracted packages inside it);
target one package directly with its name, for example
`blood test --release sang.collision` (45 tests),
`blood test --release sang.assets.gltf` (33 tests),
`blood test --release sang.assets.textures` (8 tests),
`blood test --release sang.assets.audio` (14 tests),
`blood test --release sang.core.time` (6 tests),
`blood test --release sang.core.serialize` (3 tests),
`blood test --release sang.core.io` (7 tests),
`blood test --release sang.core.input` (25 tests),
`blood test --release sang.core.tasks` (3 tests), or
`blood test --release sang.move.controller` (11 tests).
