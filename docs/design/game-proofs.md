# SANG Game Proofs — Design (step 2)

Status: design for lots 1-6 of the game-proofs branch. New modules
`sang/proofs/replay.blood` and `sang/proofs/walk_bot.blood` (namespace `sang.proofs`), new example
`examples/proofs` (package `proofs`). Proofs are CPU-side: no GPU, no window,
they run anywhere the simulation runs.

## Goals

1. **Per-step fingerprint.** A 64-bit hash of the simulation state after each
   fixed tick, chained so the final value covers the whole run. Same seed and
   same inputs must give the same chain.
2. **Replay comparison.** Two runs are compared fingerprint by fingerprint; any
   difference is reported at the first diverging tick, with both values.
3. **Crash delivered with its replay.** When a run fails, the input log up to
   the failure is captured, then minimized (delta debugging) to a shorter
   log that still reproduces the same failure. The failure arrives with the
   proof that triggers it.
4. **Traversal bot.** A bot walks a `CollisionWorld` along the deterministic
   navgrid A* path from spawn to goal, emitting one input word per tick into a
   replay log. When it cannot reach the goal, the level is reported NOT
   playable, with the shortest replay that shows the problem.
5. **A report readable by a human and an agent**: plain text on stdout by
   default, one JSON object with `--json`.

## Non-goals

- Cross-platform bit-exactness. Fingerprints prove bit-exact determinism on
  the same build and platform; cross-platform float determinism is not claimed.
- Rendering proofs (pixel comparison). Step 2 is simulation-only.
- New `sang` CLI verbs. `cli/` is owned by another workstream; the example
  binary carries the report and the exit codes.
- Branching (resume at tick T, compare variants): possible later because the
  simulation is bit-exact; not built in this step.

## Module sang/proofs/replay.blood

- `ProofHasher`: FNV-1a 64 over state fields (`proof_hash_u64`, `proof_hash_f32`
  on bits, `proof_hash_i32`, `proof_hash_bool`, `proof_hash_bytes`). Mutating
  helpers work in place (repo convention). A game hashes its own state fields;
  the engine provides `engine_state_hash` for the base `EngineState`.
- `ProofChain` + `proof_chain_new(seed)` + `proof_chain_step(chain, state_hash)`:
  advances the tick, mixes the state hash into the chain, returns the per-step
  fingerprint. Store the returned values in a `Vec<u64>` to compare runs.
- `proof_first_divergence(a: [u64], b: [u64]) -> Option<u64>`: first tick where
  two fingerprint vectors differ; a length difference diverges at the shorter
  length.
- `ReplayLog { seed, inputs: Vec<u32> }`: one u32 input word per tick, tick =
  index. `replay_new`, `replay_push`, `replay_len`, `replay_input`,
  `replay_prefix(log, ticks)` (capture helper).
- Replay file: same envelope family as saves (magic 8 + format u32 + flags u32 +
  payload length u64 + FNV-1a 64 + payload; payload = seed u64 + count u64 +
  count x u32 little-endian). `replay_encode` / `replay_decode` /
  `replay_write` / `replay_read`, `ReplayError` with named variants
  (BadMagic, Truncated, BadLength, Corrupt, BadFormat). Reads are bounded
  (REPLAY_MAX_BYTES). Writes go through `std.sys.Fs.write`; a replay is a proof
  artifact, not a save, so no .bak dance — corruption is detected on read.
- `replay_run_engine(log, initial: EngineState, map: fn(u32) -> Input)`:
  out-of-the-box determinism proof of the base engine tick; returns the final
  state and the per-step fingerprints. `replay_input_default` maps word bits
  0..5 to the `Input` variants.
- Minimization, caller-driven pure data (no closures needed):
  `MinimizeSession` + `minimize_begin(log, idle)` + `minimize_candidate(s)` +
  `minimize_feedback(s, still_fails)` + `minimize_result(s)`. Delta debugging
  over chunks of the non-idle inputs: a removed input is replaced by the idle
  input at its own tick, so later inputs never move; the idle tail is cut. The
  caller re-runs each candidate and reports whether the same failure still
  occurs; the session converges to a log where idling any remaining chunk no
  longer reproduces the failure.

## Module sang/proofs/walk_bot.blood

- Input words: `WALK_INPUT_N/S/W/E` bits (1/2/4/8), diagonals are bit
  combinations, 0 = idle. `walk_dir_vector(input)` gives the normalized
  direction; `walk_apply_input(world, x, z, input, speed, radius)` moves the
  character with `move_circle` by speed x FIXED_DT — the single movement path
  shared by bot mode and replay mode, so a replay re-derives the exact same
  positions from the log alone.
- `WalkBot` + `walk_bot_new(radius)` + `walk_bot_plan(bot, grid, from, to)`
  (nav_find_path; returns reached) + `walk_bot_step(bot, x, z) -> WalkStep`
  ({ input, done, stuck }). The bot quantizes the direction to the next
  waypoint into the input bits; `stuck` is sticky once the position has not
  progressed over WALK_STUCK_WINDOW ticks.
- `walk_bot_advance(bot, world, x, z, speed) -> (f32, f32, WalkStep)`:
  convenience combining step + movement for the example loop.

## Example examples/proofs

A small arena built from collision boxes only (no binary assets): spawn, a
corridor, a goal zone, a hazard cell that makes the game step fail with a typed
error, and a wall variant that blocks the goal. The binary runs the proofs and
prints the report:

1. bot run spawn -> goal, recording inputs and fingerprints;
2. replay of the log from the initial state: chains identical (deterministic);
3. one flipped input at tick K: first divergence reported at tick K;
4. bot run into the hazard: crash captured with its log, minimized, written to
   a file and re-read (round trip), shortest reproducing replay printed;
5. blocked-goal variant: bot cannot reach, level reported NOT playable with the
   shortest replay showing the stuck bot.

Exit codes mirror the `sang` command: 0 all proofs pass, 4 a proof failed,
2 usage error, 1 io/runtime error. `--json` emits one JSON object.

## Determinism contract

- The simulation advances only in fixed ticks; inputs are applied per tick from
  the log (or from the bot), never from wall-clock time.
- Fingerprints hash raw bits (f32 via to_bits), never rounded values.
- The bot is deterministic: same world + same start = same input log.
- Claimed: same build + same platform + same seed + same inputs = same chain.
  Not claimed: cross-platform bit-exactness, wall-clock-dependent behavior.

## Limits

- ddmin minimizes over chunks of non-idle inputs (single chunks); the result is
  minimal for that neighborhood, not a global minimum. Kept inputs keep their
  ticks, so the replay length is the tick of the last kept input plus one.
- The bot moves on the XZ plane with 8 quantized directions; no jumping, no
  doors, no dynamic obstacles in this step.
- Stuck detection is a fixed window (WALK_STUCK_WINDOW ticks without progress);
  a legitimately slow section longer than the window reports stuck.
- Replay logs store one u32 per tick; very long sessions grow linearly
  (4 bytes/tick, ~14 MB/hour).

## Lots

1. This design doc.
2. replay.blood: hasher, chain, engine_state_hash, first_divergence + tests.
3. replay.blood: ReplayLog, file format, replay_run_engine + tests.
4. replay.blood: replay_prefix, MinimizeSession (crash replay) + tests.
5. walk_bot.blood: bot, input words, movement helper + tests.
6. examples/proofs: the proof binary + tests + workspace member.
7. Docs in the same branch: README, skills/sang/SKILL.md, docs/api/, CHANGELOG,
   check_docs green; no sentence left false.
