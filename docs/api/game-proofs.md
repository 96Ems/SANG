# Game proofs

Deterministic game proofs (package `sang.proofs`, folder `sang/proofs/`,
namespace `sang.proofs`, caps `[.Fs]`, deps `sang.collision`, `sang.nav.grid`,
`sang.core.time`; 34 tests): per-step fingerprints, replay
logs and comparison, crash replays with minimization, prefix exploration, and a
traversal bot.
CPU-only: no GPU, no window, no clock. See [the design](../design/game-proofs.md).

## Fingerprints — `replay.blood`

A game hashes its state after each fixed tick and chains the hashes; same seed
+ same inputs give the same chain on the same build and platform. Cross-platform
bit-exactness is not claimed. Hash raw bits (f32 via to_bits), never rounded
values, in a fixed field order.

| Item | Signature |
|---|---|
| `ProofHasher` | FNV-1a 64 hasher over state fields |
| `proof_hasher_new` | `fn () -> ProofHasher` |
| `proof_hash_u64` | `fn (mut h: ProofHasher, v: u64)`, in place |
| `proof_hash_f32` | `fn (mut h: ProofHasher, v: f32)`, on raw bits |
| `proof_hash_bool` | `fn (mut h: ProofHasher, v: bool)`, in place |
| `proof_hash_bytes` | `fn (mut h: ProofHasher, bytes: [u8])`, in place |
| `proof_hasher_value` | `fn (h: ProofHasher) -> u64` |
| `ProofChain` | rolling chain: `pub tick: u64` + priv hash |
| `proof_chain_new` | `fn (seed: u64) -> ProofChain` |
| `proof_chain_step` | `fn (mut c: ProofChain, state_hash: u64) -> u64`, per-step fingerprint |
| `proof_chain_hash` | `fn (c: ProofChain) -> u64`, current chain hash |
| `proof_first_divergence` | `fn (a: [u64], b: [u64]) -> Option<u64>`, first differing tick; a length difference diverges at the shorter length |

```
let chain = proof_chain_new(seed)
let fingerprints: Vec<u64> = []
// after each fixed tick, hashed by the game:
fingerprints.push(proof_chain_step(mut chain, game_state_hash(state)))
// compare two runs:
let divergence = proof_first_divergence(run_a.view_of(), run_b.view_of())
```

## Replay logs — `replay.blood`

One u32 input word per tick (tick = index); the word meaning is game-defined.
The base-engine word mapping lives with the engine in `examples/minimal`.

| Item | Signature |
|---|---|
| `REPLAY_FORMAT` | `const u32 = 1` file format version |
| `REPLAY_MAX_BYTES` | `const u64` read bound (64 MiB) |
| `ReplayError` | enum: BadMagic, Truncated, BadLength, Corrupt, BadFormat |
| `ReplayLog` | `{ pub seed: u64, pub inputs: Vec<u32> }` |
| `replay_new` | `fn (seed: u64) -> ReplayLog` |
| `replay_push` | `fn (mut log: ReplayLog, input: u32)`, in place |
| `replay_len` | `fn (log: ReplayLog) -> u64` |
| `replay_input` | `fn (log: ReplayLog, tick: u64) -> Option<u32>` |
| `replay_encode` | `fn (log: ReplayLog) -> Vec<u8>` envelope + payload |
| `replay_decode` | `fn (bytes: Bytes) -> ReplayLog fails { ReplayError }` |
| `replay_write` | `fn (path: str, log: ReplayLog) needs { Fs } fails { IoError }` |
| `replay_read` | `fn (path: str) -> ReplayLog needs { Fs } fails { IoError, ReplayError }` |
| `replay_run<S: std.Storable, I: std.Storable>` | `fn (log: ReplayLog, move initial: S, map: fn(u32) -> I, step: fn(move S, move I) -> S, hash: fn(S) -> u64) -> (S, Vec<u64>)` |
| `replay_run_words<S: std.Storable>` | `fn (log: ReplayLog, move initial: S, step: fn(move S, move u32) -> S, hash: fn(S) -> u64) -> (S, Vec<u64>)`, identity word map |

File layout: magic 8 (`SANGRPLY`) + format u32 + flags u32 + payload length u64
+ FNV-1a 64 + payload (seed u64 + count u64 + count words u32, little-endian).
Writes go through `std.sys.Fs.write` (atomic replace); reads are bounded and
checksum-verified.

```
let log = replay_new(seed)
replay_push(mut log, word)      // one word per tick, during the run
replay_write(path, log)?
let back = replay_read(path)?
let init = initial_state
let (final_state, fingerprints) = replay_run(back, move init, map_word, step_tick, hash_state)
```

## Crash replays — `replay.blood`

When a run fails, capture the log up to the failing tick with
`replay_prefix`, then minimize it with a caller-driven delta debugging
session: the caller re-runs each candidate and reports whether the same
failure still occurs.

| Item | Signature |
|---|---|
| `replay_prefix` | `fn (log: ReplayLog, ticks: u64) -> ReplayLog` first ticks, same seed |
| `MinimizeSession` | delta debugging state over contiguous chunks |
| `minimize_begin` | `fn (move log: ReplayLog, idle: u32) -> MinimizeSession` |
| `minimize_candidate` | `fn (s: MinimizeSession) -> Option<ReplayLog>` phase 1: next chunk of the non-idle inputs set to idle; phase 2: next chunk removed |
| `minimize_feedback` | `fn (mut s: MinimizeSession, still_fails: bool)` in place |
| `minimize_done` | `fn (s: MinimizeSession) -> bool` |
| `minimize_result` | `fn (move s: MinimizeSession) -> ReplayLog` shortest log found |

```
let captured = replay_prefix(log, failing_tick)
let session = minimize_begin(move captured, idle)
while !minimize_done(session) {
    let candidate = minimize_candidate(session) ?? replay_new(0u64)
    let still_fails = run_and_check(candidate)   // the caller re-runs it
    minimize_feedback(mut session, still_fails)
}
let shortest = minimize_result(move session)
```

The session runs one algorithm in two phases, one candidate at a time. Phase 1
idles chunks of the non-idle inputs: the log keeps its length and every tick stays
where it is. Phase 2 removes chunks of the whole log, as delta debugging does: later
inputs shift. Each candidate is replayed by the caller before the session accepts it,
so a shifted candidate is kept only if it still reproduces the failure. A log with no
non-idle input goes straight to phase 2. The result is minimal for those chunk moves,
not a global minimum.

## Prefix exploration — `explore.blood`

A light Go-Explore search (idea of Ecoffet et al., "First return, then explore",
arXiv:1901.10995; no code taken). The archive keeps one entry per cell, a key the
game defines from its state, with the replay log that reaches it. Each expansion
replays the least visited entry's log, appends a burst of input words drawn from
`ProofHasher` over (seed, run, index), and archives the new end cell. The search
stops when `goal` holds at the end of a replay, or when `max_runs` replays are
spent.

| Item | Signature |
|---|---|
| `ExploreConfig` | `{ seed: u64, alphabet: u32, burst: u64, max_runs: u64, max_cells: u64 }` |
| `explore_run` | `fn<S: Storable + Clone, I: Storable>(cfg, move initial: S, map, step, hash, cell: fn(S) -> u64, goal: fn(S) -> bool, progress: fn(S) -> u64) -> ExploreResult` |
| `ExploreResult` | `Reached { log, runs, cells }` or `NotReachedInBudget { frontier, runs, cells }` |

`map`, `step` and `hash` are the `replay_run` contract. `goal` should latch (stay
true once reached), because a burst can run past the goal. `progress` ranks the
`frontier`: the log that reaches the largest progress, for diagnosis.

The outcome is about this budget only. `NotReachedInBudget` never says a state is
impossible. Words come from a hash, so the same config and game give the same
archive and the same result, bit for bit, on one build and platform. Cells are
compared exactly: a coarser key merges distinct states and can hide a path.

The demo is `examples/proofs/door.blood`: a 7 by 3 level with a door and a lever.
`proofs --door broken` reports not reached and a minimal replay that pushes the closed door and is refused (the lever is behind it). `proofs --door fixed` moves
the lever in front of the door, reaches the goal, and the replay replays bit for
bit after an encode and decode round trip. One JSON object on stdout, exit 0 when
the report is as expected, 4 otherwise, 2 on usage error.

## Traversal bot — `walk_bot.blood`

A bot walks a `CollisionWorld` along the deterministic navgrid A* path,
one quantized input word per tick. `walk_apply_input` is the single
movement path shared by bot mode and replay mode, so a replay re-derives
the exact same positions from the log alone.

| Item | Signature |
|---|---|
| `WALK_INPUT_N`, `WALK_INPUT_S`, `WALK_INPUT_W`, `WALK_INPUT_E` | `const u32` direction bits (1/2/4/8), diagonals combine, 0 = idle |
| `WALK_STUCK_WINDOW` | `const u64 = 45` ticks without progress before stuck |
| `WALK_PROGRESS_FRACTION` | `const f32 = 0.25` share of the expected step a tick must gain to count as progress |
| `WalkStep` | `{ pub input: u32, pub done: bool, pub stuck: bool }` |
| `WalkBot` | planned waypoints + stuck window; radius = arrival distance |
| `walk_bot_new` | `fn (radius: f32) -> WalkBot` |
| `walk_bot_plan` | `fn (mut bot: WalkBot, grid: NavGrid, from_x: f32, from_z: f32, to_x: f32, to_z: f32) -> bool` reached |
| `walk_bot_step` | `fn (mut bot: WalkBot, x: f32, z: f32, speed: f32) -> WalkStep` |
| `walk_dir_vector` | `fn (input: u32) -> (f32, f32)` normalized direction |
| `walk_apply_input` | `fn (world: CollisionWorld, x: f32, z: f32, input: u32, speed: f32, radius: f32) -> (f32, f32)` |
| `walk_bot_advance` | `fn (mut bot: WalkBot, world: CollisionWorld, x: f32, z: f32, speed: f32) -> (f32, f32, WalkStep)` |

```
let bot = walk_bot_new(radius)
let reached = walk_bot_plan(mut bot, grid, from_x, from_z, to_x, to_z)
while !done && !stuck {
    let adv = walk_bot_advance(mut bot, world, x, z, speed)
    x = adv.0
    z = adv.1
    replay_push(mut log, adv.2.input)
    done = adv.2.done
    stuck = adv.2.stuck
}
```

Each tick the bot picks one of the eight XZ directions whose one-radius step ends nearest the segment between two waypoints (a dead zone of `WALK_LANE_EPS` keeps it on the lane). A blocked diagonal is not corrected by the bot: `walk_apply_input` moves it as the physics layer allows.

`stuck` is sticky. It is set when the distance to the current waypoint has not dropped by `WALK_PROGRESS_FRACTION` of the expected step (`speed * FIXED_DT`) for `WALK_STUCK_WINDOW` ticks; an oscillation is reported too, at any speed. A bot without a plan reports `stuck`, never `done`.

Advice to the caller, not done by the bot: on `stuck`, replan from the stop position with `walk_bot_plan` (the bot keeps the waypoints of the last plan until then). A wall that appears after planning (grid and world
disagree) makes the bot push, stop progressing, and report stuck: the log
up to that tick is the replay that shows the problem.

## Base-engine adapter — `examples/minimal`

The adapter that replays a log over the base `minimal.EngineState`
(`engine_state_hash`, `replay_input_default`, `EngineReplay`, `replay_run_engine`)
lives with the engine it adapts, in `examples/minimal/engine_replay.blood`,
not in this package: `sang.proofs` stays free of any game dependency.
Its tests, including fingerprints pinned to their pre-move values, are in
`examples/minimal/engine_replay_tests.blood`.

## Game host — `game_host.blood`

The shared business logic behind the `game.*` tools (the CLI `sang game ...`
commands and the MCP `game.run`, `game.step`, `game.observe`, `game.assert`,
`game.replay` tools). A session is a replay log plus metadata; the state is
re-derived by replaying the log through the game spec, so both facades share
one implementation: no second replay system, no new protocol. A game
registers by implementing `GameSpec` with one pub function in its own
package; the facades only look the spec up by name.

| Item | Signature |
|---|---|
| `GameSpec` | `{ name, build, default_seed, inputs, idle_word, max_ticks, run: fn(move ReplayLog) -> GameRun }` |
| `GameInput` | `{ name, word, idle }`: one named input, its replay word and whether it is the idle word |
| `GameRun` | plain-data outcome of replaying one log: `tick`, `words`, `status`, `terminal`, `fingerprint`, `chain` (one `proof_chain_step` per word), `facts`, `events`, `objectives` |
| `GameSession` | `{ id, game, build, seed, log, event_cursor, created_ms, last_ms, run }` |
| `game_session_new(spec, id, seed, now_ms)` | an empty log at `seed`, re-derived through `run` |
| `game_session_step(s, spec, names, now_ms)` | validates every name first, appends one word per tick (refuses past `max_ticks`), re-derives the run |
| `game_session_observe(s, spec)` | the current run plus the events since the last call; the cursor advances |
| `game_session_assert(s, spec, cond)` | `GameCondition { fact, op, value }` with op in `eq ne lt le gt ge`; numeric operators parse unsigned integers; built-in facts: `status`, `tick`, `words`, `fingerprint`, `terminal` |
| `game_session_export(s, spec)` | `replay_encode` of the session log |
| `game_session_replay(s, spec, hex, minimize, cond)` | decodes an optional hex replay (the seed must match the session), re-runs it, compares the chains with `proof_first_divergence`, and optionally minimizes with `minimize_*` (predicate: the assert expression, or the session final status and terminal) and verifies the encode/decode round trip |
| `game_sessions_prune(sessions, now_ms, max, ttl_ms)` | frees expired sessions and enforces the count bound, oldest first; returns kept sessions and freed ids |
| `GameHostError` | typed refusals; `game_error_info` maps each variant to `{ kind, message, remedy, target, next_action }` |
| `GAME_MAX_SESSIONS`, `GAME_SESSION_TTL_MS` | the shared bounds: 8 concurrent sessions, 10 minutes |

`run` must be pure, deterministic and infallible: a game that cannot start
reports an error status in the `GameRun` instead of failing. Events carry
their tick. A game whose rules drain its event queue every tick (such as
`waves`) keeps a per-tick emitted buffer that is not folded into the state
hash, because it never influences the future — the same rationale as the
`EventQueue` head cursor.

### Registered games: inputs, goals, end states, events, statuses

**waves** (examples/waves/waves.blood, build waves-1, 600 ticks max):
- Inputs: fire (shoot the incoming enemy), wait (hold position, the idle word), restart (restart after a defeat).
- Goal: survive three waves by firing before each enemy reaches the base.
- End states: victory (all waves cleared, terminal), defeat (base health reaches 0, terminal). playing is the transient non-terminal status. After a terminal status the run freezes: further inputs are recorded in the log but do not change the state.
- Facts: wave (current wave number), base_health, enemies.
- Statuses enumerated: playing, victory, defeat.

**door-broken** / **door-fixed** (examples/proofs/door.blood, door_game_spec(fixed), build door-1, 200 ticks max):
- Inputs: idle, north, south, east, west, act (pull the lever or push the door).
- Goal: reach the goal cell. In door-fixed the lever is in front of the door and act opens the way; in door-broken the lever sits behind the door and every route to the goal is blocked.
- End states: reached (goal cell entered, terminal). running is the normal transient status. blocked is a **transient** status: it appears when the mover pushes the closed door without having pulled the lever (refused && !lever). It is not terminal — the mover can back off and try another route. In door-broken no route exists, so blocked recurs until the tick bound; in door-fixed pulling the lever first clears it. The door-broken end state is therefore the tick bound (200 ticks) with status blocked or running, never reached.
- Facts: x, y, lever, done, refused, level (broken/fixed).
- Statuses enumerated: running, blocked (transient), reached (terminal).
- Event kinds (game-defined kind numbers in GameEventRecord): DOOR_EV_REFUSED (door pushed while closed), DOOR_EV_LEVER (lever pulled), DOOR_EV_GOAL (goal reached). See examples/proofs/door.blood for the numeric values.

**Event kinds and objectives.** GameEventRecord.kind is a game-defined u32; the game documents its meaning next to its GameSpec implementation. GameObjectiveView carries { id, status } where id is the game-defined objective number and status is a word such as pending, done or failed; the game documents the objective names and their possible statuses next to its spec. The built-in run status field is separate from objective statuses: it is the game-level outcome word (playing/victory/defeat for waves, running/blocked/reached for door).

### Registering a new game: the exact files to touch

Blood has no runtime registry: each facade looks the spec up by name through an if-chain. Adding a game means touching all of these:

1. The game package: implement GameSpec with one pub fn <game>_game_spec() -> sang.proofs.GameSpec (see examples/proofs/door.blood door_game_spec for the pattern). Add the package to workspace.blood members and to scripts/ci-packages.tsv (see docs/CI.md).
2. mcp/game_tools.blood: add one line to mcp_game_spec (the if-chain) and one name to mcp_game_names.
3. cli/game_commands.blood: add one line to cli_game_spec (the if-chain) and one name to cli_game_names.
4. mcp/tools.blood: the MCP_TOOLS_JSON schema lists the valid game names in the game.run input schema description; update it.
5. docs/api/game-proofs.md: add the game to the registered-games section above (inputs, goal, end states, statuses, event kinds).
6. docs/api/index.md and docs/PACKAGES.md: add the package row if the package is new.
7. Tests: add a smoke test in the game package (*_tests.blood) and extend cli/game_tests.blood and mcp/game_tests.blood if the game needs facade-level coverage.

A single shared table is not possible in Blood 0.0.30: there is no reflection or runtime registration, and the MCP and CLI facades are separate packages that both depend on sang.proofs but not on each other. The if-chains in step 2 and 3 are the registration mechanism; this list is the checklist to keep them in sync.

### Registered games and facades

- `waves` (`examples/waves/waves.blood`, `waves_game_spec()`): inputs
  `fire`/`wait`/`restart`, build `waves-1`, 600 ticks max. Its old
  command-line demo builds as `waves_cli.main` (package
  `examples/waves_cli`, a ten-line program main that provides `std.sys.Host` and calls
  `waves_cli_main`): `./scripts/blood build waves_cli.main --release -o out/waves_cli`
  then `env -u LD_LIBRARY_PATH ./out/waves_cli [F|W|R ...]`; the
  `game.*` tools drive waves directly too.
- `door-broken` / `door-fixed` (`examples/proofs/door.blood`,
  `door_game_spec(fixed)`): inputs `idle`/`north`/`south`/`east`/`west`/`act`,
  build `door-1`, 200 ticks max; the broken lever sits behind the door,
  the fixed one is reachable.
- `game_session_restore(spec, id, log, event_cursor, created_ms, last_ms)` rebuilds
  a persisted session: the run is re-derived from the log through the spec,
  never trusted from storage. The CLI facade persists one JSON file per
  session under `--dir` (metadata plus the hex-encoded log) and restores
  through it on every command; the MCP facade keeps sessions in the server
  state and prunes them with `game_sessions_prune`.
- Facade registries: `mcp_game_spec` (`mcp/game_tools.blood`) and
  `cli_game_spec` (`cli/game_commands.blood`) map the registered names to
  specs; adding a game means implementing `GameSpec` in its package and
  adding one registry line per facade.
- Proof: `scripts/mcp_contracts.py` drives the real `sang_mcp` stdio server
  and the real `sang` CLI through a full session (start, play to defeat,
  observe, assert, export, minimize, replay with the same fingerprint) and
  validates every real result against the published schemas; transcripts are
  written under the `--work` directory.

### Plain-data records and helpers

| Item | Signature |
|---|---|
| `GameFact` | `{ name, value }`: one flattened state fact |
| `GameEventRecord` | `{ tick, kind, source, target, value }`: one emitted event with its tick; `kind` is game-defined |
| `GameObjectiveView` | `{ id, status }`: one objective with its status word |
| `GameObserve` | what `game_session_observe` returns: `tick`, `words`, `status`, `terminal`, `fingerprint`, `facts`, `objectives`, `events` |
| `GameAssertResult` | `{ ok, fact, op, expected, obtained, tick }`: the typed result of `game_session_assert` |
| `GameMinimized` | `{ hex, ticks, inputs, fingerprint, status, reproduces, bit_exact, first_divergence }`: the minimized replay and its verification |
| `GameReplayResult` | `{ exported_hex, exported_bytes, replay_fingerprint, chain_match, first_divergence, minimized }` |
| `GameErrorInfo` | `{ kind, message, remedy, target, next_action }`: the flat refusal both facades serialize |
| `game_input_word(spec, name)` | the replay word of a named input, or `.None` when the name is unknown |
| `game_input_names(spec)` | the valid input names, comma-separated, for remedies |
| `game_word_name(spec, word)` | the input name of a replay word |
| `game_fact_value(run, fact)` | the string value of a fact (built-ins plus the run facts), or `.None` |
| `game_fact_names(run)` | the valid fact names, comma-separated |
| `game_condition_eval(cond, run)` | evaluates a `GameCondition` against a run; the minimizer predicate |
| `game_hex_encode(bytes)` / `game_hex_decode(text)` | lowercase hex codec for replay bytes; decode returns `.None` on non-hex input |
| `game_session_check(spec, s)` | refuses a session whose game or build does not match the spec |
| `game_session_find(sessions, id)` | the index of a session by id, or `.None` |
| `game_session_take(sessions, id)` | removes the session and returns it, so a facade can mutate it and put it back |
| `game_session_put(sessions, s)` | replaces the stored session with the same id, or appends it |
