# Scene editor (`sang_editor`, package `editor/`)

`editor/` is a workspace program package named `sang_editor` (entry
`sang_editor.main`). It is the visual editor for SANG scene files: it
renders the scene through the shared SANG scene render path, lists and selects
objects, edits them through `SceneOp` + `SceneHistory`, shows clickable
`scene_check` findings, reloads external file changes, exports standalone
folders, and hosts the message box described in
[editor-messages.md](editor-messages.md).

The editor is split so its state, messages, operations, diff, command runner,
reload, export, notes and thumbnail logic are testable without a window:

| File | Role |
|---|---|
| `editor/model.blood` | Pure editor state (workspace, panel drag, edit camera, modal tool and field/color drag state), `EditorMsg`, `editor_update`; every scene mutation goes through `sang.scene.SceneOp` and `SceneHistory` |
| `editor/io.blood` | Filesystem/process effects: `editor_open`, save, check refresh, command execution, reload detection, standalone export |
| `editor/diff.blood` | Pure line diff and hunk extraction for the message box |
| `editor/thumbs.blood` | CPU-rendered model previews for the palette (static, rigged and skinned GLB paths, deterministic placeholder) |
| `editor/render.blood` | Shared SANG scene render path cache: plan, loaded models, fixed decor stage, lights, camera, frame submission |
| `editor/view.blood` | Retained UI over `ui` / `ui.kit`: anthracite/red workspace bar, resizable splitters, toolbar, tool rail, object list, viewport overlay (anchor circle + projected XYZ gizmo), inspector with draggable fields and inline color picker, ambient controls, notes and messages panels, thumbnail palette, findings, status |
| `editor/main.blood` | CLI, windowed loop (`ui.Window` `SurfaceMode.Standard`), headless capture loop (`SurfaceMode.Headless` + `ui.Window.screenshot`), deterministic mouse and studio splitter demos |

## Command line

```sh
./scripts/blood build sang_editor.main --release -o out/sang-editor
env -u LD_LIBRARY_PATH ./out/sang-editor --scene examples/street/street.scene
```

```
sang_editor [--scene <path>] [--width <px>] [--height <px>]
            [--command <cmd>] [--timeout-ms <n>]
            [--demo main|messages|edited|notes|lights|color|mouse|studio]
            [--headless] [--shot <png>] [--frames-dir <dir>]
            [--export-dir <dir>] [--work-dir <dir>]
            [--camera <id>] [--snap-pos <m>] [--snap-angle <deg>]
            [--help]
```

- `--scene <path>` is required. The editor opens the file read-only; edits
  stay in memory until `Save` or message `Accept` writes the canonical scene
  through the editor verified atomic write (`std.sys.Fs.write_atomic` plus a
  read-back comparison, the same primitive and check the MCP server uses).
- `--width` / `--height` default to `1280` / `720`; minimum `640` x `480`,
  maximum `4096`. The shell is verified at `960x540`, `1280x720` and
  `2560x1440`; narrow windows show fewer workspace tabs.
- `--command <cmd>` configures the message-box command; the
  `SANG_EDITOR_COMMAND` environment variable is used when the flag is absent.
  Empty means the message box is disabled and explains how to enable it. See
  [editor-messages.md](editor-messages.md) for the contract.
- `--timeout-ms <n>` bounds the command (default `10000` ms).
- `--demo main|messages|edited|notes|lights|color|mouse|studio` applies a deterministic
  preset before the first frame: selection (`main`), message proposal
  (`messages`), accepted proposal + save (`edited`), persisted notes in the
  Notes panel (`notes`), new point light + edited light/ambient values
  (`lights`), an inline color-picker session (`color`), or the scripted
  pointer/wheel session (`mouse`), or real host pointer drags on both panel
  splitters and a focused keyboard step (`studio`, width >= 960).
- `--headless` opens `ui.SurfaceMode.Headless` with the same UI tree and the
  same 3D scene render path as the window. `--shot <png>` (requires
  `--headless`) writes the presented frame through `ui.Window.screenshot`.
- `--frames-dir <dir>` (requires `--headless` and `--demo mouse`) records
  the deterministic mouse demonstration as `mouse-00.png`, `mouse-01.png`,
  ... by posting real host pointer/scroll/modifier events through the same
  `ui.Window.route_event_with` path as a window. A small crosshair marker
  drawn in the demo frames shows the synthetic pointer position.
- `--export-dir <dir>` selects the export target; default is
  `<scene>.export`. `--work-dir <dir>` selects the candidate/work directory;
  `SANG_EDITOR_WORKDIR` is used when absent, otherwise
  `<TMPDIR>/sang-editor-work`.
- `--camera <id>` selects a camera by id; otherwise `main` or the first
  scene camera is used, with a fallback orthographic camera when the scene has
  none.
- `--snap-pos <m>` / `--snap-angle <deg>` set the position and yaw snap
  steps (defaults `0.5` m and `15` degrees; shown next to the Snap button).
- `--help` prints usage.

Exit codes: `0` success, `1` runtime/PNG/GPU failure, `2` usage/window
failure, `3` scene not found, `4` invalid scene or setup error.

## Studio shell

- The top bar registers Scene, Cinematics, Assets, Lighting, Materials,
  Effects and Animation. Only Scene is available; every other button is
  explicitly disabled until its real workspace exists. Cinematics/Assets/
  Lighting appear from 900 px, and Materials/Effects/Animation from 1200 px.
  There is no Agent panel and no indigo/violet accent.
- Six-pixel splitters resize the left and right panels by pointer drag or
  focused Left/Right arrows. `PanelResize` carries Start/Move/End/Cancel; the
  press width is stored so Cancel restores it even if the window changes
  during the gesture. Keyboard arrows apply a 16 px step.
- Left width is bounded to 180..420 px and right width to 240..520 px. The
  central viewport keeps a 160 px minimum when the window size allows it;
  `editor_fit_panels` refits both panels on `ViewportResize`. The Messages
  panel asks for 480 px and Notes for 340 px, subject to the same bounds.
- `--demo studio` requires width >= 960 and posts real host pointer events:
  left splitter +64 px, then right splitter -48 px, then focuses the right
  splitter and checks a 16 px Left-arrow step. It fails unless all three
  expected deltas are applied and no drag remains active. Headless captures
  were inspected at 1280x720 and 2560x1440. Real-window splitter dragging is not verified
  yet, and the splitters do not yet change the host cursor.

## State and operations (`editor/model.blood`)

`EditorState` holds the `SceneHistory`, the canonical saved text, the last
disk text seen, the selected id, snap settings (`0.5 m` and `15 degrees` by
default), findings, the model library, drag state, notes/message/field drafts
and the message-box proposal. `editor_update(mut s, msg) -> Vec<EditorEffect>`
is pure and returns host effects (`Check`, `Save`, `OverwriteDisk`, `Export`,
`ReloadFile`, `DiscardEdits`, `SaveElsewhere`, `RunCommand`).

Operations:

- **Select**: list click or viewport click; the viewport picks the nearest
  selectable object (instance, light, marker, camera, group) within 56 px using
  the edit camera view-projection at the current window size. A click on empty
  space clears selection. The selection overlay is an anchor circle with a
  projected XYZ gizmo at the transform anchor, not a true mesh outline.
- **Move**: inspector buttons, arrow keys while the viewport is focused, a
  click-drag on the viewport, or the modal `G` tool. A simple click selects
  without creating history; a drag only starts after a 4 px threshold, unprojects
  screen points through the inverse view-projection onto the object's
  horizontal plane, snaps to the position step, and applies one `MoveTo` on
  release (a single undo step; `Cancel` discards the preview without history).
- **Rotate**: inspector `Rot-`/`Rot+`, `Q`/`E` (and `[`/`]`) in the
  viewport, or the modal `R` tool (yaw only). With Snap off the step is 5
  degrees. Works for instances, groups, colliders and markers.
- **Wheel**: a plain wheel notch zooms the free edit camera (`Zoom view`
  status; no scene or history change). `Shift` + wheel still moves the selected
  position-bearing object up/down by `snap_pos` per notch (wheel up raises),
  and `Ctrl` (on Linux mapped to the primary Cmd bit, so `Ctrl`/`Cmd`/`Primary`
  all work) + wheel still scales the selected instance by `0.25` per notch
  (`EDITOR_SCALE_STEP`, clamped to `>= 0.05`): the modifier combinations
  temporarily retain object height/uniform-scale editing instead of zooming.
  The editor reads `InputEvent.mods` for hosts that provide wheel modifiers
  (macOS, Windows, tests) and also tracks `InputKind.Mods` events for hosts
  whose wheel event omits them (Wayland sends `EV_MODS`); the inspector
  `+`/`-` buttons are always available as a fallback. Each object-editing
  notch is one undoable `SceneOp`.
- **Free edit camera**: the viewport is driven by an edit camera separate from
  the scene camera; orbit, pan, zoom and frame never modify the scene document
  or history. Middle-drag or `Alt`+left-drag orbits, `Shift`+middle-drag or
  right-drag pans, `Alt`+`Shift`+left-drag pans, a plain wheel notch zooms, and
  `F` (key or rail button) frames the selection. Framing is anchor-based: it
  centers the selected object's transform anchor (or the scene when nothing is
  selected), not mesh bounds (`Framed selection` / `Framed scene` status).
- **Modal G/R/S tools**: `G` (move), `R` (rotate) and `S` (scale) start a modal
  tool on the selection (rail buttons or keys); `X`/`Y`/`Z` constrain the axis.
  `G` supports X/Y/Z (Y moves vertically), `R` is yaw only with Y (X/Z report
  `Rotation is yaw only: use Y`), `S` is uniform (an axis constraint reports
  `Scale is uniform: axis constraint unavailable`). Left release or `Enter`
  confirms exactly one history entry (`Tool edit confirmed`); right click or
  `Escape` cancels and restores the initial document (`Drag cancelled`).
  Unsupported objects show explicit status limits (for example
  `Scale applies to instances`).
- **Draggable numeric inspector fields**: numeric fields can be dragged; the
  drag uses the total drag `dx` from the press point and previews live from the
  initial document, commits exactly one history entry on release
  (`Field edit confirmed`) and restores on cancel (`Field edit cancelled`).
  Keyboard stepping (arrows, `+`/`-`) remains available.
- **Inline color picker**: color fields open an inline picker with a swatch, a
  hue strip and a saturation/value canvas next to the existing hex/tuple field,
  using the same one-history live-preview model (`Color edit confirmed` /
  `Color edit cancelled`).
- **Keyboard path (Linux native)**: plain letters arrive as `InputKind.Text`
  from `EV_TEXT`; viewport shortcuts (`F`, `G`, `R`, `S`, `X`/`Y`/`Z`, `Q`/`E`)
  share the `Key.Char`/`Text` path, and multi-byte IME text is not treated as a
  shortcut.
- **Layout and status hints**: left tool rail (`V`/`G`/`R`/`S`/`F`) beside the
  object list, central viewport with the anchor selection circle and projected
  XYZ gizmo, right inspector and model library, and contextual status-bar hints
  (for example `X/Y/Z: axis · LMB/Enter: confirm · RMB/Esc: cancel`).
- **Scale** (inspector buttons) uses `SceneOp.Scale`.
- **Duplicate** / **Delete** use `Duplicate` / `Remove`; Delete of a
  referenced model/prefab is refused by `sang.scene.ops.scene_apply` and reported in
  the status bar.
- **Palette (model library)**: a two-column grid of rendered thumbnails for
  every scene `model` block plus `.glb` files scanned in `assets/models`,
  `<scene dir>/models` and `<scene dir>/../../assets/models`. Thumbnails are
  rendered once at window open by `editor/thumbs.blood` using the existing SANG
  GLB loaders and software triangle rasterizer (`glb_scene_triangles_ortho`,
  `glb_rigged_scene_triangles_ortho`, `glb_triangles_ortho` +
  `rasterize_triangles_rgb`), converted RGB -> RGBA and uploaded through
  `ui.Window.upload_image`. Unreadable/oversized files and unsupported models
  get a deterministic dark placeholder; clicking a card adds an instance near
  the selection or camera target as before (adding a `model` block when the
  file is not yet declared).
- **Add light** creates a unique `point` light with explicit color,
  intensity and range.
- **Light inspector** (when a light is selected): type, position buttons and
  viewport drag, hex `#rrggbb` or linear `(r, g, b)` color field with an
  inline picker (swatch, hue strip, saturation/value canvas), intensity
  field with `-`/`+` steps, range field/steps for point and spot lights, and
  a Shadows on/off toggle (reads `shadow`, default off; toggling writes
  `shadow = true/false`). Every apply
  is a `SceneOp.SetProperty` / `MoveTo` on `SceneHistory`; the shared render
  path is resynchronised on the version bump so color, intensity, range and
  shadow changes appear immediately.
- **Ambient controls** (always visible in the inspector): `exposure`,
  `ambient_color`, `ambient_intensity` and `clear_color` fields with steps
  for exposure/intensity. They edit the unnamed ambient block through
  `SceneOp.SetBlockProperty { kind: .Ambient, key, value }` (the same
  operation as `sang scene edit set-ambient/set-world`), creating the ambient
  block when absent; the static render configuration is rebuilt when ambient
  values change so the effect is visible immediately.
- **Notes** (toolbar `Notes` button/panel, always available): persistent
  scene notes (`note <id>` blocks in format 1, additive). The panel shows a
  text field, optional time in seconds, `New note`, `Save note` and
  `Link to selection` buttons, then the note list with open/resolved state,
  target, position/time metadata and text. `New note` creates a unique
  `note`/`note_2` id with `text`, `target` = current selection when
  present, `position` = selected position or camera target, optional
  `time`, and default `resolved = false`. Clicking a note card loads it for
  editing and selects its target when that target exists; `Resolve`,
  `Reopen` and `Delete` buttons apply `SceneOp.SetProperty`/`Remove`;
  everything is undoable through `SceneHistory` and saved with the scene.
  Agents read and resolve the same blocks through `sang scene notes` and
  `sang scene note resolve|reopen|set <scene> <id> [--resolved true|false]`.
- **Undo / Redo** call `sang.scene.ops.scene_undo` / `sang.scene.ops.scene_redo` and cover
  selection edits, drag and tool previews committed on release, wheel height/
  scale, draggable field and color-picker edits, light and ambient field edits,
  and note operations.
- **Snap** toggles snapping; the status bar shows the position and angle steps.
- **Preview** hides all opaque panels (only a small exit button remains) and
  blocks edit/undo/redo messages until toggled off.
- **Findings**: every `sang.scene.check.scene_check` finding is listed with its level,
  rule and target; clicking a row selects the finding target.
- **Save** writes the canonical scene through one verified atomic write
  (`std.sys.Fs.write_atomic`, then the file is read back and compared; the same
  primitive and check the MCP server uses). **Reload** checks the file on
  disk (also every 500 ms in the windowed loop): a clean working document
  reloads (refreshing notes, light and ambient drafts); unsaved local edits
  report a conflict in the status bar without overwriting or losing them.
  Editing, undo, redo and accepting a proposal cannot clear the conflict.
  **Overwrite** saves local edits only if the last observed disk contents
  still match; **Discard edits** reloads from disk after successful parsing.
  **Save elsewhere** (toolbar button, conflict only) writes the local version
  to the first free `<stem>-N.scene` next to the current file and then follows
  it (file name in the status bar, disk watch, dirty state, undo/redo); the
  current file is left untouched on disk. The underlying `editor_save_as`
  refuses an empty path, the current file itself, a missing folder, a
  different folder (relative model paths would break), a symbolic link or an
  existing target - never a silent overwrite. The disk version is re-checked
  just before the write and the written file is read back and verified. None
  of the three conflict choices is the default action.
  The read before atomic replacement is not a lock against concurrent writers.
  **Export** writes a standalone folder like `sang scene export` (canonical
  `scene.scene` with paths rewritten to `models/<file>`, copied models, and
  license/readme files when present); non-empty targets are refused.

## Filesystem/process helpers (`editor/io.blood`)

- `editor_open(scene_path, command, timeout_ms, work_dir, export_dir) -> Result<EditorState, str>`
  reads, parses and checks a scene, builds the model library and prepares the
  candidate path.
- `editor_refresh_check(mut s)` reruns `sang.scene.check.scene_check`.
- `editor_do_save(mut s)` saves canonical text through `editor_write_verified`
  (atomic replace + read-back check) and records the saved/disk text.
- `editor_save_elsewhere(mut s)` implements the toolbar save-elsewhere choice:
  first free `<stem>-N.scene` name next to the current file, then
  `editor_save_as`.
- `editor_save_as(mut s, path)` implements save elsewhere: explicit refusals
  (empty path, current file, missing or different folder, symbolic link,
  existing target), a disk re-check just before the shared atomic write, a
  read-back verification, then the state follows the new file; the previous
  file is left untouched on disk.
- `editor_execute_command(mut s) -> EditorCommandOutcome` runs the configured
  command on the candidate scene with `SANG_EDITOR_SCENE`,
  `SANG_EDITOR_REQUEST` and `SANG_EDITOR_ORIGINAL` in its environment and a
  timeout.
- `editor_reload_check(mut s) -> EditorReloadResult` implements the clean
  reload / dirty conflict rule and refreshes editor drafts.
- `editor_export_to(doc, scene_path, out_dir) -> Result<EditorExportResult, str>`
  and `editor_do_export(mut s)` implement standalone export.
- `editor_split_command(command)` splits the command string with simple
  single/double quote handling; `editor_excerpt(text, max_chars)` trims child
  output for status display.

## Rendering (`editor/render.blood`)

`EditorRender` caches the runtime plan, loaded models (reloaded only when the
model list changes), the fixed-decor stage and render configuration (rebuilt
only when static scene blocks change; ambient edits therefore reconfigure the
shared environment, fog, exposure and clear colour), lights and camera. Each
frame calls `sang.scene.render.scene_render_begin`, `scene_render_submit_decor` and
`scene_render_submit_fx`; the ui host pre-pass draws the 3D frame before the
UI pass, so the transparent central viewport shows the scene and opaque panels
cover it around the edges. Thumbnails are uploaded once after GPU attach and
drawn with `ui.View.image` in rounded framed cards.

A real-window resize arrives as `ViewportResize { width, height }` and updates
the window dimensions used by picking and rendering in the same frame, then
refits the resizable side panels around the central viewport.
The windowed loop polls `ui.Window.poll_inputs`, runs host effects on the same
thread, and presents through `ui.Window.present`. The headless loop calls
`ui.Scene.step_host`, submits one 3D frame and presents before
`ui.Window.screenshot`. Two identical headless runs are byte-identical.

## Dialogue with agents

Two modes were requested. Mode (b) is delivered in v0: persistent notes in the
scene file, written by the Notes panel without any configuration, readable and
resolvable by an agent through `sang scene notes` / `sang scene note`. Mode
(a), talking to an ACP harness directly from the editor, is **not**
implemented. The configurable local command message box remains the editor's
only outbound integration and never runs without the explicit Send click.
Agent composition over MCP is provided separately by `sang_mcp`; see
`docs/api/mcp.md`. The
ergonomics batch changed no agent-facing behavior: no implicit command
execution and no implicit scene or proposal acceptance (Send and Accept stay
explicit).

## Tests

`editor/editor_tests.blood` covers the pure diff and model updates, viewport
picking/drag thresholds and cancel, wheel zoom/height/scale and tracked
modifiers, edit-camera orbit/pan/zoom/frame preserving the scene document,
modal G/R/S tool confirm/cancel with axis limits, draggable field and
color-picker drag confirm/cancel, EV_TEXT-driven viewport shortcuts, notes
creation/editing/resolution/deletion + canonical file + CLI
notes/resolve/reopen round trip, canonical equivalence with `out/sang scene
edit` (including light and ambient edits), light/ambient inspector edits and
render plan updates, thumbnail pixel non-emptiness/distinctness/placeholder and
headless upload ids, the fake-agent message flow, reload/conflict, open/export
workspace availability, panel bounds/cancel/resize refit, real headless
pointer routing on both splitters and deterministic headless capture.
`cli/scene_notes_tests.blood` covers the
CLI note formatting/JSON and `set-ambient` parsing.
Batch verification on Blood 0.0.26 (full record in `docs/CHANGELOG.md`):
`./scripts/blood check` pass, `./scripts/blood test --release sang_editor`
22/22 pass, `./scripts/blood lint sang_editor` exit 0, release build pass.
The studio shell record covers inspected headless demos at 1280x720 and
2560x1440 plus real pointer splitter drags. Earlier ergonomics real Hyprland
0.57.2 evidence remains referenced there; real-window dragging of the new
splitters is not claimed.
