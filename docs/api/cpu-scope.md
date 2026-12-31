# CPU scopes — per-system CPU measurement

Package `sang.tools.profiler_cpu` (`sang/tools/profiler_cpu/cpu_scope.blood`
over the `sang.core.platform_api.CpuScope` service) and the C registry
`sang/platform/audio/cpu_scope.c` + `cpu_scope.h` with the
`sang.platform.audio.CpuScopeLive` layer measure where main-thread and
secondary-thread time goes, per system, with P50/P95/P99 and the worst frame —
without allocating or locking on the record path.

## Model

- Fixed registry of 64 slots in C, shared by every thread through atomics.
- Each slot keeps a ring of the last 2048 samples (nanoseconds,
  CLOCK_MONOTONIC), an all-time worst since reset, and an optional name
  (32 bytes).
- `cpu_scope_begin(slot)` returns a start timestamp, or 0 when scopes are
  disabled or the slot is invalid; `cpu_scope_end(slot, t0)` records the delta
  and ignores a 0 start. When disabled, a begin/end pair costs one atomic load
  and one branch — no clock read, no store.
- Stats are computed on demand from the ring, never per frame:
  `cpu_scope_stats(slot)` gives count, p50/p95/p99 (nearest-rank over the
  retained samples), worst and mean. `cpu_scope_report(entries)` gives one text
  line per entry; `cpu_scope_write_csv(path, entries)` writes plot-ready rows
  `slot,name,index,ns`.

## Slot ranges

| Slots  | Owner                                                    |
|--------|----------------------------------------------------------|
| 0..7   | engine main-thread systems (0 submit, 1 present, 2 pose) |
| 8..31  | game systems (allocated by the game)                     |
| 32..47 | audio device thread (32 mix block, 33 device write)      |
| 48..63 | workers (std.tasks)                                      |

The ranges only avoid cache-line contention; atomics make any assignment safe.
The audio thread is already instrumented (`sang/platform/audio/audio_host.c`
wraps each mixed block, `audio_alsa.c` wraps the device write), so audio cost
appears in the same report as main-thread systems. The C registry and its
`CpuScopeLive` layer live in `sang.platform.audio`; the public API and stats
live in `sang.tools.profiler_cpu`.

## Using it from a game

```blood
provide { ..., sang.platform.audio.CpuScopeLive } {
    sang.tools.profiler_cpu.cpu_scope_enable(true)                 // or leave off: nearly free
    sang.tools.profiler_cpu.cpu_scope_name(8u64, "ia")
    // per frame, around each system:
    let t = sang.tools.profiler_cpu.cpu_scope_begin(8u64)
    update_ia()
    sang.tools.profiler_cpu.cpu_scope_end(8u64, t)
    // on demand (menu, exit, hitch):
    let lines = sang.tools.profiler_cpu.cpu_scope_report(entries)
    let _ = sang.tools.profiler_cpu.cpu_scope_write_csv("out/scopes.csv", entries)
}
```

Instrument unconditionally and toggle with `cpu_scope_enable`: disabled scopes
cost one atomic load and a branch per call (measured with
`examples/scale --scope-cost`), so release builds can leave the calls in place.

## Directive integration plan (no game change required now)

Directive already has `--hitch-log`. When that work happens:

1. Allocate game slots 8..31, one per system (ia, physics, animation, audio
   events, render submit...).
2. Wrap each system per frame with begin/end; the calls stay in place when
   scopes are off.
3. Enable scopes at startup when `--hitch-log` is on; dump the text report and
   the CSV next to the hitch log at exit.
4. Correlate: CSV rows (`slot,name,index,ns`) line up with hitch-log frames by
   index, so a hitch is attributed to a system instead of guessed.

## Demo

`examples/scale` instruments submit/present/pose:

    ./out/scale --objects 50000 --warmup 10 --frames 100 --scopes
    ./out/scale --characters 250 --scopes
    ./out/scale --scope-cost

`--scopes` prints one `cpu_scope name=... slot=... count=... p50_ns=...` line
per system and writes `out/scale-scopes-objects.csv` /
`out/scale-scopes-characters.csv`. `--scope-cost` times 2 000 000 begin/end
pairs with scopes disabled vs enabled and prints
`scale.scope_cost pairs=... disabled_ns_per_pair=... enabled_ns_per_pair=...`.

Tests: `sang/platform/audio/cpu_scope_tests.blood` (disabled default, synthetic nearest-rank
stats, audio-thread recording through the null-mode pump).

## Pure GPU timing line

`gpu_timing_total_line(samples)` formats a nonempty sample of GPU timestamps in nanoseconds (min, p50, p95, max, p99, sample count) with one sort; an empty sample returns an "unavailable" line.
