# Handover — CIN: cinematic format 2, deterministic reader, CLI and street proof

Branch `cinematics` (from `develop` `d58cb41`), worktree `wt/sang-cine`.
Status: vertical delivered, tests and docs included, tree clean at handover.
Nothing pushed, merged, consolidated or published. No water, physics or move
files were touched; `workspace.blood` is unchanged.

## Commits

- `17d8da8` `feat(scene): format 2 cinematic tracks, controls and deterministic player`
  — `sang/scene.blood` (format 2, `Track`/`Key` kinds, canonical round-trip,
  format 1 preserved), `sang/scene_cine.blood`, `sang/scene_cine_check.blood`,
  `sang/scene_cine_tests.blood`, structural arms in `scene_check.blood`,
  `scene_ops.blood`, `scene_runtime.blood`, `cli/scene_commands.blood`,
  `scene_tests.blood` updated for accepted format 2.
- `e153e2f` `feat(cli,street): cine check/render commands and 24 s night street cinematic`
  — `sang/scene_cine_render.blood`, `cli/main.blood` (dispatch, help human and
  `help --json`), `cli/cine_commands.blood`, `cli/cine_tests.blood`,
  `examples/street/cine.scene`, `examples/street/street_cine_tests.blood`,
  `scripts/verify-scenes` cine gate, `docs/images/cine-street-{establish,hound,wasp,sheet}.png`.
- `dc3df65` `chore(cine): clear lint warnings and format test expectation`
  — lint cleanup in the new cinematic files/tests and the existing
  `scene_tests.blood` missing-header message assertion.
- Documentation commit on the same branch (branch tip): `README.md`, `skills/sang/SKILL.md`,
  `docs/SCENES.md`, `docs/CLI.md`, `docs/api/cinematics.md`, `docs/api/index.md`,
  `docs/api/scene.md`, `docs/CHANGELOG.md`, `docs/ARCHITECTURE.md`,
  `examples/README.md`, this handover.

## Format 2 (additive, lossless)

Header `format 2` adds top-level `track <id> { ... }` blocks with nested
`key <id> { ... }` blocks. Format 1 stays accepted, stays format 1 on write and
round-trips byte for byte with comments; `track` in format 1 is a syntax error
telling to switch to `format 2`. Canonical writing is unchanged generic block
writing (LF, 2-space indent, blank line between top-level blocks).

Track kinds and key fields:

- `camera` (target = camera block): `eye`, `target` or `look_at` (+
  `look_offset`), `projection`, `fov`, `half_height`, `near`, `far`, `up`,
  `shot`, `cut`, `ease = linear|smooth`, `shake`, `shake_rate`, `fade`.
  Different `shot` or `cut = true` is an instant cut; inside a shot eye uses a
  Catmull-Rom curve (linear with `ease = linear`); `look_at` resolves animated
  characters, lights, instances, markers at time `t`; deterministic sin-based
  shake; fade 0..1.
- `character` (target = instance with a rigged model): `position`, `yaw`,
  `scale`, `clip` (quoted GLB clip name, required first key), `clip_time`,
  `stride` (meters per clip loop; advances clip time from travelled distance
  instead of seconds), `blend` (seconds crossfade from previous key clip),
  `look_at` or `look_yaw`.
- `light` (target = light block): `intensity`, `color`, `position`, `range`,
  `enabled`.
- `sound`: `cue`, `file`, `volume`, `loop`, `duration` (timed or one-shot cue).
- `music`: track `file`, `loop`, keyed `volume` envelope.
- `subtitle`: `text`, `duration`, active in its window.
- `event`: `name`, optional `value`, fired in chronological stable order.

Duration = max key end (`time` plus positive `duration`) and track `end`.
Budgets: 600 s, 512 total keys, 256 per track, 64 tracks.

## Controls (`cine_check`)

`cine_check(doc, base_dir)` returns `CineCheckReport { findings, errors,
warnings, duration, tracks, keys }` using `SceneDiagnostic` (`file:line:col`
position, rule, target, cause, remedy). Rules: `cine_no_tracks`,
`cine_no_camera`, `cine_schema`, `cine_target_missing`, `cine_key_range`
(negative or past track `end`), `cine_key_order` (strictly increasing; event
keys may tie), `cine_camera_discontinuity` (eye jump > 12 m or direction swing
> 110 deg inside a shot, projection change, eye == target),
`cine_clip_missing` (GLB clips read from the target instance model),
`cine_track_conflict` (multiple camera/music tracks, duplicate character/light
target, overlapping subtitles), `cine_budget`, `cine_asset_missing`.
`scene_check` accepts Track/Key structurally and knows these rule names for
`exception` blocks.

## Deterministic reader and player

`cine_plan(doc, runtime)`, `cine_eval(plan, t)` / `cine_eval_at(plan, t,
paused)` evaluate camera, characters, lights, sound cues, music, subtitles and
fired events purely at `t` (clamped to `[0, duration]`), with no wall clock,
no network and no GPU. Public state structs: `CineState`, `CineCameraState`,
`CineCharacterState`, `CineLightState`, `CineSoundState`, `CineMusicState`,
`CineSubtitleState`, `CineEventState`; `cine_camera_plan` converts the camera.
`cine_state_same` compares states bit for bit (float `.to_bits()`).
`CinePlayer` (`cine_player_new`, `cine_player_set_paused`,
`cine_player_advance`, `cine_player_finish`) holds time while paused, clamps
playback to the exact duration, and immediate finish is bit-identical to a
complete fixed-step playback (tested on the inline sample and the 24 s street
scene).

## Shared render path (`scene_cine_render.blood`)

`cine_load_rigs` loads rigged GLB scenes with
`glb_load_rigged_scene_file_textured`; `cine_render_submit` reuses
`scene_render_begin`, `scene_render_submit_fx`, stage/models loading and
`scene_render_configure` with the evaluated camera, faded ambient/exposure/
lights, static decor minus character-target instances, skinned character
submissions (clip time wrapped by clip duration, two-clip blend) and scene
halos. Character instances in the scene plan are skipped as static when a
character track targets them. No water files were modified.

## CLI

- `sang cine check <scene> [--json]` — report findings; exit 0 clean, 3
  missing file, 4 parse error or findings.
- `sang cine render <scene> --at <t> --out <png> [--width] [--height]
  [--vignettes] [--json]` — headless offscreen capture through
  `gpu_offscreen_capture` and `encode_png_rgb`, written with `Fs.write`; single
  frame at `--at` (0..duration) or reproducible 6-tile 3x2 contact sheet at
  times `duration * (k + 0.5) / 6` with `--vignettes`. Default 1280x720,
  minimum 64x64. Exit 0 ok, 2 usage/out-of-range `--at`, 3 missing scene, 4
  invalid scene or failed `cine check`, 1 GPU/PNG failure.
- `sang help cine` human help and `sang help --json` manifest entries added;
  CLI argument tests in `cli/cine_tests.blood`.

## Street proof

`examples/street/cine.scene` is a format 2 scene based on the night street
with two character instances (`cine_hound`, `cine_wasp`) and 9 tracks / 75
keys / 24.0 s: four camera shots (fade-in establish, curved travelling
follow-the-hound using `look_at`, wasp shot with shake, crane-out with fade to
black), two character tracks with clips (`idle`/`walk`/`attack` from the
public `mob_molosse.glb` and `mob_guepe.glb`), stride-driven walking and
crossfade blends, two light tracks (`lamp_spot`, `cyan_neon`), sound cues
(loop ambient + growl + buzz), a music volume envelope, four subtitles and six
events. `street.scene` (format 1) is unchanged; frozen street == scene render
gate still passes bit for bit.

Inspected images (`docs/images/cine-street-*.png`, rendered at 960x540 with
`sang cine render`; sheet 992x384):

- `cine-street-establish.png` — `--at 3.0`, wide establishing shot of the
  street with the hound walking and the wasp visible.
- `cine-street-hound.png` — `--at 10.5`, low travelling medium shot of the
  hound with the wasp above the shop front.
- `cine-street-wasp.png` — `--at 15.0`, medium wasp shot with the hound
  lower left and the shop signs.
- `cine-street-sheet.png` — `--vignettes`, six distinct tiles across the four
  shots (times 2, 6, 10, 14, 18, 22 s), byte-identical when re-rendered.

SHA-256:

- `22233ffa3c1c6d586c8283b7092afe6e20852461c3bb24d970892f2d28f0ee3a` — establish
- `b68de26c37ee341f8f021e9484c602fc25dd497f574de818a566625039d7971a` — hound
- `a93e69a6e1e68ea5320e58306d9fea490b17e70ea23857b56d899d3d608543ea` — wasp
- `ba26299c25814e656c4e8f168706f8da30719d81c2f65e003682f48ca63c6b4f` — sheet

## Verification (exact commands and results)

All commands run from the `cinematics` worktree (prefix `lourd (host load wrapper)`
for Blood commands). Final run after the last code change:

- `lourd (host load wrapper) ./scripts/blood check` -> `ok: check`.
- `lourd (host load wrapper) ./scripts/blood lint sang` -> exit 0 (advice only).
- `lourd (host load wrapper) ./scripts/blood lint street` -> exit 0.
- `lourd (host load wrapper) ./scripts/blood lint sang_cli` -> exit 0.
- `lourd (host load wrapper) ./scripts/blood test --release sang -k 'scene' --show-output`
  -> 67 picked, 67 executed, 67 passed, 0 failed, 0 skipped (covers
  `scene_tests`, `scene_check_tests`, `scene_cine_tests`).
- `lourd (host load wrapper) ./scripts/blood test --release sang -k 'cine' --show-output`
  -> 4 picked, 4 executed, 4 passed (cine check, evaluation, player pause and
  bit-exact immediate finish).
- `lourd (host load wrapper) ./scripts/blood test --release street --show-output`
  -> 8 picked, 8 executed, 8 passed (includes street cine checks, 24 s scene
  determinism, bit-exact immediate finish and GPU render path test).
- `lourd (host load wrapper) ./scripts/blood test --release sang_cli --show-output`
  -> 1 picked, 1 executed, 1 passed (cine render argument parsing and exit
  codes).
- `lourd (host load wrapper) ./scripts/verify-scenes` -> ok: builds `sang_cli` and
  `street`, help JSON manifest, 21 broken scenes, street render, frozen street
  == scene render byte-identical (0/230400 differing pixels, max delta 0,
  sha256 `b5519da0ba84dfc2...`), cine check/manifest/exit codes, cine render
  640x360 plus 671x264 vignette sheet byte-identical on repeat.
- `python3 scripts/check_docs` -> OK, 1334 public items documented, no
  truncated signatures, no French text, no local paths, all links resolve.

Images opened and inspected with the image reader: all four
`docs/images/cine-street-*.png` files; the three single frames show distinct
camera shots and distinct actor poses, the sheet shows six distinct tiles.

## Known limits

- No depth of field.
- Camera fade darkens exposure/ambient/lights (near black at 1), not a 2D
  overlay; halo sprites are not faded.
- `sang cine render` returns subtitles, sounds, music and events in the state
  and JSON report; it does not play audio and does not burn subtitle text into
  the PNG.
- Character crossfades blend two clips (previous and current key); no
  multi-clip mask or upper/lower body split.
- Cinematic bit-exactness is proven on one build and platform; cross-platform
  bit-exactness is not claimed.
- A format 2 scene without character tracks does not need rigged models;
  character tracks require a rigged model with existing clip names.
- `sang scene render` renders a format 2 scene with its static camera, not the
  cinematic camera; use `sang cine render` for the evaluated camera.

## Integration points and conflicts

- `workspace.blood` untouched (no new package/member); `sang` and `sang_cli`
  files only, plus `examples/street` files.
- Shared root/docs lines likely to conflict with other branches:
  `README.md`, `skills/sang/SKILL.md`, `docs/CHANGELOG.md`,
  `docs/ARCHITECTURE.md`, `docs/CLI.md`, `docs/SCENES.md`, `docs/api/index.md`,
  `docs/api/scene.md`, `scripts/verify-scenes`, `cli/main.blood` (new `cine`
  dispatch/help entries), `sang/scene.blood` (format/enum), 
  `sang/scene_check.blood` (schema arms and rule names), 
  `sang/scene_ops.blood` / `sang/scene_runtime.blood` (enum arms).
- `examples/street/cine.scene` is a new file next to `street.scene`; existing
  street proof files and `docs/images/street.jpg` are unchanged.
- No water (`gpu_water*`, `gpu_frame`, `gpu_state`, `gpu_surface*`,
  `gpu_wgsl_geometry`, `examples/water`), physics or move files touched.