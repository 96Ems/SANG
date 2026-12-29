# Handover — EDITOR: sang_editor v0 and configurable message box (PLAN step 4, ROADMAP V2.4–V2.5)

Branch `editor-v0` (from `develop` `3393e00`), worktree
`wt/sang-editor-v0`. Status: delivered and verified on Blood 0.0.25; tree
clean. Nothing pushed, merged, consolidated or published.

## Commits

- `f7b634d` `feat(editor): add sang_editor visual scene editor v0 and message box`
  — `editor/**` (program package `sang_editor`, 9 tests, fake-agent fixture)
  and `workspace.blood` member `editor`.
- `16c7ae7` `docs(editor): document the editor, message box and real captures`
  — `README.md`, `skills/sang/SKILL.md`, `docs/ARCHITECTURE.md`,
  `docs/CHANGELOG.md`, `docs/CLI.md`, `docs/SCENES.md`,
  `docs/api/editor.md`, `docs/api/editor-messages.md`, `docs/api/index.md`,
  and the three real captures in `docs/images/editor-*.png`.
- Handover commit (this file).

## Package and dependencies

- Folder `editor/`, package name `sang_editor`, entry `sang_editor.main`,
  workspace member `editor`. Deps: `sang` (allow_ffi), `ui` (allow_ffi),
  `math`. Caps: `.Fs .Process .Stdio .Clock .Scheduler .Env` (no `.Net`).
- Files: `main.blood` (CLI, windowed + headless loops), `model.blood` (pure
  state/messages/update), `io.blood` (open/save/check/command/reload/export),
  `diff.blood` (pure line diff/hunks), `render.blood` (shared SANG scene
  render path cache), `view.blood` (UI on vendor/ui + ui.kit),
  `editor_tests.blood`, `fixtures/fake_agent.sh`.

## Delivered behaviour

- Real window (`ui.Window` `SurfaceMode.Standard`) and headless capture
  (`SurfaceMode.Headless` + `ui.Window.screenshot`) through the same UI tree
  and the same `sang.scene_render_*` 3D path (GPU prepass beneath the opaque
  UI panels). The 3D viewport shows the loaded scene with its scene camera.
- Object list (instances, lights, cameras, markers, groups), selection by
  list click or viewport click (projected nearest within 56 px), inspector
  (position, yaw, properties), model library (scene models + `.glb` files
  in public asset folders), add light, add instance.
- Move/rotate/scale/duplicate/delete, arrow keys / Q-E / drag on the viewport,
  snap toggle and steps (`0.5 m`, `15 deg`), undo/redo through
  `SceneOp` + `SceneHistory`, preview (panels hidden), save canonical,
  reload from disk (500 ms poll; clean reload, dirty conflict reported
  without loss), standalone export (scene + copied models + licenses).
- Clickable `scene_check` findings (click selects target).
- Message box: configurable local command (`--command` or
  `SANG_EDITOR_COMMAND`, timeout `--timeout-ms`), request field, explicit
  **Send** (nothing runs before the click), candidate copy in the work
  directory, `SANG_EDITOR_SCENE` / `SANG_EDITOR_REQUEST` /
  `SANG_EDITOR_ORIGINAL` environment contract, coloured line diff with
  hunks, **Accept** (one undoable history step + canonical save + check
  refresh) and **Cancel** (no document/history/disk change). Missing command,
  launch failure, non-zero exit, timeout, no change and invalid candidate are
  explicit error states. No key, no network, no hosted service.
- `editor/fixtures/fake_agent.sh` runs `sang scene edit` on
  `SANG_EDITOR_SCENE` (moves/rotates `cart_main`, adds `editor_lamp`).

## Verification (exact commands and results)

Run from the `editor-v0` worktree, release, foreground via the load wrapper
`lourd` for Blood commands:

- `blood check` -> `ok: check`.
- `blood test --release sang_editor --show-output` -> 9 picked, 9 executed,
  9 passed, 0 failed, 0 skipped, 0 refused. Tests cover: diff/hunks;
  selection/snapped edits/undo/redo/preview through SceneOps; viewport
  picking and drag; byte-for-byte equivalence between editor actions and
  `sang scene edit`; message proposal/diff/cancel/accept with the original
  untouched until Accept; missing command/failure/timeout/no change/bad
  candidate; reload/conflict; open/export; deterministic headless capture.
- `blood lint sang_editor` -> 0 findings.
- `blood build sang_editor.main --release -o out/sang-editor` -> ok.
- `python3 scripts/check_docs` -> OK (all links resolve).
- Headless captures run twice -> byte-identical SHA-256 (see below).
  Windowed smoke: `timeout 5 env -u LD_LIBRARY_PATH ./out/sang-editor --scene
  examples/street/street.scene` ran without error until timeout (rc 124),
  no error output.

## Real captures (opened and inspected)

Produced by the built `out/sang-editor` in headless mode with the final code
at 1280x720; all three show the live 3D street viewport and rendered UI:

- `docs/images/editor-main.png` — street scene, `shop_main` selected,
  object list, inspector, model library, findings, toolbar.
  SHA-256 `2ef3e6d246492930be28138d178db2990611d205c3efdb7238596caeb2c4ffb9`.
- `docs/images/editor-messages.png` — message box with request, fake-agent
  proposal, coloured before/after diff (+10/-2 lines), Cancel/Accept, caption
  "Scene file unchanged until Accept."
  SHA-256 `f753d7c954caa1f1f666a118693a261a31d7b4a014dc8e973ca05d316a369088`.
- `docs/images/editor-edited.png` — after Accept on a working copy: cart
  moved/rotated, `editor_lamp` added, warning `light_without_fixture`
  clickable, status "Saved scene".
  SHA-256 `77303aa33ff2625dd33766753d4c3f46916f8a31b89de320ddb20cf05318e30d`.

Reproduce:

```sh
./scripts/blood build sang_editor.main --release -o out/sang-editor
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot out/editor-main.png --demo main
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot out/editor-messages.png \
  --demo messages --command "sh editor/fixtures/fake_agent.sh"
# For the edited capture, use a working copy in examples/<tmp>/street.scene
# (relative model paths resolve), run --demo edited with the same --command,
# then remove the copy; the original examples/street/street.scene stays untouched.
```

## Known limits

- Viewport uses the scene camera or a fallback orthographic camera; no free
  orbit camera, no cinematic timeline editing, no material/puddle authoring,
  no multi-window workspace, no multi-object selection.
- The message command runs synchronously on the UI thread with a bounded
  timeout (the UI waits for completion; no background job queue in v0).
- The editor is validated on the Linux reference platform; Windows follows
  the same `vendor/ui` + SANG GPU stack but was not run here.
- Export covers scene, models and license/readme files present next to
  models; it does not package textures/models not referenced by the scene.
- Header colours and UI layout were inspected at 1280x720; 960x540 is
  supported by layout constraints but not captured here.

## Integration notes

- `workspace.blood` adds `editor`; `docs/ARCHITECTURE.md` now says 33
  members / 16 examples on this branch (32/16 + editor). After merging the
  in-flight `grid-sort` and `tasks-probe` branches, recompute counts and
  resolve shared README/skill/changelog/architecture conflicts keeping all
  three lots.
- `scripts/check_docs` passes without changes; no shared script modified.
- No water, physics, move or other worktree files were touched.
- Blood 0.0.25 only; V1 package split waits for the Blood 0.0.26 migration.


## Addendum 29/12 — demandes joueur (1b, 2, 3, 4)

Status: delivered and verified on Blood 0.0.25; branch `editor-v0`, tree
clean. Nothing pushed, merged, consolidated or published. No new workspace
member: 33 members / 16 examples on the isolated branch; after merging `grid-sort` and `tasks-probe` the workspace is 36 members / 18 examples. No water, physics, move or other
worktree files touched.

### Addendum commits

- `d806e73` `feat(scene): add persistent note blocks and singleton block property ops`
  — `sang/scene.blood`, `sang/scene_ops.blood`, `sang/scene_check.blood`,
  `sang/scene_runtime.blood` and their tests.
- `23e6640` `feat(cli): add scene notes, note resolve/reopen and set-ambient commands`
  — `cli/main.blood`, `cli/scene_commands.blood`, `cli/util.blood`,
  `cli/scene_notes_tests.blood`.
- `f4d4098` `feat(editor): add notes panel, mouse edits, preview palette and live lights`
  — `editor/model.blood`, `io.blood`, `main.blood`, `view.blood`,
  new `editor/thumbs.blood`, `editor/editor_tests.blood`.
- `39a1159` `docs(editor): document and capture the 29/12 editor addendum`
  — README, skill, ARCHITECTURE, CHANGELOG, CLI/SCENES/scene API, editor
  API/messages docs, updated captures and GIF.
- Handover commit (this file).

### Delivered for the 29/12 requests

1b. **Persistent notes, configuration-free, readable/resolvable by `sang`.**
- Format 1 additively accepts named `note <id> { text target position time resolved }`
  blocks; scenes without notes stay byte-identical, comments preserved,
  canonical read/write lossless. `text` required and non-empty, `target`
  ident optional, `position` vec3 optional, `time` non-negative f32
  optional, `resolved` bool default false. `SceneKind.Note`,
  `scene_kind_name/parse`. Runtime plan and renderer ignore notes.
- `scene_check` validates note keys/types/no children; missing target is the
  soft warning `note_target_missing` with remedy (suppressible by a normal
  motivated `exception`). Rename retargets `note.target`; Remove/SetProperty
  work through `SceneOp` and undo.
- CLI: `sang scene notes <scene> [--json]` lists id, text, target, position,
  time, resolved/open (human lines and stable JSON with count/open/resolved);
  `sang scene note resolve|reopen <scene> <id>` and `--resolved true|false`
  write through `SceneOp.SetProperty` + canonical atomic save, with
  documented exit codes (0/2/3/4/5) and JSON fields; `help`, `help --json`,
  `scene list` counts, `scene edit add note ...` all updated.
- Editor **Notes** panel (toolbar button, always available, no configuration):
  text + optional time fields, New note, Save note, Link to selection; notes
  list with open/resolved state, target, position/time, text; clicking a note
  selects its target and loads it for editing; Resolve / Reopen / Delete;
  everything through `SceneOp` + `SceneHistory` (undoable) and saved with
  the scene. New note binds target to the current selection when present and
  records the selected position (or camera target). Editor test round trip:
  create note in editor -> canonical file -> `out/sang scene notes --json` ->
  `out/sang scene note resolve` -> editor reload sees it resolved -> reopen
  -> open; unknown id exits 5; delete undo restores.

2. **Direct mouse manipulation.**
- Viewport click selects, a 4 px threshold separates click from drag,
  click-drag moves on the object's XZ plane with snap, previews through
  `SceneOp.MoveTo`, commits **one** history step on release; `Cancel`
  discards the preview without history.
- Wheel over the viewport rotates around Y by `snap_angle` per notch
  (wheel up `dy < 0` = `+snap_angle`, wheel down reverses; 5 deg when Snap
  is off). `Shift` + wheel moves height by `snap_pos` (wheel up raises);
  `Ctrl`/`Cmd`/`Primary` + wheel scales an instance by `0.25` per notch
  (`EDITOR_SCALE_STEP`, min 0.05), wheel up increases. Modifiers come from
  `InputEvent.mods` (macOS/Windows/tests) or tracked `InputKind.Mods`
  (Wayland `EV_MODS`); inspector `+`/`-` buttons remain the fallback.
  Every notch is one undoable `SceneOp`; undo/redo covers all actions.
- Deterministic `--demo mouse --frames-dir <dir>` posts real host
  pointer/scroll/modifier events through `ui.Window.route_event_with`
  (EV_MOVE/DOWN/UP/SCROLL/MODS), records 15 PNG frames at 960x540, and draws
  a crosshair marker for the synthetic pointer in demo frames only.
  `docs/images/editor-mouse.gif`: 15 frames, 960x540, optimised 160-colour
  GIF (176 KiB); first/last frames and a 15-frame contact sheet were
  inspected; two runs produced byte-identical frame hashes.

3. **Model palette with rendered thumbnails.**
- Library replaced by a two-column scrollable grid of 64x64 rendered
  previews + short names (scene models and scanned `.glb` files), click adds
  the instance as before. `editor/thumbs.blood` renders each GLB on CPU
  through the existing SANG loaders and software rasterizer: static scenes
  (`glb_load_scene` + `glb_scene_triangles_ortho`), rigged scenes
  (`glb_load_rigged_scene` + bind/clip pose + `glb_skin`/triangles), and
  single skinned models (`glb_load_model` + bind pose), dark background,
  RGB->RGBA, uploaded once via `ui.Window.upload_image` and drawn with
  `ui.View.image` in rounded framed cards. Unreadable/oversized/unsupported
  files show a deterministic placeholder. Tests check non-empty pixels,
  several distinct thumbnails (pixels differ) and distinct non-zero uploaded
  `ImageId`s. Grid checked at 1280x720 and 960x540 with full visible names.

4. **Live light and ambient control.**
- Light inspector: type, position (`X-/X+/Y-/Y+/Z-/Z+` buttons and viewport
  drag), colour `#rrggbb` or linear `(r, g, b)` tuple field, intensity
  field + `-`/`+`, range field + `-`/`+` for point/spot, Shadows on/off
  toggle (writes `shadow = true/false`); `SceneOp.SetProperty`/`MoveTo`,
  refused invalid inputs keep the scene unchanged.
- Ambient section always visible in the inspector: exposure field/steps,
  ambient colour, ambient intensity field/steps, clear colour; edits the
  unnamed ambient block through new `SceneOp.SetBlockProperty { kind, key,
  value }` (also `set-world` in CLI), creating the block when absent.
- Shared render cache invalidates on `doc_version` and rebuilds the static
  configuration when ambient/static blocks change; light color/intensity/
  range/position update immediately in the viewport. Tests cover adds, moves,
  color/intensity/range/shadow, ambient values, undo/redo, canonical file,
  plan values and byte-for-byte equivalence with `sang scene edit` including
  `set-ambient`. Visual proof: `editor-lights.png` vs `editor-main.png`
  viewport crop (740x648) differs on 477,227 of 479,520 pixels (99.5%).

### Verification (exact commands and results)

Run from the `editor-v0` worktree, release, foreground via `lourd`:

- `blood check` -> `ok: check`.
- `blood test --release sang` -> 621 picked, 621 passed, 0 failed, 0 refused.
- `blood test --release sang_editor` -> 14 picked, 14 passed, 0 failed.
- `blood test --release sang_cli` -> 3 picked, 3 passed, 0 failed.
- `blood lint sang_editor` / `lint sang_cli` / `lint sang` -> exit 0, no
  warnings or errors (advice-only clone hints remain in editor code).
- `blood build sang_editor.main --release -o out/sang-editor` -> ok.
- `blood build sang_cli.main --release -o out/sang` -> ok (used by tests and
  manual CLI note resolve/reopen check; `--resolved false` and exit 5 for
  unknown note verified).
- `python3 scripts/check_docs` -> `check_docs: OK`.
- Headless captures run twice (main): byte-identical SHA-256.
- Mouse demo frames run twice: all 15 PNG hashes byte-identical; GIF
  coalesced and last frame inspected.

### Real captures (opened and inspected)

Produced with the final `out/sang-editor` at 1280x720 (GIF frames 960x540):

- `docs/images/editor-main.png` — palette with rendered thumbnails, Notes
  and Messages toolbar buttons, inspector with ambient controls.
  SHA-256 `b1b64ceb19f008f1e723ce3b51f9664883638da280e00cf97e0de4807693ba06`.
- `docs/images/editor-messages.png` — message box proposal and diff with
  fake agent, updated toolbar.
  SHA-256 `34aa244cd4b09f171fd5b69e76a7de5a8285d90cfbd200f424da16a452b753e9`.
- `docs/images/editor-edited.png` — after Accept: cart moved/rotated,
  `editor_lamp` added, warning and palette thumbs.
  SHA-256 `39eef20b345dc819b3bcaf264f6e0ae07d52b67e959a917117898a72ef171302`.
- `docs/images/editor-notes.png` — Notes panel with an open note linked to
  `shop_main` (time 3.5 s), a resolved note, editing highlight and fields.
  SHA-256 `873a4e1c48a545140738b2b32f764cf0b19d6d30a5957afc707398821f81d363`.
- `docs/images/editor-lights.png` — new point light selected with colour,
  intensity, range, shadow toggle, and all ambient controls visible; warm
  light pooled near the cart, brighter bluish scene.
  SHA-256 `9bbb1d327d71a115ecb659bba812d9240d3ef18456155675f1992f479984fd15`.
- `docs/images/editor-mouse.gif` — 15 real frames 960x540: click select,
  click-drag move, 4 wheel yaw notches, 2 Shift+wheel height notches,
  2 Ctrl+wheel scale notches, with pointer marker.
  SHA-256 `6621e7afe566f078048ce470e62aa8ce80eee96b4485a750fcbb49f4fa046bbe`.

Reproduce:

```sh
./scripts/blood build sang_editor.main --release -o out/sang-editor
./scripts/blood build sang_cli.main --release -o out/sang
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot docs/images/editor-main.png --demo main
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot docs/images/editor-notes.png --demo notes
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 1280 --height 720 --headless --shot docs/images/editor-lights.png --demo lights
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --command "sh editor/fixtures/fake_agent.sh" --demo messages --headless \
  --work-dir out/editor-work --shot docs/images/editor-messages.png
# edited uses a working copy in examples/<tmp>/street.scene (relative models resolve)
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene \
  --width 960 --height 540 --headless --demo mouse --frames-dir out/mouse
magick -delay 45 -loop 0 out/mouse/mouse-*.png -layers Optimize -colors 160 \
  docs/images/editor-mouse.gif
```

### Agent dialogue status and limits

- Mode (b) (configuration-free notes in the scene, read/resolved by
  `sang scene notes` / `sang scene note`) is delivered and always works.
- Mode (a), ACP dialogue from the editor (`opencode acp` or another harness),
  is **not implemented** in this batch: planned for a second batch after
  verifying the official ACP protocol. The message box remains the only
  outbound integration and still never runs before explicit Send.
- Note text in the panel is single-line (scene strings may still contain
  escaped newlines written by hand/agents). At 960x540 the inspector scrolls
  to reach ambient controls; light and ambient fields require Apply or the
  +/- steppers. On Linux wheel modifier bits depend on Wayland `EV_MODS`
  (macOS/Windows/tests carry them in the event); the inspector +/- controls
  are the fallback.
- Still no free orbit camera, cinematic timeline editing, material/puddle
  authoring, multi-object selection or multi-window workspace; the message
  command still runs synchronously on the UI thread with a timeout; editor
  validated on the Linux reference platform only; export still copies only
  referenced models and adjacent license files.
