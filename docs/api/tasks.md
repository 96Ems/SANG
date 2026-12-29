# Deterministic parallel tasks — package `sang.core.tasks`

Package `sang.core.tasks` (folder `sang/core/tasks/`, namespace
`sang.core.tasks`) is a pure Blood library for bounded CPU passes on the
`std.tasks` scheduler: `caps: []`, no FFI, no GPU, audio, UI or filesystem
dependency. Every function that runs work takes the `std.tasks.Tasks` service
from the caller: provide `std.tasks.PoolTasks` in a game or example, and
`std.tasks.Tasks.Deterministic` in purity runs.

The layer provides explicit contiguous tickets `(lo, len)`, dynamic ticket
claiming by the `std.tasks` work-stealing combinators, caller-owned output
buffers and ordered reductions. A pass never depends on worker count or
scheduling: tickets return results in ticket order, and `par_reduce` combines
the ticket partials sequentially in ticket order, so its result is bit-for-bit
identical to `reduce_seq` (including `f32` bits) for any worker count and
repeat.

## Quick use

```blood
// Qualified with the package namespace in a consumer package.
let plan = sang.core.tasks.chunk_plan(items.len(), 1024u64)?

// One partial per ticket, dynamically claimed (workers = 1, 2, 4, 8 ...).
let sum_bits = sang.core.tasks.par_reduce<f32>(
    items.len(), 1024u64, 4u64, 0.0f32,
    |ticket: u64| -> f32 {
        // Per-ticket work is written inline or calls a named helper.
        let c = sang.core.tasks.chunk_of(plan, ticket)
        sum_chunk(items, c, 0.0f32)
    },
    |a: f32, b: f32| -> f32 { a + b })?

// Sequential reference with the exact same operation order.
let seq_bits = sang.core.tasks.reduce_seq<f32>(
    items.len(), 1024u64, 0.0f32,
    |ticket: u64| -> f32 {
        let c = sang.core.tasks.chunk_of(plan, ticket)
        sum_chunk(items, c, 0.0f32)
    },
    |a: f32, b: f32| -> f32 { a + b })?
```

## Types and constants

- `MAX_WORKERS: u64 = 64`: hard ceiling on concurrent workers, matching
  `std.tasks`'s 64 runs. Larger worker budgets are clamped by `std.tasks`.
- `TasksError` (`@derive(Copy, Eq, Show)`): every failure is explicit and
  typed: `ZeroChunkLen` (a chunk length of zero cannot partition a range),
  `ZeroWorkers` (a worker budget of zero cannot run a pass), and
  `ChunkOutOfRange` (a ticket index is outside the chunk plan).
- `Chunk` (`@derive(Copy, Eq, Show)`): one contiguous ticket
  `{ index: u64, lo: u64, len: u64 }`. `index` is its deterministic result
  order in `0..count`, `lo` the first element in the caller's range and
  `len` the element count (`chunk_len` except the last ticket).
- `ChunkPlan` (`@derive(Copy, Eq, Show)`): `{ total: u64, chunk_len: u64,
  count: u64 }`, the fixed layout of a range.

## Chunk planning

- `chunk_plan(total: u64, chunk_len: u64) -> ChunkPlan fails { TasksError }`:
  builds the layout for `total` elements of at most `chunk_len` each; an
  empty range has zero tickets; fails `ZeroChunkLen` when `chunk_len == 0`.
- `chunk_at(plan: ChunkPlan, index: u64) -> Chunk fails { TasksError }`:
  returns the ticket at `index`; fails `ChunkOutOfRange` past `count`.
- `chunk_of(plan: ChunkPlan, index: u64) -> Chunk requires index < plan.count`:
  non-failing ticket lookup for code inside a parallel callback, where a
  failing helper cannot be called. It traps on an out-of-range index (a bug)
  and never returns a partial ticket.

## Parallel entry points

- `parallel_chunks<T: std.Portable>(total: u64, chunk_len: u64, workers: u64,
  ticket_work: |u64| -> T from {}) -> Vec<T> needs { std.tasks.Tasks } fails {
  TasksError }`: runs `ticket_work(ticket)` once per ticket, with at most
  `workers` concurrent workers (dynamic claiming through
  `std.tasks.for_n_bounded`, clamped to `min(workers, tickets, 64)`;
  `workers == 1` runs inline on the calling thread), and returns one result
  per ticket in ticket order. Allocates one result `Vec<T>` of ticket count
  entries inside `std.tasks`. An empty range returns `[]`; `workers == 0`
  fails `ZeroWorkers`.
- `parallel_chunks_into<T: std.Portable>(mut out: [T], chunk_len: u64,
  ticket_work: |u64, mut [T]| -> () from {}) -> () needs { std.tasks.Tasks }
  fails { TasksError }`: zero-allocation dispatch into a caller-provided
  mutable buffer. `out` is partitioned by `chunk_len`; each ticket receives
  its index and its own disjoint sub-slice (`lo = ticket * chunk_len`,
  `len = slice.len()`), writes only that slice, and all tickets are visited
  even if the enclosing scope is cancelled. It forwards straight to
  `std.tasks.par_for_chunks_mut`, whose tickets are claimed dynamically across
  `min(tickets, Tasks.width())` workers. Fails `ZeroChunkLen` when
  `chunk_len == 0`; an empty `out` does nothing.
- `par_map<T: std.Shareable, U: std.Portable>(items: [T], chunk_len: u64,
  map: |T| -> U from {}) -> Vec<U> needs { std.tasks.Tasks } fails {
  TasksError }`: maps `items` into a new `Vec<U>` in item order with
  `std.tasks.par_map_dynamic` tiles of `chunk_len` elements claimed
  dynamically (work stealing). Uses `Tasks.width()` workers and allocates one
  result `Vec<U>` of `items.len()` entries inside `std.tasks`; fails
  `ZeroChunkLen` when `chunk_len == 0`; an empty slice returns `[]`.
- `par_reduce<U: std.Clone + std.Shareable + std.Portable>(total: u64,
  chunk_len: u64, workers: u64, identity: U, ticket_partial: |u64| -> U from
  {}, combine: |U, U| -> U) -> U needs { std.tasks.Tasks } fails {
  TasksError }`: ordered two-level reduction. `ticket_partial(ticket)`
  computes one ticket's partial with at most `workers` concurrent workers
  (dynamic claiming through `std.tasks.for_n_bounded`); after every ticket
  finishes, `combine` folds the partials sequentially in ticket order
  starting from `identity`, folding each partial in ticket order. The
  operation sequence is exactly `reduce_seq`. An empty plan returns
  `identity.clone()`; `workers == 0` fails `ZeroWorkers`. Allocates one
  `Vec<U>` of ticket count entries inside `std.tasks`.
- `reduce_seq<U: std.Clone>(total: u64, chunk_len: u64, identity: U,
  ticket_partial: |u64| -> U, combine: |U, U| -> U) -> U fails { TasksError }`:
  sequential chunked reference for `par_reduce`. It computes each ticket
  partial on the calling thread with the same callback and folds them in
  ticket order with the same `combine`, with no `Tasks` service and no
  allocation in this package. `par_reduce` and `reduce_seq` return the
  exact same bits for the same inputs, `chunk_len`, `identity`, callback and
  combine, whatever the worker count.
- `combine_ordered<U: std.Clone>(partials: [U], identity: U, combine: |U, U|
  -> U) -> U`: folds already computed ticket partials in slice order
  starting from `identity` (the exact sequential combine step of
  `par_reduce`). Use it with `parallel_chunks_into` over a caller-provided
  scratch buffer of one partial per ticket for a zero-allocation ordered
  reduction; an empty slice returns `identity.clone()`.

`combine` receives the accumulator and the next partial by read borrow and
returns the new accumulator. `ticket_partial` and `combine` are evaluated in
the calling thread's order for the combine step; `ticket_partial` must be
pure with respect to shared state and write only its own return value.
Callbacks cannot capture another closure in Blood 0.0.25 (see Limits
below).

## Semantics and guarantees

- **Ordered reduction**: a chunked float sum is ordered by ticket: each
  ticket folds its elements left to right from `identity`, and ticket
  partials are combined in ticket order from `identity`. The result matches
  `reduce_seq` bit-for-bit, but it is deliberately not a naive element-by-
  element left fold when rounding is non-associative. For example, chunking
  `[100000000.0, 1.0, -100000000.0, 1.0]` into two chunks gives `0.0` while
  a naive left fold gives `1.0`.
- **Determinism**: the same inputs, `chunk_len`, callbacks and worker count
  produce the same bits on every repeat and under `PoolTasks` or
  `Tasks.Deterministic`. Worker count changes only scheduling, never results.
- **No shared mutable output**: `parallel_chunks_into` gives each ticket a
  disjoint mutable sub-slice; `parallel_chunks`, `par_map` and `par_reduce`
  collect per-ticket return values. There is no lock and no race; the caller
  must not alias the input through a captured mutable value.
- **Dynamic tickets and parked workers**: tickets are claimed from atomic
  counters by the live workers; remaining tickets are picked by other workers
  and by the joining thread while a worker is parked (see `std.tasks`
  token lending). A pass still waits for every ticket callback to return, so
  a callback must not wait for a ticket that cannot be claimed (with
  `workers == 1` the pass runs inline). Do not call a blocking wait inside a
  one-worker pass.
- **Typed errors**: invalid chunk lengths, zero worker budgets and out-of-range
  ticket lookups fail `TasksError`. `chunk_of` is a checked precondition for
  callbacks.

## Allocation

| Function | Allocation in this package | Allocation inside `std.tasks` |
|---|---|---|
| `parallel_chunks` | none | one result buffer of `ticket_count` entries |
| `parallel_chunks_into` | none | fork/scope bookkeeping bounded by `min(tickets, Tasks.width())` |
| `par_map` | none | one result `Vec<U>` of `items.len()` entries |
| `par_reduce` | none | one partial buffer of `ticket_count` entries |
| `reduce_seq` | none | none |
| `combine_ordered` | none | none |

No function in the package allocates per element or per ticket itself; the
only allocations are the bounded result buffers listed above and the bounded
`std.tasks` fork/scope bookkeeping.

## Example and tests

- `examples/tasks_probe` is a headless proof over 1 000 000 elements (sum and
  map of a trigonometric kernel): it compares the sequential chunked path
  with `par_reduce` under 1, 2 and 4 workers, checks `par_map` bit parity and
  hash equality, reports p50/p95 ns over repetitions with the machine load
  average, accepts `--n`, `--chunk`, `--repeats`, `--json` and
  `--deterministic`, and exits 0 (pass), 4 (parity failure), 2 (usage) or 1
  (task error). See `examples/README.md`.
- Package tests: `./scripts/blood test --release sang.core.tasks` cover
  plans/errors/edges, 10 000-element map/ticket/reduce parity across 1, 2, 4
  and 8 workers, ordered `f32` sums, `parallel_chunks_into` disjoint writes,
  caller-scratch ordered reduction, variable ticket loads and a parked
  worker under `PoolTasks`. Run the probe with `--deterministic` to check
  the same parity under `std.tasks.Tasks.Deterministic`.

## Limits

- **Blood 0.0.25 callback capture rule**: parallel callbacks may only read
  Shareable captures; a closure value is not Shareable, so a library wrapper
  cannot capture a closure parameter into a parallel callback
  (`worker_violation`). The callbacks of this package are therefore
  forwarded straight to `std.tasks` combinators, and `par_reduce` takes a
  per-ticket partial callback and a sequential combine rather than separate
  item-fold and combine closures. Write per-ticket work inline in the
  callback or call a named helper taking plain data.
- **Worker ceiling**: `MAX_WORKERS = 64` (the `std.tasks` run limit).
  `parallel_chunks_into` and `par_map` use `Tasks.width()`; only
  `parallel_chunks` and `par_reduce` take an explicit worker budget.
- **Test runner gap**: Blood 0.0.25 marks any test cone that wires
  `std.tasks.Tasks.Deterministic` as VM-fiber-only, while `--release`
  requires native execution, so a Deterministic unit test cannot run in a
  `--release` package test pass. The Deterministic path is exercised by
  `examples/tasks_probe --deterministic` in release (native inline forks).
- **Small inputs**: for tiny ranges the fork and result-buffer overhead can
  make the parallel path slower than `reduce_seq` or a plain loop; measure
  the actual workload and chunk size.
- **No nested capture of a closure**: a callback may call `std.tasks` again
  (nested parallel work is supported by the scheduler), but it cannot capture
  another caller closure in Blood 0.0.25.
- **Platform**: `PoolTasks` provides real OS threads on Linux and Windows;
  on WebAssembly it runs in turn with `width() == 1`. The deterministic
  `Tasks.Deterministic` layer runs inline natively and on VM fibers in the
  VM test engine.
