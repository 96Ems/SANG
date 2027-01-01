#!/usr/bin/env python3
"""Check a headless Street capture: PNG structure, size, non-empty image, repeatability.

Standard library only. Decodes 8-bit RGB or RGBA PNGs written without interlacing and
checks every chunk CRC. Fails when the size is not the expected one, when the image is
blank or nearly one colour, or when two captures of the same command differ by more
than the allowed number of channel values (default 0: the same driver must repeat).

Usage: python3 scripts/software_render_check.py WIDTH HEIGHT first.png [second.png]
"""
import collections
import struct
import sys
import zlib
from pathlib import Path


def read_png(path):
    data = Path(path).read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    pos, idat, ihdr = 8, [], None
    while pos + 12 <= len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        kind = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        crc = struct.unpack(">I", data[pos + 8 + length:pos + 12 + length])[0]
        if zlib.crc32(kind + body) & 0xFFFFFFFF != crc:
            raise ValueError(f"{path}: bad CRC in chunk {kind!r}")
        if kind == b"IHDR":
            ihdr = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"IEND":
            break
        pos += 12 + length
    if ihdr is None:
        raise ValueError(f"{path}: no IHDR")
    width, height, depth, color, _comp, _filt, interlace = ihdr
    if depth != 8 or color not in (2, 6) or interlace != 0:
        raise ValueError(f"{path}: unsupported PNG (depth {depth}, colour {color}, interlace {interlace})")
    bpp = 3 if color == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat))
    if len(raw) != height * (stride + 1):
        raise ValueError(f"{path}: decoded size {len(raw)} does not match {width}x{height}")
    rows, prev, p = [], bytearray(stride), 0
    for _ in range(height):
        f = raw[p]
        line = bytearray(raw[p + 1:p + 1 + stride])
        p += stride + 1
        if f == 1:
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 0xFF
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif f == 3:
            for i in range(stride):
                left = line[i - bpp] if i >= bpp else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif f == 4:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 0xFF
        elif f != 0:
            raise ValueError(f"{path}: unknown filter {f}")
        rows.append(bytes(line))
        prev = line
    return width, height, bpp, rows


def stats(path, width, height):
    w, h, bpp, rows = read_png(path)
    if (w, h) != (width, height):
        raise ValueError(f"{path}: size {w}x{h}, expected {width}x{height}")
    counts = collections.Counter()
    for row in rows:
        for i in range(0, len(row), bpp):
            counts[row[i:i + bpp]] += 1
    total = w * h
    top, top_n = counts.most_common(1)[0]
    return {
        "size": [w, h],
        "colours": len(counts),
        "dominant_share": round(top_n / total, 4),
        "dominant_colour": list(top),
    }, rows


def main(argv):
    if len(argv) < 3:
        print(__doc__, file=sys.stderr)
        return 2
    width, height = int(argv[0]), int(argv[1])
    first = argv[2]
    second = argv[3] if len(argv) > 3 else None
    info, rows_a = stats(first, width, height)
    problems = []
    if info["colours"] < 64:
        problems.append(f"{first}: only {info['colours']} colours (blank or flat image)")
    if info["dominant_share"] > 0.95:
        problems.append(f"{first}: {info['dominant_share']:.1%} of pixels share one colour")
    if second:
        _info_b, rows_b = stats(second, width, height)
        differing = sum(1 for a, b in zip(rows_a, rows_b) for x, y in zip(a, b) if x != y)
        info["differing_bytes_between_runs"] = differing
        if differing:
            problems.append(f"{second}: {differing} bytes differ from {first} (same command, same driver)")
    print(f"software_render_check: {first} {info}")
    if problems:
        for p in problems:
            print("software_render_check: " + p, file=sys.stderr)
        return 1
    print("software_render_check: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
