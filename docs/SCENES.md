# SANG scene format (version 1)

Status: design and implementation of steps 1-2 (scene file, `sang` CLI,
scene check). Cinematographic dated tracks and the visual editor are planned
for later steps; the format reserves room for them without changing version 1
(see the last section).

A scene is one plain-text data file (`*.scene`), UTF-8, one entity per block.
Blood code stays the game logic; it loads the scene and finds objects by id.
A SANG scene is the same file whether written by a human, an agent or the
visual editor: **one source of truth**.

## Why a small line grammar

Blood's standard library has `std.json` (no comments, diff-hostile) and its
package list has `toml` (external dependency, table nesting awkward for
ordered entity blocks) and early `yaml`. A tiny line-oriented grammar has a
50-line parser, preserves every comment through load/edit/save, keeps one
value per line for short Git diffs, and needs no dependency. Models are
referenced by **relative paths** (`assets/models/name.glb`, forward slashes)
joined to the scene file directory, so exported folders move anywhere.

## Grammar (canonical form)

```
file      := comment* "format" 1 (blank* block)* blank*
block     := comment* kind [id] "{" line* "}" [trailing-comment]
line      := blank | comment | property | block
property  := key "=" value [trailing-comment]
value     := number | "true" | "false" | ident | "..." | "(" v ("," v)* ")" | "[" v ("," v)* "]"
comment   := "#" text to end of line
```

- **Identifiers** are `[A-Za-z_][A-Za-z0-9_-]*`, unique across all named
  blocks of the file. Model, prefab, group and entity ids share one lookup
  namespace; `sang.scene_find(doc, id)` is unambiguous.
- **Units**: meters, degrees around +Y (`yaw`), seconds later. Colors and
  directions are linear RGB triples, not hex, so engine values round-trip bit
  for bit.
- **Numbers** are IEEE f32, written in shortest round-trip decimal form
  (`0.0`, `1.65`, `-0.55`). **Strings** are double-quoted with `\n \t \r \" \\`.
- **Comments** are `#` outside strings. Full-line comments attach to the next
  block/property and keep their position; a trailing comment stays on its
  line. `scene_write(scene_read(text))` returns the same bytes for every
  canonical file, comments included. Non-canonical whitespace is accepted and
  normalized; comments survive.
- The canonical writer emits: LF line endings (input CRLF is accepted),
  two-space indentation, one blank line between top-level blocks, `key = value`
  spacing, no blank lines inside a block, one trailing newline.

## Block kinds

| Kind | Id | Keys |
|---|---|---|
| `ambient` | none (at most 1) | `sky_color horizon_color ground_color env_intensity clear_color ambient_color ambient_intensity exposure wetness reflection_height reflections fog fog_color fog_density fog_near fog_far fog_height_base fog_height_scale shadows shadow_size bloom bloom_threshold bloom_knee bloom_intensity` |
| `world` | none (at most 1) | `ground bounds_min bounds_max max_triangles max_lights` |
| `model` | yes | `path` (relative, forward slashes) |
| `prefab` | yes | child entity blocks (no nested prefabs/groups) |
| `instance` | yes | either `model = id` or `prefab = id`; `position yaw scale clip tint` |
| `group` | yes | `position yaw members = [ids]` (group transform composes under members) |
| `light` | yes | `type = directional\|point\|spot direction position color intensity range inner_angle outer_angle shadow` |
| `camera` | yes | `projection = ortho\|perspective eye target up half_height fov near far` (`fov` in degrees) |
| `collider` | yes | `shape = box\|sphere\|capsule position size radius height yaw solid` |
| `marker` | yes | `position yaw` |
| `water` | yes | `min = (x, z) size = (w, d) level basin = id` |
| `basin` | yes | `min size rim floor` |
| `halo` | yes | `position size = (half_w, half_h) color alpha seed` |
| `exception` | yes | `rule target reason` (non-empty reason required) |
| `properties` | none | free-form properties for the game, nested in any entity |

## Complete street example

The canonical complete file is `examples/street/street.scene` (the street
example loads it). Extract:

```
# Night street — SANG example scene
format 1

ambient {
  clear_color = (0.016, 0.020, 0.034)
  sky_color = (0.050, 0.075, 0.150)
  horizon_color = (0.150, 0.120, 0.220)
  ground_color = (0.026, 0.030, 0.046)
  env_intensity = 1.25
  ambient_color = (0.26, 0.31, 0.42)
  ambient_intensity = 0.46
  exposure = 1.65
  wetness = 0.60
  fog = true
  fog_color = (0.040, 0.052, 0.088)
  fog_density = 0.008
  fog_near = 8.0
  fog_far = 48.0
  shadows = true
  shadow_size = 2048
  bloom = true
  bloom_threshold = 1.12
  bloom_knee = 0.40
  bloom_intensity = 0.44
}

world {
  ground = 0.0
  bounds_min = (-24.0, -1.0, -16.0)
  bounds_max = (24.0, 24.0, 16.0)
  max_triangles = 100000
  max_lights = 16
}

model tower {
  path = "assets/models/bld_tower.glb"
}

prefab lamp_kit {
  instance pole {
    model = lamp
    position = (0.0, 0.0, 0.0)
  }
  light glow {
    type = point
    position = (0.0, 3.0, 0.0)
    color = (1.0, 0.64, 0.30)
    intensity = 12.0
    range = 8.0
  }
}

instance tower_main {
  model = tower
  position = (-7.7, 0.0, -10.7)
}

instance tower_far {
  model = tower
  position = (34.0, 0.0, -10.7)
}

group buildings {
  position = (0.0, 0.0, 0.0)
  yaw = 0.0
  members = [tower_main]
}

light moon {
  type = directional
  direction = (-0.55, 0.78, 0.30)
  color = (0.68, 0.78, 0.98)
  intensity = 2.15
  shadow = true
}

light lamp_spot {
  type = spot
  position = (-4.75, 4.55, 1.6)
  direction = (0.22, -1.0, -0.30)
  color = (1.0, 0.64, 0.30)
  intensity = 270.0
  range = 16.0
  inner_angle = 12.6
  outer_angle = 40.1
}

halo lamp_glow {
  position = (-4.75, 4.84, 1.6)
  size = (0.78, 0.78)
  color = (2.0, 1.3, 0.62)
  alpha = 0.19
  seed = 1.0
}

camera main {
  projection = ortho
  eye = (23.00553, 26.86553, 19.40553)
  target = (-1.2, 2.65, -4.8)
  half_height = 7.05
}

marker player_spawn {
  position = (0.0, 0.0, -3.0)
  properties {
    team = "players"
  }
}

exception tower_far_cull {
  rule = outside_world
  target = tower_far
  reason = "view-culling probe placed far outside the playable street"
}
```

(For brevity the extract omits the other models, instances, lights and halos
of the complete file; they use the same blocks.)

## Prefabs, groups, transforms

Points are transformed as `world = parent.position + rotY(parent.yaw) *
(local.position * parent.scale)`, yaw adds, scale multiplies. An `instance`
of a prefab expands its children with ids `<instance>.<child>`; a group's
members are transformed by the group. Runtime plans resolve all of this.

## Check rules (each has a name, a level, a motivated exception)

`error`: `syntax`, `format_version`, `duplicate_id`, `unknown_reference`,
`model_missing`, `clip_missing`, `invalid_property`, `invalid_exception`,
`water_unretained`, `halo_without_light`. `warning`: `floating_object`,
`sunk_object`, `overlap`, `light_without_fixture`, `suspicious_scale`,
`outside_world`, `triangle_budget`, `light_budget`.

`exception <id> { rule = ...; target = <id>|scene; reason = "..." }`
suppresses one finding of that rule for that target; an empty reason is an
error. `water_unretained` fires when water sits above `world.ground` without
a covering `basin` whose `rim` reaches the water level. `halo_without_light`
fires when no `light` lies within 2 m of a `halo`; `light_without_fixture`
fires when a point/spot light has no `halo` within 2 m (directional lights
are exempt). The test street passes without unjustified warnings.

## Hooks for later steps (not implemented yet)

- **Dated tracks (cinematics)**: version 1 keeps unknown top-level blocks out
  of syntax, so version 2 can add `track <id> { target = <id>; key <time> { ... } }`
  as new block kinds and `key` children without changing existing scenes;
  the parser reports `format_version` for a newer file instead of guessing.
- **Editor**: every editor action is one `sang.scene_*_op` on a
  `SceneHistory` (add, move, rotate, scale, duplicate, remove, set); the same
  operations the `sang scene edit` command uses, with undo/redo snapshots.
  The editor reloads on file change, previews with the check findings, and
  the agent message box drives `sang scene edit --json`.
- **Editor IDs**: generated ids are `<kind>_<slug>_<n>`, checked against the
  document before insertion, so a human and an agent produce the same text.
