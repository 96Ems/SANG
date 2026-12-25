// SANG GPU textures (package sang, FFI C) — lot R6 « textures/UV PBR » :
// décodage RÉEL des images PNG/JPEG embarquées dans les GLB, conversion
// sRGB exacte (fonction de transfert IEC 61966-2-1) et génération de mipmaps
// par filtrage box 2×2 en espace LINÉAIRE.
//
// Ce fichier ne dépend PAS de wgpu : il compile en C23 strict avec ou sans
// les includes wgpu (gate Clang du workspace). Le côté GPU (textures WGPU,
// samplers, pipelines texturés) vit dans gpu_renderer.c qui appelle ces
// fonctions pures. Toutes les fonctions exposées sont préfixées sang_gpu_*
// (pattern de symboles FFI du package sang) et SANS état global : elles sont
// testables depuis Blood sans device GPU (provide { sang.GpuHost }).
//
// Décodage : libpng (API simplifiée png_image_*) pour PNG — gère palette,
// 16 bits, entrelacé Adam7, tRNS — et libjpeg (jpeg_mem_src) pour JPEG —
// gère baseline ET progressif (SOF2) de façon transparente. Toute erreur de
// décodage est un code de retour EXPLICITE (jamais de exit() : le handler
// d'erreur libjpeg est détourné par setjmp/longjmp).
//
// Contrats exacts (miroir des tests Blood et de la référence Python du
// script de preuves) :
//   - sortie décodée : RGBA8, octets sRGB tels que stockés dans le fichier
//     (pas de conversion à la décodée ; la conversion sRGB→linéaire est
//     faite par le format WGPU RGBA8UnormSrgb à l'échantillonnage) ;
//   - srgb_to_linear / linear_to_srgb : piecewise exact, domaine [0,1]
//     (hors domaine clampé), calcul interne en double ;
//   - mipmaps : chaîne complète jusqu'à 1×1 ; chaque niveau est la moyenne
//     des texels 2×2 du parent (bords répliqués par clamp) calculée en
//     LINÉAIRE (srgb_to_linear par canal RGB, moyenne, linear_to_srgb,
//     arrondi half-up : floor(x*255 + 0.5) clampé [0,255]) ; l'alpha est
//     moyenné directement (déjà linéaire) avec le même arrondi.

#include <math.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>
#include <jpeglib.h>

// Codes de retour (0 = succès) — documentés dans docs/API.md section R6.
#define SANG_TEX_OK 0u
#define SANG_TEX_ERR_ARG 1u       // pointeurs nuls / longueurs invalides
#define SANG_TEX_ERR_FORMAT 2u    // magic ni PNG ni JPEG
#define SANG_TEX_ERR_PNG 3u       // échec de décodage libpng
#define SANG_TEX_ERR_JPEG 4u      // échec de décodage libjpeg
#define SANG_TEX_ERR_CAP 5u       // buffer de sortie trop petit (dims relues dans out_info)
#define SANG_TEX_ERR_DIM 6u       // dimensions invalides ou débordement
#define SANG_TEX_ERR_MEMORY 7u    // allocation échouée
#define SANG_TEX_ERR_MIME 8u      // magic détecté != mime déclaré

#define SANG_TEX_FMT_PNG 1u
#define SANG_TEX_FMT_JPEG 2u

// Bornes de sécurité (au-delà : refus explicite AVANT toute allocation,
// jamais d'allocation géante suivie d'un OOM — revue R6 R2).
// SANG_TEX_MAX_DIM = 4096 : 4096×4096×4 = 64 MiB exactement reste possible
// (assets du jeu : 32×32 à 1024×1024) ; 16384×16384 (1 GiB level0 + ~1,33 GiB
// de mips) est refusé au probe, avant le moindre malloc.
#define SANG_TEX_MAX_DIM 4096u
// Plafond d'octets du niveau 0 (RGBA8) : 64 MiB. La chaîne de mipmaps complète
// ajoute ~1/3 (box 2×2) → ~85 MiB au total, tenable sur la GTX 960 (4 GiB).
#define SANG_TEX_MAX_LEVEL0_BYTES (64uLL * 1024u * 1024u)

// ---------------------------------------------------------------------------
// Sniffing / en-têtes (probe SANS décodage complet)
// ---------------------------------------------------------------------------

static int sang_tex_sniff(const uint8_t *bytes, uint64_t len) {
    static const uint8_t png_sig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    if (len >= 8u && memcmp(bytes, png_sig, 8u) == 0) return (int)SANG_TEX_FMT_PNG;
    if (len >= 3u && bytes[0] == 0xFFu && bytes[1] == 0xD8u && bytes[2] == 0xFFu) return (int)SANG_TEX_FMT_JPEG;
    return 0;
}

// Dimensions PNG depuis l'IHDR (offset fixe après signature + longueur + type).
static int sang_tex_png_dims(const uint8_t *bytes, uint64_t len, uint32_t *out_w, uint32_t *out_h) {
    if (len < 33u) return 0;
    // bytes[8..12) = longueur IHDR (big-endian) doit valoir 13, bytes[12..16) = "IHDR".
    if (bytes[8] != 0u || bytes[9] != 0u || bytes[10] != 0u || bytes[11] != 13u) return 0;
    if (memcmp(bytes + 12, "IHDR", 4u) != 0) return 0;
    uint32_t w = ((uint32_t)bytes[16] << 24) | ((uint32_t)bytes[17] << 16) | ((uint32_t)bytes[18] << 8) | (uint32_t)bytes[19];
    uint32_t h = ((uint32_t)bytes[20] << 24) | ((uint32_t)bytes[21] << 16) | ((uint32_t)bytes[22] << 8) | (uint32_t)bytes[23];
    if (w == 0u || h == 0u || w > SANG_TEX_MAX_DIM || h > SANG_TEX_MAX_DIM) return 0;
    // R6 R2 : plafond d'octets du niveau 0 AVANT toute allocation.
    if ((uint64_t)w * (uint64_t)h * 4u > SANG_TEX_MAX_LEVEL0_BYTES) return 0;
    *out_w = w;
    *out_h = h;
    return 1;
}

// Dimensions JPEG : marche de markers jusqu'au premier SOF (baseline,
// extended ou progressif). Bornée à len, gère les markers sans longueur.
static int sang_tex_jpeg_dims(const uint8_t *bytes, uint64_t len, uint32_t *out_w, uint32_t *out_h) {
    uint64_t off = 2u; // après SOI (FFD8)
    while (off + 4u <= len) {
        if (bytes[off] != 0xFFu) { off += 1u; continue; }
        uint8_t marker = bytes[off + 1u];
        if (marker == 0xFFu) { off += 1u; continue; } // fill byte
        if (marker == 0xD8u || marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u)) { off += 2u; continue; }
        if (marker == 0xD9u) break; // EOI avant SOF : invalide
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
            // R6 R2 : plafond d'octets du niveau 0 AVANT toute allocation.
            if ((uint64_t)w * (uint64_t)h * 4u > SANG_TEX_MAX_LEVEL0_BYTES) return 0;
            *out_w = w;
            *out_h = h;
            return 1;
        }
        if (marker == 0xDAu) break; // SOS avant SOF : invalide
        off += 2u + (uint64_t)seglen;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// API FFI : probe + decode
// ---------------------------------------------------------------------------

// out_info (cap ≥ 4) reçoit : [0]=largeur, [1]=hauteur, [2]=format
// (1=PNG, 2=JPEG), [3]=octets RGBA nécessaires (w*h*4). Retour : code
// SANG_TEX_* (0 = succès). SANS décodage complet (en-têtes seuls).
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

// Handler d'erreur libjpeg : longjmp au lieu de exit() (jamais de sortie
// processus silencieuse depuis une bibliothèque).
struct SangJpegErr {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
};

static void sang_jpeg_error_exit(j_common_ptr cinfo) {
    struct SangJpegErr *err = (struct SangJpegErr *)cinfo->err;
    longjmp(err->jb, 1);
}

static uint64_t sang_tex_decode_png(const uint8_t *bytes, uint64_t len, uint8_t *out_rgba, uint64_t cap,
                                    uint32_t w, uint32_t h) {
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
}

static uint64_t sang_tex_decode_jpeg(const uint8_t *bytes, uint64_t len, uint8_t *out_rgba, uint64_t cap,
                                     uint32_t w, uint32_t h) {
    uint64_t need = (uint64_t)w * (uint64_t)h * 4u;
    if (cap < need) return SANG_TEX_ERR_CAP;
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
    // Sortie RGBA directe si les extensions libjpeg-turbo sont disponibles.
    // NOTE : JCS_EXT_RGBA est une VALEUR D'ENUM (J_COLOR_SPACE), pas une
    // macro — « #if defined(JCS_EXT_RGBA) » est donc toujours faux (code
    // mort, signalé en revue). Le test de feature portable est la macro
    // JCS_EXTENSIONS, définie par libjpeg-turbo dans jpeglib.h quand les
    // extensions (dont JCS_EXT_RGBA) sont compilées.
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
    // L3 : vérification DÉFENSIVE avant les écritures RGBA — le chemin
    // direct écrit 4 octets par pixel ; si la bibliothèque ne produit pas
    // exactement 4 composantes (comportement inattendu), erreur EXPLICITE
    // au lieu d'écritures hors format.
    if (cinfo.output_components != 4) {
        jpeg_destroy_decompress(&cinfo);
        return SANG_TEX_ERR_JPEG;
    }
    // Chemin RGBA direct (extensions libjpeg-turbo) : alpha = 255 pour un
    // JPEG 3 composantes. Vérifié byte-identique au chemin RGB + expansion
    // et à ImageMagick (preuves R6, harness decode-check).
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = (JSAMPROW)(out_rgba + (uint64_t)cinfo.output_scanline * (uint64_t)ow * 4u);
        jpeg_read_scanlines(&cinfo, &row, 1u);
    }
#else
    // L3 (symétrique) : le chemin RGB + expansion attend 3 composantes.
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
}

// Décode une image PNG ou JPEG (détectée par magic) en RGBA8.
// out_info (cap ≥ 4) reçoit [0]=w, [1]=h, [2]=format, [3]=octets écrits.
// `declared_format` : 0 = aucun contrôle, 1 = exiger PNG, 2 = exiger JPEG
// (contrôle magic vs mimeType déclaré côté Blood — erreur SANG_TEX_ERR_MIME).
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
    // R6 R2 : double contrôle du plafond avant que l'appelant n'alloue.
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
// Conversion sRGB ↔ linéaire (IEC 61966-2-1, piecewise exact, double interne)
// Domaine [0,1] ; hors domaine clampé. Miroir de la conversion matérielle
// RGBA8UnormSrgb et de la référence Python du script de preuves.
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
// Mipmaps : chaîne complète, box 2×2 en espace linéaire
// ---------------------------------------------------------------------------

// Nombre de niveaux de la chaîne complète (niveau 0 inclus) : on divise par
// deux (plancher, min 1) jusqu'à 1×1. Ex. 1024→11, 32→6, 3×3→2, 5×3→3.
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

// Dimensions du niveau suivant (plancher, min 1 par axe). out (cap ≥ 2).
uint64_t sang_gpu_tex_mip_next_dims(uint64_t w, uint64_t h, uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 2u || w == 0u || h == 0u) return SANG_TEX_ERR_ARG;
    out[0] = w > 1u ? w / 2u : 1u;
    out[1] = h > 1u ? h / 2u : 1u;
    return SANG_TEX_OK;
}

// Génère UN niveau de mip depuis le niveau parent (RGBA8 sRGB) :
// dst_dims = (max(1,w/2), max(1,h/2)). Chaque texel destination moyenne les
// texels 2×2 du parent (indices clampés aux bords pour les dimensions
// impaires) : RGB converti en linéaire (double), moyenné, reconverti en sRGB
// avec arrondi half-up floor(x*255+0.5) clampé [0,255] ; alpha moyenné
// directement (linéaire) avec le même arrondi. Retour : code SANG_TEX_*.
// Signature alignée sur l'expansion FFI Blood des slices : chaque [u8]
// contribue (ptr, len) — src_len doit couvrir src_w*src_h*4 octets.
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
                    if (sx >= src_w) sx = src_w - 1u; // bord : réplication par clamp
                    if (sy >= src_h) sy = src_h - 1u;
                    const uint8_t *p = src + (sy * src_w + sx) * 4u;
                    sum_r += sang_tex_srgb_to_linear_double((double)p[0] / 255.0);
                    sum_g += sang_tex_srgb_to_linear_double((double)p[1] / 255.0);
                    sum_b += sang_tex_srgb_to_linear_double((double)p[2] / 255.0);
                    sum_a += (double)p[3] / 255.0; // alpha déjà linéaire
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
