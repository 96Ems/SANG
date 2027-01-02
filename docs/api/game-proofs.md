# Game proofs

Deterministic game proofs (package `sang.proofs`, folder `sang/proofs/`,
namespace `sang.proofs`, caps `[.Fs]`, deps `sang.collision`, `sang.nav.grid`,
`sang.core.time`; 42 tests): per-step fingerprints, replay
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

## Crash reports - crash_report.blood

Blood has no native crash handler, so crash reports cover typed errors raised
to the root and brutal ends (trap, kill). Inputs and the readable journal are
written along the way; a clean end writes a marker. The next launch detects a
missing clean marker with crash_prior_brutal_end, which accepts either an
input file or a journal as evidence of the interrupted session. The marker of
a running session carries the writer's process id (`running <pid>`): a launch
that finds the marker of a still-living process answers false instead of
reporting a false brutal end (liveness is read from /proc on Linux; without
/proc the historical behavior is kept), and a clean end leaves another
process's running marker untouched. Known limits: two programs sharing one
folder still share one marker file, one session inputs.bin and one journal,
so one program's brutal end can be masked by the other's clean end, a report
written while another program runs can hold an interleaved input stream that
C refuses (crash_incomplete) instead of concluding, and a reused pid can hide
a brutal end (never invent one).

| Item | Signature |
|---|---|
| CrashJournal | bounded readable tail: 64 lines, 200 bytes per line, 16 KiB total, UTF-8-safe truncation |
| crash_journal_new | fn (cap_lines: u64) -> CrashJournal |
| crash_journal_push | fn (mut j: CrashJournal, line: [u8]) |
| crash_journal_push_file | push, then atomic rewrite every CRASH_JOURNAL_FLUSH_EVERY (8) lines or on the first push |
| crash_journal_flush_file | write the bounded tail and its truncation metadata |
| crash_journal_bytes / crash_journal_read_file | journal bytes in memory / bounded read of the file |
| crash_journal_read_truncated | read the persisted truncation flag; missing or unknown metadata is conservatively true |
| crash_session_begin / crash_session_end_clean | mark the session running (marker `running <pid>` with the writer process id) / clean in dir; the clean end leaves another process's running marker untouched |
| crash_prior_brutal_end | fn (dir: str) -> bool: inputs or journal present without the clean marker; a `running <pid>` marker of a still-living process answers false (liveness read from /proc on Linux; without /proc the historical behavior is kept) |
| CrashReport | game, versions, build, system, GPU, process error, expected replay_error, cause, seed, origin step and fingerprint, journal, replay, and the three truncation flags |
| crash_report_write | write a new `report-<n>` folder (absolute report number `n`, created exclusively so two programs never share one; an unreadable or truncated `counter.bin` is rebuilt from the folders on disk): report.txt, report.bin (format 3) and the separate inputs.bin |
| CrashFailure | callback outcome: error, step, fingerprint, optional first_divergence, and incomplete |
| CrashReproduce | NoReport, UnreadableReport, IncompleteReplay, SameErrorAtSameStep { step, fingerprint }, DivergedAt { step } |
| crash_reproduce | re-run the newest report folder on disk's inputs.bin and compare the callback with the origin metadata, so a lost counter never hides present reports; zero fingerprints are compared, never skipped |

Bounds: CRASH_MAX_REPORTS (8 report folders kept, the newest; older ones are removed), CRASH_JOURNAL_MAX_LINES (64 lines),
CRASH_JOURNAL_MAX_LINE_BYTES (200 bytes), CRASH_JOURNAL_MAX_BYTES (16
KiB), CRASH_REPLAY_MAX_BYTES (1 MiB), and CRASH_REPORT_MAX_BYTES (64 KiB).
CRASH_JOURNAL_FLUSH_EVERY (8) bounds grouped journal writes, so a brutal end
can lose the last 7 readable lines. Report folders are created exclusively
and numbered absolutely: two programs writing at the same time never share a
folder, and a folder that already exists (a concurrent writer) is skipped for
the next number. `counter.bin` is only a hint: when it is missing, unreadable
or shorter than one u64, the next report number is rebuilt from the report
folders on disk, and `crash_reproduce` reads the newest folder on disk, so a
truncated counter neither crashes nor hides present reports. Known limit: the
report number is bounded by 64 exclusive-creation attempts per write. The complete input stream is separate:
waves appends one grouped record per command after computing its origin state
fingerprint, never a whole-file rewrite. At most the in-flight command or one
partial final record can be lost. A partial tail is accepted at the last
complete record and flagged replay_truncated=1; an over-bound stream is
flagged replay_incomplete=1 and C refuses to conclude.

CRASH_BLOOD_VERSION is the Blood toolchain version written as
blood_version. crash_engine_version() answers the SANG version and commit
from engine-version.txt or .git, or sang@unknown when neither is readable.
Report text also carries seed, error, replay_error, cause, step, fingerprint,
journal_truncated, replay_truncated, and replay_incomplete. The process error
of a killed run is brutal_end, not clean; replay_error=clean records the
outcome expected from its inputs.

The waves input header records the seed, build and initial fingerprint. Each
command record carries its ordinal, input word, origin state fingerprint and
a chained history fingerprint. An L record carries the verified save payload,
so replay starts from that checkpoint without reading the save file again.
Removed, added or changed commands are reported at the first divergent step.
No personal data is read or written: no environment variable, user name, home
path or host name, and the package has no network capability. The real-disk
cost measurement accompanying this change is recorded in docs/CHANGELOG.md.
Real user: the waves_cli program (waves_cli_main in examples/waves), whose C
command prints the replayed step and fingerprint on success.
## Game host — `game_host.blood`

The shared business logic behind the `game.*` tools (the CLI `sang game ...`
commands and the MCP `game.list`, `game.run`, `game.step`, `game.observe`,
`game.assert`, `game.replay` tools). A session is a replay log plus metadata;
the state is re-derived by replaying the log through the game spec, so both
facades share one implementation: no second replay system, no new protocol.
A game registers by implementing `GameSpec` with one pub function in its own
package and one line in the single registry table (the `game_catalog`
package, `examples/game_catalog`); the facades only look the spec up
by name. `GameSpec` also carries the description data the responses expose:
the goal, the input descriptions, and the legends of statuses, event kinds,
objectives, facts and end reasons, so a player that sees only the responses
understands what every number means.

| Item | Signature |
|---|---|
| `GameSpec` | `{ name, build, default_seed, goal, inputs, idle_word, max_ticks, statuses, event_kinds, objective_infos, fact_infos, end_reasons, run: fn(move ReplayLog) -> GameRun }` |
| `GameInput` | `{ name, word, idle, description }`: one named input, its replay word, whether it is the idle word, and its one-line description |
| `GameStatusInfo` | `{ name, terminal, description }`: one possible run status in the legend |
| `GameEventKindInfo` | `{ kind, name, description }`: one event kind in the legend |
| `GameObjectiveInfo` | `{ id, name, description }`: one objective in the legend |
| `GameFactInfo` | `{ name, description }`: one fact in the legend |
| `GameEndReasonInfo` | `{ status, code, text }`: the end reason of one terminal status |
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

The host reserves the status name `tick_limit`: `game_derive_run` ends any
non-terminal run at the `max_ticks` word bound with it, so a session that
stalls reaches an explicit end instead of refusing every further step. Every
derived run (new, restore, step, replay, minimization) goes through
`game_derive_run`, so the facades agree bit for bit. Games declare
`tick_limit` in their `statuses` and `end_reasons` legends like any other
status; the catalog test fails a registered game that does not.

### Registered games: inputs, goals, end states, events, statuses

**waves** (examples/waves/waves.blood + examples/waves/waves_legends.blood, build waves-1, 600 words max):
- Inputs: fire, wait (the idle word), restart, each with a one-line description in the spec.
- Goal (spec `goal`): survive three waves by shooting each enemy before it reaches the base.
- End states: victory (end reason `all_waves_cleared`, terminal), defeat (end reason `base_destroyed`, terminal), id_exhausted (end reason `id_space_exhausted`, terminal), error (end reason `init_failed`, terminal, unreachable with the static prefab data). playing is the transient non-terminal status. After a terminal status the run freezes: further inputs are recorded in the log but do not change the state. A session stalled at the 600-word bound ends with the host status `tick_limit` (end reason `tick_limit`).
- Facts: wave, base_health, enemies, player_id, base_id, id_error (plus the host built-ins status, tick, words, fingerprint, terminal), each described in the spec `fact_infos`.
- Statuses legend: playing, victory, defeat, id_exhausted, error, tick_limit, each with a terminal flag and a description.
- Event kinds legend: wave_started, enemy_killed, base_hit, wave_cleared, victory, defeat (kinds 1-6).
- Objectives legend: defend_base, clear_wave_1, clear_wave_2, clear_wave_3. The ids come from a fresh initial state (the id book is deterministic) and the run emits those same ids for the whole log, restarts included: a restart issues fresh internal ids (sang.game never reuses one within a history), but the player-facing views keep their numbers so the legend stays valid.

**door-broken** / **door-fixed** (examples/proofs/door.blood, door_game_spec(fixed), build door-1, 200 words max):
- Inputs: idle, north, south, east, west, act, each described in the spec.
- Goal: reach the goal cell. In door-fixed the lever is in front of the door and act opens the way; in door-broken the lever sits behind the door and every route to the goal is blocked (the spec `goal` says so in one sentence).
- End states: reached (end reason `goal_reached`, terminal). running is the normal transient status. blocked is a **transient** status: it appears when the mover pushes the closed door without having pulled the lever (refused && !lever), and its legend description says so. It is not terminal — the mover can back off and try another route. In door-broken no route exists, so blocked recurs until the word bound, where the host ends the session with `tick_limit` (end reason `tick_limit`): the door-broken end state is an explicit tick_limit end, never reached.
- Facts: x, y, lever, done, refused, level, each described in the spec.
- Statuses legend: running, blocked (transient), reached, tick_limit.
- Event kinds legend: door_refused, lever_pulled, goal_reached (kinds 1-3).
- Objectives legend: one objective, reach_goal (id 1), pending until the goal cell is entered, then done; door-broken never advances it.

**Legends are data in the spec.** `GameSpec.statuses`, `event_kinds`, `objective_infos`, `fact_infos` and `end_reasons` list everything a game can emit; `sang game list` (CLI) and `game.list` (MCP) publish them, and the run/step/observe responses name every event and objective from them, describe the status, and give the end reason code and phrase when the run is finished. The catalog test (`examples/game_catalog/game_catalog_tests.blood`) fails any registered game whose runs emit an event kind, objective, fact or status absent from its own legends, on varied plays (empty log, each input alone and repeated, cycled inputs, three seeds, the word bound). Objective status words (pending, done, failed) are the `sang.game` vocabulary, separate from the run status.

### Registering a new game: the exact files to touch

The single registry table lives in the `game_catalog` package
(`examples/game_catalog/game_catalog.blood`); both facades depend on it and
look specs up through it, so adding a game means touching all of these:

1. The game package: implement GameSpec with one pub fn <game>_game_spec() -> sang.proofs.GameSpec (see examples/proofs/door.blood door_game_spec for the pattern), with the goal, the input descriptions and the five legends filled in. Add the package to workspace.blood members and to scripts/ci-packages.tsv (see docs/CI.md) if it is new.
2. examples/game_catalog/game_catalog.blood: add one line to game_catalog_specs. That is the only registry edit; the MCP and CLI facades pick the game up through game_catalog_spec.
3. docs/api/game-proofs.md: add the game to the registered-games section above.
4. docs/api/index.md and docs/PACKAGES.md: add the package row if the package is new.
5. Tests: the catalog test covers the new game automatically (it iterates game_catalog_specs); add a smoke test in the game package (*_tests.blood) and extend cli/game_tests.blood and mcp/game_tests.blood if the game needs facade-level coverage.

A single shared table is possible in Blood 0.0.30: the catalog is an ordinary
workspace package that both facades depend on (the MCP server and the CLI
cannot depend on each other, but they can both depend on a third package).

### Registered games and facades

- `waves` (`examples/waves/waves.blood`, `waves_game_spec()`): inputs
  `fire`/`wait`/`restart`, build `waves-1`, 600 ticks max. Its old
  command-line demo builds as `waves_cli.main` (package
  `examples/waves_cli`, a ten-line program main that provides `std.sys.Host` and calls
  `waves_cli_main`): `./scripts/blood build waves_cli.main --release -o out/waves_cli`
  then `env -u LD_LIBRARY_PATH ./out/waves_cli [F|W|R|S|L|C ...]`; the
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
- Single registry: `game_catalog_specs` / `game_catalog_spec` /
  `game_catalog_names` (`examples/game_catalog/game_catalog.blood`) map the
  registered names to specs; the facades keep only thin private wrappers
  (`mcp_game_spec`, `cli_game_spec`) that delegate to it.
- `game.list` (MCP) and `sang game list [game]` (CLI): every registered game
  with its descriptions and bounds, plus the open sessions (id, game, tick,
  status) and the host session bounds; the optional game argument lists one
  game and refuses an unregistered name with unknown_game. Both facades write the game entries
  through the shared `game_write_spec_json` and the observations through
  `game_write_observe_json` (sang/proofs/game_host.blood), so the response
  shapes cannot drift.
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
| `GameStatusInfo` | `{ name, terminal, description }`: one run status in the spec legend |
| `GameEventKindInfo` | `{ kind, name, description }`: one event kind in the spec legend |
| `GameObjectiveInfo` | `{ id, name, description }`: one objective in the spec legend |
| `GameFactInfo` | `{ name, description }`: one fact in the spec legend |
| `GameEndReasonInfo` | `{ status, code, text }`: the end reason of one terminal status |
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
| `game_event_kind_name(spec, kind)` / `game_objective_name(spec, id)` / `game_status_description(spec, status)` | the legend name or description of an emitted number, or "" when undeclared |
| `game_end_reason(spec, status, terminal)` | the `GameEndReasonInfo` of a finished run, or `.None` |
| `game_is_builtin_fact(name)` | true for the five host built-in facts |
| `game_write_observe_json(writer, spec, obs)` / `game_write_spec_json(writer, spec)` | the shared JSON writers both facades use |
