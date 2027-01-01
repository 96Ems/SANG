# Cinematics (`sang.scene.cine*`)

Deterministic cinematic scenes on format 2 of the SANG scene text format.
A format 2 scene is a format 1 scene plus top-level `track` blocks with dated
`key` blocks. The parser, canonical writer and `scene check` accept formats 1
and 2; format 1 files stay format 1 and round-trip byte for byte. Evaluation,
controls and the player are pure Blood: no wall clock, no network, no GPU.
The packages are `sang.scene.cine` (`sang/scene/cine/scene_cine.blood`),
`sang.scene.cine.check` (`sang/scene/cine/check/scene_cine_check.blood`) and
`sang.scene.render` (`sang/scene/render/scene_cine_render.blood`). The GPU
render path reuses the shared `sang.scene.render.scene_render_*` machinery.

See `docs/SCENES.md` for the file grammar (including the full `ease` curve vocabulary), `docs/CLI.md` for the `sang cine`
commands and `docs/api/scene.md` for the base scene document model.

## Format constants (`sang.scene`, `sang/scene/scene.blood`)

- `SCENE_FORMAT_VERSION` — newest accepted and written format number (`2`).
- `SCENE_FORMAT_MIN` — oldest accepted format number (`1`).
- `SceneKind.Track` / `SceneKind.Key` — new block kinds (`track <id> { ... }`,
  `key <id> { ... }`), named by `scene_kind_name` and parsed by
  `scene_kind_parse`. `track` is top-level only (format 2); `key` is nested
  inside a track only.

## Track model (`sang.scene.cine`, `sang/scene/cine/scene_cine.blood`)

Track kinds: `camera`, `character`, `light`, `sound`, `music`, `subtitle`,
`event` (`cine_track_kind_name`, `cine_track_kind_parse`, enum `CineTrackKind`).

- `CineTrack` — `{ id, kind, target, file, looped, end, keys }`: one parsed
  track; `keys` keeps the `key` blocks in file order so typed scene getters
  (`scene_get_f32`, `scene_get_text`, ...) read key properties.
- `CinePlan` — `tracks`, `duration`, base cameras, lights, instances and
  markers copied from the runtime plan. `cine_plan(doc, runtime)` extracts it;
  malformed tracks (unknown kind) are skipped and reported by `cine_check`.
- `cine_doc_duration(doc)` — pure duration: maximum key end (`time` plus an
  optional positive `duration`) and optional positive track `end`.
- `cine_key_time(key)` and `cine_key_duration(key)` — key time and duration
  in seconds (0 when absent).
- `cine_cos_deg(deg)` — cosine of an angle in degrees.

Durations, budgets and camera thresholds:

- `CINE_MAX_DURATION` (600 s), `CINE_MAX_KEYS` (512 total),
  `CINE_MAX_KEYS_PER_TRACK` (256), `CINE_MAX_TRACKS` (64).
- `CINE_CAMERA_JUMP_DISTANCE` (12 m) and `CINE_CAMERA_JUMP_ANGLE_DEG` (110
  degrees): limits inside one camera shot before `cine_check` reports a
  discontinuity.

### Key properties by track kind

Every key requires `time = <seconds>` (non-negative, strictly increasing in
its track; simultaneous keys are allowed only on `event` tracks).

- **camera** (`target` is a `camera` block): `eye` (vec3, required on each
  key), `target` (vec3) or `look_at` (id, plus optional `look_offset` vec3),
  `projection = ortho|perspective`, `fov`, `half_height`, `near`, `far`,
  `up`, `shot` (identifier; a different value starts a cut), `cut = true`
  (force a cut), `ease = linear|smooth` (default smooth Catmull-Rom for a
  curved travelling), `shake` (meters), `shake_rate` (Hz, default 12),
  `fade` (0..1, black fade factor). Omitted optional fields inherit the
  previous key; the first key inherits the target camera block.
  `look_at` resolves to a character, light, instance or marker position at
  the evaluated time, so the camera can follow a moving actor.
- **character** (`target` is an `instance` whose model has clips): `position`
  (vec3), `yaw` (degrees), `scale`, `clip` (quoted clip name; required on the
  first key, then inherited), `clip_time` (start offset seconds), `stride`
  (meters per clip loop; when positive, clip time advances with the distance
  walked instead of wall seconds, avoiding foot sliding), `blend` (seconds of
  crossfade from the previous key's clip), `look_at` (id) or `look_yaw`
  (degrees). Omitted `position`, `yaw`, `scale`, `clip` inherit the previous
  key.
- **light** (`target` is a `light` block): `intensity`, `color`, `position`,
  `range`, `enabled`. Omitted fields inherit the previous key or the base
  light. Numeric values interpolate smoothly; `enabled` steps at key time.
- **sound**: `cue` (identifier, default track id), `file` (quoted path
  relative to the scene, default track `file`), `volume` (0..1), `loop`,
  `duration` (seconds; positive timed cue). A key fires when `time <= t`;
  `active` is true while inside a timed window or for a looping cue.
- **music**: track `file` (quoted path), optional `loop = true`; keys carry
  `time` and `volume` (0..1). Volume interpolates linearly between keys.
- **subtitle**: `text` (quoted, non-empty) and `duration` (seconds, positive);
  active while `time <= t < time + duration`.
- **event**: `name` (identifier, required) and optional `value` (quoted text);
  fired when `time <= t`, returned in chronological order (stable on ties).

## Easing curves (cine_ease.blood)

Camera keys accept an `ease` identifier selecting the timing curve applied to
the normalized key interval [0, 1]. The enum `CineEase` (namespace
`sang.scene.cine`) provides:

- `linear` — historical: lerp spatial interpolation; time is smoothed by
  smoothstep (the former `cine_smooth`). Bit-identical to the old behavior.
- `smooth` — historical default: Catmull-Rom spatial interpolation with
  smoothstep time. Bit-identical to the former behavior.
- `quad_in/out/inout`, `cubic_in/out/inout`, `quart_in/out/inout`,
  `quint_in/out/inout`, `expo_in/out/inout`, `circ_in/out/inout` — named
  timing curves; they replace smoothstep and use lerp spatial interpolation.
- `back_out` — overshoots the target by about 5.7 percent and settles back.
- `snap`, `whip`, `exit` — cubic-bezier presets
  (respectively 0.16,1,0.3,1 / 0.83,0,0.17,1 / 0.7,0,0.84,0).

The cubic-bezier solver uses a fixed iteration count (8 Newton steps then 4
bisection refinements): deterministic, no data-dependent loop count.

API: `cine_ease_parse(name)`, `cine_ease_name(e)`, `cine_ease_eval(e, u)`
returns (value, slope), `cine_ease_at(e, u)`, `cine_ease_uses_catmull(e)`,
`cine_ease_accepted_names()`. `cine_ease_snap()`, `cine_ease_whip()` and
`cine_ease_exit()` return the default arrival, rest-to-rest and departure
curves. `cine_ease_smoothstep(x)` is the historical smoothstep timing.
`CINE_EASE_SLOPE_MAX` (64.0) is the slope reported where a tangent is vertical.

Ported from bloodshot src/core/ease.blood (MIT, (c) 2026 Anomaly, commit
a4ad8321fb685638162e38f2cd6b572f6c2b6d7e); evaluation reimplemented in pure
Blood. See `vendor/NOTICE.md`.

## Evaluated state

`cine_eval(plan, t)` and `cine_eval_at(plan, t, paused)` clamp `t` to
`[0, duration]` and return a `CineState`:

- `time`, `duration`, `paused`;
- `camera` — `CineCameraState { id, shot, projection, eye, target, up,
  half_height, fov_deg, near, far, fade }`;
- `characters` — `CineCharacterState { id, model, position, yaw_deg, scale,
  clip, clip_time, prev_clip, prev_clip_time, blend, look_dir }`;
- `lights` — `CineLightState { id, light_type, position, direction, color,
  intensity, range, inner_angle_deg, outer_angle_deg, shadow, enabled }`;
- `sounds` — `CineSoundState { cue, file, volume, looped, started_at,
  duration, active }`;
- `music` — `Option<CineMusicState { track, file, volume, looped }>`;
- `subtitles` — `CineSubtitleState { text, started_at, ends_at }`;
- `events` — `CineEventState { name, at, value }` (fired events so far).

`cine_camera_plan(cam)` converts the evaluated camera to a `SceneCameraPlan`
for the shared render path.

`cine_state_same(a, b)` compares two states bit for bit (float `.to_bits()`,
strings, flags and list lengths): same scene and same `t` always give the
same bits, and immediate finish matches full playback.

### Deterministic player

`CinePlayer { plan, time, paused }` with `cine_player_new(plan)`,
`cine_player_set_paused(player, paused)`, `cine_player_advance(player, dt)`
and `cine_player_finish(player)`.

- Paused: `advance` returns the same time and state (`paused = true`).
- Advancing past the duration clamps `time` to the exact duration.
- `finish` jumps to the duration and evaluates: its state is bit-identical to
  a complete fixed-step playback (`cine_state_same`).

## Controls (`sang.scene.cine.check`, `sang/scene/cine/check/scene_cine_check.blood`)

`cine_check(doc, base_dir)` returns `CineCheckReport { findings, errors,
warnings, duration, tracks, keys }`. Findings use `SceneDiagnostic` with
`file:line:col`, rule, target, message, remedy and empty `fix`. Rules:

| Rule | Meaning |
|---|---|
| `cine_no_tracks` | no `track` block in the scene |
| `cine_no_camera` | tracks exist but no camera track |
| `cine_schema` | missing/unknown/ill-typed property, bad enum, invalid range or empty subtitle |
| `cine_target_missing` | track target absent or wrong block kind |
| `cine_key_range` | negative key time or time past track `end` |
| `cine_key_order` | key time not after the previous key (event keys may tie) |
| `cine_camera_discontinuity` | eye jump, view swing, projection change inside one shot, or eye equals target |
| `cine_clip_missing` | character key clip absent from the target model GLB |
| `cine_track_conflict` | several camera/music tracks, duplicate character/light target, overlapping subtitles |
| `cine_budget` | duration, total keys, per-track keys or track count over budget |
| `cine_asset_missing` | referenced sound/music file does not exist |

The rules are also accepted by `exception` blocks in `scene check`.

## Render path (`sang.scene.render`, `sang/scene/render/scene_cine_render.blood`)

- `CineRig { instance_id, model, path, scene }` — rigged GLB scene loaded for
  one character track target.
- `cine_load_rigs(doc, plan, base_dir)` — loads rigged scenes through
  `glb_load_rigged_scene_file_textured` for every character track.
- `cine_render_submit(plan, state, loaded, stage, rigs, width, height,
  shadow_size)` — submits one evaluated frame: shared scene render setup with
  the evaluated camera, lights scaled by the camera fade factor, static decor
  minus character-target instances, skinned character instances evaluated
  from their clips (with crossfade blending), and scene halos. Returns
  `Result<bool, GlbError>`; `false` means GPU submission refusal.

The CLI builds the headless window, loads models with `sang.scene.render.scene_load_models_sync`
and `scene_stage_upload`, calls `scene_render_configure`, captures frames with
`gpu_offscreen_capture` and writes PNGs with `encode_png_rgb`.

## Limits

- No depth of field.
- Fade darkens exposure, ambient and lights (near black at 1); it is not a 2D
  compositing pass, so halo sprites are not faded.
- `cine render` evaluates subtitles, music, sounds and events into the state
  and JSON report; it does not play audio nor burn subtitle text into the PNG.
- Character clip blending uses two clips (previous and current key).
- Evaluation is deterministic on one build and platform; cross-platform
  bit-exactness is not claimed.