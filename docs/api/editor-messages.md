# Editor message box

The editor's message box (`Messages` toolbar button) lets a human describe a
scene change in words and send it to a user-configured local command. SANG
provides no key, no network call and no hosted service; an empty configuration
disables the box with an explanation.

The message box is the editor's only outbound command integration. The
configuration-free **Notes** panel (persistent `note` blocks in the scene
file, read/resolved with `sang scene notes` and `sang scene note`) is the
always-available dialogue mode. Talking to an ACP harness directly from the
editor is not implemented. The separate `sang_mcp` package provides the MCP
stdio boundary outside the editor; see `docs/api/mcp.md`.

## Contract

```
sang_editor --scene <scene> --command "<program> [args...]" [--timeout-ms <n>]
```

`SANG_EDITOR_COMMAND` supplies the command when `--command` is absent. The
command string is split on whitespace with simple single/double quoting (no
shell expansion by the editor); it runs in the editor's working directory with
the inherited environment plus:

- `SANG_EDITOR_SCENE`: path of the **candidate copy** of the scene (canonical
  serialization of the current working document), written in the work
  directory.
- `SANG_EDITOR_REQUEST`: the exact request text typed in the Request field.
- `SANG_EDITOR_ORIGINAL`: the original scene path (read-only for the command).

The command may modify the candidate file (for example with
`sang scene edit "$SANG_EDITOR_SCENE" ...`). The original scene file is never
touched before `Accept`. A non-zero exit, a launch failure, a timeout or an
unparseable candidate is reported as an explicit error state; no proposal is
created.

`editor/fixtures/fake_agent.sh` is a test command: it validates the two
environment variables and calls `sang scene edit` on `SANG_EDITOR_SCENE`
to move `cart_main`, rotate it and add a point light `editor_lamp`.

## UI flow

1. **Request**: single-line field with a visible label; nothing executes while
   typing or when the field changes.
2. **Send**: explicit button (disabled while the box is unconfigured or the
   request is empty). It sets the status to `Running...`, emits one
   `RunCommand` effect, and returns control to the UI.
3. **Result**: once the command exits, the candidate is parsed and compared
   with the current working scene. The panel shows:
   - a status line (`Running...`, `Proposal ready: +N -M lines`,
     `Command failed (exit N)`, `Command timed out (...)`,
     `Command finished with no scene change`, or the parse error);
   - a before/after line diff with changed lines highlighted (green additions,
     red removals), two lines of context around each change and a `...` gap
     marker between distant hunks;
   - a summary `Before -> After  +N additions  -M removals`.
4. **Accept** (enabled only with a proposal): pushes the previous document on
   `SceneHistory`, installs the parsed candidate document, closes the panel,
   saves the canonical scene atomically and refreshes the scene check. The
   saved file is byte-identical to the canonical candidate produced by the
   command (for example by `sang scene edit`).
5. **Cancel** discards the proposal and the diff without changing the document,
   history, or the file on disk.

The state is `EditorMessagePhase` (`Idle`, `Running`, `Proposal`,
`NoChange`, `Error`), and `EditorMsg.CommandDone` carries the outcome back
into pure `editor_update`. The panel can be closed and reopened with the
`Messages` toolbar button; closing it does not accept or discard a pending
proposal.

## Errors handled

| Situation | Result |
|---|---|
| No command configured | Panel explains how to enable it; Send disabled; no process starts |
| Command program missing | `Command failed to start` state, no proposal |
| Non-zero exit | `Command failed (exit N)` with an excerpt of stderr/stdout, no proposal |
| Timeout | `Command timed out (N ms)`, no proposal |
| Exit 0 without candidate change | `Command finished with no scene change`, no proposal |
| Candidate parse error | `Candidate scene parse error at line L: ...`, no proposal |
| Accept | one undoable history step, canonical save, check refresh |
| Cancel | no change to document, history or disk |

## Work directory

The candidate scene is written to `<work-dir>/candidate.scene`. `--work-dir`
sets it explicitly; otherwise `SANG_EDITOR_WORKDIR` is used, or
`<TMPDIR>/sang-editor-work`. The editor creates the directory if needed.
