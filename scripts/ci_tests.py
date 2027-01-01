#!/usr/bin/env python3
"""Run the CI test plan and prove every selected test actually executed.

scripts/ci-packages.tsv is the only package plan. Workflow jobs call:

    python3 scripts/ci_tests.py run JOB [--show-output]
    python3 scripts/ci_tests.py files ui

For every batch, Blood lists the exact targets and then runs those same targets.
The JSON choices are attributed to workspace members by path. A member with no
listed test, a missing choice, a cached or zero-run observation, a skip, a refusal,
or a non-zero Blood exit fails the job. Per-package listed/executed/passed counts
are printed for the CI record.

The gate skips only the bench tag: collision-bench stays in contracts. Other
plans skip bench and collision-bench. Windows also skips symlink tests, which
remain in windows.yml. Partial vendor/ui coverage runs only files that need no
real window, GPU or platform shell; every exclusion prints its source reason.
"""
import json
import os
import platform
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "scripts"))
import check_ci_packages as cp  # noqa: E402

BLOOD = os.environ.get("BLOOD", "blood")
MAX_ARGS_CHARS = 20000  # Stay below the Windows command-line limit.

# These files were inspected and run without a real WindowHost, GPU or platform
# shell. The first 13 are the reviewer list; the other 9 were also run locally:
# 97/97 passed. Keep this allowlist explicit so a new ambiguous file fails closed
# instead of being silently dropped from CI.
UI_PORTABLE_FILES = frozenset({
    "vendor/ui/choice_tests.blood",
    "vendor/ui/hover_query_tests.blood",
    "vendor/ui/interaction_tests.blood",
    "vendor/ui/layers_tests.blood",
    "vendor/ui/layout_lint_tests.blood",
    "vendor/ui/lint_tests.blood",
    "vendor/ui/motion_tests.blood",
    "vendor/ui/on_click_tests.blood",
    "vendor/ui/phase0_contract_tests.blood",
    "vendor/ui/round21_a11y_spring_tests.blood",
    "vendor/ui/scope_rect_tests.blood",
    "vendor/ui/scope_tests.blood",
    "vendor/ui/session/session_tests.blood",
    "vendor/ui/sidecar_trim_tests.blood",
    "vendor/ui/slab_motion_tests.blood",
    "vendor/ui/spring_book_tests.blood",
    "vendor/ui/spring_tests.blood",
    "vendor/ui/text_metrics_tests.blood",
    "vendor/ui/theme_scope_tests.blood",
    "vendor/ui/track_tests.blood",
    "vendor/ui/view_scope_guards_tests.blood",
    "vendor/ui/wave2_perf_tests.blood",
})
UI_PLATFORM_FILES = frozenset({
    "android_vk_tests.blood",
    "frame_buffers_phase1_tests.blood",
    "gpu_abi_tests.blood",
    "linux_shell_tests.blood",
    "mac_display_link_tests.blood",
    "mac_shell_tests.blood",
    "mac_smoke_tests.blood",
    "round21_field_tests.blood",
    "round21_metal_tests.blood",
    "rounded_clip_tests.blood",
    "win_shell_tests.blood",
})
STRING = re.compile(r'"(?:\\.|[^"\\])*"')
WINDOW = re.compile(r"\b(?:ui\.)?Window\b|\b(?:ui\.)?WindowHost\b")
GPU = re.compile(r"\bGpuHostLive\b|\bgpu_attach\b|\bgpu_detach\b|\bhost_handle\b|\bwgpu\b|\bMetal\b|\bmetal\b")
PROCESS = re.compile(r"\bSystemProcess\b|\bstd\.sys\.Process\b")


def skip_args(job):
    args = ["--skip-tag", "bench"]
    if job != "gate":
        args += ["--skip-tag", "collision-bench"]
    if platform.system() == "Windows":
        args += ["--skip-tag", "symlink"]
    return args


def code_line(line):
    # Test names and comments are not evidence of a host dependency.
    return STRING.sub('""', line).split("//", 1)[0]


def ui_hit(path):
    """Return the real host/platform reason for excluding a UI test file."""
    if Path(path).name in UI_PLATFORM_FILES:
        return f"{path}: platform-specific shell, GPU or external-process test"
    for number, line in enumerate((ROOT / path).read_text(encoding="utf-8").splitlines(), 1):
        code = code_line(line)
        if WINDOW.search(code):
            return f"{path}:{number}: real Window/WindowHost use: {line.strip()[:120]}"
        if GPU.search(code):
            return f"{path}:{number}: GPU/host-surface use: {line.strip()[:120]}"
        if PROCESS.search(code):
            return f"{path}:{number}: external platform process: {line.strip()[:120]}"
    return None


def ui_files():
    """Return (included files, excluded file -> reason), failing on ambiguity."""
    included, excluded, ambiguous = [], {}, []
    for path in sorted((ROOT / "vendor" / "ui").rglob("*_tests.blood")):
        rel = path.relative_to(ROOT).as_posix()
        hit = ui_hit(rel)
        if rel in UI_PORTABLE_FILES:
            if hit:
                raise SystemExit(f"ci_tests: portable UI file now has a host dependency: {hit}")
            included.append(rel)
        elif hit:
            excluded[rel] = hit
        else:
            ambiguous.append(rel)
    if ambiguous:
        raise SystemExit(
            "ci_tests: unclassified vendor/ui test file(s); refusing to silently exclude them: "
            + ", ".join(ambiguous)
        )
    return included, excluded


def owner(path, members):
    best = None
    for member in members:
        if path.startswith(member + "/") and (best is None or len(member) > len(best)):
            best = member
    return best


def plan(job):
    members = cp.members()
    rows, errors = cp.manifest()
    if errors:
        raise SystemExit("\n".join(errors))
    selected = [
        member for member in members
        if member in rows and rows[member][1] == job and rows[member][0] in ("test", "partial")
    ]
    if not selected:
        raise SystemExit(f"ci_tests: no package for job {job!r}")
    return members, rows, selected


def parse_report(text):
    try:
        value = json.loads(text)
        if isinstance(value, dict) and "choices" in value:
            return value
    except (TypeError, ValueError):
        pass
    decoder = json.JSONDecoder()
    for start, char in enumerate(text):
        if char != "{":
            continue
        try:
            value, _ = decoder.raw_decode(text[start:])
        except ValueError:
            continue
        if isinstance(value, dict) and "choices" in value:
            return value
    raise SystemExit("ci_tests: Blood did not emit a JSON test report")


def blood(args):
    cmd = [BLOOD, "--json", "test"] + args
    print("ci_tests: $ " + " ".join(cmd[:10]) + (" ..." if len(cmd) > 10 else ""), flush=True)
    env = os.environ.copy()
    env["BLOOD_NO_VERDICT_CACHE"] = "1"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    proc = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, encoding="utf-8")
    if proc.stderr:
        sys.stderr.write(proc.stderr)
    return proc, parse_report(proc.stdout)


def list_report(targets, job):
    return blood(["--list", "--offline"] + skip_args(job) + list(targets))


def run_report(targets, job):
    # Capture output in JSON even when the caller does not print it: failures
    # must remain diagnosable, and --show-output prints the checksum in gate logs.
    return blood(["--release", "--offline", "--timeout", "600", "--show-output"] + skip_args(job) + list(targets))


def choice_key(choice):
    return choice.get("path", ""), choice.get("name", "")


def batches(items):
    """Batch (member, target) pairs without exceeding the OS command line."""
    result, current, size = [], [], 0
    for item in items:
        extra = len(item[1]) + 1
        if current and size + extra > MAX_ARGS_CHARS:
            result.append(current)
            current, size = [], 0
        if extra > MAX_ARGS_CHARS:
            raise SystemExit(f"ci_tests: target is too long for one command: {item[1]}")
        current.append(item)
        size += extra
    if current:
        result.append(current)
    return result


def emit_observation(report, force):
    if not force:
        return
    for choice in report.get("choices", []):
        observation = choice.get("observation") or {}
        for stream in ("stdout", "stderr"):
            value = observation.get(stream) or ""
            if value:
                print(f"ci_tests: {choice.get('name', '')} [{stream}]")
                sys.stdout.write(value)
                if not value.endswith("\n"):
                    sys.stdout.write("\n")


def check_batch(job, members, batch, expected, counts, problems, show_output):
    targets = [target for _, target in batch]
    proc, report = run_report(targets, job)
    expected_map = {choice_key(choice): choice for choice in expected}
    actual_map = {}
    for choice in report.get("choices", []):
        key = choice_key(choice)
        if key not in expected_map:
            problems.append(f"unplanned test in {job}: {key[0]} :: {key[1]}")
        else:
            actual_map[key] = choice
    for key, choice in expected_map.items():
        member = owner(key[0], members)
        actual = actual_map.get(key)
        observation = (actual or {}).get("observation") or {}
        ran = observation.get("ran", 0)
        if actual is None:
            problems.append(f"{member}: listed test was not picked: {key[1]}")
            continue
        if actual.get("cached") or observation.get("cached"):
            problems.append(f"{member}: cached verdict is not execution proof: {key[1]}")
        if not isinstance(ran, int) or ran <= 0:
            problems.append(f"{member}: zero tests executed for {key[1]}")
            continue
        counts[member]["executed"] += 1
        if observation.get("stop") == "Complete":
            counts[member]["passed"] += 1
        elif report.get("ok"):
            problems.append(f"{member}: test did not complete: {key[1]} (stop={observation.get('stop')})")
    for field in ("failed", "skipped", "refused", "omitted", "cached"):
        if report.get(field, 0):
            problems.append(f"{job}: Blood reported {field}={report[field]}")
    if proc.returncode != 0:
        problems.append(f"{job}: Blood exit {proc.returncode}")
    if not report.get("ok") or report.get("exit_code", proc.returncode) != 0:
        problems.append(f"{job}: Blood report is not ok")
    if report.get("picked") != len(report.get("choices", [])):
        problems.append(f"{job}: picked={report.get('picked')} but choices={len(report.get('choices', []))}")
    if report.get("executed") != report.get("picked"):
        problems.append(f"{job}: executed={report.get('executed')} of picked={report.get('picked')}")
    if report.get("passed") != report.get("executed"):
        problems.append(f"{job}: passed={report.get('passed')} of executed={report.get('executed')}")
    emit_observation(report, show_output or proc.returncode != 0 or bool(problems))


def listed_for_batch(job, members, batch, partial, counts, problems):
    targets = [target for _, target in batch]
    proc, report = list_report(targets, job)
    selected_members = {member for member, _ in batch}
    selected_paths = {target for _, target in batch} if partial else set()
    expected = []
    for choice in report.get("choices", []):
        path = choice.get("path", "")
        member = owner(path, members)
        if member not in selected_members or (partial and path not in selected_paths):
            problems.append(f"unplanned listed test in {job}: {path} :: {choice.get('name', '')}")
            continue
        expected.append(choice)
        counts[member]["listed"] += 1
    for member, target in batch:
        mine = [choice for choice in expected if owner(choice.get("path", ""), members) == member]
        if partial:
            mine = [choice for choice in mine if choice.get("path") == target]
        if not mine:
            problems.append(f"{member}: zero tests listed for {target}")
    if proc.returncode != 0:
        problems.append(f"{job}: blood --list exit {proc.returncode} for {', '.join(targets)}")
    if not report.get("ok") and proc.returncode == 0:
        problems.append(f"{job}: blood --list report is not ok")
    return expected


def run(job, show_output):
    members, rows, selected = plan(job)
    counts = {member: {"listed": 0, "executed": 0, "passed": 0} for member in selected}
    problems = []
    full = [member for member in selected if rows[member][0] == "test"]
    partial = [member for member in selected if rows[member][0] == "partial"]
    for batch in batches([(member, cp.namespace(member)) for member in full]):
        expected = listed_for_batch(job, members, batch, False, counts, problems)
        check_batch(job, members, batch, expected, counts, problems, show_output)
    for member in partial:
        if member != "vendor/ui":
            problems.append(f"{member}: no partial-file classifier is defined")
            continue
        included, _ = ui_files()
        for batch in batches([(member, path) for path in included]):
            expected = listed_for_batch(job, members, batch, True, counts, problems)
            check_batch(job, members, batch, expected, counts, problems, show_output)
    for member in selected:
        count = counts[member]
        if count["executed"] != count["listed"]:
            problems.append(f"{member}: executed {count['executed']} of {count['listed']} listed tests")
        if count["passed"] != count["executed"]:
            problems.append(f"{member}: passed {count['passed']} of {count['executed']} executed tests")
    print("ci_tests: per package (listed / executed / passed)")
    for member in selected:
        count = counts[member]
        print(f"ci_tests:   {member:32} {cp.namespace(member):28} {count['listed']:5} / {count['executed']:5} / {count['passed']:5}")
    total_listed = sum(count["listed"] for count in counts.values())
    total_executed = sum(count["executed"] for count in counts.values())
    if problems:
        print(f"ci_tests: job {job}: FAILED, {total_executed}/{total_listed} tests executed")
        for problem in problems:
            print("ci_tests: ERROR: " + problem, file=sys.stderr)
        return 1
    print(f"ci_tests: job {job}: ok, {total_executed} tests executed across {len(selected)} packages")
    return 0


def files(job):
    included, excluded = ui_files()
    print(f"ci_tests: {len(included)} vendor/ui files run, {len(excluded)} excluded:")
    for path in included:
        print(f"ci_tests:   included {path}")
    for path, reason in excluded.items():
        print(f"ci_tests:   excluded {path}  <- {reason}")
    return 0


def main(argv):
    cp.configure_utf8_stdio()
    if len(argv) < 2 or argv[0] not in ("run", "files"):
        print(__doc__)
        return 2
    show = "--show-output" in argv
    if argv[0] == "run":
        return run(argv[1], show)
    return files(argv[1])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
