#!/usr/bin/env python3
"""Byte-exact pixel diff of two PNG images.

Decodes both files to raw RGBA8 with ImageMagick and compares the decoded
pixels byte by byte (never magick compare -metric AE, which underestimates
strongly on the reference machine). Prints the differing pixel count and
percentage plus the mean absolute channel difference.

Usage: image_diff.py <a.png> <b.png>
Exit code: 0 identical, 1 different, 2 usage or decode error.
"""

import subprocess
import sys


def decode(path):
    proc = subprocess.run(
        ["magick", path, "-depth", "8", "rgba:-"],
        capture_output=True,
    )
    if proc.returncode != 0:
        print("decode failed for %s: %s" % (path, proc.stderr.decode()[:200]), file=sys.stderr)
        raise SystemExit(2)
    return proc.stdout


def main(argv):
    if len(argv) != 3:
        print("usage: image_diff.py <a.png> <b.png>", file=sys.stderr)
        return 2
    a = decode(argv[1])
    b = decode(argv[2])
    if len(a) != len(b):
        print("decoded size mismatch: %d vs %d bytes" % (len(a), len(b)), file=sys.stderr)
        return 2
    pixels = len(a) // 4
    if a == b:
        print("pixels=%d differing=0 (0.0000 %%) mean_abs_channel_diff=0.000000" % pixels)
        return 0
    differing = 0
    total_abs = 0
    for i in range(0, len(a), 4):
        d = (abs(a[i] - b[i]) + abs(a[i + 1] - b[i + 1])
             + abs(a[i + 2] - b[i + 2]) + abs(a[i + 3] - b[i + 3]))
        if d:
            differing += 1
            total_abs += d
    pct = 100.0 * differing / pixels if pixels else 0.0
    mean = total_abs / (4.0 * pixels) if pixels else 0.0
    print("pixels=%d differing=%d (%.4f %%) mean_abs_channel_diff=%.6f"
          % (pixels, differing, pct, mean))
    return 0 if differing == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
