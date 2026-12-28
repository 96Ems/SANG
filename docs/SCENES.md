# SANG scene format (version 1)

Status: steps 1-2 of the plan (scene file, `sang` CLI, scene check with
reversible repairs). One plain-text data file (`*.scene`), UTF-8, one entity
per block, one value per line. Blood code stays the game logic; it loads the
scene and finds objects by stable ids.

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
comment   := "#" text to end of line
```

- **Identifiers** are `[A-Za-z_][A-Za-z0-9_-]*`, chosen by the author and
  never regenerated. Named top-level blocks share one namespace. Dotted keys
  (`child.property`) exist only in `overrides`.
- **Units**: meters, degrees around +Y (`yaw`), seconds. Colors/directions are
  linear RGB triples so engine values round-trip bit for bit.
- **Numbers** are f32 shortest round-trip decimals (`0.0`, `1.65`, `-0.55`);
  strings use `\n \t \r \" \\`.
- **Comments** attach to the next block/property (or trail a line) and keep
  their place. `scene_write(scene_parse(text))` is byte-identical for every
  canonical file, comments included. CRLF and a UTF-8 BOM are accepted; the
  writer emits LF, two-space indent, one blank line between top-level blocks,
  one final newline. Blocks keep declared order; an edit touches only its
  block or line.

## Block kinds

| Kind | Id | Keys |
|---|---|---|
| `ambient`, `world` (at most 1 each) | none | `sky_color horizon_color ground_color env_intensity clear_color ambient_color ambient_intensity exposure wetness reflection_height reflections fog fog_color fog_density fog_near fog_far fog_height_base fog_height_scale shadows shadow_size bloom bloom_threshold bloom_knee bloom_intensity` (color/float/bool); `ground bounds_min bounds_max max_triangles max_lights` |
| `model` | yes | `path` (relative, forward slashes) |
| `prefab` | yes | child entities (`instance light halo marker collider`), **two levels max** |
| `instance` | yes | `model = id` or `prefab = id`; `position yaw scale clip tint`; optional `properties`, prefab-only `overrides` |
| `group` | yes | `position yaw members = [ids]` (composes under members) |
| `light` | yes | `type = directional\\|point\\|spot direction position color intensity range inner_angle outer_angle shadow` |
| `camera` | yes | `projection = ortho\\|perspective eye target up half_height fov near far` |
| `collider` | yes | `shape = box\\|sphere\\|capsule position size radius height yaw solid` |
| `marker` | yes | `position yaw` |
| `row` | yes | `model = id` or `prefab = id`; `from to spacing yaw` |
| `water` | yes | `level basin = id` (level in a terrain basin, never a plate/dam) |
| `basin` | yes | `min size rim floor terrain` (depression placeholder until relief) |
| `terrain` | yes | reserved for the relief workstream; free properties kept untouched |
| `halo` | yes | `position size = (half_w, half_h) color alpha seed` |
| `exception` | yes | `rule target reason` (non-empty reason required) |
| `properties` | none | free game properties nested in an entity |

## Prefabs, overrides, rows, water

Resolution is instance > prefab base (no USD inheritance or variants). An
override names a child id and a property valid for that child; a missing
child/property or wrong type is `prefab_override_orphan` / `invalid_property`
and gets a one-line unset repair. `row` repeats a model or prefab along a
segment (`from`, `to`, `spacing`, `yaw`); `scene_expand_rows` and `sang scene
expand` replace it with ordinary `instance` blocks `<row>_1`, `<row>_2`, ...
and generate the same plan as the rule. Water carries no footprint:
`water flood { level = -0.4; basin = street_bed }` sits in `basin street_bed
{ min size rim floor }`; the rule only checks the level stays strictly below
the rim (`water_unretained` when `level >= rim`). Terrain heights come later:
`terrain` and `basin.terrain` are reserved now.

## Complete street example (extract; full file `examples/street/street.scene`)

```
# Night street — SANG example scene
format 1

ambient {
  clear_color = (0.016, 0.02, 0.034)
  ambient_color = (0.26, 0.31, 0.42)
  ambient_intensity = 0.46
  exposure = 1.65
  wetness = 0.6
  fog = true
  shadows = true
  shadow_size = 2048.0
  bloom = true
  bloom_threshold = 1.12
  bloom_knee = 0.4
  bloom_intensity = 0.44
}
world {
  ground = 0.0
  bounds_min = (-24.0, -1.0, -16.0)
  bounds_max = (24.0, 24.0, 16.0)
  max_triangles = 100000.0
  max_lights = 16.0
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

(The file has the other models, instances, lights, halos, a collider and
exceptions for the two far culling probes.) The street example loads this file
for models, instances, lights, camera and halos; animation stays in Blood.

## Check rules, levels and reversible repairs

`error`: `syntax`, `format_version`, `duplicate_id`, `unknown_reference`,
`model_missing`, `model_invalid`, `clip_missing`, `invalid_property`,
`invalid_exception`, `prefab_override_orphan`, `water_unretained`,
`halo_without_light`.
`warning`: `floating_object`, `sunk_object`, `overlap`,
`light_without_fixture`, `suspicious_scale`, `outside_world`,
`triangle_budget`, `light_budget`.

Every finding has a stable rule, severity, `file:line:col`, target id, cause
and remedy. `exception <id> { rule target reason }` suppresses one finding for
that id; a missing reason, unknown rule or unknown target is
`invalid_exception`. Safe repairs are `SceneOp` batches from the same
reversible edit vocabulary as `scene edit`: floating/sunk -> move to ground,
overlap -> shortest X/Z separation, missing clip -> unset clip, orphan halo ->
remove, light without fixture -> add halo, water over rim -> lower level,
suspect scale -> 1.0, outside world -> clamp, orphan override -> unset.
`sang scene check --fix --dry-run` shows them; `--fix` applies one
`SceneHistory` batch, whose undo restores the original canonical file byte for
byte. Missing models, budgets and structural errors have no automatic repair.
`examples/scenes/broken/` holds 20 small broken scenes (one expected rule per
file, all detected); `examples/street/street.scene` has zero findings.

## Hooks for later steps (not implemented)

- **Cinematics**: version 2 can add `track <id> { target = <id>; key <time> { ... } }`
  blocks; version 1 rejects `format 2` explicitly.
- **Editor**: every action is a `SceneOp` on `SceneHistory`; same operations
  as `sang scene edit`, findings and repairs clickable, explicit derived ids
  checked for uniqueness.
- **No MCP server**: `sang help --json` is the machine manifest; `--json`
  prints one stable object on stdout (see `docs/CLI.md`).