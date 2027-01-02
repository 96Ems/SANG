# SANG scene format (versions 1 and 2)

Status: steps 1-3 (scene file, `sang` CLI, scene check and reversible repairs,
format 2 cinematic tracks with deterministic evaluation and `sang cine`).
One plain-text data file (`*.scene`), UTF-8, one entity per block, one value
per line. Blood code stays game logic; it loads the scene and finds objects by
stable ids. Humans, agents and the future editor write the same text.

Format 1 is the static scene; format 2 adds dated cinematic `track`/`key`
blocks without changing format 1 meaning. Format 1 also accepts additive
`note` blocks (editor comments bound to an object, a position and/or a
cinematic instant); scenes without notes stay identical byte for byte.
`track` blocks require format 2.

## Why this grammar

Blood has `std.json` (no comments, noisy diffs), a `toml` package (external
dependency, awkward ordered entity lists) and early `yaml`; none keeps
comments through edits while staying trivial line by line. A small line
grammar preserves comments, gives one block per entity for short Git diffs,
merges and diagnostics, and needs no dependency. Model paths are **relative
to the scene file** with forward slashes (`../../assets/models/x.glb`), so
exported folders move anywhere.

## Grammar (canonical form)

```
file      := comment* "format" 1 (blank* block)* blank*
block     := comment* kind [id] "{" line* "}" [trailing-comment]
line      := blank | comment | property | block
property  := key "=" value [trailing-comment]
value     := number | "true" | "false" | ident | "..." | "(" v ("," v)* ")" | "[" v ("," v)* "]"
```

- **Identifiers** `[A-Za-z_][A-Za-z0-9_-]*` are author-chosen and never
  regenerated; named top-level blocks share one namespace. Dotted keys
  (`child.property`) exist only in `overrides`.
- **Units** meters, degrees around +Y (`yaw`), seconds; colors accept either a
  linear `(r, g, b)` triple or a readable sRGB `#rrggbb` (the writer keeps the
  written form, tuples stay valid); positions/directions are tuples; numbers
  are f32 shortest round-trip decimals; strings use `\n \t \r \" \\`.
- **Comments** attach to the next block/property (or trail a line) and keep
  their place. `scene_write(scene_parse(text))` is byte-identical on every
  canonical file, comments included. CRLF and a UTF-8 BOM are accepted; the
  writer emits LF, two-space indent, one blank line between top-level blocks,
  one final newline. Declared block order is kept; an edit touches one block.

## Block kinds

| Kind | Id | Keys |
|---|---|---|
| `ambient` / `world` (1 each) | none | ambient colors/floats/bools (`sky_color horizon_color ground_color env_intensity clear_color ambient_color ambient_intensity exposure wetness reflection_height reflections fog fog_color fog_density fog_near fog_far fog_height_base fog_height_scale shadows shadow_size shadow_target shadow_distance shadow_half_extents shadow_near shadow_far shadow_bias shadow_normal_offset bloom bloom_threshold bloom_knee bloom_intensity`), nested `env_card <id> { direction half_size color }`; `ground bounds_min bounds_max max_triangles max_lights` |
| `model` | yes | `path` (relative, forward slashes); optional `lod` screen-size LOD levels (see below) |
| `prefab` | yes | child entities (`instance light halo marker collider`), **two levels max** |
| `instance` | yes | `model` or `prefab`; `position yaw scale clip tint`; optional `properties`, prefab-only `overrides` |
| `group` | yes | `position yaw members = [ids]` (composes under members) |
| `light` | yes | `type = directional\\|point\\|spot direction position color intensity range inner_angle outer_angle shadow` |
| `camera` | yes | `projection = ortho\\|perspective eye target up half_height fov near far` |
| `collider` | yes | `shape = box\\|sphere\\|capsule position size radius height yaw solid` |
| `marker` | yes | `position yaw` |
| `material` | yes | `albedo` (color), `emissive` (color), `metallic`, `roughness` |
| `ground` (1) | yes | `material min size level wetness reflections reflection_height seed map_resolution lane_center lane_width`, nested `puddle <id> { center radius falloff strength }` |
| `shape` | yes | `type = box\|cylinder\|beam\|surface\|dashes`, `material`, then per type: box `position size yaw`; cylinder `position radius height segments`; beam `from to width`; surface `position size yaw`; dashes `from to width dash gap wear seed` |
| `row` | yes | `model` or `prefab`; `from to spacing yaw` (ids freeze as `<row>_<n>`, n from 1) |
| `water` | yes | `level basin = id` (level in a terrain basin, never a plate/dam) |
| `basin` | yes | `min size rim floor terrain` (depression placeholder until relief) |
| `terrain` | yes | reserved for the relief workstream; free properties kept |
| `halo` | yes | `position size = (half_w, half_h) color alpha seed` |
| `exception` | yes | `rule target reason` (non-empty reason required) |
| `properties` | none | free game properties nested in an entity |
| `track` | yes | format 2 only: `kind = camera\|character\|light\|sound\|music\|subtitle\|event`, `target`, `file`, `loop`, `end`, nested `key` blocks |
| `key` | yes | nested in `track` only: `time` required, then per-kind fields (see below) |
| `note` | yes | persistent editor note in format 1 (additive): `text` (required, non-empty), optional `target` (id), `position` (x, y, z), `time` (seconds, cinematic instant), `resolved` (bool, default false) |

## Prefabs, overrides, rows, water

Resolution is instance > prefab base (no USD inheritance or variants). An
override names a child id and a property valid for it; missing child/property
or wrong type is `prefab_override_orphan` / `invalid_property`, with a
one-line unset repair. `row` repeats a model or prefab along `from`..`to` every
`spacing` meters (`yaw`); expanded ids are frozen **`<row>_<n>`** (`n` starts
at 1, no padding); `scene_expand_rows` and `sang scene expand` replace the
row with ordinary `instance` blocks using those ids and generate the same
plan. `sang scene edit ... rename <old> <new>` rewrites every structural
reference (model/prefab links, group members, basin/terrain, overrides,
exception targets) in one undoable operation, so renaming a row also renames
its generated family. Fixed decor lives in the file: `material` blocks,
`ground` with material/size/wetness/puddles, and `shape` primitives
(box/cylinder/beam/flat surface/dashes); `env_card` blocks inside `ambient`
describe reflection cards; only moving/playing things stay in Blood. `#rrggbb`
colours are sRGB and converted to linear RGB when loaded; tuples stay linear. Water
carries no footprint: `water flood { level = -0.4; basin = street_bed }` sits
in `basin street_bed { min size rim floor }`; only the level below the rim is
checked (`water_unretained` when `level >= rim`). Terrain heights arrive
later: `terrain` and `basin.terrain` are reserved.

## Street example (extract; full file `examples/street/street.scene`)

```
format 1

ambient {
  clear_color = (0.016, 0.02, 0.034)
  ambient_color = (0.26, 0.31, 0.42)
  ambient_intensity = 0.46
  exposure = 1.65
  fog = true
  shadows = true
  shadow_size = 2048.0
  shadow_target = (-1.0, 0.5, -3.0)
  shadow_distance = 22.0
  bloom = true
  bloom_threshold = 1.12
  bloom_knee = 0.4
  bloom_intensity = 0.44
  env_card sky_cyan {
    direction = (0.85, 0.42, -0.3)
    half_size = (0.24, 0.18)
    color = (0.3, 1.3, 1.75)
  }
}
material wet_ground {
  albedo = (0.05, 0.054, 0.064)
  roughness = 0.45
}
ground street {
  material = wet_ground
  min = (-24.0, -16.0)
  size = (42.0, 30.0)
  wetness = 0.6
  reflections = 0.85
  reflection_height = 12.0
  seed = 5706727.0
  map_resolution = (252.0, 180.0)
  lane_center = -1.6
  lane_width = 3.2
  puddle pool_shop {
    center = (2.6, -3.75)
    radius = (2.6, 2.6)
    falloff = 0.7692308
    strength = 0.68
  }
}
shape road_dashes {
  type = dashes
  material = road_paint
  from = (-13.0, 0.015, -1.9)
  to = (12.5, 0.015, -1.9)
  width = 0.17
  dash = 1.35
  gap = 1.15
  wear = 0.55
  seed = 5.0
}
model tower {
  path = "../../assets/models/bld_tower.glb"
}
prefab debris_can {
  instance body {
    model = can
  }
}
instance tower_main {
  model = tower
  position = (-7.7, 0.0, -10.7)
}
instance can_a {
  prefab = debris_can
  position = (1.2, 0.0, -2.0)
  yaw = 22.918312
}
group buildings {
  members = [tower_main, shop_main, block_main, wall_main]
}
light moon {
  type = directional
  direction = (-0.55, 0.78, 0.3)
  color = (0.68, 0.78, 0.98)
  intensity = 2.15
  shadow = true
}
halo lamp_halo {
  position = (-4.75, 4.84, 1.6)
  size = (0.78, 0.78)
  color = (2.0, 1.3, 0.62)
  alpha = 0.19
  seed = 1.0
}
camera main {
  projection = ortho
  eye = (23.04871, 26.89871, 19.448711)
  target = (-1.2, 2.65, -4.8)
  half_height = 7.05
}
marker player_spawn {
  position = (0.0, 0.0, -3.0)
  properties {
    team = "players"
  }
}
exception ac_wall_mount {
  rule = overlap
  target = ac_main
  reason = "AC units are mounted against the block facade"
}
```

(The full file also has the other materials, shapes, reflection cards, models,
instances, lights, halos, a collider, world limits and exceptions for two far
culling probes.) The street example loads this file for fixed decor, models,
instances, lights, camera and halos; only moving/playing things (actors,
flicker, rain, flames, impacts) stay animated in Blood.

## Notes in the scene file (format 1, additive)

The visual editor's **Notes** panel writes regular top-level `note <id>`
blocks into the scene file; no configuration is needed and agents can read or
resolve them from the command line:

```sh
sang scene notes examples/street/street.scene
sang scene note resolve examples/street/street.scene fix_lamp
sang scene note reopen examples/street/street.scene fix_lamp
```

```
note fix_lamp {
  text = "Add a warm light near the shop door"
  target = shop_sign
  position = (-0.4, 3.0, -6.05)
  time = 2.5
  resolved = false
}
```

`text` is required and must be non-empty; `target` names any existing
entity (a missing target is the soft warning `note_target_missing` with a
remedy, suppressible by a motivated `exception`), `position` records where
the note was taken, `time` records an optional cinematic instant in seconds,
and `resolved` defaults to false. Parsing, editing and writing preserve
comments and canonical bytes; renaming an entity also retargets notes that
point to it. The runtime plan and renderer ignore `note` blocks, so rendering
is unchanged. Notes are read/written through the same `SceneOp` operations as
every other edit (add, set, remove, rename, undoable history).

## Format 2: cinematic tracks and keys

A format 2 file adds top-level `track <id> { ... }` blocks with nested
`key <id> { ... }` blocks. Keys are dated in seconds, strictly increasing
inside a track (event keys may share a time). The cinematic duration is the
maximum key end (`time` and optional positive `duration`) or track `end`.

```
format 2

camera main {
  projection = perspective
  eye = (10.0, 6.0, 14.0)
  target = (0.0, 2.0, 0.0)
  fov = 50.0
}

track camera_main {
  kind = camera
  target = main
  end = 24.0
  key k0 {
    time = 0.0
    shot = wide
    eye = (10.0, 6.0, 14.0)
    target = (0.0, 2.0, 0.0)
    fov = 50.0
    fade = 1.0
  }
  key k1 {
    time = 6.0
    shot = follow
    eye = (3.0, 2.5, 5.0)
    look_at = actor_a
    look_offset = (0.0, 0.9, 0.0)
    fov = 42.0
    fade = 0.0
  }
}

track actor_performance {
  kind = character
  target = actor_a
  key a0 {
    time = 0.0
    position = (0.0, 0.0, 0.0)
    clip = "walk"
    stride = 1.2
  }
  key a1 {
    time = 4.0
    position = (3.0, 0.0, 0.0)
    yaw = 90.0
    clip = "attack"
    blend = 0.25
  }
}
```

Track kinds and key fields:

- **camera** (target = camera id): `eye`, `target` or `look_at` (+
  `look_offset`), `projection`, `fov`, `half_height`, `near`, `far`,
  `up`, `shot`, `cut`, `ease` (see below), `shake`, `shake_rate`,
  `fade`. A changed `shot` or `cut = true` is an instant cut; inside a shot
  the eye follows a smooth Catmull-Rom curve (linear with `ease = linear`).
  `look_at` aims at a character, light, instance or marker at time `t`.

  `ease` accepts: `linear` (lerp spatial; time is smoothed by smoothstep,
  historical), `smooth` (Catmull-Rom spatial + smoothstep time, historical
  default), `quad_in/out/inout`,
  `cubic_in/out/inout`, `quart_in/out/inout`, `quint_in/out/inout`,
  `expo_in/out/inout`, `circ_in/out/inout`, `back_out`, and the cubic-bezier
  presets `snap` (0.16,1,0.3,1), `whip` (0.83,0,0.17,1), `exit` (0.7,0,0.84,0).
  Named curves replace the smoothstep timing and use lerp spatial interpolation.
- **character** (target = instance id): `position`, `yaw`, `scale`, `clip`
  (quoted GLB clip name), `clip_time`, `stride`, `blend`, `look_at`,
  `look_yaw`. `stride` advances the clip with travelled distance (no foot
  sliding); `blend` crossfades from the previous key's clip.
- **light** (target = light id): `intensity`, `color`, `position`, `range`,
  `enabled`.
- **sound** (track or key `file`): `cue`, `file`, `volume`, `loop`,
  `duration`; cues fire at key time and report whether they are active.
- **music** (track `file`): keys carry `time` and `volume`.
- **subtitle**: `text` and `duration`; active during its window.
- **event**: `name` and optional `value`; fired events are returned in
  chronological order.

The parser and writer are lossless and keep comments. `sang scene check`
accepts the structural track/key shape; `sang cine check` runs the cinematic
controls: `cine_no_tracks`, `cine_no_camera`, `cine_schema`,
`cine_target_missing`, `cine_key_range`, `cine_key_order`,
`cine_camera_discontinuity`, `cine_clip_missing`, `cine_track_conflict`,
`cine_budget` and `cine_asset_missing`, each with file:line:col, cause and
remedy. Budgets: 600 s, 512 keys total, 256 per track, 64 tracks. Full API and
limits: [docs/api/cinematics.md](api/cinematics.md).

## Screen-size LOD levels (model lod property)

A model block may declare coarser levels with lod = [[below_px, path], ...]:
one pair per coarser level, in declaration order, thresholds strictly
decreasing. An instance draws level 0 (its path) while its projected height
stays above the first threshold, then the level whose band contains the
projected height; an empty path declares a draw-nothing level. Choose each
threshold where the visual difference between the two levels stays under a few
pixels: crossing a threshold replaces one model with another, and very different
models change many pixels at once.
sang.scene.check validates the lod property shape (lod_schema), the threshold order
(lod_thresholds), the level files (lod_missing, lod_invalid) and the skeleton
compatibility with the base model (lod_skeleton), and warns (lod_bounds_differ)
when a level static-scene box differs from the base model box by more than 10 % on
any axis (files that do not load as a static scene, such as rigged models, are
skipped). The load path refuses the same
invalid declarations with a typed error (scene_model_lod_levels, scene_models_files,
scene_plan, scene_load_models_sync), so a game never runs with silently skipped
levels. The per-instance choice,
the caller-owned hysteresis state (SceneLodState, reset when the instance list changes) and the draw-nothing skip rule (no shadow
cast, no emissive material, no attached light, else the coarsest drawn level
is kept) live in sang.scene.render (scene_submit_static_lod); an instance whose
projected size cannot be computed (empty or invalid model bounds) keeps its
most detailed level and is never removed; the option is off unless the caller
uses the lod submission path, which stays byte-identical when no level
triggers. See docs/api/render.md.

## Rules, levels and reversible repairs

`error`: `syntax`, `format_version`, `duplicate_id`, `unknown_reference`,
`model_missing`, `model_invalid`, `lod_schema`, `lod_thresholds`, `lod_missing`, `lod_invalid`, `lod_skeleton`, `clip_missing`, `invalid_property`,
`invalid_exception`, `prefab_override_orphan`, `water_unretained`,
`halo_without_light`, `halo_without_source` (a light with a halo needs a
model or an emissive-material surface within 2 m).
`warning`: `floating_object`, `sunk_object`, `overlap`,
`light_without_fixture`, `suspicious_scale`, `outside_world`,
`triangle_budget`, `light_budget`, `note_target_missing` (a note names an id
that does not exist), `lod_bounds_differ` (a LOD level box differs from the base
model box by more than 10 % on an axis).

Each finding has rule, severity, `file:line:col`, target id, cause, remedy.
`exception <id> { rule target reason }` suppresses one finding for an id (or
`scene`); a missing reason, unknown rule or target is `invalid_exception`.
Safe repairs are reversible `SceneOp` batches shared with `scene edit`:
floating/sunk -> move to ground, overlap -> shortest X/Z separation, missing
clip -> unset clip, orphan halo -> remove, light without fixture -> add halo,
water over rim -> lower level, suspect scale -> 1.0, outside world -> clamp,
orphan override -> unset. `sang scene check --fix --dry-run` shows them;
`--fix` applies one `SceneHistory` batch whose undo restores the original
canonical file byte for byte. Missing models, budgets and structural errors
have no automatic repair. `examples/scenes/broken/` holds 21 small broken
scenes (all detected); `examples/street/street.scene` has zero findings.

## One render path

`examples/street` and `sang scene render` both call the same SANG scene render
functions (`sang/scene/render/scene_render.blood`): environment, shadow map, occlusion,
grading, reflections, wet ground map, lights, fixed decor and halo sprites are
prepared once from the `.scene` file. The CLI renders the static scene; the
example adds only actors, flicker, rain, flames and impacts on top.

Proof: `examples/street --frozen` submits the same static frame without the
animated extras, at the same camera and size as `sang scene render`:

```sh
./out/street --headless out/street-frozen.png --frozen --sync --width 640 --height 360
./out/sang scene render examples/street/street.scene --out out/scene-street.png --width 640 --height 360
```

The two PNGs are byte-identical: 0/230400 differing pixels, max channel delta
0, same SHA-256. `scripts/verify-scenes` runs this check automatically. With
the animated extras enabled, the only differences against the CLI image are
the two actors, rain/impact/flame sprites and the flicker-modulated light
intensities, all driven by Blood.

## Editor (step 4)

The visual editor lives in the `editor/` program package (binary
`out/sang-editor`, package `sang_editor`). Every edit is a `SceneOp` on
`SceneHistory` (same operations as `sang scene edit`): select in the object
list or the viewport, click-drag to move on XZ, wheel to rotate (+ Shift for
height, Ctrl/Primary for scale), rotate/scale/duplicate/delete, add instances
from the thumbnail palette or add a point light, edit light colour, intensity,
range and shadow, and ambient exposure, colour and clear colour in the
inspector with immediate viewport updates, undo/redo, snap toggle, preview,
save, reload on external changes with conflict detection, standalone export,
clickable `scene_check` findings, and a persistent **Notes** panel stored in
the scene file (linked to a selection, a position and an optional cinematic
instant, resolvable from `sang scene note`). Its message box runs a
user-configured local command on a candidate copy and shows a before/after
diff with explicit Send, Accept and Cancel; direct ACP dialogue is not
implemented. The separate `sang_mcp` server provides MCP outside the editor.
Details: `docs/api/editor.md`, `docs/api/editor-messages.md` and
`docs/api/mcp.md`.

## Still not implemented

- **No MCP transport in the CLI or editor**: `sang help --json` is the CLI
  machine manifest and `--json` prints one stable object on stdout (see
  `docs/CLI.md`). The separate `sang_mcp` server exists, but nested track/key
  editing, asset import, rendering and interactive editor control remain
  unimplemented (see `docs/api/mcp.md`).