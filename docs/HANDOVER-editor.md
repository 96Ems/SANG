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
