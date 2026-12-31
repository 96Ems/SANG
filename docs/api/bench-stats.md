# Benchmark statistics — `sang.tools.bench_stats`

Package `sang.tools.bench_stats` (`sang/tools/bench_stats/`, `caps: []`, dep
`sang.tools.profiler_gpu`). Pure functions: no GPU, no clock. Percentiles call
`sang.tools.profiler_gpu.gpu_timing_percentile` (nearest-rank, sorts a copy).

## Two questions, two tools

1. **One execution** (`bench_block_ci`): frame times are autocorrelated, so
   the interval comes from a moving-block bootstrap (Künsch 1989). The block
   length is the smallest b with b³ ≥ n (about n^(1/3), the rule of Politis &
   White 2004). It says how much one run moves. It is **indicative only** and
   never gives a verdict.
2. **Between executions** (`bench_compare`): the unit of comparison is the
   execution. Each run gives one statistic (p50, p95 or p99 of its frames).
   The runs of the two sides are compared with the **exact two-sided
   permutation test** (Fisher 1935; Good 2005): every split of the pooled runs
   into the same two group sizes is enumerated, and the p-value is the share
   of splits whose absolute mean difference is at least the observed one. No
   seed is used by this test.

## Functions

| Function | Returns | Notes |
|---|---|---|
| `bench_summary(samples)` | `BenchSummary { count, rejected, min, p50, p95, p99, max, mean }` | Over the finite values. `rejected` counts NaN and infinities. No finite value: `count == 0`. |
| `bench_finite(samples)` | `Vec<f32>` | Finite values only, same order. |
| `bench_is_finite(x)` | `bool` | False for NaN and ±infinity. |
| `BenchVerdict` | enum `Faster`, `Slower`, `Inconclusive` | Verdict kind of `bench_compare`. |
| `BenchRng` | struct `{ s: u64 }` | State of the splitmix64 generator; copying it forks the stream. |
| `bench_block_ci(samples, p, resamples, seed)` | `BenchBlockInterval { lo, hi, block }` | 95 % moving-block bootstrap of the percentile `p`. Same input, same seed: same bits. Indicative. |
| `bench_block_length(n)` | `u64` | Smallest b with b³ ≥ n, at least 1. |
| `bench_compare(before, after)` | `BenchComparison` | Inputs are one statistic per run. Verdict on `after - before`. |
| `bench_verdict_label(verdict)` | `str` | `"faster"`, `"slower"` or `"inconclusive"`. |
| `bench_rng_next(rng)` | `u64` | Splitmix64 step used by the block bootstrap. |

Constants: `BENCH_MIN_RUNS` = 5 (per side), `BENCH_MAX_EXACT_RUNS` = 20 (both
sides together), `BENCH_ALPHA` = 0.05, `BENCH_DEFAULT_RESAMPLES` = 1000.

`BenchComparison` fields: `verdict`, `tested`, `runs_before`, `runs_after`,
`rejected`, `mean_before`, `mean_after`, `delta` (after − before, ms),
`delta_pct` (% of `mean_before`), `p_value`.

## Verdict rule

- Fewer than 5 runs on either side, or more than 20 runs in total: **not
  tested** (`tested = false`), verdict inconclusive. Nothing is guessed.
- Otherwise: `p_value < 0.05` gives **faster** (after lower) or **slower**
  (after higher); any other p-value gives **inconclusive**.
- Non-finite run statistics are dropped and counted in `rejected`.

Cross-check vector (the same values are in `scripts/bench_compare.py --self-test`):
before 10.0 … 10.4, after 11.0 … 11.4 (5 runs each) gives p = 2/252 = 0.00794
and verdict slower, delta 1.0 ms, delta 9.80 %.

## Tests

- Known series: constant, 1…100 nearest-rank percentiles, outlier, NaN and ±∞
  rejection, block lengths, block interval brackets and bit reproducibility.
- Cross-check vector above; 4 runs per side is not tested; a 2× difference
  across 6 runs is detected in both directions.
- **False verdicts**: 400 pairs of same-law AR(1) series (φ = 0.9), 5 runs per
  side, fixed seed. Bound: 99 % one-sided binomial upper limit for nominal 5 %,
  20 + 2.33·√(400·0.05·0.95) = 30.2, so at most 31 (7.75 %). Measured with seed
  20260101: **15 of 400 (3.75 %)**.
- **Detection**: a 15 % shift in the after side is detected as slower in all 20
  fixed-seed pairs.

## Limits

- The exact test assumes the runs are exchangeable (independent executions of
  one law). Two builds run at different times on a shared machine are not
  exchangeable unless the runs are alternated (A B A B …). Alternate them.
- The test is exact up to 20 runs in total; more runs are not tested.
- Within one run, the block interval is indicative: it is not a verdict and
  it is not a substitute for more runs.
- A verdict says nothing about another machine, driver or GPU.

## Runner: `scripts/bench_compare.py`

Compares two sets of `street --bench` reports (stdlib Python, `python3 -I`).
It takes the statistic (default p95 of `cpu_frame_ms` of the hot pass) of each
run, runs the same permutation test, and prints the verdict as JSON. It refuses
(exit 2, `"refused": true`) when the reports differ in machine (CPU model,
kernel, GPU name and driver), in settings (resolution, shadow size, sync load,
GPU timing) or in scenario (seconds, requested ticks). It also reports whether
the runs alternated A/B. Usage and the A B A B procedure are in the script header.

## Street camera-path benchmark (`street --bench`)

`examples/street` runs a deterministic path at the fixed 60 Hz tick (90 s =
5400 ticks), first as a cold pass, then as a hot pass in the same process:

```sh
env -u LD_LIBRARY_PATH ./out/street --bench out/street-bench.json            # 90 s
env -u LD_LIBRARY_PATH ./out/street --bench out/street-bench.json --bench-seconds 2
```

The orthographic target pans 20 m each way over 90 s (x from −21 to 19 on the
48 m scene), lifts 0.25 m over 45 s, and half_height varies by ±15 % over 60 s.
A test checks that the set of static instances projected inside the frame
changes along the path. The report (`schema` `sang.street.bench/1`) keeps
three counts apart:

- `simulated_frames`: ticks stepped on the fixed clock;
- `rendered_frames`: submissions accepted by the renderer;
- `presented_frames`: `present()` calls accepted (return > 0).

Per pass, each series is a summary or `null` when no sample was taken:
`cpu_prepare_ms` (scene submission), `cpu_submit_present_ms`
(`ui.Window.flush`), `cpu_frame_ms`, `gpu_frame_ms` (`null` without timestamps),
`draws` and `triangles`. `cpu_frame_p95_block_ci` is the indicative within-run
interval. The raw finite samples of `cpu_frame_ms` and `gpu_frame_ms` are in
`samples`, which the runner reads.

Phases: the scene is night-only and rain is a constant strength (0.65). There
is no day or dry phase, and the report says so (`phases.day` is `null`).

Known limits of the report:

- GPU timestamps are read back synchronously after each present; the report
  sets `gpu_timing_enabled`. Compare runs with the same setting only.
- The GPU name and driver are not exposed by the SANG API; `machine.gpu_name`
  and `gpu_driver` are `null` and must be recorded from the host.
- Headless runs do not prove what a user sees; `presented_frames` counts
  accepted calls, not what reached a display.
