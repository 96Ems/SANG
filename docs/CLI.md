# `sang` command reference

`sang` is the command-line toolchain for SANG scenes (package `sang_cli`,
built with `./scripts/blood build sang_cli.main --release -o out/sang`).
Human output is the default; `--json` prints **one JSON object on stdout**
with `"schema_version": 1`, `"ok"`, `"command"` and `"code"`. Human errors go
to stderr; JSON errors go to stdout in the same envelope (see `sang help
--json` for the full machine manifest).

## Exit codes

| Code | Meaning |
|---|---|
| 0 | success |
| 1 | I/O or runtime failure (render, write, copy) |
| 2 | usage error (bad flag, missing argument) |
| 3 | scene file or named thing not found |
| 4 | scene check failed (error or warning finding) or invalid scene |
| 5 | conflict (non-empty export directory, refused edit) |

## Commands

```sh
sang help [command] [--json]
sang new <dir> [--sang-root <path>] [--scene <export-dir|scene-file>]
sang scene list <scene> [--kind <kind>]
sang scene check <scene> [--fix] [--dry-run]
sang scene edit <scene> [--dry-run] <operations...>
sang scene expand <scene> [--out <path>] [--dry-run]
sang scene export <scene> <out-dir> [--force]
sang scene render <scene> --out <png> [--camera <id>] [--width <px>] [--height <px>]
```

Every command accepts `--json`; `--help` / `-h` prints usage. `sang help
--json` lists commands, flags, JSON fields and exit codes (there is no MCP
server).

### `sang new`

Creates a standalone workspace (auto-detecting SANG from the current
directory when run at the SANG root, or via `--sang-root`), a starter scene
(or a copy of an exported scene folder with `--scene`), `game/main.blood`
that loads and checks the scene, `game/game_tests.blood`, `README.md` and a
`scripts/blood` wrapper. Inside the SANG checkout the workspace links to it;
outside, the required engine packages are copied under `engine/` so the
project builds standalone. JSON reports `engine`: `linked` or `vendored`.
Build and run from the new directory:

```sh
sh scripts/blood build game.main --release -o out/game
env -u LD_LIBRARY_PATH ./out/game
sh scripts/blood test --release game
```

### `sang scene check`

Runs schema validation, model/clip checks, placement rules and budgets.
Findings print as `file:line:col: level [rule]: message (fix: remedy)` and
exit 4 whenever any finding remains (errors and warnings both fail; exit 0
means a clean scene). Findings that know a safe repair carry a list of
reversible `SceneOp`s:

```sh
sang scene check examples/street/street.scene
sang scene check broken.scene --fix --dry-run --json   # preview operations
sang scene check broken.scene --fix                    # apply one history step
```

`--fix` applies all repair operations as one `SceneHistory` batch and writes
the canonical file; the library undo (`scene_undo`) restores the original
canonical file byte for byte. `--dry-run` prints/show the operations without
writing. JSON fields: `scene`, `format`, `errors`, `warnings`,
`exceptions_used`, `triangles`, `lights`, `fixable`, `findings` (each with
`at`, `line`, `col`, `rule`, `level`, `target`, `message`, `remedy`, `fix`)
and `fix` (`applied`, `dry_run`, `changed`, `ops`).

### `sang scene edit`

Applies operations in order, writes atomically in canonical form, preserves
comments, and accepts `--dry-run`. Separate operations with `--`:

```sh
sang scene edit s.scene add instance lamp_2 model=lamp "position=(4.0, 0.0, 2.0)" yaw=90
sang scene edit s.scene move lamp_2 0 0 1 -- rotate lamp_2 15
sang scene edit s.scene set lamp_2 intensity 12.0 -- unset lamp_2 clip
sang scene edit s.scene duplicate lamp_2 lamp_3 -- remove lamp_3
sang scene edit s.scene rename lamp_2 lamp_main
```

Operations: `add <kind> <id> [key=value ...]`, `remove <id>`, `move <id> dx
dy dz`, `move-to <id> x y z`, `rotate <id> delta_deg`, `scale <id> factor`,
`duplicate <id> new_id`, `set <id> <key> <value>`, `unset <id> <key>`,
`rename <old_id> <new_id>` (rewrites every reference in one undoable step;
row expanded ids stay `<row>_<n>`). Keys accept `properties.<name>` for free
game properties and `overrides.<child>.<prop>` for named prefab overrides.
Colors accept linear tuples or sRGB `#rrggbb`; the file keeps the written
form.

### `sang scene expand`, `scene export`, `scene render`

- `scene expand` materializes `row` rules into ordinary `instance` blocks
  with stable ids `<row>_1`, `<row>_2`, ... (`--out` writes another file).
- `scene export` creates a standalone folder: `scene.scene` (model paths
  rewritten to `models/<file>`), `models/` copied from the scene, and
  `licenses/` for license/readme files sitting next to those models. Refuses
  a non-empty target unless `--force`.
- `scene render` renders a scene headlessly to PNG through the public SANG
  GPU path (materials, ground and puddles, shapes, environment cards,
  camera, lights, halos, static instances), no window. It shares the single
  render path (`sang.scene_render_*`) with `examples/street`. Default size
  1280x720; `--camera <id>` selects one when several exist. JSON reports
  `png`, `camera`, `projection`, `instances`, `lights`, `halos`, `shapes`,
  `draws`, `triangles`.

## JSON envelope

Success: `{"schema_version": 1, "ok": true, "command": "...", "code": 0, ...}`.
Failure: `{"schema_version": 1, "ok": false, "command": "...", "code": N,
"error": {"kind", "at", "file", "line", "col", "message", "remedy"}}`.
Field order is deterministic; `help --json` is the complete manifest.