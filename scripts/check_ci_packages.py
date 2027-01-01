#!/usr/bin/env python3
"""Check that every workspace member is tested or explicitly excluded in CI.

Reads the member list of workspace.blood and scripts/ci-packages.tsv
(member, status, job, reason). It fails when a member is missing, listed twice
or unknown; when a "test" or "partial" member has no job, or no test file; when a
"check" member has test files; or when an excluded member (gpu, host, bench) has no reason.
The CI job that runs the tests is checked by scripts/ci_tests.py, which fails if a test
of a listed package does not run.

Usage: python3 scripts/check_ci_packages.py [--markdown]
"""
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = ROOT / "scripts" / "ci-packages.tsv"
WORKFLOW = ROOT / ".github" / "workflows" / "contracts.yml"
STATUSES = {"test", "partial", "check", "gpu", "host", "bench"}
JOBS = {"gate", "portable", "ui", "software"}
NEEDS_REASON = {"gpu", "host", "bench", "partial"}


def configure_utf8_stdio():
    """Emit UTF-8 on consoles regardless of the Windows locale."""
    for stream in (sys.stdout, sys.stderr):
        reconfigure = getattr(stream, "reconfigure", None)
        if reconfigure is not None:
            reconfigure(encoding="utf-8")


def members():
    text = (ROOT / "workspace.blood").read_text(encoding="utf-8")
    body = text.split("members", 1)[1]
    return re.findall(r'"([^"]+)"', body)


def namespace(member):
    pkg = ROOT / member / "package.blood"
    m = re.search(r'name:\s*"([^"]+)"', pkg.read_text(encoding="utf-8"))
    if not m:
        raise SystemExit(f"{member}: no package name in package.blood")
    return m.group(1)


def manifest():
    """member -> (status, job, reason)."""
    rows = {}
    errors = []
    for n, line in enumerate(MANIFEST.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 2:
            errors.append(f"{MANIFEST.name}:{n}: expected member<TAB>status<TAB>job<TAB>reason")
            continue
        member, status = parts[0], parts[1]
        job = parts[2].strip() if len(parts) > 2 else ""
        reason = parts[3].strip() if len(parts) > 3 else ""
        if member in rows:
            errors.append(f"{member}: listed twice ({MANIFEST.name}:{n})")
        rows[member] = (status, job, reason)
    return rows, errors


def test_files_by_member(all_members):
    owner = {}
    for path in ROOT.rglob("*_tests.blood"):
        rel = path.relative_to(ROOT).as_posix()
        if rel.startswith(".blood/") or "/out/" in rel:
            continue
        best = None
        for m in all_members:
            if rel.startswith(m + "/") and (best is None or len(m) > len(best)):
                best = m
        if best is not None:
            owner.setdefault(best, []).append(rel)
    return owner


def main():
    configure_utf8_stdio()
    markdown = "--markdown" in sys.argv
    all_members = members()
    rows, errors = manifest()
    for m in all_members:
        if m not in rows:
            errors.append(f"{m}: in workspace.blood but not in {MANIFEST.name} (test it or exclude it with a reason)")
    for m in rows:
        if m not in all_members:
            errors.append(f"{m}: in {MANIFEST.name} but not a workspace member")
    workflow = WORKFLOW.read_text(encoding="utf-8")
    tests = test_files_by_member(all_members)
    table = []
    for m in all_members:
        if m not in rows:
            continue
        status, job, reason = rows[m]
        ns = namespace(m)
        count = len(tests.get(m, []))
        if status not in STATUSES:
            errors.append(f"{m}: unknown status {status!r}")
            continue
        if status in NEEDS_REASON and not reason:
            errors.append(f"{m}: status {status} needs a reason")
        if status in ("test", "partial"):
            if job not in JOBS:
                errors.append(f"{m}: status {status} needs a job (one of {sorted(JOBS)})")
            if count == 0:
                errors.append(f"{m}: status {status} but no *_tests.blood file")
            if job and f"ci_tests.py run {job}" not in workflow:
                errors.append(f"{m}: job {job} is not run by {WORKFLOW.relative_to(ROOT)} (ci_tests.py run {job})")
        if status == "check" and count:
            errors.append(f"{m}: status check but {count} test file(s); classify it as test")
        where = job if status in ("test", "partial") else "no"
        table.append((m, ns, status, count, where, reason))
    if markdown:
        print("| Package | Namespace | Status | Test files | CI job | Reason |")
        print("|---|---|---|---:|---|---|")
        for m, ns, status, count, where, reason in table:
            print(f"| `{m}` | `{ns}` | {status} | {count} | {where} | {reason or '-'} |")
    if errors:
        for e in errors:
            print("check_ci_packages: " + e, file=sys.stderr)
        print(f"check_ci_packages: FAILED ({len(errors)} problem(s))", file=sys.stderr)
        return 1
    print(f"check_ci_packages: ok, {len(all_members)} members: " + ", ".join(
        f"{s}={sum(1 for r in table if r[2] == s)}" for s in sorted(STATUSES)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
