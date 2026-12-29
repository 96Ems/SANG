# Handover — IDEA-TASKS (deterministic parallel tasks)

## State

Branch `tasks-probe` (from `develop`), worktree clean, nothing pushed or
merged. One worktree only; no changes to `sang/*.blood`, `cli/`, `editor/`,
`sang_physics/`, water files, or other worktrees. The blood-tank study was
read for idea 1 and licensing only; no blood-tank source file was opened and
no GPL-3.0 content was copied.

Commits:

- `15b3d56` feat(tasks): add sang.core.tasks deterministic parallel task package and tasks_probe example
- `d3337df` docs(tasks): document sang.core.tasks and the tasks_probe proof
- (this commit) docs(tasks): add handover

## Delivered

### Package `sang.core.tasks`

Folder `sang/core/tasks/` (`package.blood`, `tasks.blood`,
`tasks_tests.blood`), member `"sang/core/tasks"` in `workspace.blood`.
`caps: []`, `test_caps: [.Scheduler]`, no dependencies, no FFI/GPU/audio/UI/
filesystem, pure Blood over the caller-provided `std.tasks.Tasks` service.

Public API (all documented in `docs/api/tasks.md`):

- `MAX_WORKERS = 64`
- `TasksError { ZeroChunkLen, ZeroWorkers, ChunkOutOfRange }`
- `Chunk { index, lo, len }`, `ChunkPlan { total, chunk_len, count }`
- `chunk_plan(total, chunk_len)`, `chunk_at(plan, index)`,
  `chunk_of(plan, index)` (non-failing callback helper with
  `requires index < plan.count`)
- `parallel_chunks(total, chunk_len, workers, ticket_work) -> Vec<T>`:
  explicit worker budget, dynamic tickets through `std.tasks.for_n_bounded`,
  results in ticket order.
- `parallel_chunks_into(mut out, chunk_len, ticket_work)`: caller-owned
  mutable buffer, disjoint slices, zero allocation in this package, forwards
  to `std.tasks.par_for_chunks_mut`.
- `par_map(items, chunk_len, map) -> Vec<U>`: dynamic `chunk_len` tiles via
  `std.tasks.par_map_dynamic`, order preserved, `Tasks.width()` workers.
- `par_reduce(total, chunk_len, workers, identity, ticket_partial, combine)`:
  explicit worker budget, ordered two-level reduction; ticket partials are
  combined sequentially in ticket order, bit-for-bit identical to
  `reduce_seq`.
- `reduce_seq(total, chunk_len, identity, ticket_partial, combine)`:
  sequential chunked reference with no `Tasks` service and no allocation.
- `combine_ordered(partials, identity, combine)`: ordered fold for caller
  scratch buffers filled by `parallel_chunks_into`.

Semantics: tickets are contiguous `(lo, len)` spans claimed dynamically from
the `std.tasks` work-stealing combinators; remaining tickets are picked by
other workers and by the joining thread; each ticket writes only its own
return value or disjoint slice; results are in ticket order; ordered
reductions match `reduce_seq` bits. Allocations are bounded and documented:
`parallel_chunks` / `par_reduce` allocate one ticket-count result buffer inside
`std.tasks`, `par_map` one item-count result Vec, `parallel_chunks_into` /
`reduce_seq` / `combine_ordered` allocate nothing in this package.

Tests in `sang/core/tasks/tasks_tests.blood`: chunk plans, typed errors and
empty/one-element/tail/large-chunk edges; 10 000-element hash/map/ticket/reduce
parity across 1, 2, 4 and 8 workers under `PoolTasks`; ordered `f32` sums
matching `reduce_seq` bits (and the crafted chunked-vs-naive difference);
`parallel_chunks_into` disjoint writes and caller-scratch ordered reduction;
variable ticket loads (one 200 000-spin ticket among 15 tiny ones); and a
parked worker test (`WaitFlag` wait in ticket 0, notify in ticket 1, 32
tickets, 2 workers) proving a parked worker does not block the remaining
tickets from completing the pass.

### Example `examples/tasks_probe`

Member `"examples/tasks_probe"` in `workspace.blood`, entry
`tasks_probe.main`, headless, dependency only `sang.core.tasks`, caps
`.Fs .Process .Stdio .Clock .Scheduler .Env`. `tasks_probe.blood` +
`tasks_probe_tests.blood`.

Workload: deterministic 1 000 000-element f32 input, kernel using
`sin`/`cos`/`sqrt`, `par_map` parity against a sequential map (element bits,
hash) and `par_reduce` ordered sum against `reduce_seq` across 1, 2 and 4
workers. Flags: `--n N`, `--chunk C`, `--repeats R`, `--json`,
`--deterministic`, `--help`. Human report and one JSON object (schema 1)
include sum bits, hash, repeat equality, p50/p95 ns, machine load average
(`/proc/loadavg`, "unavailable" elsewhere) and explicit limits. Exit codes:
0 all checks pass, 4 parity failure, 2 usage error, 1 task error.

Tests in `tasks_probe_tests.blood`: 8 192-element run parity across 1/2/4
workers with repeat equality and JSON contract; edge sizes (1 element,
`chunk_len` 1, one big chunk); argument parsing acceptance/rejection.

### Documentation

`docs/api/tasks.md`, `docs/api/index.md`, `README.md` (What it does,
section, Known limits, repository layout), `skills/sang/SKILL.md`
(description + section), `docs/CHANGELOG.md`, `docs/ARCHITECTURE.md`
(34 members / 17 examples; package in overview, layers and workspace layout),
`examples/README.md`, and this handover.

## Verification performed

All commands in release and foreground, one Blood command at a time. After
the final code edits (lint fixes) the tree was clean when the handover was
added.

- `./scripts/blood check`: `ok: check`.
- `./scripts/blood test --release sang.core.tasks --show-output`:
  `ok listed=0 picked=5 executed=5 passed=5 failed=0 skipped=0 refused=0`.
- `./scripts/blood test --release tasks_probe --show-output`:
  `ok listed=0 picked=3 executed=3 passed=3 failed=0 skipped=0 refused=0`.
- `./scripts/blood lint sang.core.tasks`: `ok: 0 lint findings`.
- `./scripts/blood lint tasks_probe`: `ok: 0 lint findings`.
- `python3 scripts/check_docs`: OK (1377 public items documented).
- `python3 scripts/check_docs sang/core/tasks`: OK (13 public items
  documented, no local paths/French/truncated signatures).
- `./scripts/blood build tasks_probe.main --release -o out/tasks_probe`:
  built.
- `env -u LD_LIBRARY_PATH ./out/tasks_probe --json` run twice: exit 0 both,
  identical non-timing fields (sum bits `1225387356`, hash
  `5370125282957598641`, all equality flags true); timings vary with load.
- `env -u LD_LIBRARY_PATH ./out/tasks_probe --deterministic --json`: exit 0,
  `tasks_width: 1`, same sum bits and hash.
- `--help` exits 0; `--bad` exits 2 with usage.

## Measurements (reference machine, release)

4-core Intel i5-6600K, 16 GB, other builds running; load average reported by
the probe 8.18-8.24. Default `n=1000000`, `chunk_len=8192` (123 tickets),
5 repetitions, warmup run per path:

| Path | sum bits | p50 / p95 (ms), run 1 | p50 / p95 (ms), run 2 |
|---|---|---|---|
| sequential `reduce_seq` | 1225387356 | 25.65 / 28.68 | 20.79 / 28.23 |
| `par_reduce` 1 worker | 1225387356 | 24.21 / 28.84 | 20.73 / 21.11 |
| `par_reduce` 2 workers | 1225387356 | 20.98 / 25.23 | 20.75 / 21.10 |
| `par_reduce` 4 workers | 1225387356 | 12.78 / 15.45 | 17.23 / 20.03 |

`par_map` output was bit-equal to the sequential map with equal hash
`5370125282957598641` in both runs. Under `--deterministic`
(`tasks_width: 1`) the bits and hash were identical. Small workload
(`n=8192`, `chunk_len=512`, 3 repetitions): sequential p50 160 us vs 4
workers 258 us, confirming no speedup promise on small inputs.

## Limits and API gaps observed (Blood 0.0.25)

- **blood-tank hooks absent**: the C pool hooks used by blood-tank
  (`blood_thread_enter` / `blood_last_trap_code`) are not a Blood 0.0.25
  job-spawn API; they belong to C staticlib export plumbing. There is no
  user-level C pool API in this version. The package uses the supported
  runtime instead: `std.tasks.PoolTasks` (work-stealing scope/fork/join,
  token lending for parked workers, `par_for_chunks_mut`, `par_map_dynamic`,
  `for_n_bounded`) with `Tasks.Deterministic` as the purity scheduler.
- **Closure capture restriction**: a parallel callback cannot capture another
  closure in Blood 0.0.25 (`worker_violation`, generic/closure captures must
  be Shareable). Callbacks are therefore forwarded directly to `std.tasks`
  combinators; `par_reduce` takes a per-ticket partial callback plus a
  sequential ordered `combine`, not separate item-fold and combine closures.
  Per-ticket work must be written inline or in a named helper.
- **Deterministic test-runner gap**: a test cone that wires
  `std.tasks.Tasks.Deterministic` is classified VM-fiber-only by the Blood
  0.0.25 runner, while `--release` requires native execution, so such a test
  is refused (exit 2) in `blood test --release`. The package test set keeps
  only native `PoolTasks` tests; the Deterministic scheduler path is verified
  by `tasks_probe --deterministic` in release (inline native forks) and the
  gap is documented in `docs/api/tasks.md`, README and the skill.
- **Worker ceilings**: `MAX_WORKERS = 64` (std.tasks run limit).
  `parallel_chunks` and `par_reduce` take an explicit worker budget;
  `parallel_chunks_into` and `par_map` use `Tasks.width()` only.
- **Pass completion**: remaining tickets run on other live carriers when a
  worker parks (proven by the `WaitFlag` test), but a pass still joins every
  ticket callback; with `workers == 1` it runs inline and a callback blocking
  on another ticket of the same pass would deadlock.
- **Ordered float semantics**: chunked reductions are ordered by ticket and
  match `reduce_seq` bit-for-bit, not a naive running left fold; chunked sums
  are deliberately reassociated by chunk boundary.
- **Small inputs / machine load**: timings on the shared reference machine
  move with load (observed 4-worker p50 12.8-21.3 ms); no gain is promised
  for small sizes, and the example reports load and prints the limits.
- **Scope**: the package is a pure opt-in layer with tests and the probe
  example only; no SANG subsystem (rendering, skinning, physics queries) has
  been migrated to it yet.
