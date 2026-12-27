// SANG GPU textures (package sang, FFI C):
// REAL decoding of PNG/JPEG images embedded in GLB, conversion
// exact sRGB (IEC 61966-2-1 transfer function) and mipmap generation
// by 2x2 box filtering in LINEAR space.
//
// This file does NOT depend on wgpu: it compiles as strict C23 with or without
// the wgpu includes (workspace Clang gate). The GPU side (WGPU textures,
// samplers, textured pipelines) lives in gpu_renderer.c which calls these
// pure functions. All exposed functions are prefixed sang_gpu_*
// (sang package FFI symbol pattern) and WITHOUT global state: they are
// testable from Blood without a GPU device (provide { sang.GpuHost }).
//
// Decoding: libpng (simplified png_image_* API) for PNG — handles palette,
// 16-bit, Adam7 interlaced, tRNS — and libjpeg (jpeg_mem_src) for JPEG —
// handles baseline AND progressive (SOF2) transparently. Any decoding error
// is an EXPLICIT return code (never exit(): the libjpeg error handler
// is diverted by setjmp/longjmp).
//
// Exact contracts (mirror of Blood tests and the Python reference from
// the proof script):
//   - decoded output: RGBA8, sRGB bytes as stored in the file
//     (no conversion at decode time; sRGB->linear conversion is
//     done by the WGPU RGBA8UnormSrgb format at sampling time);
//   - srgb_to_linear / linear_to_srgb: exact piecewise, domain [0,1]
//     (out-of-domain clamped), internal computation in double;
//   - mipmaps: full chain down to 1x1; each level is the average
//     of the parent 2x2 texels (edges replicated by clamp) computed in
//     LINEAR (srgb_to_linear per RGB channel, average, linear_to_srgb,
//     half-up rounding: floor(x*255 + 0.5) clamped [0,255]); alpha is
//     averaged directly (already linear) with the same rounding.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
// Windows has no system libpng/libjpeg: decode with stb_image instead
// (public domain / MIT dual license, vendored at third-party/stb_image.h,
// pinned commit 21866938dc8288aec83f31bb02e655a0d3847cd7, SHA-256
// dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020).
// Only the PNG and JPEG decoders are compiled in. Same decoded contract:
// RGBA8 out, sRGB bytes as stored in the file. Byte-parity with the
// libpng/libjpeg reference is checked by the texture test lot.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_BMP
#define STBI_NO_PSD
#define STBI_NO_TGA
#define STBI_NO_GIF
#define STBI_NO_HDR
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_LINEAR
#include "stb_image.h"
#else
#include <setjmp.h>
#include <png.h>
#include <jpeglib.h>
#endif

// Return codes (0 = success) — documented in docs/API.md.
#define SANG_TEX_OK 0u
#define SANG_TEX_ERR_ARG 1u       // null pointers / invalid lengths
#define SANG_TEX_ERR_FORMAT 2u    // magic is neither PNG nor JPEG
#define SANG_TEX_ERR_PNG 3u       // libpng decode failure
#define SANG_TEX_ERR_JPEG 4u      // libjpeg decode failure
#define SANG_TEX_ERR_CAP 5u       // output buffer too small (dims re-read in out_info)
#define SANG_TEX_ERR_DIM 6u       // invalid dimensions or overflow
#define SANG_TEX_ERR_MEMORY 7u    // allocation failed
#define SANG_TEX_ERR_MIME 8u      // detected magic != declared mime

#define SANG_TEX_FMT_PNG 1u
#define SANG_TEX_FMT_JPEG 2u

// Safety bounds (beyond: explicit refusal BEFORE any allocation,
// never a giant allocation followed by OOM).
// SANG_TEX_MAX_DIM = 4096: 4096x4096x4 = 64 MiB exactly is still possible
// (game assets: 32x32 to 1024x1024); 16384x16384 (1 GiB level0 + ~1.33 GiB
// of mips) is refused at probe, before any malloc.
#define SANG_TEX_MAX_DIM 4096u
// Level 0 byte ceiling (RGBA8): 64 MiB. The full mipmap chain
// adds ~1/3 (box 2x2) -> ~85 MiB total, fits on a 4 GiB GPU.
#define SANG_TEX_MAX_LEVEL0_BYTES (64uLL * 1024u * 1024u)

// ---------------------------------------------------------------------------
// Sniffing / headers (probe WITHOUT full decoding)
// ---------------------------------------------------------------------------

static int sang_tex_sniff(const uint8_t *bytes, uint64_t len) {
    static const uint8_t png_sig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    if (len >= 8u && memcmp(bytes, png_sig, 8u) == 0) return (int)SANG_TEX_FMT_PNG;
    if (len >= 3u && bytes[0] == 0xFFu && bytes[1] == 0xD8u && bytes[2] == 0xFFu) return (int)SANG_TEX_FMT_JPEG;
    return 0;
}

// PNG dimensions from IHDR (fixed offset after signature + length + type).
static int sang_tex_png_dims(const uint8_t *bytes, uint64_t len, uint32_t *out_w, uint32_t *out_h) {
    if (len < 33u) return 0;
    // bytes[8..12) = IHDR length (big-endian) must be 13, bytes[12..16) = "IHDR".
    if (bytes[8] != 0u || bytes[9] != 0u || bytes[10] != 0u || bytes[11] != 13u) return 0;
    if (memcmp(bytes + 12, "IHDR", 4u) != 0) return 0;
    uint32_t w = ((uint32_t)bytes[16] << 24) | ((uint32_t)bytes[17] << 16) | ((uint32_t)bytes[18] << 8) | (uint32_t)bytes[19];
    uint32_t h = ((uint32_t)bytes[20] << 24) | ((uint32_t)bytes[21] << 16) | ((uint32_t)bytes[22] << 8) | (uint32_t)bytes[23];
    if (w == 0u || h == 0u || w > SANG_TEX_MAX_DIM || h > SANG_TEX_MAX_DIM) return 0;
    // Level 0 byte ceiling BEFORE any allocation.
    if ((uint64_t)w * (uint64_t)h * 4u > SANG_TEX_MAX_LEVEL0_BYTES) return 0;
    *out_w = w;
    *out_h = h;
    return 1;
}

// JPEG dimensions: marker walk to the first SOF (baseline,
// extended or progressive). Bounded by len, handles markers without length.
static int sang_tex_jpeg_dims(const uint8_t *bytes, uint64_t len, uint32_t *out_w, uint32_t *out_h) {
    uint64_t off = 2u; // after SOI (FFD8)
    while (off + 4u <= len) {
        if (bytes[off] != 0xFFu) { off += 1u; continue; }
        uint8_t marker = bytes[off + 1u];
        if (marker == 0xFFu) { off += 1u; continue; } // fill byte
        if (marker == 0xD8u || marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u)) { off += 2u; continue; }
        if (marker == 0xD9u) break; // EOI before SOF: invalid
        if (off + 4u > len) break;
        uint16_t seglen = (uint16_t)((bytes[off + 2u] << 8) | bytes[off + 3u]);
        if (seglen < 2u) return 0;
        int is_sof = (marker >= 0xC0u && marker <= 0xC3u) || (marker >= 0xC5u && marker <= 0xC7u)
                  || (marker >= 0xC9u && marker <= 0xCBu) || (marker >= 0xCDu && marker <= 0xCFu);
        if (is_sof) {
            if (seglen < 8u || off + 2u + (uint64_t)seglen > len) return 0;
            uint32_t h = (uint32_t)((bytes[off + 5u] << 8) | bytes[off + 6u]);
            uint32_t w = (uint32_t)((bytes[off + 7u] << 8) | bytes[off + 8u]);
            if (w == 0u || h == 0u || w > SANG_TEX_MAX_DIM || h > SANG_TEX_MAX_DIM) return 0;
            // Level 0 byte ceiling BEFORE any allocation.
            if ((uint64_t)w * (uint64_t)h * 4u > SANG_TEX_MAX_LEVEL0_BYTES) return 0;
            *out_w = w;
            *out_h = h;
            return 1;
        }
        if (marker == 0xDAu) break; // SOS before SOF: invalid
        off += 2u + (uint64_t)seglen;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// API FFI : probe + decode
// ---------------------------------------------------------------------------

// out_info (cap >= 4) receives: [0]=width, [1]=height, [2]=format
// (1=PNG, 2=JPEG), [3]=required RGBA bytes (w*h*4). Return: code
// SANG_TEX_* (0 = success). WITHOUT full decoding (headers only).
uint64_t sang_gpu_tex_probe(const uint8_t *bytes, uint64_t len, uint64_t *out_info, uint64_t out_cap) {
    if (!bytes || !out_info || out_cap < 4u || len == 0u) return SANG_TEX_ERR_ARG;
    int fmt = sang_tex_sniff(bytes, len);
    uint32_t w = 0u, h = 0u;
    int ok = 0;
    if (fmt == (int)SANG_TEX_FMT_PNG) ok = sang_tex_png_dims(bytes, len, &w, &h);
    else if (fmt == (int)SANG_TEX_FMT_JPEG) ok = sang_tex_jpeg_dims(bytes, len, &w, &h);
    if (fmt == 0) return SANG_TEX_ERR_FORMAT;
    if (!ok) return SANG_TEX_ERR_DIM;
    out_info[0] = (uint64_t)w;
    out_info[1] = (uint64_t)h;
    out_info[2] = (uint64_t)fmt;
    out_info[3] = (uint64_t)w * (uint64_t)h * 4u;
    return SANG_TEX_OK;
}

#if !defined(_WIN32)
// libjpeg error handler: longjmp instead of exit() (never silent
// process exit from a library).
struct SangJpegErr {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
};

static void sang_jpeg_error_exit(j_common_ptr cinfo) {
    struct SangJpegErr *err = (struct SangJpegErr *)cinfo->err;
    longjmp(err->jb, 1);
}
#endif

#if defined(_WIN32)
// stb_image backend (Windows): same contract as the libpng/libjpeg path —
// RGBA8 out, sRGB bytes as stored, explicit error codes, dimensions
// re-checked against the probe. stbi_load_from_memory takes an int length.
static uint64_t sang_tex_decode_stb(const uint8_t *bytes, uint64_t len, uint8_t *out_rgba, uint64_t cap,
                                    uint32_t w, uint32_t h, uint64_t err) {
    uint64_t need = (uint64_t)w * (uint64_t)h * 4u;
    if (cap < need) return SANG_TEX_ERR_CAP;
    if (len > (uint64_t)0x7FFFFFFF) return SANG_TEX_ERR_ARG;
    int sw = 0, sh = 0, sn = 0;
    stbi_uc *decoded = stbi_load_from_memory(bytes, (int)len, &sw, &sh, &sn, 4);
    if (!decoded) return err;
    if (sw != (int)w || sh != (int)h || sw <= 0 || sh <= 0) {
        stbi_image_free(decoded);
        return SANG_TEX_ERR_DIM;
    }
    memcpy(out_rgba, decoded, (size_t)need);
    stbi_image_free(decoded);
    return SANG_TEX_OK;
}
#endif

static uint64_t sang_tex_decode_png(const uint8_t *bytes, uint64_t len, uint8_t *out_rgba, uint64_t cap,
                                    uint32_t w, uint32_t h) {
#if defined(_WIN32)
    return sang_tex_decode_stb(bytes, len, out_rgba, cap, w, h, SANG_TEX_ERR_PNG);
#else
    png_image img;
    memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, bytes, (size_t)len)) {
        png_image_free(&img);
        return SANG_TEX_ERR_PNG;
    }
    img.format = PNG_FORMAT_RGBA;
    uint64_t need = (uint64_t)w * (uint64_t)h * 4u;
    if (cap < need) {
        png_image_free(&img);
        return SANG_TEX_ERR_CAP;
    }
    if (!png_image_finish_read(&img, NULL /* background */, out_rgba, 0 /* row_stride */, NULL /* colormap */)) {
        png_image_free(&img);
        return SANG_TEX_ERR_PNG;
    }
    png_image_free(&img);
    return SANG_TEX_OK;
#endif
}

static uint64_t sang_tex_decode_jpeg(const uint8_t *bytes, uint64_t len, uint8_t *out_rgba, uint64_t cap,
                                     uint32_t w, uint32_t h) {
    uint64_t need = (uint64_t)w * (uint64_t)h * 4u;
    if (cap < need) return SANG_TEX_ERR_CAP;
#if defined(_WIN32)
    return sang_tex_decode_stb(bytes, len, out_rgba, cap, w, h, SANG_TEX_ERR_JPEG);
#else
    struct jpeg_decompress_struct cinfo;
    struct SangJpegErr jerr;
    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = sang_jpeg_error_exit;
    if (setjmp(jerr.jb)) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_JPEG;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, (unsigned char *)bytes, (unsigned long)len);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_JPEG;
    }
    // Direct RGBA output if libjpeg-turbo extensions are available.
    // NOTE: JCS_EXT_RGBA is an ENUM VALUE (J_COLOR_SPACE), not a
    // macro — << #if defined(JCS_EXT_RGBA) >> is therefore always false (code
    // dead, flagged in review). The portable feature test is the macro
    // JCS_EXTENSIONS, defined by libjpeg-turbo in jpeglib.h when the
    // extensions (including JCS_EXT_RGBA) are compiled.
#ifdef JCS_EXTENSIONS
    cinfo.out_color_space = JCS_EXT_RGBA;
#else
    cinfo.out_color_space = JCS_RGB;
#endif
    if (!jpeg_start_decompress(&cinfo)) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_JPEG;
    }
    uint32_t ow = cinfo.output_width;
    uint32_t oh = cinfo.output_height;
    if (ow != w || oh != h || ow == 0u || oh == 0u || ow > SANG_TEX_MAX_DIM || oh > SANG_TEX_MAX_DIM) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_DIM;
    }
#ifdef JCS_EXTENSIONS
    // L3: DEFENSIVE check before RGBA writes — the direct path
    // writes 4 bytes per pixel; if the library does not produce
    // exactly 4 components (unexpected behavior), EXPLICIT error
    // instead of out-of-format writes.
    if (cinfo.output_components != 4) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_JPEG;
    }
    // Direct RGBA path (libjpeg-turbo extensions): alpha = 255 for a
    // 3-component JPEG. Verified byte-identical to the RGB + expansion path
    // and to ImageMagick (decode-check harness).
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = (JSAMPROW)(out_rgba + (uint64_t)cinfo.output_scanline * (uint64_t)ow * 4u);
        jpeg_read_scanlines(&cinfo, &row, 1u);
    }
#else
    // L3 (symmetric): the RGB + expansion path expects 3 components.
    if (cinfo.output_components != 3) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_JPEG;
    }
    uint8_t *rgb = (uint8_t *)malloc((size_t)ow * (size_t)oh * 3u);
    if (!rgb) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_MEMORY;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = (JSAMPROW)(rgb + (uint64_t)cinfo.output_scanline * (uint64_t)ow * 3u);
        jpeg_read_scanlines(&cinfo, &row, 1u);
    }
    for (uint64_t i = 0u; i < (uint64_t)ow * (uint64_t)oh; i++) {
        out_rgba[i * 4u + 0u] = rgb[i * 3u + 0u];
        out_rgba[i * 4u + 1u] = rgb[i * 3u + 1u];
        out_rgba[i * 4u + 2u] = rgb[i * 3u + 2u];
        out_rgba[i * 4u + 3u] = 255u;
    }
    free(rgb);
#endif
    if (!jpeg_finish_decompress(&cinfo)) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_JPEG;
    }
    jpeg_destroy_decompress(&cinfo);
    return SANG_TEX_OK;
#endif
}

// Decodes a PNG or JPEG image (detected by magic) to RGBA8.
// out_info (cap >= 4) receives [0]=w, [1]=h, [2]=format, [3]=bytes written.
// `declared_format`: 0 = no check, 1 = require PNG, 2 = require JPEG
// (magic check vs mimeType declared on the Blood side — SANG_TEX_ERR_MIME error).
uint64_t sang_gpu_tex_decode(const uint8_t *bytes, uint64_t len, uint8_t *out_rgba, uint64_t cap,
                             uint64_t declared_format, uint64_t *out_info, uint64_t out_cap) {
    if (!bytes || !out_info || out_cap < 4u || len == 0u) return SANG_TEX_ERR_ARG;
    int fmt = sang_tex_sniff(bytes, len);
    if (fmt == 0) return SANG_TEX_ERR_FORMAT;
    if (declared_format != 0u && (uint64_t)fmt != declared_format) return SANG_TEX_ERR_MIME;
    uint32_t w = 0u, h = 0u;
    int ok = (fmt == (int)SANG_TEX_FMT_PNG) ? sang_tex_png_dims(bytes, len, &w, &h)
                                            : sang_tex_jpeg_dims(bytes, len, &w, &h);
    if (!ok) return SANG_TEX_ERR_DIM;
    uint64_t need = (uint64_t)w * (uint64_t)h * 4u;
    // Double ceiling check before the caller allocates.
    if (need > SANG_TEX_MAX_LEVEL0_BYTES) return SANG_TEX_ERR_DIM;
    out_info[0] = (uint64_t)w;
    out_info[1] = (uint64_t)h;
    out_info[2] = (uint64_t)fmt;
    out_info[3] = need;
    if (!out_rgba || cap < need) return SANG_TEX_ERR_CAP;
    uint64_t rc = (fmt == (int)SANG_TEX_FMT_PNG)
        ? sang_tex_decode_png(bytes, len, out_rgba, cap, w, h)
        : sang_tex_decode_jpeg(bytes, len, out_rgba, cap, w, h);
    if (rc != SANG_TEX_OK) return rc;
    out_info[3] = need;
    return SANG_TEX_OK;
}

// ---------------------------------------------------------------------------
// sRGB <-> linear conversion (IEC 61966-2-1, exact piecewise, internal double)
// Domain [0,1]; out-of-domain clamped. Mirror of the hardware conversion
// RGBA8UnormSrgb and of the Python reference from the proof script.
// ---------------------------------------------------------------------------

static double sang_tex_srgb_to_linear_double(double c) {
    if (c <= 0.0) return 0.0;
    if (c >= 1.0) return 1.0;
    if (c <= 0.04045) return c / 12.92;
    double v = (c + 0.055) / 1.055;
    return pow(v, 2.4);
}

static double sang_tex_linear_to_srgb_double(double c) {
    if (c <= 0.0) return 0.0;
    if (c >= 1.0) return 1.0;
    if (c <= 0.0031308) return c * 12.92;
    return 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

float sang_gpu_tex_srgb_to_linear(float c) {
    return (float)sang_tex_srgb_to_linear_double((double)c);
}

float sang_gpu_tex_linear_to_srgb(float c) {
    return (float)sang_tex_linear_to_srgb_double((double)c);
}

// ---------------------------------------------------------------------------
// Mipmaps: full chain, 2x2 box in linear space
// ---------------------------------------------------------------------------

// Number of levels in the full chain (level 0 included): divide by
// two (floor, min 1) down to 1x1. E.g. 1024->11, 32->6, 3x3->2, 5x3->3.
uint64_t sang_gpu_tex_mip_levels(uint64_t w, uint64_t h) {
    if (w == 0u || h == 0u) return 0u;
    uint64_t levels = 1u;
    while (w > 1u || h > 1u) {
        w = w > 1u ? w / 2u : 1u;
        h = h > 1u ? h / 2u : 1u;
        levels += 1u;
    }
    return levels;
}

// Next level dimensions (floor, min 1 per axis). out (cap >= 2).
uint64_t sang_gpu_tex_mip_next_dims(uint64_t w, uint64_t h, uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 2u || w == 0u || h == 0u) return SANG_TEX_ERR_ARG;
    out[0] = w > 1u ? w / 2u : 1u;
    out[1] = h > 1u ? h / 2u : 1u;
    return SANG_TEX_OK;
}

// Generates ONE mip level from the parent level (RGBA8 sRGB):
// dst_dims = (max(1,w/2), max(1,h/2)). Each destination texel averages the
// parent 2x2 texels (indices clamped at edges for odd dimensions):
// RGB converted to linear (double), averaged, converted back to sRGB
// with half-up rounding floor(x*255+0.5) clamped [0,255]; alpha averaged
// directly (linear) with the same rounding. Return: SANG_TEX_* code.
// Signature aligned with the Blood FFI slice expansion: each [u8]
// contributes (ptr, len) — src_len must cover src_w*src_h*4 bytes.
uint64_t sang_gpu_tex_generate_mip(const uint8_t *src, uint64_t src_len, uint64_t src_w, uint64_t src_h,
                                   uint8_t *dst, uint64_t dst_cap) {
    if (!src || !dst || src_w == 0u || src_h == 0u) return SANG_TEX_ERR_ARG;
    if (src_w > SANG_TEX_MAX_DIM || src_h > SANG_TEX_MAX_DIM) return SANG_TEX_ERR_DIM;
    if (src_len < src_w * src_h * 4u) return SANG_TEX_ERR_ARG;
    uint64_t dw = src_w > 1u ? src_w / 2u : 1u;
    uint64_t dh = src_h > 1u ? src_h / 2u : 1u;
    uint64_t need = dw * dh * 4u;
    if (dst_cap < need) return SANG_TEX_ERR_CAP;
    for (uint64_t y = 0u; y < dh; y++) {
        for (uint64_t x = 0u; x < dw; x++) {
            double sum_r = 0.0, sum_g = 0.0, sum_b = 0.0, sum_a = 0.0;
            uint64_t count = 0u;
            for (uint64_t dy = 0u; dy < 2u; dy++) {
                for (uint64_t dx = 0u; dx < 2u; dx++) {
                    uint64_t sx = x * 2u + dx;
                    uint64_t sy = y * 2u + dy;
                    if (sx >= src_w) sx = src_w - 1u; // edge: replication by clamp
                    if (sy >= src_h) sy = src_h - 1u;
                    const uint8_t *p = src + (sy * src_w + sx) * 4u;
                    sum_r += sang_tex_srgb_to_linear_double((double)p[0] / 255.0);
                    sum_g += sang_tex_srgb_to_linear_double((double)p[1] / 255.0);
                    sum_b += sang_tex_srgb_to_linear_double((double)p[2] / 255.0);
                    sum_a += (double)p[3] / 255.0; // alpha already linear
                    count += 1u;
                }
            }
            double inv = 1.0 / (double)count;
            uint8_t *d = dst + (y * dw + x) * 4u;
            double lr = sang_tex_linear_to_srgb_double(sum_r * inv);
            double lg = sang_tex_linear_to_srgb_double(sum_g * inv);
            double lb = sang_tex_linear_to_srgb_double(sum_b * inv);
            double la = sum_a * inv;
            long rr = (long)floor(lr * 255.0 + 0.5);
            long rg = (long)floor(lg * 255.0 + 0.5);
            long rb = (long)floor(lb * 255.0 + 0.5);
            long ra = (long)floor(la * 255.0 + 0.5);
            d[0] = (uint8_t)(rr < 0 ? 0 : (rr > 255 ? 255 : rr));
            d[1] = (uint8_t)(rg < 0 ? 0 : (rg > 255 ? 255 : rg));
            d[2] = (uint8_t)(rb < 0 ? 0 : (rb > 255 ? 255 : rb));
            d[3] = (uint8_t)(ra < 0 ? 0 : (ra > 255 ? 255 : ra));
        }
    }
    return SANG_TEX_OK;
}
