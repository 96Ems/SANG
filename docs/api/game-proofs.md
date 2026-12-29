# Game proofs

Deterministic game proofs: per-step fingerprints, replay logs and comparison,
crash replays with minimization, and a traversal bot. CPU-only: no GPU, no
window, no clock. See [the design](../design/game-proofs.md).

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
| `engine_state_hash` | `fn (s: EngineState) -> u64`, mirrors `same_state` (debug field not hashed) |
| `ProofChain` | rolling chain: `pub tick: u64` + priv hash |
| `proof_chain_new` | `fn (seed: u64) -> ProofChain` |
| `proof_chain_step` | `fn (mut c: ProofChain, state_hash: u64) -> u64`, per-step fingerprint |
| `proof_chain_hash` | `fn (c: ProofChain) -> u64`, current chain hash |
| `proof_first_divergence` | `fn (a: [u64], b: [u64]) -> Option<u64>`, first differing tick; a length difference diverges at the shorter length |

```
let chain = proof_chain_new(seed)
let fingerprints: Vec<u64> = []
// after each fixed tick:
fingerprints.push(proof_chain_step(mut chain, engine_state_hash(state)))
// compare two runs:
let divergence = proof_first_divergence(run_a.view_of(), run_b.view_of())
```

## Replay logs — `replay.blood`

One u32 input word per tick (tick = index); the word meaning is game-defined.
`replay_input_default` maps words to the base engine `Input` (1 Left, 2 Right,
3 Up, 4 Down, 5 Reset, anything else Idle).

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
| `replay_input_default` | `fn (word: u32) -> Input` |
| `replay_encode` | `fn (log: ReplayLog) -> Vec<u8>` envelope + payload |
| `replay_decode` | `fn (bytes: Bytes) -> ReplayLog fails { ReplayError }` |
| `replay_write` | `fn (path: str, log: ReplayLog) needs { Fs } fails { IoError }` |
| `replay_read` | `fn (path: str) -> ReplayLog needs { Fs } fails { IoError, ReplayError }` |
| `EngineReplay` | `{ pub final_state: EngineState, pub fingerprints: Vec<u64> }` |
| `replay_run_engine` | `fn (log: ReplayLog, move initial: EngineState, map: fn (u32) -> Input) -> EngineReplay` |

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
let run = replay_run_engine(back, move init, replay_input_default)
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
| `minimize_begin` | `fn (move log: ReplayLog) -> MinimizeSession` |
| `minimize_candidate` | `fn (s: MinimizeSession) -> Option<ReplayLog>` next chunk removed |
| `minimize_feedback` | `fn (mut s: MinimizeSession, still_fails: bool)` in place |
| `minimize_done` | `fn (s: MinimizeSession) -> bool` |
| `minimize_result` | `fn (move s: MinimizeSession) -> ReplayLog` shortest log found |

```
let captured = replay_prefix(log, failing_tick)
let session = minimize_begin(move captured)
while !minimize_done(session) {
    let candidate = minimize_candidate(session) ?? replay_new(0u64)
    let still_fails = run_and_check(candidate)   // the caller re-runs it
    minimize_feedback(mut session, still_fails)
}
let shortest = minimize_result(move session)
```

The result is minimal for contiguous chunk removal, not a global minimum.


