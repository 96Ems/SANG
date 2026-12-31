#!/usr/bin/env python3
"""Check that every workspace member is tested or explicitly excluded in CI.

Reads the member list of workspace.blood and scripts/ci-packages.tsv. It fails when
a member is missing, listed twice or unknown; when a "test" member has no test file
or its namespace is not named in .github/workflows/contracts.yml; when a "check"
member has test files; or when an excluded member (gpu, host, bench) has no reason.

Usage: python3 scripts/check_ci_packages.py [--markdown]
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = ROOT / "scripts" / "ci-packages.tsv"
WORKFLOW = ROOT / ".github" / "workflows" / "contracts.yml"
STATUSES = {"test", "check", "gpu", "host", "bench"}
NEEDS_REASON = {"gpu", "host", "bench"}


def members():
    text = (ROOT / "workspace.blood").read_text()
    body = text.split("members", 1)[1]
    return re.findall(r'"([^"]+)"', body)


def namespace(member):
    pkg = ROOT / member / "package.blood"
    m = re.search(r'name:\s*"([^"]+)"', pkg.read_text())
    if not m:
        raise SystemExit(f"{member}: no package name in package.blood")
    return m.group(1)


def manifest():
    rows = {}
    errors = []
    for n, line in enumerate(MANIFEST.read_text().splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 2:
            errors.append(f"{MANIFEST.name}:{n}: expected member<TAB>status[<TAB>reason]")
            continue
        member, status = parts[0], parts[1]
        reason = parts[2].strip() if len(parts) > 2 else ""
        if member in rows:
            errors.append(f"{member}: listed twice ({MANIFEST.name}:{n})")
        rows[member] = (status, reason)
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
    markdown = "--markdown" in sys.argv
    all_members = members()
    rows, errors = manifest()
    for m in all_members:
        if m not in rows:
            errors.append(f"{m}: in workspace.blood but not in {MANIFEST.name} (test it or exclude it with a reason)")
    for m in rows:
        if m not in all_members:
            errors.append(f"{m}: in {MANIFEST.name} but not a workspace member")
    workflow = WORKFLOW.read_text()
    tests = test_files_by_member(all_members)
    table = []
    for m in all_members:
        if m not in rows:
            continue
        status, reason = rows[m]
        ns = namespace(m)
        count = len(tests.get(m, []))
        if status not in STATUSES:
            errors.append(f"{m}: unknown status {status!r}")
            continue
        if status in NEEDS_REASON and not reason:
            errors.append(f"{m}: status {status} needs a reason")
        if status == "test":
            if count == 0:
                errors.append(f"{m}: status test but no *_tests.blood file")
            if not re.search(r"(?<![\w.])" + re.escape(ns) + r"(?![\w.])", workflow):
                errors.append(f"{m}: namespace {ns} is not named in {WORKFLOW.relative_to(ROOT)}")
        if status == "check" and count:
            errors.append(f"{m}: status check but {count} test file(s); classify it as test")
        where = "dans la CI" if status == "test" else "exclu"
        table.append((m, ns, status, count, where, reason))
    if markdown:
        print("| Paquet | Espace de noms | Statut | Fichiers de tests | Dans la CI | Raison |")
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
