#!/usr/bin/env python3
"""Before/after verdict from several street --bench executions (stdlib only).

The unit of comparison is the execution: each run gives one statistic (p95 by
default) of its per-frame samples; the runs of the two sides are compared with
the exact two-sided permutation test, the same test as
sang.tools.bench_stats.bench_compare (see docs/api/bench-stats.md). Frame times
inside one run are autocorrelated, so no verdict comes from one run's frames.

Alternate the builds while measuring, A B A B ..., so drift in the machine
affects both sides equally:

  for i in 1 2 3 4 5; do
    env -u LD_LIBRARY_PATH ./out/street-A --bench runs/A$i.json
    env -u LD_LIBRARY_PATH ./out/street-B --bench runs/B$i.json
  done
  python3 -I scripts/bench_compare.py \
    --run A=runs/A1.json --run B=runs/B1.json --run A=runs/A2.json --run B=runs/B2.json \
    --run A=runs/A3.json --run B=runs/B3.json --run A=runs/A4.json --run B=runs/B4.json \
    --run A=runs/A5.json --run B=runs/B5.json --out verdict.json

Refused (exit 2, JSON error on stdout) when the reports differ in machine,
resolution or settings, or when a run lacks the requested samples. Exit 0 on a
verdict. Self-test (same vector as the Blood test): --self-test.
"""
import itertools
import json
import math
import sys

ALPHA = 0.05
MIN_RUNS = 5
MAX_EXACT_RUNS = 20
SCHEMA = "sang.street.bench/1"
MACHINE_KEYS = ["cpu_model", "kernel", "gpu_name", "gpu_driver"]
SETTING_KEYS = ["width", "height", "shadow_size", "sync_load", "gpu_timing_enabled"]
SCENARIO_KEYS = ["seconds", "ticks_requested", "name"]


def percentile(values, p):
    """Nearest-rank percentile, as gpu_timing_percentile: rank = ceil(p/100 * n)."""
    s = sorted(values)
    n = len(s)
    rank = min(max(math.ceil(p / 100.0 * n), 1), n)
    return s[rank - 1]


def is_finite(x):
    return isinstance(x, (int, float)) and not isinstance(x, bool) and math.isfinite(x)


def permutation_compare(before, after):
    """Exact two-sided permutation test on the means of two sets of run statistics."""
    b = [x for x in before if is_finite(x)]
    a = [x for x in after if is_finite(x)]
    rejected = len(before) - len(b) + len(after) - len(a)
    n, m = len(b), len(a)
    mean_b = sum(b) / n if n else 0.0
    mean_a = sum(a) / m if m else 0.0
    delta = mean_a - mean_b
    pct = 100.0 * delta / mean_b if mean_b != 0.0 else 0.0
    out = {"runs_before": n, "runs_after": m, "rejected": rejected,
           "mean_before": mean_b, "mean_after": mean_a, "delta": delta,
           "delta_pct": pct, "p_value": 1.0, "tested": False, "verdict": "inconclusive"}
    total = n + m
    if n < MIN_RUNS or m < MIN_RUNS or total > MAX_EXACT_RUNS:
        return out
    pooled = b + a
    total_sum = sum(pooled)
    observed = abs(mean_a - mean_b)
    tol = 1e-6 * (1.0 + observed)
    hits = 0
    count = 0
    for idx in itertools.combinations(range(total), n):
        count += 1
        sum_in = 0.0
        for i in idx:
            sum_in += pooled[i]
        diff = abs(sum_in / n - (total_sum - sum_in) / m)
        if diff >= observed - tol:
            hits += 1
    p = hits / count
    out["p_value"] = p
    out["tested"] = True
    if p < ALPHA:
        out["verdict"] = "faster" if mean_a < mean_b else "slower"
    return out


def self_test():
    before = [10.0, 10.1, 10.2, 10.3, 10.4]
    after = [11.0, 11.1, 11.2, 11.3, 11.4]
    r = permutation_compare(before, after)
    ok = (r["tested"] and r["verdict"] == "slower"
          and abs(r["p_value"] - 2.0 / 252.0) < 1e-6
          and abs(r["delta"] - 1.0) < 1e-4 and abs(r["delta_pct"] - 9.8039) < 1e-3)
    four = permutation_compare([10.0, 10.1, 10.2, 10.3], [20.0, 20.1, 20.2, 20.3, 20.4])
    ok = ok and (not four["tested"]) and four["verdict"] == "inconclusive"
    print(json.dumps({"self_test": "ok" if ok else "failed", "p_value": r["p_value"],
                      "four_runs_tested": four["tested"]}))
    return 0 if ok else 1


def refuse(reason, detail=None):
    print(json.dumps({"verdict": None, "refused": True, "reason": reason, "detail": detail}, indent=2))
    return 2


def main(argv):
    if "--self-test" in argv:
        return self_test()
    runs = []
    metric, pass_name, p_value_pct, out_path = "cpu_frame_ms", "hot", 95.0, None
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--run":
            label, _, path = argv[i + 1].partition("=")
            runs.append((label, path))
            i += 2
        elif a == "--metric":
            metric = argv[i + 1]
            i += 2
        elif a == "--pass":
            pass_name = argv[i + 1]
            i += 2
        elif a == "--p":
            p_value_pct = float(argv[i + 1])
            i += 2
        elif a == "--out":
            out_path = argv[i + 1]
            i += 2
        else:
            return refuse("unknown argument", a)
    labels = {l for l, _ in runs}
    if labels != {"A", "B"} or len(runs) < 2 * MIN_RUNS:
        return refuse("need --run A=... and --run B=... with at least 5 runs each")

    reports = []
    for label, path in runs:
        with open(path, encoding="utf-8") as f:
            rep = json.load(f)
        if rep.get("schema") != SCHEMA:
            return refuse("not a street bench report", path)
        reports.append((label, path, rep))

    first = reports[0][2]
    for label, path, rep in reports[1:]:
        for key in MACHINE_KEYS:
            if rep["machine"].get(key) != first["machine"].get(key):
                return refuse("machine differs", {"key": key, "path": path})
        for key in SETTING_KEYS:
            if rep["settings"].get(key) != first["settings"].get(key):
                return refuse("settings differ", {"key": key, "path": path})
        for key in SCENARIO_KEYS:
            if rep["scenario"].get(key) != first["scenario"].get(key):
                return refuse("scenario differs", {"key": key, "path": path})

    stats = {"A": [], "B": []}
    for label, path, rep in reports:
        block = rep["passes"].get(pass_name)
        if block is None:
            return refuse("pass missing", {"pass": pass_name, "path": path})
        samples = block["samples"].get(metric)
        if not samples:
            return refuse("no raw samples for metric", {"metric": metric, "path": path})
        stats[label].append(percentile(samples, p_value_pct))

    order = "".join(label for label, _ in runs)
    alternating = all(order[k] != order[k + 1] for k in range(len(order) - 1))
    result = permutation_compare(stats["A"], stats["B"])
    # Verdict orientation: A is the before side, B the after side.
    result.update({"metric": metric, "pass": pass_name, "statistic": "p%g" % p_value_pct,
                   "alpha": ALPHA, "run_order": order, "alternating": alternating,
                   "refused": False, "machine": {k: first["machine"].get(k) for k in MACHINE_KEYS},
                   "settings": {k: first["settings"].get(k) for k in SETTING_KEYS},
                   "run_statistics": stats, "unit": "ms"})
    text = json.dumps(result, indent=2)
    if out_path:
        with open(out_path, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
