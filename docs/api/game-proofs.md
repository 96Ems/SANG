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
