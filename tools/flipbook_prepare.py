#!/usr/bin/env python3
"""flipbook_prepare.py — Converts a TGA/EXR sheet into an R/G/A texture for SANG.

Output channels (RGBA8):
  R = heat                 -> HDR emission via the palette
  G = light on smoke       -> lighting received by the smoke
  B = unused (0)
  A = density               -> opacity / smoke mask

Usage:
  python3 -I flipbook_prepare.py input.tga output.rgba --cols 5 --rows 5 \
      [--heat-from luminance|alpha|red] [--invert-heat] [--gamma 2.2]

The input is a square sheet (size x size) divided into cols x rows cells.
The output is the same format: size x size RGBA8, cells in the same order.
Cell extraction into a texture array is done on the CPU in
 gpu_fx_set_flipbook (sang/render/gpu_fx_flipbook.blood).

Examples with the CC0 Unity sources:
  python3 -I flipbook_prepare.py Explosion02HD_5x5.tga out.rgba --cols 5 --rows 5
  python3 -I flipbook_prepare.py FireBall03_8x8.tga out.rgba --cols 8 --rows 8 \
      --heat-from luminance
"""
import argparse
import struct
import sys


def read_tga(path):
    """Reads an uncompressed or RLE TGA, returns (width, height, RGBA pixels)."""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 18:
        raise ValueError("TGA too short")
    id_len = data[0]
    cmap_type = data[1]
    img_type = data[2]
    cmap_start = struct.unpack_from("<H", data, 3)[0]
    cmap_len = struct.unpack_from("<H", data, 5)[0]
    cmap_bits = data[7]
    x0 = struct.unpack_from("<H", data, 8)[0]
    y0 = struct.unpack_from("<H", data, 10)[0]
    width = struct.unpack_from("<H", data, 12)[0]
    height = struct.unpack_from("<H", data, 14)[0]
    bpp = data[16]
    desc = data[17]
    if cmap_type != 0:
        raise ValueError("TGA with palette not supported")
    if img_type not in (2, 3, 10, 11):
        raise ValueError(f"TGA type {img_type} not supported (expected 2,3,10,11)")
    offset = 18 + id_len
    top_origin = (desc & 0x20) != 0
    right_origin = (desc & 0x10) != 0
    npx = width * height
    pixels = bytearray(npx * 4)

    def read_px(pos):
        if bpp == 32:
            b, g, r, a = data[pos], data[pos + 1], data[pos + 2], data[pos + 3]
            return r, g, b, a
        if bpp == 24:
            b, g, r = data[pos], data[pos + 1], data[pos + 2]
            return r, g, b, 255
        if bpp == 16:
            v = struct.unpack_from("<H", data, pos)[0]
            r = ((v >> 10) & 0x1F) * 255 // 31
            g = ((v >> 5) & 0x1F) * 255 // 31
            b = (v & 0x1F) * 255 // 31
            a = 255 if (v & 0x8000) else 0
            return r, g, b, a
        if bpp == 8:
            v = data[pos]
            return v, v, v, 255
        raise ValueError(f"BPP {bpp} not supported")

    px_size = bpp // 8
    if img_type in (2, 3):  # uncompressed
        pos = offset
        for i in range(npx):
            r, g, b, a = read_px(pos)
            pos += px_size
            # TGA origin: bottom-left by default
            src_x = i % width
            src_y = i // width
            if not top_origin:
                src_y = height - 1 - src_y
            if right_origin:
                src_x = width - 1 - src_x
            dst = (src_y * width + src_x) * 4
            pixels[dst] = r
            pixels[dst + 1] = g
            pixels[dst + 2] = b
            pixels[dst + 3] = a
    else:  # RLE
        pos = offset
        i = 0
        while i < npx:
            header = data[pos]
            pos += 1
            count = (header & 0x7F) + 1
            if header & 0x80:  # run-length packet
                r, g, b, a = read_px(pos)
                pos += px_size
                for _ in range(count):
                    src_x = i % width
                    src_y = i // width
                    if not top_origin:
                        src_y = height - 1 - src_y
                    if right_origin:
                        src_x = width - 1 - src_x
                    dst = (src_y * width + src_x) * 4
                    pixels[dst] = r
                    pixels[dst + 1] = g
                    pixels[dst + 2] = b
                    pixels[dst + 3] = a
                    i += 1
            else:  # raw packet
                for _ in range(count):
                    r, g, b, a = read_px(pos)
                    pos += px_size
                    src_x = i % width
                    src_y = i // width
                    if not top_origin:
                        src_y = height - 1 - src_y
                    if right_origin:
                        src_x = width - 1 - src_x
                    dst = (src_y * width + src_x) * 4
                    pixels[dst] = r
                    pixels[dst + 1] = g
                    pixels[dst + 2] = b
                    pixels[dst + 3] = a
                    i += 1
    return width, height, pixels


def read_exr(path):
    """Reads an uncompressed (or zip) scanline EXR, returns (width, height, RGBA float pixels)."""
    # Minimal EXR reader: parses header, finds first scanline chunk.
    # Supports: no compression, ZIPS, RLE. Half float and float channels.
    import zlib

    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x76\x2f\x31\x01":
        raise ValueError("Not an EXR file")
    pos = 4
    version = struct.unpack_from("<I", data, pos)[0]
    pos += 4
    if version & 0x200:  # tiled
        raise ValueError("EXR tiled not supported")
    if version & 0x1000:  # deep data
        raise ValueError("EXR deep not supported")
    # Parse header attributes
    channels = {}
    compression = 0
    width = height = 0
    while True:
        # attribute name
        end = data.index(b"\x00", pos)
        name = data[pos:end].decode("ascii")
        pos = end + 1
        if name == "":
            break
        end = data.index(b"\x00", pos)
        attr_type = data[pos:end].decode("ascii")
        pos = end + 1
        size = struct.unpack_from("<I", data, pos)[0]
        pos += 4
        value = data[pos:pos + size]
        pos += size
        if name == "channels":
            cpos = 0
            while cpos < len(value):
                cend = value.index(b"\x00", cpos)
                cname = value[cpos:cend].decode("ascii")
                cpos = cend + 1
                pix_type = struct.unpack_from("<i", value, cpos)[0]
                cpos += 4
                plinear = value[cpos]
                cpos += 1
                cpos += 3  # reserved
                xs = struct.unpack_from("<i", value, cpos)[0]
                cpos += 4
                ys = struct.unpack_from("<i", value, cpos)[0]
                cpos += 4
                channels[cname] = (pix_type, xs, ys)
        elif name == "compression":
            compression = value[0]
        elif name == "dataWindow":
            x0, y0, x1, y1 = struct.unpack_from("<iiii", value, 0)
            width = x1 - x0 + 1
            height = y1 - y0 + 1
        elif name == "displayWindow":
            pass
    if width == 0 or height == 0:
        raise ValueError("dataWindow missing")
    # Find channel offsets in the pixel data
    chan_list = sorted(channels.keys())
    nch = len(chan_list)
    # bytes per pixel per channel
    def ch_bytes(pix_type):
        return 2 if pix_type == 1 else 4  # 1=HALF, 2=FLOAT
    # Scanline offset table
    table_size = (height + 15) // 16 if compression in (2, 3) else height
    # Actually: lines in buffer per chunk
    lines_per_chunk = 1
    if compression == 2:  # ZIPS
        lines_per_chunk = 16
    elif compression == 3:  # ZIP
        lines_per_chunk = 16
    elif compression == 4:  # RLE
        lines_per_chunk = 8
    elif compression == 5:  # ZS
        lines_per_chunk = 16
    elif compression == 6:  # PXR24
        lines_per_chunk = 16
    nchunks = (height + lines_per_chunk - 1) // lines_per_chunk
    table_off = pos
    pos += nchunks * 8
    # Read chunks
    pixels = bytearray(width * height * 4)  # RGBA8 output
    # We need float buffers per channel
    chan_data = {}
    for cname in chan_list:
        chan_data[cname] = [0.0] * (width * height)
    for ci in range(nchunks):
        chunk_off = struct.unpack_from("<Q", data, table_off + ci * 8)[0]
        if chunk_off == 0:
            continue
        cy = struct.unpack_from("<i", data, chunk_off)[0]
        csize = struct.unpack_from("<i", data, chunk_off + 4)[0]
        cdata = data[chunk_off + 8:chunk_off + 8 + csize]
        if compression == 2:
            cdata = zlib.decompress(cdata)
        elif compression == 3:
            cdata = zlib.decompress(cdata)
        elif compression == 8:  # DWAA
            raise ValueError("EXR DWAA not supported")
        # Parse scanline block: y, data_size, then channels
        nlines = min(lines_per_chunk, height - cy)
        # Channel data is planar: all scanlines of channel 0, then channel 1...
        # Actually EXR scanline: for each scanline, all channels interleaved per pixel
        # No: EXR stores per-channel planar within a chunk for zip, interleaved for no compression
        if compression == 0:
            # No compression: interleaved per scanline
            p = 0
            for line in range(nlines):
                y = cy + line
                for x in range(width):
                    for cname in chan_list:
                        pt, xs, ys = channels[cname]
                        nb = ch_bytes(pt)
                        raw = cdata[p:p + nb]
                        p += nb
                        if pt == 1:  # half
                            val = struct.unpack("<e", raw)[0]
                        else:
                            val = struct.unpack("<f", raw)[0]
                        chan_data[cname][y * width + x] = val
        else:
            # Compressed: planar per channel, then per scanline
            # First, de-predict if needed (zlib already undone the deflate;
            # EXR applies a predictor + reorder before deflate)
            # Reorder: split into two halves, interleave
            def reorder(buf):
                n = len(buf)
                out = bytearray(n)
                h = (n + 1) // 2
                for i in range(n):
                    if i % 2 == 0:
                        out[i] = buf[i // 2]
                    else:
                        out[i] = buf[h + i // 2]
                return bytes(out)
            def unpredict(buf):
                out = bytearray(buf)
                for i in range(1, len(out)):
                    out[i] = (out[i] + out[i - 1] - 128) & 0xFF
                return bytes(out)
            cdata = reorder(cdata)
            cdata = unpredict(cdata)
            p = 0
            for cname in chan_list:
                pt, xs, ys = channels[cname]
                nb = ch_bytes(pt)
                for line in range(nlines):
                    y = cy + line
                    for x in range(width):
                        raw = cdata[p:p + nb]
                        p += nb
                        if pt == 1:
                            val = struct.unpack("<e", raw)[0]
                        else:
                            val = struct.unpack("<f", raw)[0]
                        chan_data[cname][y * width + x] = val
    # Compose RGBA8
    def get(cname, idx, default=0.0):
        if cname in chan_data:
            return chan_data[cname][idx]
        return default
    for i in range(width * height):
        r = get("R", i)
        g = get("G", i)
        b = get("B", i)
        a = get("A", i, 1.0)
        pixels[i * 4] = max(0, min(255, int(r * 255.0 + 0.5)))
        pixels[i * 4 + 1] = max(0, min(255, int(g * 255.0 + 0.5)))
        pixels[i * 4 + 2] = max(0, min(255, int(b * 255.0 + 0.5)))
        pixels[i * 4 + 3] = max(0, min(255, int(a * 255.0 + 0.5)))
    return width, height, pixels



def resample_nearest(src, src_w, src_h, dst_w, dst_h):
    """Nearest-neighbor resample of RGBA bytearray."""
    out = bytearray(dst_w * dst_h * 4)
    for y in range(dst_h):
        sy = min(src_h - 1, y * src_h // dst_h)
        for x in range(dst_w):
            sx = min(src_w - 1, x * src_w // dst_w)
            si = (sy * src_w + sx) * 4
            di = (y * dst_w + x) * 4
            out[di:di+4] = src[si:si+4]
    return out

def convert(width, height, pixels, args):
    """Converts source RGBA into R=heat, G=smoke_light, B=0, A=density."""
    out = bytearray(width * height * 4)
    gamma = args.gamma
    for i in range(width * height):
        r = pixels[i * 4] / 255.0
        g = pixels[i * 4 + 1] / 255.0
        b = pixels[i * 4 + 2] / 255.0
        a = pixels[i * 4 + 3] / 255.0
        # Luminance
        lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
        if args.heat_from == "luminance":
            heat = lum
        elif args.heat_from == "alpha":
            heat = a
        elif args.heat_from == "red":
            heat = r
        else:
            heat = lum
        if args.invert_heat:
            heat = 1.0 - heat
        # Density from alpha (or luminance if no alpha)
        density = a
        if args.density_from == "luminance":
            density = lum
        elif args.density_from == "alpha":
            density = a
        # Smoke light: inverse of heat (cooler areas = more smoke lit)
        smoke_light = (1.0 - heat) * density
        # Apply gamma
        heat = max(0.0, min(1.0, heat)) ** (1.0 / gamma)
        density = max(0.0, min(1.0, density)) ** (1.0 / gamma)
        smoke_light = max(0.0, min(1.0, smoke_light))
        out[i * 4] = int(heat * 255.0 + 0.5)
        out[i * 4 + 1] = int(smoke_light * 255.0 + 0.5)
        out[i * 4 + 2] = 0
        out[i * 4 + 3] = int(density * 255.0 + 0.5)
    return out


def main():
    ap = argparse.ArgumentParser(description="TGA/EXR sheet -> SANG R/G/A texture")
    ap.add_argument("input")
    ap.add_argument("output")
    ap.add_argument("--cols", type=int, default=5)
    ap.add_argument("--rows", type=int, default=5)
    ap.add_argument("--heat-from", choices=["luminance", "alpha", "red"], default="luminance")
    ap.add_argument("--density-from", choices=["luminance", "alpha"], default="alpha")
    ap.add_argument("--invert-heat", action="store_true")
    ap.add_argument("--gamma", type=float, default=2.2)
    ap.add_argument("--output-size", type=int, default=0, help="Resample sheet to this size (must be divisible by cols)")
    args = ap.parse_args()
    if args.input.lower().endswith(".tga"):
        w, h, px = read_tga(args.input)
    elif args.input.lower().endswith(".exr"):
        w, h, px = read_exr(args.input)
    else:
        print("Unsupported format (TGA or EXR)", file=sys.stderr)
        return 1
    if w != h:
        print(f"Warning: non-square sheet {w}x{h}", file=sys.stderr)
    if args.output_size > 0:
        target = args.output_size
        if target % args.cols != 0:
            print(f"Error: output-size {target} not divisible by {args.cols}", file=sys.stderr)
            return 1
        px = resample_nearest(px, w, h, target, target)
        w = h = target
        print(f"Resampled: -> {w}x{h} (cell={w // args.cols})", file=sys.stderr)
    if w % args.cols != 0 or h % args.rows != 0:
        print(f"Error: {w}x{h} not divisible by {args.cols}x{args.rows}", file=sys.stderr)
        return 1
    out = convert(w, h, px, args)
    with open(args.output, "wb") as f:
        f.write(out)
    cell = w // args.cols
    frames = args.cols * args.rows
    total = frames * cell * cell * 4
    print(f"OK: {w}x{h} -> {args.output} ({len(out)} bytes, {frames} frames of {cell}x{cell}, {total} bytes extracted)")
    return 0


if __name__ == "__main__":
    sys.exit(main())