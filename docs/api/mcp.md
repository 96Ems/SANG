# SANG MCP server (`sang_mcp`)

Status: **0.1.0 vertical slice**. The server is a separate Blood executable in
`mcp/`, namespace `sang_mcp`, entry `sang_mcp.main`. It calls the public
`sang` scene parser, canonical writer, `SceneOp` batches and scene/cinematic
checks directly. It does not duplicate a scene engine and does not put an
entry point in the `sang` library.

There is **no AI panel in the editor**, no ACP implementation and no implicit
agent acceptance. AI composition is exposed through this stdio MCP server;
the textual `.scene` file, the CLI and the Blood code remain the sources of
truth.

## Build and run

```sh
./scripts/blood build sang_mcp.main --release -o out/sang-mcp
env -u LD_LIBRARY_PATH ./out/sang-mcp --root /absolute/or/resolved/project
```

**Runtime prerequisite:** the server links the GPU host for the opt-in preview, so
the wgpu-native runtime library must be loadable when the executable starts:
`libwgpu_native.so` on Linux (the link rpath points at the wgpu-native prefix) and
`wgpu_native.dll` on Windows (next to `sang-mcp.exe`, in System32, or on `PATH`;
D3D12 shader compilation also loads `dxcompiler.dll` and `dxil.dll`). Before the
preview work the server had no GPU dependency and started without the library;
now a machine without it cannot start the executable at all (Windows reports
0xC0000135), even for clients that never request a preview. Without a usable
adapter the server still starts and answers every preview with
`status: unavailable` and a reason.

`--root` is mandatory. The server resolves it to a canonical directory and
refuses a non-directory. A client configuration normally contains only:

```json
{
  "mcpServers": {
    "sang": {
      "command": "/absolute/path/to/out/sang-mcp",
      "args": ["--root", "/absolute/path/to/project"]
    }
  }
}
```

### Try Street

From the repository root, export into a fresh directory before launching
the server. The original scene references `../../assets/models`; MCP rejects
parent segments regardless of the configured root. The CLI copies the models
and license files and rewrites the model paths in the copy.

```sh
./scripts/blood build sang_cli.main --release -o out/sang
./out/sang scene export examples/street/street.scene out/street-mcp --json
env -u LD_LIBRARY_PATH ./out/sang-mcp --root out/street-mcp
```

Call `scene.read` and `scene.check` with `{"path":"scene.scene"}`.
Expect `ok: true` in the check result. Use the returned `base_hash` for
`scene.propose`; review the candidate before applying it. Edits affect
only the exported copy. Choose a new directory to keep an earlier session.

The transport is one newline-delimited JSON-RPC 2.0 message per line. Stdout
is reserved for protocol messages; diagnostics go to stderr. Exit status is
0 on clean stdin EOF, 1 on stdio failure and 2 on argument/root errors.
Request lines and scene files are bounded to 16 MiB. A process-local token
bucket allows a burst of 60 requests and refills at 4 requests/second; an
exhausted bucket returns application error code `429001`.

## Protocol versions

Two eras are implemented and tested:

- **Modern `2026-07-28`**: every request carries `params._meta` with
  `io.modelcontextprotocol/protocolVersion` and the required
  `io.modelcontextprotocol/clientCapabilities` object.
  `io.modelcontextprotocol/clientInfo` is accepted but optional.
  `server/discover` is mandatory and implemented. Successful results contain
  `resultType: "complete"` and result `_meta` with
  `io.modelcontextprotocol/serverInfo`. Unsupported versions return `-32022`,
  `Unsupported protocol version`, with `data.supported` and `data.requested`.
- **Legacy `2025-11-25`**: `initialize` negotiates the version, followed by
  the `notifications/initialized` notification. Legacy state is scoped to the
  stdio process. Legacy results deliberately have no modern `resultType` or
  modern result `_meta`.

A request with modern `_meta` selects modern stateless behavior; `initialize`
selects the legacy process-scoped lifecycle. No other legacy revision is
claimed. Modern proposal state does not depend on a connection or process
remaining alive.

## Tools

The deterministic tool order is `scene.read`, `scene.check`, `scene.propose`,
`scene.apply`, `game.run`, `game.step`, `game.observe`, `game.assert`,
`game.replay`.

| Tool | Reads | Writes | Purpose |
|---|---|---|---|
| `scene.read` | one rooted `.scene` | never | Raw scene text, byte count and SHA-256 `base_hash` |
| `scene.check` | scene and referenced assets | never | Shared scene diagnostics plus cinematic diagnostics for format 2; no fix is applied |
| `scene.propose` | base scene and candidate assets | never (preview images go to the system temp dir) | Top-level `SceneOp` batch in memory, canonical candidate, semantic diff, validation and optional render preview |
| `scene.apply` | base, batch and candidate assets | explicit atomic replace only | Re-read under a sidecar lock, reject stale/conflicting input, validate, write and verify |

Every tool result, success or `isError: true`, returns `content` with a text
item containing serialized JSON and `structuredContent` with the same JSON
value. Each of them carries `schema_version: 1` independently of the MCP
transport date and scene format; successful calls also include `command` (the
tool name). Argument errors and unknown tools are JSON-RPC protocol errors (see
below): they are not tool results and carry neither `structuredContent` nor
`schema_version`. Inspect `ok` on checks and `valid` on proposals; transport
success does not establish scene validity. A tool error may include a
human-readable `error.remedy`; branch on `error.kind`, not text. Tool execution
failures use `isError: true` and:

```json
{
  "schema_version": 1,
  "error": {
    "kind": "stale_base",
    "message": "actionable explanation",
    "remedy": "Read the scene again, propose against the current base_hash and review the new candidate."
  }
}
```

Malformed JSON-RPC, unknown methods and unknown tools use protocol errors.
Input schema violations use `-32602`; malformed JSON uses `-32700`.

### Game tools (windowless)

Six tools drive a registered game through the shared game host
(`docs/api/game-proofs.md`): `game.list` publishes every registered game
with its description data (goal, input descriptions, status legend, event
kind legend, objective legend, fact legend, end reasons) and its bounds
(build, default seed, max_ticks), plus the open sessions (id, game, tick,
status) and the host session bounds; `game.run` starts a bounded session
(game, optional seed and build) and returns its id, the named inputs with
their descriptions and the initial observation; `game.step` appends named
inputs (one replay word per tick, bounded by `max_ticks`); `game.observe`
returns tick, seed, build, status, fingerprint, structured facts, objectives
and the events since the last call; `game.assert` evaluates a predicate
(`eq ne lt le gt ge`) with a typed result (expected, obtained, tick); and
`game.replay` exports the log as hex, replays it, compares the fingerprint
chain (first divergence) and optionally minimizes it so it still reproduces
the assert predicate or the final status. Sessions live in the server state,
bounded in count (8) and duration (10 minutes) and pruned on every load.
Refusals carry `kind`, `message`, `remedy`, `target` and `next_action`.

The run/step/observe responses name what the numbers mean, as additions only
(no existing field is removed or renamed): every event and objective carries
its legend `name` next to its number, the status carries
`status_description`, and a finished run carries `end_reason` (stable code)
and `end_reason_text` (phrase) from the spec legends. A session stalled at
its `max_ticks` word bound ends with the host-reserved status `tick_limit`
instead of refusing every further step. Registered games come from the single
registry table in the `game_catalog` package (`examples/game_catalog`); a
game registers by implementing `GameSpec` in its own package and adding one
line there, never one line per facade, and there is no per-game case in the
dispatch. The same host drives the CLI `sang game ...` verbs, which persist
sessions as JSON files under `--dir` (default `.sang-game`) and re-derive
the run from the stored log on every load; both facades share the JSON
writers in sang/proofs/game_host.blood. These tools need no GPU and no window.

| Tool | Reads | Writes | Purpose |
|---|---|---|---|
| `game.list` | server state | never (prunes expired sessions) | Registered games with descriptions and bounds, open sessions, host bounds; optional `game` argument lists one game, unknown names refused with unknown_game |
| `game.run` | server state | session store | Start a bounded session, return id, described inputs and initial observation |
| `game.step` | session | session store | Append named inputs, return the new observation with named events |
| `game.observe` | session | event cursor | Tick, seed, build, status + description, fingerprint, facts, named objectives, named events, end reason when finished |
| `game.assert` | session | never | Typed predicate result: ok, expected, obtained, tick |
| `game.replay` | session | never | Export hex, verify the chain (first divergence), optional minimized replay |

### Render preview (opt-in)

`scene.propose` accepts an optional `preview` object, disabled by default so
plain proposals stay fast and compatible. When present, the server renders the
base scene and an **isolated copy** of the candidate (written as
`candidate.scene` inside the preview directory, never the original file)
through each requested camera with the shared headless render path
(`sang.scene.render.scene_render_headless`), compares the frames and adds a
`preview` object to the proposal result:

```json
{
  "status": "ok",
  "directory": "<temp>/sang-preview-0123456789abcdef/scene.scene--1a2b3c4d--a1b2c3d4e5f6",
  "width": 640,
  "height": 360,
  "cameras": [
    {
      "id": "main",
      "width": 640,
      "height": 360,
      "before_png": "<temp>/sang-preview-0123456789abcdef/scene.scene--1a2b3c4d--a1b2c3d4e5f6/main-before.png",
      "after_png": "<temp>/sang-preview-0123456789abcdef/scene.scene--1a2b3c4d--a1b2c3d4e5f6/main-after.png",
      "diff_png": "<temp>/sang-preview-0123456789abcdef/scene.scene--1a2b3c4d--a1b2c3d4e5f6/main-diff.png",
      "changed_pixels": 157572,
      "total_pixels": 230400,
      "changed_ratio": 0.6839,
      "bbox": { "x": 0, "y": 0, "width": 640, "height": 360 }
    }
  ],
  "budgets": {
    "instances": { "status": "measured", "before": 12, "after": 12, "delta": 0 },
    "textures": { "status": "not_measured", "reason": "the GPU draw stats expose no texture counter" }
  },
  "touched": [
    { "id": "tower_main", "kind": "instance", "change": "modified", "properties": ["position"] }
  ],
  "diagnostics": { "new": [], "resolved": [] }
}
```

- Argument shape: `{ "cameras": ["main"], "width": 640, "height": 360 }`, all
  optional. `cameras` lists camera ids (omit for all, ceiling 8); `width` is
  64..1280 and `height` 64..720 (defaults 640x360). Shape errors are `-32602`;
  bound violations are tool errors of kind `invalid_preview`.
- `status` is `ok` (rendered), `unavailable` (no usable GPU: window or
  attach refused) or `failed` (anything else, with `reason`). A non-ok
  preview never invalidates the proposal: the proposal id, candidate and
  validation are identical with or without the argument.
- Images are paths, never base64. Files live in a per-proposal directory under
  the system temp dir, `sang-preview-<root hash prefix>/<scene slug>--<hash
  prefix>--<proposal id prefix>/`, written atomically, and nothing is written
  inside the server root. Every directory component under the system temp dir
  is created and verified one by one: a symbolic link or an ordinary file at
  any component is refused (`failed` with a reason), never followed, and each
  file target is re-checked just before its atomic write; the system temp dir
  itself may legitimately be a symbolic link and is not refused. Previews stay
  in that temp directory: delete the `sang-preview-<root hash prefix>/`
  directory there to clean them, nothing is deleted automatically. Successive
  previews of the same proposal overwrite the same files; different proposals
  get different directories, so concurrent previews do not collide. Limit: the
  owner and permissions of existing directories are not verified.
- `budgets` reports before/after/delta for `instances`, `lights`,
  `triangles` and `draw_calls` (measured), and `textures` /
  `memory_bytes` as `not_measured` with the reason when no per-scene
  counter exists (GPU static bytes accumulate across both loads in one process).
- `touched` lists added/removed/modified top-level blocks with their changed
  property keys; `diagnostics` lists new and resolved findings between base
  and candidate.
- Guarantees: the original scene stays byte-identical (re-hashed after the
  render); a scene that changes **while the preview renders** is refused as
  `stale_base`; the proposal id does not depend on the preview.

### Output schemas

`tools/list` gives each tool an `outputSchema` (JSON Schema 2020-12, `$schema`
set on each one) that describes its `structuredContent`. It is a `oneOf` of the
success shape and the error shape above, so a client can validate every tool
result, `isError` results included. The whole `tools/list` result is also
committed as a snapshot, `docs/api/schemas/mcp-tools-v1.json`, with
`schema_version: 1`. Changing a tool name, description, input schema or output
schema changes the snapshot: regenerate it with `--update-snapshot` (below) and
review the diff. Each schema root is `type: object`. The published schemas leave extra fields
allowed: clients must ignore fields they do not know. A breaking change (removing
or retyping a field, or changing its meaning) comes with a new `schema_version`.
The contract test is stricter than the published schema: every property that a
real response carries must be declared, so an undeclared field fails the test.

## Operation format

`scene.propose` and `scene.apply` take the same `operations` array (1 to 64
items). Property values are **strings in the existing SANG scene grammar**,
not a second JSON value type system.

```json
[
  {
    "op": "add",
    "kind": "marker",
    "id": "spawn",
    "props": {
      "position": "(1.0, 0.0, 0.0)"
    }
  },
  {
    "op": "move_to",
    "id": "spawn",
    "x": 2.0,
    "y": 0.0,
    "z": 3.0
  },
  {
    "op": "set",
    "id": "spawn",
    "key": "label",
    "value": "\"north gate\""
  }
]
```

Supported top-level operations are `add`, `remove`, `move`, `move_to`
(`move-to` also accepted), `rotate`, `scale`, `duplicate`, `set`,
`set-block` (ambient/world only, like the CLI), `unset` and `rename`.
`add` requires `props`, which may be empty. `properties.<name>` and
`overrides.<child>.<prop>` use the same shared block helpers as the CLI.

Nested track/key editing is **not implemented**. Operations named for tracks
or keys, `track_id`, `key_id`, `parent_id`, `time`, and `add` of
`track`/`key` fail explicitly with `nested_edit_unsupported`. Shared nested
operations must exist before an editable timeline or MCP kinematic editing
can be added.

## Stateless proposal and explicit apply

A proposal argument set is:

```json
{
  "path": "scenes/street.scene",
  "base_hash": "<64 lowercase hex>",
  "operations": ["<operation objects>"]
}
```

The server verifies the current file hash, parses the base, applies the batch
through `sang.scene.ops.scene_apply_batch` and canonicalizes with `sang.scene.scene_write`.
Cinematic requirements are evaluated only for format 2; format 1 scenes keep
their existing semantics and return zero cinematic counts.
The result includes:

- `proposal_id`, `base_hash` and `candidate_hash`;
- the complete canonical `candidate`;
- `changed` (canonical semantic difference), `canonicalized` (base bytes differ from their canonical form), `valid` and `written: false`;
- `diff` with type `sang-scene-operations-v1` and the normalized operation
  array (a **semantic diff**, not a line diff). `diff.before` and `diff.after`
  count top-level `blocks`, `instances`, `lights` and `models` in the source
  and candidate documents, without expanding prefabs or loading extra assets.
  These are declaration counts, not draw calls or GPU costs;
- scene and cinematic counts/findings. Findings include cause and remedy but
  omit repair operations, so checking never becomes an automatic fix.

The proposal id is SHA-256 over a versioned domain separator, the canonical
absolute scene path, the base hash and the candidate hash. There is no
in-memory proposal store.

After a human reviews the candidate and diff, `scene.apply` repeats `path`,
`base_hash` and the **same** `operations`, plus `proposal_id` and
`confirm: true`. The server:

1. resolves the scene and acquires `<scene>.sang-mcp.lock`;
2. re-reads the base and rejects a hash mismatch as `stale_base`;
3. repeats the batch and recomputes the candidate and proposal id;
4. rejects any mismatch as `proposal_mismatch`;
5. refuses scene or cinematic errors as `invalid_candidate`;
6. writes with `std.sys.Fs.write_atomic` only if bytes changed;
7. re-reads and verifies the candidate hash before reporting `verified: true`.

A proposal therefore survives a server restart. Replaying an already applied
request fails on the new base hash instead of writing twice. Changing the
batch, path or base invalidates the handle. A concurrent human edit is
preserved and reported rather than overwritten.

## Roots and security limits

- Only portable **relative `.scene` paths** are accepted. Absolute paths,
  backslashes, empty/`.`/`..` segments, NUL and other file types are refused.
- Paths are resolved beneath the canonical root. Symlink escape is refused,
  final-component reads use `read_regular_bounded_nofollow`, and the resolved
  path is checked again after reading. Model `path` and track/key `file`
  references go through the same lexical and symbolic-link preflight before
  `scene_check`/`cine_check`; a missing asset inside the root remains a normal
  diagnostic instead of becoming a path error.
- Read, check and propose do not write scene bytes or mtime. There is no
  auto-fix and no implicit apply from any read-only tool. The opt-in `preview`
  argument of `scene.propose` writes comparison images under the system temp
  dir only (see [Render preview](#render-preview-opt-in)); the scene file
  itself stays byte-identical.
- The sidecar lock coordinates cooperating `sang_mcp` processes. It is **not
  an OS sandbox** and cannot stop a non-cooperating writer from racing between
  the final check and rename. The lock file can remain beside the scene. This
  limitation is explicit rather than claiming compare-and-swap against every
  local process.
- `confirm: true` is the caller's assertion of explicit review. The server
  cannot prove a human identity; the MCP host must show the candidate and diff
  and gate the call. Clients should treat `scene.apply` as destructive and
  should not retry it blindly.
- No network transport, authentication, resources, prompts, asset import,
  interactive editor control or ACP adapter is included in 0.1.0. The only
  rendering is the opt-in [render preview](#render-preview-opt-in) of
  `scene.propose`, through the shared headless scene render path.

## Verification

```sh
./scripts/blood check
./scripts/blood test --release sang_mcp
./scripts/blood lint sang_mcp
./scripts/blood build sang_mcp.main --release -o out/sang-mcp
```

Blood 0.0.30 cannot create a symbolic link on Windows: `std.os.symlink` fails
with `ENOSYS` there, whatever the rights (this is not error 1314). The two
`symlink` tests therefore read a fixture that the Windows CI job creates with
PowerShell (`New-Item -ItemType SymbolicLink`) and names in
`SANG_MCP_LINK_FIXTURE`. Each test fails when its link is missing; none is
skipped. POSIX hosts create their own links in a temporary directory.
On Windows, `blood test --release sang_mcp --skip-tag symlink` runs the portable
subset only: it excludes two tests and is not a full pass. The symlink tests
need the fixture from the "Prepare MCP symlink fixture" step of
`.github/workflows/windows.yml`, which needs an elevated shell or Developer Mode.

The package tests cover modern discovery and metadata, legacy initialize,
deterministic tool order, malformed JSON, SHA-256/proposal handles, rooted
read/check with unchanged bytes and mtime, symlink/traversal refusal,
asset path/symlink escape, stateless propose/apply across fresh servers, stale replay, confirmation,
batch mismatch, nested refusal, concurrent edits, invalid candidates, rate
limiting, direct `SceneOp` equivalence, grouped undo/redo, format 1/2
comments, format 1 propose/apply without format 2 cine requirements and deterministic `cine_eval_at`/`cine_state_same`. Real stdio smoke
tests also exercise two separate processes and validate that every stdout
line is JSON. `scripts/verify` now includes `sang_editor` and `sang_mcp`
tests/lints, both release builds and a modern discover probe.

### Contract test

`scripts/mcp_contracts.py` drives the real binaries over stdio. It needs no GPU
and runs on Linux and Windows in `.github/workflows/contracts.yml`:

```sh
./scripts/blood build sang_cli.main --release -o out/sang
./scripts/blood build sang_mcp.main --release -o out/sang-mcp
python3 scripts/mcp_contracts.py --sang out/sang --sang-mcp out/sang-mcp
```

It exports Street into a new directory under `out/mcp-contracts` and then runs
read, check, propose and apply through stdio. Apply is refused without
`confirm`, refused for a foreign proposal id, and only then writes; the written
bytes are re-read and must match the candidate. A replay of an applied proposal
and a propose on an old base are refused as `stale_base`. The preview is the
semantic diff of `scene.propose`, and an image preview. When a wgpu adapter
exists (hardware or software, for example WARP on Windows), the candidate is
written into an isolated copy and `sang scene render` renders it next to the
original, in a headless surface; the two PNGs are checked (signature, chunk
CRCs, size) and must differ, and the original export must stay unchanged. The
render step runs in `--render auto` mode by default: without an adapter it
prints `NOT RUN` with the reason, which is never counted as passed. `--render
require` makes the preview mandatory; the Windows job in `windows.yml` uses it.

The script also checks that each `examples/scenes/broken` file returns its
expected rule through `scene.check`. Those files refer to assets with `../../../`,
which MCP refuses by design, so the script copies each one into a fresh root
without those segments (a path rewrite of the same kind as the scene export's).
A negative control checks that the original paths are still refused under the
repository root (`asset_path_outside_root`).

Finally it compares `tools/list` with the snapshot and validates every real tool
result (success and error) against its `outputSchema`. After an intended
contract change, rerun with `--update-snapshot`.
