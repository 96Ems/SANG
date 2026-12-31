# Benchmark statistics — `sang.tools.bench_stats`

Package `sang.tools.bench_stats` (`sang/tools/bench_stats/`, `caps: []`, dep
`sang.tools.profiler_gpu`). Pure functions: no GPU, no clock, no allocation
outside the sample buffers. Percentiles are not reimplemented here: they call
`sang.tools.profiler_gpu.gpu_timing_percentile` (nearest-rank, sorts a copy).

## Functions

| Function | Returns | Notes |
|---|---|---|
| `bench_summary(samples)` | `BenchSummary { count, min, p50, p95, p99, max, mean }` | Empty sample: `count == 0`, all zeros. Test `count` before reading. |
| `bench_bootstrap_ci(samples, p, resamples, seed)` | `BenchInterval { lo, hi }` | 95 % percentile bootstrap of the percentile `p` (2.5 / 97.5 of the replicate distribution). Same samples, same seed: same bits. |
| `bench_compare(before, after, p, resamples, seed)` | `BenchComparison` | Verdict on `after - before` for the percentile `p` (a time: lower is better). |
| `bench_verdict_label(verdict)` | `str` | `"faster"`, `"slower"` or `"inconclusive"`. |
| `bench_rng_next(rng)` | `u64` | Splitmix64 step used by the bootstrap; `BenchRng { s }` is its state. |
| `BenchVerdict` | enum `Faster`, `Slower`, `Inconclusive` | Result kind of `bench_compare`. |

Constants: `BENCH_MIN_SAMPLES` = 30, `BENCH_DEFAULT_RESAMPLES` = 1000.

## Verdict rule

`bench_compare` resamples both series independently with the same seeded
generator. The verdict is **faster** only if the whole 95 % interval of
`after - before` is below zero, **slower** only if it is above zero, and
**inconclusive** otherwise. Fewer than `BENCH_MIN_SAMPLES` samples in either
series is always inconclusive, whatever the numbers.

## Limits

- The bootstrap treats samples as independent. Frame times are autocorrelated,
  so the interval is optimistic. Read it with the run-to-run spread.
- Method: percentile bootstrap (Efron 1979). Nearest-rank percentiles are the
  convention of the existing `profiler_gpu` helper.
- A verdict says nothing about another machine, driver or GPU.

## Street camera-path benchmark (`street --bench`)

`examples/street` runs a deterministic 90 s path at the fixed 60 Hz tick (5400
ticks), first as a cold pass, then as a hot pass in the same process:

```sh
env -u LD_LIBRARY_PATH ./out/street --bench out/street-bench.json            # 90 s
env -u LD_LIBRARY_PATH ./out/street --bench out/street-bench.json --bench-seconds 2
```

The camera moves by a lateral pan (1.2 m over 90 s) and a lift (0.25 m over
45 s), applied to eye and target alike. The report (`schema`
`sang.street.bench/1`) keeps three counts apart:

- `simulated_frames`: ticks stepped on the fixed clock;
- `rendered_frames`: submissions accepted by the renderer;
- `presented_frames`: `present()` calls accepted (return > 0).

Per pass, each series is a summary or `null` when no sample was taken:
`cpu_prepare_ms` (scene submission), `cpu_submit_present_ms`
(`ui.Window.flush`), `cpu_frame_ms`, `gpu_frame_ms` (`null` when the device
has no timestamps), `draws` and `triangles`.

Phases: the scene is night-only and rain is a constant strength (0.65). There
is no day or dry phase, and the report says so (`phases.day` is `null`).

Known limits of the report:

- GPU timestamps are read back synchronously after each present, and the
  report sets `gpu_timing_enabled`; that read adds cost to the frame loop.
  Compare runs with the same setting only.
- The GPU name and driver are not exposed by the SANG API; `machine.gpu_name`
  and `gpu_driver` are `null` and must be recorded from the host.
- Headless runs do not prove what a user sees; `presented_frames` counts
  accepted calls, not what reached a display.
