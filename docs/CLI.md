# `sang` command reference

The visual editor is a separate program package `editor/` (binary
`out/sang-editor`, package `sang_editor`); it shares the same
`SceneOp`/`SceneHistory` operations and canonical writer with `sang scene
edit`, so a sequence of editor actions and the equivalent CLI operations
produce byte-identical scene files. See
[docs/api/editor.md](api/editor.md) and
[docs/api/editor-messages.md](api/editor-messages.md).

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
sang scene notes <scene> [--json]
sang scene note resolve|reopen|set <scene> <id> [--resolved true|false]
sang scene expand <scene> [--out <path>] [--dry-run]
sang scene export <scene> <out-dir> [--force]
sang scene render <scene> --out <png> [--camera <id>] [--width <px>] [--height <px>]
sang cine check <scene> [--json]
sang cine render <scene> --at <t> --out <png> [--width <px>] [--height <px>] [--vignettes] [--json]
sang cine record <scene> --out <dir> --duration <d> [--fps 60] [--start 0] [--width <px>] [--height <px>] [--json]
```

Every command accepts `--json`; `--help` / `-h` prints usage. `sang help
--json` lists commands, flags, JSON fields and exit codes. The CLI itself is
not an MCP server; the separate `sang_mcp` package provides that stdio
boundary (see `docs/api/mcp.md`).

### `sang assets`

Model directory manifest and incremental import cache (roadmap point 14).
`sang assets manifest [root] [--out <file>] [--check] [--json]` writes
`<root>/manifest.tsv` (default root `assets/models`): one deterministic row
per `.glb` — file, bytes, BLAKE3 content fingerprint, embedded textures
(`index:mime:byte_length` joined by `;`), source and SPDX license. No date
is ever read; rows are sorted by file name. Provenance is hand-maintained in
`<root>/sources.tsv` (`file<TAB>source<TAB>license`, `#` comments, empty
lines ignored). `--check` verifies instead of writing and signals `missing`,
`modified`, `unlisted`, `unlicensed`, `unsourced`, `unreadable` and `corrupt`
entries (exit 4). The directory scan itself signals `notfile` (a non-regular file with a .glb name in any letter case, such as a symbolic link: ignored, never followed) and `case` (a regular file whose extension is not lowercase .glb: ignored) instead of ignoring them silently. `sang assets import [root] [--cache <dir>] [--json]` parses
each model and caches the inspection under `<root>/cache` (default): the key
is the content fingerprint plus the importer settings version, never a date;
valid entries are skipped, corrupted entries (bad header, fingerprint
mismatch, truncated or garbled body) are detected and redone, and writes are
atomic (temporary file + rename). Exit codes: 0 ok, 1 io, 2 usage,
4 check failed.

### `sang new`

Creates a standalone workspace (auto-detecting SANG from the current
directory when run at the SANG root, or via `--sang-root`), a starter scene
(or a copy of an exported scene folder with `--scene`), `game/main.blood`
that loads and checks the scene, `game/game_tests.blood`, `README.md` and a
`scripts/blood` wrapper. Linked mode (JSON `engine`: `linked`) writes
relative member paths in `workspace.blood` pointing at the SANG checkout
(16 engine/vendor folders plus `game`; no symlink); vendored mode (JSON
`engine`: `vendored`) copies those 16 folders under `engine/` plus
`tools/wgpu-cc` so the project builds standalone. In both modes `scripts/blood`
exports `BLOOD_CC` to the matching `wgpu-cc` path before running Blood.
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
sang scene edit s.scene set-ambient exposure 1.8 -- set lamp_2 color "#ffaa33"
sang scene edit s.scene add note fix_lamp text="Warm the lamp" target=lamp_2 time=2.5
```

Operations: `add <kind> <id> [key=value ...]`, `remove <id>`, `move <id> dx
dy dz`, `move-to <id> x y z`, `rotate <id> delta_deg`, `scale <id> factor`,
`duplicate <id> new_id`, `set <id> <key> <value>`, `set-ambient <key>
<value>`, `set-world <key> <value>`, `unset <id> <key>`, `rename <old_id>
<new_id>` (rewrites every reference in one undoable step; row expanded ids
stay `<row>_<n>`). Keys accept `properties.<name>` for free game properties
and `overrides.<child>.<prop>` for named prefab overrides. Colors accept
linear tuples or sRGB `#rrggbb`; the file keeps the written form. The
`set-ambient` and `set-world` operations edit the unnamed singleton blocks
through `SceneOp.SetBlockProperty` (creating the block when absent); the
editor uses the same operation for its Ambient controls.

### `sang scene notes` and `sang scene note`

Persistent editor notes are ordinary format 1 `note <id> { text target
position time resolved }` blocks stored in the scene file. They are readable
and resolvable by agents without any configuration:

```sh
sang scene notes s.scene
sang scene notes s.scene --json
sang scene note resolve s.scene fix_lamp --json
sang scene note reopen s.scene fix_lamp
sang scene note set s.scene fix_lamp --resolved false
```

Human output prints one line per note with state, target, position, time and
text. JSON for `scene notes` contains `scene`, `count`, `open`,
`resolved` and `notes` (each with `id`, `text`, `target`, `position`,
`time`, `resolved` and `state`). Resolve/reopen write through
`SceneOp.SetProperty` and canonical `scene_save_file`, preserving comments;
their JSON fields are `scene`, `op`, `id`, `resolved`, `state`,
`changed` and `written`. Exit codes: 0 success, 2 usage, 3 scene not found,
4 invalid scene, 5 note not found or block is not a note.

### `sang scene expand`, `scene export`, `scene render`, `scene preview`

- `scene expand` materializes `row` rules into ordinary `instance` blocks
  with stable ids `<row>_1`, `<row>_2`, ... (`--out` writes another file).
- `scene export` creates a standalone folder: `scene.scene` (model paths
  rewritten to `models/<file>`), `models/` copied from the scene, and
  `licenses/` for license/readme files sitting next to those models. Refuses
  a non-empty target unless `--force`.
- `scene render` renders a scene headlessly to PNG through the public SANG
  GPU path (materials, ground and puddles, shapes, environment cards,
  camera, lights, halos, static instances), no window. It shares the single
  render path (`sang.scene.render.scene_render_*`) with `examples/street`. Default size
  1280x720; `--camera <id>` selects one when several exist. JSON reports
  `png`, `camera`, `projection`, `instances`, `lights`, `halos`, `shapes`,
  `draws`, `triangles`.
- `scene preview <scene> <ops...> [--camera <id>] [--width <px>] [--height <px>]
  [--out-dir <dir>] [--json]` applies edit operations in memory (same token
  syntax as `scene edit`, `--` separates operations), renders the base and an
  isolated candidate copy through each requested camera and compares them:
  before/after/diff PNGs, changed pixels, ratio and bounding box per camera,
  touched blocks, diagnostics delta and budgets. The scene file is never
  written. Default size 640x360, all cameras (ceiling 8); images go to a
  per-scene directory under the system temp dir unless `--out-dir` is given.
  Every component under the system temp dir is created and verified one by one
  (a symbolic link or an ordinary file at any component is refused, never
  followed); previews stay in the temp dir — delete the `sang-preview-*`
  directory there to clean them, nothing is deleted automatically.
  JSON reports a `preview` object with `status` (`ok`, `unavailable`
  without a usable GPU, `failed` with `reason`), `cameras`, `budgets`,
  `touched` and `diagnostics`. The exit code stays 0 when the preview is
  unavailable or failed: the report carries the reason.

### `sang cine check`

Validates a format 2 cinematic scene with the rules in
[docs/api/cinematics.md](api/cinematics.md): `cine_no_tracks`,
`cine_no_camera`, `cine_schema`, `cine_target_missing`, `cine_key_range`,
`cine_key_order`, `cine_camera_discontinuity`, `cine_clip_missing`,
`cine_track_conflict`, `cine_budget`, `cine_asset_missing`. Findings print
as `file:line:col: error [rule]: cause (fix: remedy)`. Exit 0 when clean, 3
when the scene is missing, 4 on parse errors or findings (errors and warnings
both fail). JSON fields: `scene`, `format`, `errors`, `warnings`, `tracks`,
`keys`, `duration`, `findings`.

```sh
sang cine check examples/street/cine.scene
sang cine check broken.scene --json
```

### `sang cine render`

Evaluates the cinematic at `--at <t>` (seconds, 0..duration; required unless
`--vignettes`) and renders one PNG through the shared SANG scene render path:
evaluated cinematic camera, faded lights, static decor, skinned actors with
clip/crossfade poses and halos, no window. `--vignettes` renders a reproducible
6-tile (3 columns x 2 rows) contact sheet at fixed fractions
`(k + 0.5) / 6` of the duration and ignores `--at`. Re-running the same
command produces the same file. Default size 1280x720, minimum 64x64.

```sh
sang cine render examples/street/cine.scene --at 3.0 --out out/cine-3.png --width 960 --height 540
sang cine render examples/street/cine.scene --vignettes --out out/cine-sheet.png --width 960 --height 540
```

Single-frame JSON fields: `scene`, `png`, `width`, `height`, `vignettes`
(false), `at`, `duration`, `camera` (shot id), `characters`, `lights`,
`sounds`, `music`, `subtitles`, `events`, `draws`, `triangles`. Sheet JSON
fields: `scene`, `png`, `width`, `height`, `vignettes` (true), `tile_width`,
`tile_height`, `tiles`, `columns`, `rows`, `times`, `duration`. Exit codes:
0 rendered, 2 bad flags or `--at` out of range, 3 scene not found, 4 invalid
scene or failed `cine check`, 1 GPU/PNG failure.

### `sang cine record`

Records a fixed-fps frame range of a format 2 cinematic scene through the
same headless render path as `sang cine render` (evaluated cinematic camera,
faded lights, static decor, skinned actors, no window). The flags
`--start <t>` (seconds, default 0) and `--duration <d>` (seconds, required)
select the range; `--fps <n>` (default 60) sets the fixed step and must
divide 48000. Each step writes one `f_XXXXX.png` (5-digit numbering starting
at `f_00000.png` for the first recorded frame), and the command finishes with `film.json`
(manifest, schema_version 1), a 48 kHz 16-bit stereo `audio.wav` (silent in
this lot: the CLI records no game audio yet) and, when the scene has event
or subtitle keys, `cues.json` and `subtitles.srt` (`subtitles.srt` is empty
when the scene has events but no subtitle keys). Default size 1280x720,
minimum 64x64; the range must fit the scene duration; at most 1000000
frames. Video encoding (ffmpeg) stays external.

```sh
sang cine record examples/street/cine.scene --out out/film --duration 4 --fps 60 --width 1280 --height 720 --json
sang cine record examples/street/cine.scene --out out/film --start 2 --duration 1.5 --fps 30
```

JSON fields: `scene`, `out_dir`, `width`, `height`, `fps`, `start`,
`duration`, `frames`, `images`, `first_frame`, `last_frame`, `audio`
(`sample_rate`, `channels`, `frames`, `file`), `manifest`, `cues`,
`subtitles` (empty strings when the scene has no event or subtitle track),
`draws`, `triangles`. Exit codes: 0 recorded, 2 bad flags or range outside
the scene duration, 3 scene not found, 4 invalid scene or failed
`cine check`, 1 GPU/PNG/IO failure.

## JSON envelope

Success: `{"schema_version": 1, "ok": true, "command": "...", "code": 0, ...}`.
Failure: `{"schema_version": 1, "ok": false, "command": "...", "code": N,
"error": {"kind", "at", "file", "line", "col", "message", "remedy"}}`.
Field order is deterministic; `help --json` is the complete manifest.