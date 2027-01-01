#!/usr/bin/env bash
# Installs Ubuntu packages on a CI runner: scripts/ci_apt.sh PACKAGE...
# A stuck mirror once held a job until its time limit, so each attempt is bounded and retried. Downloads
# resume from /var/cache/apt, so a slow mirror still progresses. Recommended packages are left out: for
# clang-20 they are most of the download (llvm-20-dev, clang-tools-20) and no build uses them.
set -u
opts=(-o Acquire::Retries=3 -o Acquire::http::Timeout=20 -o Acquire::https::Timeout=20 -o DPkg::Lock::Timeout=60)
for attempt in 1 2 3; do
    if sudo timeout -k 10 90 apt-get "${opts[@]}" update &&
        sudo timeout -k 10 240 apt-get "${opts[@]}" install -y --no-install-recommends "$@"; then
        exit 0
    fi
    echo "ci_apt: attempt $attempt failed" >&2
    sudo dpkg --configure -a || true
done
echo "ci_apt: packages not installed: $*" >&2
exit 1
