#!/usr/bin/env python3
"""Extend flipbook R/G into low-alpha pixels before BC3 compression.

For every frame cell independently, pixels with integer A < ceil(0.1*255)
receive a confidence-weighted average of their eight neighbours.  Six passes
propagate the values outwards; confidence starts at A/255 on confident pixels
and is multiplied by 0.85 per pass.  A and B are never modified.

Usage:
  python3 tools/flipbook_extend_rg.py SOURCE OUTPUT --workers 4

SOURCE contains one *.manifest.json and planches/*.png.  OUTPUT receives the
same PNG names and a manifest with rg_extension metadata and updated SHA-256.
Run this before the BC3/DDS compressor; it does not compress or alter A.
"""
import argparse
import concurrent.futures
import hashlib
import json
import math
import multiprocessing
import os
import subprocess
from pathlib import Path


def extend_frame(raw, cell, passes=6, decay=0.85, threshold=0.1):
    """Return (rgba, metrics), filtering one square cell only."""
    if cell <= 0 or len(raw) != cell * cell * 4:
        raise ValueError("invalid RGBA cell")
    if passes < 0 or not 0.0 <= decay <= 1.0 or not 0.0 < threshold <= 1.0:
        raise ValueError("invalid extension settings")
    limit = int(math.ceil(threshold * 255.0))
    n = cell * cell
    alpha = raw[3::4]
    r = list(raw[0::4])
    g = list(raw[1::4])
    confidence = [alpha[i] / 255.0 if alpha[i] >= limit else 0.0 for i in range(n)]
    for _ in range(passes):
        next_r = r[:]
        next_g = g[:]
        next_confidence = confidence[:]
        for y in range(cell):
            for x in range(cell):
                i = y * cell + x
                if alpha[i] >= limit:
                    continue
                weight_sum = 0.0
                r_sum = 0.0
                g_sum = 0.0
                best = 0.0
                for dy in (-1, 0, 1):
                    yy = y + dy
                    if yy < 0 or yy >= cell:
                        continue
                    for dx in (-1, 0, 1):
                        if dx == 0 and dy == 0:
                            continue
                        xx = x + dx
                        if xx < 0 or xx >= cell:
                            continue
                        j = yy * cell + xx
                        weight = confidence[j]
                        if weight <= 0.0:
                            continue
                        weight_sum += weight
                        r_sum += r[j] * weight
                        g_sum += g[j] * weight
                        best = max(best, weight)
                if weight_sum > 0.0:
                    next_r[i] = r_sum / weight_sum
                    next_g[i] = g_sum / weight_sum
                    next_confidence[i] = best * decay
        r, g, confidence = next_r, next_g, next_confidence
    out = bytearray(raw)
    changed = 0
    abs_r = 0
    abs_g = 0
    low_alpha = 0
    for i in range(n):
        if alpha[i] >= limit:
            continue
        low_alpha += 1
        if confidence[i] <= 0.0:
            continue
        rv = max(0, min(255, round(r[i])))
        gv = max(0, min(255, round(g[i])))
        j = i * 4
        abs_r += abs(rv - out[j])
        abs_g += abs(gv - out[j + 1])
        out[j] = rv
        out[j + 1] = gv
        changed += 1
    assert out[2::4] == raw[2::4]
    assert out[3::4] == raw[3::4]
    return bytes(out), {
        "changed": changed,
        "low_alpha": low_alpha,
        "unreached": low_alpha - changed,
        "abs_r": abs_r,
        "abs_g": abs_g,
        "pixels": n,
    }


def extend_sheet(raw, width, height, cell, cols, frames, passes=6, decay=0.85, threshold=0.1):
    """Extend each frame cell without reading neighbouring cells."""
    rows = (frames + cols - 1) // cols
    if width != cols * cell or height != rows * cell or len(raw) != width * height * 4:
        raise ValueError("invalid sheet dimensions")
    out = bytearray(len(raw))
    total = {"changed": 0, "low_alpha": 0, "unreached": 0, "abs_r": 0, "abs_g": 0, "pixels": 0}
    for frame in range(frames):
        cx, cy = frame % cols, frame // cols
        source_cell = bytearray(cell * cell * 4)
        for y in range(cell):
            start = ((cy * cell + y) * width + cx * cell) * 4
            source_cell[y * cell * 4:(y + 1) * cell * 4] = raw[start:start + cell * 4]
        extended, metrics = extend_frame(source_cell, cell, passes, decay, threshold)
        for key in total:
            total[key] += metrics[key]
        for y in range(cell):
            start = ((cy * cell + y) * width + cx * cell) * 4
            out[start:start + cell * 4] = extended[y * cell * 4:(y + 1) * cell * 4]
    return bytes(out), total


def process_sheet(task):
    source, output, key, meta, passes, decay, threshold = task
    cell = meta["taille_case"]
    cols = meta["colonnes"]
    frames = meta["images"]
    png = source / "planches" / key
    raw = subprocess.run(["magick", str(png), "-depth", "8", "rgba:-"], check=True, stdout=subprocess.PIPE).stdout
    width = cols * cell
    height = len(raw) // (width * 4)
    extended, metrics = extend_sheet(raw, width, height, cell, cols, frames, passes, decay, threshold)
    target = output / "planches" / key
    subprocess.run(["magick", "-size", "%dx%d" % (width, height), "-depth", "8", "rgba:-", "PNG32:" + str(target)], input=extended, check=True)
    return key, target, metrics, hashlib.sha256(target.read_bytes()).hexdigest()


def manifest_path(source, requested):
    if requested:
        return requested
    found = sorted(source.glob("*.manifest.json"))
    if len(found) != 1:
        raise ValueError("SOURCE must contain exactly one *.manifest.json, or use --manifest")
    return found[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--passes", type=int, default=6)
    parser.add_argument("--decay", type=float, default=0.85)
    parser.add_argument("--threshold", type=float, default=0.1)
    parser.add_argument("--workers", type=int, default=1)
    args = parser.parse_args()
    source = args.source.resolve()
    output = args.output.resolve()
    if source == output:
        parser.error("SOURCE and OUTPUT must differ")
    if args.workers < 1:
        parser.error("--workers must be positive")
    meta_file = manifest_path(source, args.manifest)
    meta = json.loads(meta_file.read_text())
    cell = int(meta["taille_case"])
    cols = int(meta["colonnes"])
    frames = int(meta["images"])
    if cell <= 0 or cols <= 0 or frames <= 0 or not meta.get("planches"):
        parser.error("invalid flipbook manifest")
    (output / "planches").mkdir(parents=True, exist_ok=True)
    tasks = [(source, output, key, meta, args.passes, args.decay, args.threshold) for key in meta["planches"]]
    metrics = {}
    if args.workers == 1:
        results = map(process_sheet, tasks)
        for key, target, values, digest in results:
            metrics[key] = values
            entry = meta["planches"][key]
            entry["sha256_avant"] = entry.get("sha256_avant", entry["sha256"])
            entry["sha256"] = digest
            print(key, values, flush=True)
    else:
        methods = multiprocessing.get_all_start_methods()
        context = multiprocessing.get_context("fork") if "fork" in methods else None
        kwargs = {"mp_context": context} if context else {}
        with concurrent.futures.ProcessPoolExecutor(max_workers=args.workers, **kwargs) as pool:
            for key, target, values, digest in pool.map(process_sheet, tasks):
                metrics[key] = values
                entry = meta["planches"][key]
                entry["sha256_avant"] = entry.get("sha256_avant", entry["sha256"])
                entry["sha256"] = digest
                print(key, values, flush=True)
    meta["rg_extension"] = {
        "rule": "For integer A < ceil(threshold*255), R/G = confidence-weighted mean of 8 neighbours; A and B unchanged",
        "threshold": args.threshold,
        "threshold_byte": int(math.ceil(args.threshold * 255.0)),
        "passes": args.passes,
        "confidence_decay": args.decay,
        "neighbours": 8,
        "cell_independent": True,
        "unreached_pixels_unchanged": True,
    }
    marker = "R/G extended before BC3"
    if marker not in meta.get("canaux", ""):
        meta["canaux"] = meta.get("canaux", "") + "; " + marker + ", A and B unchanged"
    (output / meta_file.name).write_text(json.dumps(meta, ensure_ascii=False, indent=2) + "\n")
    (output / "extension_metrics.json").write_text(json.dumps(metrics, indent=2, sort_keys=True) + "\n")
    print(output / meta_file.name)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
