// SANG GPU renderer (package sang, FFI C) — première vraie passe 3D GPU du moteur :
// depth buffer Depth32Float natif, depth test/write, clipping near/far matériel par le
// rasterizer (positions clip avec w), soumission de meshes indexés (position monde,
// normale, UV, index matériau) et uniformes caméra.
//
// Architecture : ce renderer ne crée NI device NI surface. Il s'attache au host ui via le
// hook générique `blood_linux_pre_next` (vendor/ui/linux/ui_linux.h) : à chaque frame
// présentée, le host appelle `sang_gpu_pre_pass` AVANT la passe UI, sur le même
// WGPUDevice, le même command encoder et la même target view. La passe 3D clear la
// couleur + le depth puis dessine les meshes ; la passe UI charge ensuite la target
// (loadOp Load) et compose le HUD par-dessus. Aucun readback CPU ni upload d'image
// entre les deux passes.
//
// Limites R1 assumées : un seul renderer par processus (singleton) ; pas de
// transparency blending (sortie opaque) ; pas de culling configuré (cullMode None,
// les faces arrière sont ombrées avec la normale inversée) ; shading diffus +
// émissif + terme spéculaire approché (metallic/roughness circulent jusqu'au shader)
// — le PBR complet, les ombres, le glow et le HDR/bloom sont hors lot R1.
// Le cycle de vie exige sang_gpu_detach() AVANT la fermeture du host (les objets GPU
// sont créés sur le device du host).
// _POSIX_C_SOURCE pour nanosleep/timespec (readback timestamps R4B, chemin WGPU).
#define _POSIX_C_SOURCE 199309L
#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__has_include)
#  if __has_include(<webgpu/webgpu.h>) && __has_include(<webgpu/wgpu.h>)
#    define SANG_GPU_HAS_WGPU 1
#  endif
#endif
#ifndef SANG_GPU_HAS_WGPU
#  define SANG_GPU_HAS_WGPU 0
#endif

#if SANG_GPU_HAS_WGPU
#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>
#endif

// ---------------------------------------------------------------------------
// Hook générique du host ui. Définition autoritaire : vendor/ui/linux/ui_linux.h
// (UiLinuxPrePass + blood_linux_pre_next). Déclaré ici pour que le build du package
// sang ne dépende pas de la disposition des includes vendor ; un test sang vérifie
// que cette déclaration reste identique à l'en-tête du host.
// ---------------------------------------------------------------------------
typedef void (*SangUiLinuxPrePassFn)(void *ctx, void *device, void *encoder, void *target_view,
                                     uint32_t width, uint32_t height, uint32_t target_format);
extern uint64_t blood_linux_pre_next(uint64_t host, SangUiLinuxPrePassFn fn, void *ctx);

// Fonctions PURES de sang/gpu_textures.c (décodage PNG/JPEG réel via
// libpng/libjpeg, conversion sRGB, mipmaps) — déclarées ici pour que le
// renderer les appelle sans inclure d'en-tête dédié.
uint64_t sang_gpu_tex_probe(const uint8_t *bytes, uint64_t len, uint64_t *out_info, uint64_t out_cap);
uint64_t sang_gpu_tex_decode(const uint8_t *bytes, uint64_t len, uint8_t *out_rgba, uint64_t cap,
                             uint64_t declared_format, uint64_t *out_info, uint64_t out_cap);
uint64_t sang_gpu_tex_mip_levels(uint64_t w, uint64_t h);
uint64_t sang_gpu_tex_generate_mip(const uint8_t *src, uint64_t src_len, uint64_t src_w, uint64_t src_h,
                                   uint8_t *dst, uint64_t dst_cap);
// R6 R2 : miroir du plafond de sang/gpu_textures.c (unités séparées, pas
// d'en-tête partagé) — 64 MiB level0, dimensions ≤ 4096 (voir gpu_textures.c).
#define SANG_TEX_MAX_LEVEL0_BYTES (64uLL * 1024u * 1024u)

// ---------------------------------------------------------------------------
// Types partagés avec Blood (@repr(C) dans sang/gpu.blood). Tailles vérifiées par
// _Static_assert et par les tests de layout Blood (sang_gpu_debug_read_*).
// ---------------------------------------------------------------------------
typedef struct { float x, y, z; } SangVec3; // 12 octets, align 4
typedef struct { float x, y; } SangVec2;    // 8 octets, align 4

typedef struct {
    SangVec3 position;       // offset 0
    SangVec3 normal;         // offset 12
    SangVec2 uv;             // offset 24
    uint32_t material_index; // offset 32
} SangGpuVertex;             // 36 octets

typedef struct {
    float base_color[4]; // 0..16  (linéaire RGBA)
    float emissive[4];   // 16..32 (linéaire RGBA)
    float metallic;      // 32
    float roughness;     // 36
    float pad0;          // 40
    float pad1;          // 44
} SangGpuMaterial;       // 48 octets (stride WGSL : multiple de 16)

typedef struct {
    float view_proj[16];  // 0..64   mat4x4 column-major (layout math.Mat4)
    float eye[4];         // 64..80  xyz + pad
    float light_dir[4];   // 80..96  direction VERS la lumière, xyz + pad
    float clear_color[4]; // 96..112 linéaire RGBA
    float params[4];      // 112..128 x = ambient
} SangGpuFrame;           // 128 octets

_Static_assert(sizeof(SangGpuVertex) == 36u, "SangGpuVertex must stay 36 bytes");
_Static_assert(sizeof(SangGpuMaterial) == 48u, "SangGpuMaterial must stay 48 bytes");
_Static_assert(sizeof(SangGpuFrame) == 128u, "SangGpuFrame must stay 128 bytes");

// ---------------------------------------------------------------------------
// Types R2 (skinning GPU + instancing). Layouts WGSL-natifs : chaque membre
// tombe à l'offset que WGSL lui donnerait (vec3 align 16, vec4 align 16,
// mat4x4 align 16), avec padding explicite — JAMAIS de array<vec3> en storage
// (stride WGSL 16 contre 12 en C). Vérifiés par _Static_assert et relus mot à
// mot côté Blood via sang_gpu_debug_read_skin_vertex / _model_material.
// ---------------------------------------------------------------------------

// Sommet de bind d'un modèle GPU R2 : 96 octets, layout identique au struct
// WGSL SkinVertex (vertex pulling en storage, pas d'attributes vertex).
typedef struct {
    float position[3];       // 0..12
    float pad0;              // 12..16
    float normal[3];         // 16..28
    float pad1;              // 28..32
    float uv[2];             // 32..40
    float pad2[2];           // 40..48
    uint32_t joints[4];      // 48..64  (indices de joints, 4 influences)
    float weights[4];        // 64..80  (poids, 4 influences)
    uint32_t mat_pad[4];     // 80..96  (x = material_index)
} SangGpuSkinVertex;         // 96 octets

// Matériau d'un modèle R2 : 48 octets. flags bit0 = double_sided.
typedef struct {
    float base_color[4];     // 0..16  (linéaire RGBA)
    float emissive[4];       // 16..32 (linéaire RGBA)
    float metallic;          // 32
    float roughness;         // 36
    uint32_t flags;          // 40     bit0 = double_sided
    uint32_t pad;            // 44
} SangGpuModelMaterial;      // 48 octets

// Instance R2 : 144 octets. model est appliqué APRÈS le skinning (T*R*S du
// ModelTransform Blood) ; palette_base indexe la palette globale de joints.
// fx (R12) : effets par instance, 12 flottants = 3 vec4 WGSL.
//   fx[0..4]  = (mode, cut_y, band_w, grid_freq)
//   fx[4..8]  = (dark_mix, scan_r, scan_g, scan_b)
//   fx[8..12] = (edge_r, edge_g, edge_b, pad)
// mode 0 = aucun effet (défaut memset) ; mode 1 = reconstruction (découpe par
// hauteur + bande de balayage + grille d aretes, sans transparence).
typedef struct {
    float model[16];         // 0..64   mat4 column-major
    float tint[4];           // 64..80  (linéaire RGBA)
    uint32_t palette_base;   // 80      première matrice de la palette de CETTE instance
    uint32_t pad[3];         // 84..96
    float fx[12];            // 96..144 effets par instance (0 = aucun)
} SangGpuInstance;           // 144 octets

_Static_assert(sizeof(SangGpuSkinVertex) == 96u, "SangGpuSkinVertex must stay 96 bytes");
_Static_assert(sizeof(SangGpuModelMaterial) == 48u, "SangGpuModelMaterial must stay 48 bytes");
_Static_assert(sizeof(SangGpuInstance) == 144u, "SangGpuInstance must stay 144 bytes");
_Static_assert(offsetof(SangGpuInstance, fx) == 96u, "instance fx offset");
_Static_assert(offsetof(SangGpuSkinVertex, normal) == 16u, "skin normal offset");
_Static_assert(offsetof(SangGpuSkinVertex, uv) == 32u, "skin uv offset");
_Static_assert(offsetof(SangGpuSkinVertex, joints) == 48u, "skin joints offset");
_Static_assert(offsetof(SangGpuSkinVertex, weights) == 64u, "skin weights offset");
_Static_assert(offsetof(SangGpuSkinVertex, mat_pad) == 80u, "skin mat_pad offset");
_Static_assert(offsetof(SangGpuInstance, tint) == 64u, "instance tint offset");
_Static_assert(offsetof(SangGpuInstance, palette_base) == 80u, "instance palette_base offset");

// ---------------------------------------------------------------------------
// Types R3A (lot HDR deferred) : lumières directes configurables + uniforme de
// la passe deferred. Layouts WGSL-natifs (vec4 align 16), vérifiés par
// _Static_assert et relus mot à mot côté Blood (sang_gpu_debug_read_light /
// sang_gpu_debug_hdr_info + tests de layout).
// ---------------------------------------------------------------------------

// Types de lumière (params.x) :
#define SANG_GPU_LIGHT_POINT 0u
#define SANG_GPU_LIGHT_DIRECTIONAL 1u
#define SANG_GPU_LIGHT_SPOT 2u

// Vues debug de la passe deferred (deferred.params.z) :
#define SANG_GPU_DEBUG_FINAL 0u
#define SANG_GPU_DEBUG_NORMAL 1u
#define SANG_GPU_DEBUG_ALBEDO 2u
#define SANG_GPU_DEBUG_DEPTH 3u
#define SANG_GPU_DEBUG_EMISSIVE 4u
#define SANG_GPU_DEBUG_METALLIC 5u
#define SANG_GPU_DEBUG_ROUGHNESS 6u
#define SANG_GPU_DEBUG_DEPTH_ORTHO 7u
#define SANG_GPU_DEBUG_SHADOW_MAP 8u  // R4A : depth de la shadow map (linéarisée ortho)
#define SANG_GPU_DEBUG_SHADOW_VIS 9u  // R4A : visibilité PCF du caster recalculée

// R4A : bornes de la taille de shadow map (config bornée, documentée).
#define SANG_GPU_SHADOW_SIZE_DEFAULT 1024u
#define SANG_GPU_SHADOW_SIZE_MIN 256u
#define SANG_GPU_SHADOW_SIZE_MAX 4096u

#define SANG_GPU_MAX_LIGHTS 64u
#define SANG_GPU_VOL_RES 128u
#define SANG_GPU_VOL_LAYERS 12u
#define SANG_GPU_VOL_MAX_LIGHTS 256u
#define SANG_GPU_VOL_MAX_BOXES 512u
#define SANG_GPU_VOL_CAP 4.0f
#define SANG_GPU_GBUF_COUNT 3u

// Lumière directe : 64 octets (4 vec4). Conventions :
//   - directionnel : dir_cone.xyz = direction VERS la lumière (comme R1), pas
//     d'atténuation ; pos_range ignoré.
//   - point : pos_range.xyz = position, pos_range.w = range (0 = sans fenêtre) ;
//     atténuation 1/d² × fenêtre de range lisse.
//   - spot : comme point + dir_cone.xyz = axe du cône (direction dans laquelle
//     le spot pointe), dir_cone.w = cos_inner, params.y = cos_outer.
typedef struct {
    float pos_range[4];       // 0..16
    float dir_cone[4];        // 16..32
    float color_intensity[4]; // 32..48  rgb linéaire, a = intensité
    float params[4];          // 48..64  x = type, y = cos_outer, z = enabled, w = pad
} SangGpuLight;               // 64 octets

// Boite d occlusion pour le bake R21 : AABB monde (min/max + pad).
typedef struct {
    float bmin[4];
    float bmax[4];
} SangGpuBox;                // 32 octets

// Uniforme de la passe deferred : 256 octets (144 R3A + 112 volume R21).
typedef struct {
    float inv_view_proj[16]; // 0..64    inverse view-projection (reconstruction position monde)
    float eye[4];            // 64..80   xyz œil + pad
    float ambient[4];        // 80..96   rgb linéaire + intensité en a (diffus seulement)
    float clear_color[4];    // 96..112  fond linéaire (pixels sans géométrie, SANS tonemap)
    float params[4];         // 112..128 x = exposition, y = tonemap (0 = ACES), z = debug_view, w = light_count
    float params2[4];        // 128..144 x = largeur px, y = hauteur px, z = near, w = far (vues debug depth 3=persp/7=ortho)
    float vol_xform[4];   // 144..160 xyz = origine monde du volume, w = pad (R21)
    float vol_inv[4];      // 160..176 xyz = 1/taille (x, hauteur, z), w = offset normale anti-fuite
    float vol_gain[4];     // 176..192 gain live de chaque groupe de lampes
    float vol_col0[4];     // 192..208 rgb groupe 0, w = wrap (part ambient directionnelle)
    float vol_col1[4];     // 208..224 rgb groupe 1, w = enabled
    float vol_col2[4];     // 224..240 rgb groupe 2, w = pad
    float vol_col3[4];     // 240..256 rgb groupe 3, w = pad
} SangGpuDeferred;           // 256 octets (144 R3A + 112 R21)

// R4A : params de la shadow map directionnelle (uniform lighting/composite).
// light_vp est calculée côté Blood (math.Mat4.look_at_rh + orthographic_rh_zo,
// fonction pure gpu_shadow_light_vp) puis uploadée telle quelle — le C ne
// duplique JAMAIS la maths de matrice.
// R4B : params3 ajouté (PCSS) — les 96 premiers octets R4A sont INCHANGÉS
// (mêmes offsets), seule la taille passe de 96 à 112 octets.
typedef struct {
    float light_vp[16];   // 0..64   mat4 column-major (layout math.Mat4)
    float params[4];      // 64..80  x = biais constant, y = normal_offset monde,
                          //          z = texel_size (1/taille), w = enabled (frame)
    float params2[4];     // 80..96  x = near lumière, y = far lumière,
                          //          z = index caster (float), w = taille (float)
    float params3[4];     // 96..112 R4B PCSS : x = mode (0=PCF R4A, 1=PCSS),
                          //          y = softness (pénombre monde / distance
                          //          receiver↔blocker), z = monde_par_texel
                          //          (2·half_extents/taille, précalculé Blood),
                          //          w = max_radius_texels (min = 1 fixe)
} SangGpuShadow;          // 112 octets (96 en R4A + 16 params3 R4B)

_Static_assert(sizeof(SangGpuLight) == 64u, "SangGpuLight must stay 64 bytes");
_Static_assert(sizeof(SangGpuShadow) == 112u, "SangGpuShadow must stay 112 bytes (R4B params3)");
_Static_assert(offsetof(SangGpuShadow, params) == 64u, "shadow params offset");
_Static_assert(offsetof(SangGpuShadow, params2) == 80u, "shadow params2 offset");
_Static_assert(offsetof(SangGpuShadow, params3) == 96u, "shadow params3 offset (R4B)");
_Static_assert(sizeof(SangGpuDeferred) == 256u, "SangGpuDeferred must stay 256 bytes (144 R3A + 112 R21)");
_Static_assert(offsetof(SangGpuLight, dir_cone) == 16u, "light dir_cone offset");
_Static_assert(offsetof(SangGpuLight, color_intensity) == 32u, "light color offset");
_Static_assert(offsetof(SangGpuLight, params) == 48u, "light params offset");
_Static_assert(offsetof(SangGpuDeferred, eye) == 64u, "deferred eye offset");
_Static_assert(offsetof(SangGpuDeferred, ambient) == 80u, "deferred ambient offset");
_Static_assert(offsetof(SangGpuDeferred, clear_color) == 96u, "deferred clear offset");
_Static_assert(offsetof(SangGpuDeferred, params) == 112u, "deferred params offset");
_Static_assert(offsetof(SangGpuDeferred, params2) == 128u, "deferred params2 offset");
_Static_assert(offsetof(SangGpuDeferred, vol_xform) == 144u, "deferred vol_xform offset (R21)");
_Static_assert(offsetof(SangGpuDeferred, vol_inv) == 160u, "deferred vol_inv offset (R21)");
_Static_assert(offsetof(SangGpuDeferred, vol_gain) == 176u, "deferred vol_gain offset (R21)");
_Static_assert(offsetof(SangGpuDeferred, vol_col0) == 192u, "deferred vol_col0 offset (R21)");
_Static_assert(offsetof(SangGpuDeferred, vol_col1) == 208u, "deferred vol_col1 offset (R21)");
_Static_assert(offsetof(SangGpuDeferred, vol_col2) == 224u, "deferred vol_col2 offset (R21)");
_Static_assert(offsetof(SangGpuDeferred, vol_col3) == 240u, "deferred vol_col3 offset (R21)");

// ---------------------------------------------------------------------------
// Types R5 (bloom HDR dans le pre-pass, DÉSACTIVÉ par défaut) : config stagée
// côté CPU + uniforme GPU de frame. Layouts WGSL-natifs (vec4 align 16),
// vérifiés par _Static_assert et relus mot à mot côté Blood
// (sang_gpu_debug_read_bloom + tests de layout SANS GPU).
//
// Insertion minimale : le bloom ne tourne QUE dans le chemin HDR deferred
// (hdr_enabled), entre la passe LIGHTING (hdr_color) et la passe COMPOSITE,
// et UNIQUEMENT quand bloom_enabled ET vue debug FINAL. Quand il est off,
// le chemin R3A/R4A/R4B est strictement inchangé : mêmes modules WGSL, mêmes
// pipelines, mêmes bind groups, mêmes uploads (non-régression byte-à-byte
// prouvée par SHA-256 dans scripts/verify).
// ---------------------------------------------------------------------------

// Bornes de la config bloom (bornée, documentée).
#define SANG_GPU_BLOOM_RADIUS_MIN 1.0f
#define SANG_GPU_BLOOM_RADIUS_MAX 8.0f

// Config bloom stagée côté CPU : 32 octets (2 vec4).
//   params  : x = seuil (threshold), y = knee (adoucissement du seuil),
//             z = intensité du glow, w = pad (enabled vit dans bloom_enabled)
//   params2 : x = poids de l'échelle demi-résolution, y = poids de l'échelle
//             quart de résolution, z = rayon du flou demi (texels, entier),
//             w = rayon du flou quart (texels, entier)
typedef struct {
    float params[4];   // 0..16
    float params2[4];  // 16..32
} SangGpuBloom;         // 32 octets

// Uniforme GPU de la frame bloom : 64 octets (4 vec4), construit à CHAQUE
// frame depuis SangGpuBloom + les dimensions courantes. UNE seule écriture
// par frame (les queue writes sont ordonnés AVANT la soumission du command
// buffer — jamais entre deux passes du même encoder) : direction H/V et
// échelle demi/quart sont donc des entry points WGSL distincts, pas des
// uniformes re-écrits entre passes.
//   params  : x = seuil, y = knee, z = intensité, w = enabled (1.0)
//   params2 : x = poids demi, y = poids quart, z = largeur px, w = hauteur px
//   params3 : x = demi_w, y = demi_h, z = quart_w, w = quart_h
//   params4 : x = rayon demi (texels), y = rayon quart (texels), z/w = pad
typedef struct {
    float params[4];   // 0..16
    float params2[4];  // 16..32
    float params3[4];  // 32..48
    float params4[4];  // 48..64
} SangGpuBloomFrame;    // 64 octets

_Static_assert(sizeof(SangGpuBloom) == 32u, "SangGpuBloom must stay 32 bytes");
_Static_assert(sizeof(SangGpuBloomFrame) == 64u, "SangGpuBloomFrame must stay 64 bytes");

// ---------------------------------------------------------------------------
// Types R7 (environnement analytique / détail procédural / brouillard) :
// DÉSACTIVÉS par défaut (flags = 0 → chemin R1..R6 strictement inchangé).
// Uniforme unique SangGpuEnv (13 vec4 = 208 octets, align 16) partagé entre le
// pipeline geometry R1 (détail + wetness dans fs_gbuffer) et le pipeline
// lighting étendu (IBL analytique, direction de vue ortho, brouillard, AO).
// ---------------------------------------------------------------------------

// Bits de SangGpuEnv.flags[0] :
#define SANG_GPU_ENV_FLAG_ENV 1u       // IBL analytique (ciel/horizon/sol + néon)
#define SANG_GPU_ENV_FLAG_DETAIL 2u    // détail procédural triplanaire (R1)
#define SANG_GPU_ENV_FLAG_WET 4u       // flaques (wetness) sur faces vers le haut
#define SANG_GPU_ENV_FLAG_FOG 8u       // brouillard distance + hauteur
#define SANG_GPU_ENV_FLAG_VIEWDIR 16u  // direction de vue constante (ortho)
#define SANG_GPU_ENV_FLAG_SSAO 32u     // interne C : applique l'AO au terme ambiant/IBL
#define SANG_GPU_ENV_FLAG_NEON 64u     // bande néon analytique

// Bornes validées côté Blood (setters) et C.
#define SANG_GPU_ENV_DETAIL_SCALE_MIN 0.0001f

// Uniforme R7 (208 octets). Layout WGSL-natif (vec4 align 16), vérifié par
// _Static_assert + tests de layout (sang_gpu_debug_read_env).
typedef struct {
    float sky[4];          // 0..16    rgb linéaire + pad
    float horizon[4];      // 16..32   rgb linéaire + pad
    float ground[4];       // 32..48   rgb linéaire + pad
    float neon_color[4];   // 48..64   rgb linéaire + pad
    float neon_dir[4];     // 64..80   x,z = direction horizontale normalisée ; y = netteté ; w = actif (0/1)
    float env_params[4];   // 80..96   x = intensité env ; y = intensité néon ; z,w pad
    float view_dir[4];     // 96..112  xyz = direction VERS l'observateur ; w = mode directionnel (0/1)
    float detail[4];       // 112..128 x = force albedo ; y = force roughness ; z = force normale ; w = échelle
    float wet[4];          // 128..144 x = wetness [0,1] ; y,z,w pad
    float fog_color[4];    // 144..160 rgb linéaire + w = densité
    float fog_params[4];   // 160..176 x = start ; y = end ; z = hauteur de base ; w = décroissance hauteur
    float fog_focus[4];    // 176..192 xyz = point focal (joueur) ; w = mode ortho (1) / distance œil (0)
    uint32_t flags[4];     // 192..208 x = bitmask (SANG_GPU_ENV_FLAG_*), y,z,w pad
} SangGpuEnv;              // 208 octets

_Static_assert(sizeof(SangGpuEnv) == 208u, "SangGpuEnv must stay 208 bytes");
_Static_assert(offsetof(SangGpuEnv, sky) == 0u, "env sky offset");
_Static_assert(offsetof(SangGpuEnv, horizon) == 16u, "env horizon offset");
_Static_assert(offsetof(SangGpuEnv, ground) == 32u, "env ground offset");
_Static_assert(offsetof(SangGpuEnv, neon_color) == 48u, "env neon_color offset");
_Static_assert(offsetof(SangGpuEnv, neon_dir) == 64u, "env neon_dir offset");
_Static_assert(offsetof(SangGpuEnv, env_params) == 80u, "env env_params offset");
_Static_assert(offsetof(SangGpuEnv, view_dir) == 96u, "env view_dir offset");
_Static_assert(offsetof(SangGpuEnv, detail) == 112u, "env detail offset");
_Static_assert(offsetof(SangGpuEnv, wet) == 128u, "env wet offset");
_Static_assert(offsetof(SangGpuEnv, fog_color) == 144u, "env fog_color offset");
_Static_assert(offsetof(SangGpuEnv, fog_params) == 160u, "env fog_params offset");
_Static_assert(offsetof(SangGpuEnv, fog_focus) == 176u, "env fog_focus offset");
_Static_assert(offsetof(SangGpuEnv, flags) == 192u, "env flags offset");

// ---------------------------------------------------------------------------
// Types R8 (post-process : SSAO, bloom pyramide, FXAA, étalonnage, dithering).
// DÉSACTIVÉS par défaut ; pipeline/module SÉPARÉS quand actifs pour laisser le
// chemin off textuellement et byte-à-byte inchangé.
// ---------------------------------------------------------------------------

#define SANG_GPU_POST_FLAG_SSAO 1u
#define SANG_GPU_POST_FLAG_FXAA 2u
#define SANG_GPU_POST_FLAG_GRADE 4u
#define SANG_GPU_POST_FLAG_DITHER 8u

#define SANG_GPU_BLOOM_QUALITY_CLASSIC 0u
#define SANG_GPU_BLOOM_QUALITY_PYRAMID 1u
#define SANG_GPU_BLOOM_PYR_RADIUS_MIN 0.25f
#define SANG_GPU_BLOOM_PYR_RADIUS_MAX 4.0f
#define SANG_GPU_BLOOM_PYR_LEVELS 5u
#define SANG_GPU_BLOOM_PYR_UPS 4u
#define SANG_GPU_SSAO_SAMPLES 8u

// Config post stagée côté CPU (non liée telle quelle au GPU).
typedef struct {
    uint32_t flags;
    int ssao_ortho;              // 1 = projection orthographique (explicite)
    float ssao_radius;           // rayon monde
    float ssao_intensity;        // [0,1]
    float ssao_bias;             // biais monde
    float fxaa_threshold;        // seuil de range luma (luma sqrt)
    float fxaa_subpix;           // [0,1]
    float grade_contrast;        // > 0 (défaut 1)
    float grade_saturation;      // >= 0 (défaut 1)
    float grade_vignette;        // [0,1] (défaut 0)
    float shadows_tint[3];       // teinte ajoutée aux ombres
    float highlights_tint[3];    // teinte ajoutée aux hautes lumières
    float dither_strength;       // [0,4] (défaut 1)
} SangGpuPost;

// Uniforme composite étendu / FXAA : 112 octets (7 vec4). Layout WGSL-natif.
typedef struct {
    float params[4];         // 0..16   x contraste, y saturation, z vignette, w dither (0/1)
    float shadows_tint[4];   // 16..32  rgb + w grade activé (0/1)
    float highlights_tint[4];// 32..48  rgb + pad
    float bloom[4];          // 48..64  x intensité, y poids_a, z poids_b, w mode (0 none,1 classic,2 pyramid)
    float fxaa[4];           // 64..80  x seuil, y subpix, z activé, w pad
    float dither[4];         // 80..96  x force, y,z,w pad
    float dims[4];           // 96..112 x w, y h, z 1/w, w 1/h
} SangGpuPostFrame;          // 112 octets

// Uniforme SSAO (passes demi-résolution + flou bilatéral) : 176 octets.
typedef struct {
    float view_proj[16];     // 0..64
    float inv_view_proj[16]; // 64..128
    float params[4];         // 128..144 x rayon, y biais, z intensité, w near
    float params2[4];        // 144..160 x far, y ortho (1/0), z full_w, w full_h
    float params3[4];        // 160..176 x half_w, y half_h, z,w pad
} SangGpuSsaoFrame;          // 176 octets

// Uniforme de la passe bloom pyramide : 16 octets.
typedef struct {
    float params[4];         // x threshold, y knee, z radius, w pad
} SangGpuBloomPyrFrame;      // 16 octets

_Static_assert(sizeof(SangGpuPostFrame) == 112u, "SangGpuPostFrame must stay 112 bytes");
_Static_assert(sizeof(SangGpuSsaoFrame) == 176u, "SangGpuSsaoFrame must stay 176 bytes");
_Static_assert(sizeof(SangGpuBloomPyrFrame) == 16u, "SangGpuBloomPyrFrame must stay 16 bytes");
_Static_assert(offsetof(SangGpuPostFrame, shadows_tint) == 16u, "post shadows offset");
_Static_assert(offsetof(SangGpuPostFrame, highlights_tint) == 32u, "post highlights offset");
_Static_assert(offsetof(SangGpuPostFrame, bloom) == 48u, "post bloom offset");
_Static_assert(offsetof(SangGpuPostFrame, fxaa) == 64u, "post fxaa offset");
_Static_assert(offsetof(SangGpuPostFrame, dither) == 80u, "post dither offset");
_Static_assert(offsetof(SangGpuPostFrame, dims) == 96u, "post dims offset");
_Static_assert(offsetof(SangGpuSsaoFrame, inv_view_proj) == 64u, "ssao inv offset");
_Static_assert(offsetof(SangGpuSsaoFrame, params) == 128u, "ssao params offset");
_Static_assert(offsetof(SangGpuSsaoFrame, params2) == 144u, "ssao params2 offset");
_Static_assert(offsetof(SangGpuSsaoFrame, params3) == 160u, "ssao params3 offset");

// ---------------------------------------------------------------------------
// Types R9 (effets transparents + lisibilité isométrique) : particules,
// rubans, décalques, découpe d'occlusion, silhouette. DÉSACTIVÉS par défaut
// (aucun appel = aucune passe/upload/draw : image bit-identique).
// ---------------------------------------------------------------------------

#define SANG_GPU_FX_MAX_SPRITES 4096u          // par mode (add/prémult)
#define SANG_GPU_FX_MAX_RIBBON_SEGMENTS 4096u  // par mode
#define SANG_GPU_FX_MAX_RIBBON_POINTS 4096u    // par mode
#define SANG_GPU_FX_MAX_DECALS 1024u           // par mode
#define SANG_GPU_FX_MAX_CUTOUT_MATERIALS 1024u // 32 mots u32

#define SANG_GPU_ERR_FX 18u          // R9 : FX/découpe demandés hors HDR ou init GPU échouée
#define SANG_GPU_ERR_FX_CAPACITY 19u // R9 : budget FX dépassé (rejet explicite)
#define SANG_GPU_ERR_OFFSCREEN 20u   // R10 : capture hors écran impossible (taille/état/readback)
#define SANG_GPU_ERR_BAKE 21u          // R21 : bake du volume de lumiere echoue

// Layouts GPU 64 octets (4 vec4), partagés C/Blood/BGSL.
typedef struct {
    float pos[4];   // xyz position monde, w seed
    float size[4];  // x = half_w, y = half_h, z = rotation, w = shape (0..6)
    float color[4]; // rgb HDR, w alpha
    float dir[4];   // xyz direction (orientation 2), w orientation (0/1/2)
} SangGpuFxSprite;  // 64 octets

typedef struct {
    float p0[4];        // xyz, w = width0 (largeur totale monde)
    float p1[4];        // xyz, w = width1
    float alpha_seed[4];// x = alpha0, y = alpha1, z = seed, w pad
    float color[4];     // rgb HDR, w pad
} SangGpuFxRibbonSeg;   // 64 octets

typedef struct {
    float pos_seed[4]; // xyz, w seed
    float size[4];     // x = half_w, y = half_h, z = rotation Y, w = shape (0..4)
    float color[4];    // rgb HDR, w alpha
    float params[4];   // x = fill 0..1, y/z/w pad
} SangGpuFxDecal;      // 64 octets

// Uniforme de frame FX : 176 octets (11 vec4), align 16.
typedef struct {
    float view_proj[16]; // 0..64
    float eye[4];        // 64..80 xyz + pad
    float view_dir[4];   // 80..96 xyz direction vers l'observateur, w = ortho (0/1)
    float params[4];     // 96..112 x near, y far, z soft_distance, w decal_offset
    float params2[4];    // 112..128 x viewport_w, y viewport_h, z/w pad
    float sil_pos[4];    // 128..144 xyz centre, w = half_width
    float sil_params[4]; // 144..160 x half_height, y alpha, z enabled, w pad
    float sil_color[4];  // 160..176 rgb HDR, w pad
} SangGpuFxFrame;        // 176 octets

// Uniforme découpe d'occlusion : 176 octets (align 16).
typedef struct {
    float focus[4];    // 0..16   xyz point focal monde, w = enabled (0/1)
    float params[4];   // 16..32  x radius_px, y softness_px, z viewport_w, w viewport_h
    float params2[4];  // 32..48  x enabled, y/z/w pad
    uint32_t mask[32]; // 48..176 1024 bits (matériaux R1 opt-in)
} SangGpuCutoutParams; // 176 octets

_Static_assert(sizeof(SangGpuFxSprite) == 64u, "SangGpuFxSprite must stay 64 bytes");
_Static_assert(sizeof(SangGpuFxRibbonSeg) == 64u, "SangGpuFxRibbonSeg must stay 64 bytes");
_Static_assert(sizeof(SangGpuFxDecal) == 64u, "SangGpuFxDecal must stay 64 bytes");
_Static_assert(sizeof(SangGpuFxFrame) == 176u, "SangGpuFxFrame must stay 176 bytes");
_Static_assert(sizeof(SangGpuCutoutParams) == 176u, "SangGpuCutoutParams must stay 176 bytes");
_Static_assert(offsetof(SangGpuFxFrame, view_dir) == 80u, "fx view_dir offset");
_Static_assert(offsetof(SangGpuFxFrame, params) == 96u, "fx params offset");
_Static_assert(offsetof(SangGpuFxFrame, params2) == 112u, "fx params2 offset");
_Static_assert(offsetof(SangGpuFxFrame, sil_pos) == 128u, "fx sil_pos offset");
_Static_assert(offsetof(SangGpuFxFrame, sil_params) == 144u, "fx sil_params offset");
_Static_assert(offsetof(SangGpuFxFrame, sil_color) == 160u, "fx sil_color offset");
_Static_assert(offsetof(SangGpuCutoutParams, params) == 16u, "cutout params offset");
_Static_assert(offsetof(SangGpuCutoutParams, params2) == 32u, "cutout params2 offset");
_Static_assert(offsetof(SangGpuCutoutParams, mask) == 48u, "cutout mask offset");

// R8 : type public SSAO/grade/etc. — ce fichier C n'expose que des fonctions
// sang_gpu_set_post_* / debug_read_post (pas de struct partagé Blood).

// ---------------------------------------------------------------------------
// Types R6 (textures/UV PBR) : records de textures uploadées, params de
// sampler glTF, slots par matériau. Le décodage PNG/JPEG et la génération de
// mipmaps vivent dans gpu_textures.c (fonctions pures sang_gpu_tex_*) ; ici :
// table de records (copies CPU des niveaux + objets GPU paresseux), upload,
// bind groups texturés et pipelines. DÉSACTIVÉ par défaut (tex_enabled = 0) :
// sans activation, tous les chemins R1..R5 sont strictement inchangés.
// ---------------------------------------------------------------------------

#define SANG_GPU_MAX_TEXTURES 64u         // textures vivantes simultanées
#define SANG_GPU_TEX_MAX_SLOTS 8u         // slots de texture par modèle/R1
#define SANG_GPU_TEX_MAX_LEVELS 16u       // chaîne de mips max (16384 → 15)
#define SANG_GPU_TEX_SLOT_NONE 0xFFFFFFFFu // mat_slots[m] = NONE → facteur seul

// Codes d'erreur R6 (sang_gpu_last_error), au-delà des 0..12 existants :
#define SANG_GPU_ERR_TEX 13u        // upload/décodage de texture échoué
#define SANG_GPU_ERR_TEX_SLOTS 14u  // configuration de slots invalide
#define SANG_GPU_ERR_TEX_STATE 15u  // textures demandées mais init GPU échouée
#define SANG_GPU_ERR_ENV 16u        // R7 : environnement/détail demandé mais création GPU échouée
#define SANG_GPU_ERR_POST 17u       // R8 : post-process demandé mais création GPU échouée

// Params de sampler glTF (valeurs brutes des enums glTF, validées à l'upload
// puis mappées vers WGPU à la création GPU paresseuse).
typedef struct {
    uint32_t mag_filter;  // 9728 NEAREST | 9729 LINEAR
    uint32_t min_filter;  // 9728 | 9729 | 9984..9987
    uint32_t wrap_s;      // 33071 CLAMP | 33648 MIRROR | 10497 REPEAT
    uint32_t wrap_t;
} SangGpuTexSamplerParams;

// Record d'une texture uploadée. Les copies CPU de TOUS les niveaux sont
// conservées (debug sans GPU + upload paresseux au pre-pass, le device n'étant
// connu qu'à cet instant — même pattern que les modèles R2). L'id public est
// générationnel ((génération << 8) | (slot + 1)) comme les modèles R2.
typedef struct {
    int used;
    uint32_t generation;
    uint64_t width, height, levels, format; // format : 1 = PNG, 2 = JPEG
    SangGpuTexSamplerParams sampler;
    uint8_t *cpu_levels[SANG_GPU_TEX_MAX_LEVELS];
    uint64_t level_w[SANG_GPU_TEX_MAX_LEVELS];
    uint64_t level_h[SANG_GPU_TEX_MAX_LEVELS];
#if SANG_GPU_HAS_WGPU
    int gpu_ready;
    WGPUTexture tex;           // RGBA8UnormSrgb, mipLevelCount = levels
    WGPUTextureView view;      // chaîne complète (sampling à lod explicite)
    WGPUSampler samp;          // mappé depuis les params glTF
#endif
} SangGpuTexture;

#define SANG_GPU_KEEP_MATERIAL 0xFFFFFFFFu // submit_mesh : garde le material_index des vertices
#define SANG_GPU_MAX_MATERIALS 1024u
#define SANG_GPU_MAX_VERTS (4u * 1024u * 1024u)
#define SANG_GPU_MAX_INDICES (8u * 1024u * 1024u)

// Budgets R2.
#define SANG_GPU_MAX_MODELS 192u           // modèles GPU persistants simultanés (R12)
#define SANG_GPU_MAX_INSTANCES 256u        // instances par modèle et par frame
#define SANG_GPU_MAX_PALETTE (16384u)      // matrices de joints globales (1 Mio)
#define SANG_GPU_MAX_MODEL_VERTS (4u * 1024u * 1024u)
#define SANG_GPU_MAX_MODEL_INDICES (8u * 1024u * 1024u)

// Codes d'erreur R2 supplémentaires (sang_gpu_last_error) :
#define SANG_GPU_ERR_MODEL_SLOTS 6u        // plus de slot modèle libre
#define SANG_GPU_ERR_BAD_MODEL 7u          // model_id inconnu / free double
#define SANG_GPU_ERR_INSTANCE_CAP 8u       // budget instances ou palette dépassé
#define SANG_GPU_ERR_BAD_PALETTE 9u        // taille de palette != joint_count du modèle
#define SANG_GPU_ERR_SHADOW 10u         // R4A : ombres demandées mais caster invalide ou création shadow échouée
#define SANG_GPU_ERR_TIMING 11u         // R4B : timestamps demandés mais features absentes du device ou création échouée
#define SANG_GPU_ERR_BLOOM 12u          // R5 : bloom demandé mais création des ressources bloom échouée

// Codes d'erreur (sang_gpu_last_error) : 0 = aucun.
#define SANG_GPU_ERR_NONE 0u
#define SANG_GPU_ERR_CAPACITY 1u      // budget vertices/indices/matériaux dépassé
#define SANG_GPU_ERR_BAD_ARG 2u       // longueurs de slices ou indices invalides
#define SANG_GPU_ERR_GPU_INIT 4u      // échec de création des ressources GPU
#define SANG_GPU_ERR_NO_HOST 5u       // blood_linux_pre_next a refusé l'attache


// Modèle GPU persistant R2. Les copies CPU sont conservées pour permettre la
// création paresseuse des buffers GPU (le device n'est connu qu'au pre-pass) et
// leur recréation si le device change. Les buffers GPU ne sont (re)créés qu'au
// premier draw du modèle — upload UNIQUE, jamais re-uploadé par frame.
typedef struct {
    int used;
    // Génération du slot : incrémentée à CHAQUE upload, préservée par free.
    // Le model_id public encode (génération << 8) | (slot + 1) — un ancien id
    // ne peut jamais désigner silencieusement un nouveau modèle réutilisant
    // le slot (validation des DEUX composantes dans sang_gpu_model_of).
    uint32_t generation;
    uint64_t joint_count;
    // R9 : modèle statique (aucun joint, aucune palette par instance) et
    // opt-in découpe d'occlusion pour les modèles statiques (bâtiments/props).
    int is_static;
    int cutout_enabled;
    uint64_t vertex_count, index_count, material_count;
    // Copies CPU (upload_model).
    SangGpuSkinVertex *cpu_verts;
    uint32_t *cpu_indices;
    SangGpuModelMaterial *cpu_materials;
    // Staging des instances de la frame courante (begin_frame remet à zéro).
    SangGpuInstance *cpu_instances;
    uint64_t instance_count, instance_cap;
    int has_xray;
    // R6 : configuration de slots de textures (upload_model_ex). cpu_mat_slots
    // a material_count entrées (SANG_GPU_TEX_SLOT_NONE si aucune config) ;
    // cpu_slot_textures a slot_textures_count ids générationnels résolus à
    // nouveau à la création du bind group (une texture libérée entre-temps →
    // échec explicite TEX_STATE, draw sauté — jamais de texture périmée).
    uint32_t *cpu_mat_slots;
    uint64_t *cpu_slot_textures;
    uint64_t slot_textures_count;
    int has_tex_config;
    // Drawable pour la frame en cours (préparatif pre-pass réussi).
    int frame_ok;
#if SANG_GPU_HAS_WGPU
    int gpu_ready;
    WGPUBuffer vert_buf;      // storage (vertex pulling) | CopyDst
    WGPUBuffer index_buf;     // index | CopyDst
    WGPUBuffer mat_buf;       // storage | CopyDst (taille exacte = material_count)
    WGPUBuffer inst_buf;      // storage | CopyDst
    uint64_t inst_buf_cap;
    WGPUBindGroup bg;         // group 1 : matériaux + palette globale + instances
    // R6 : bind group texturé (group 2) + ses buffers.
    WGPUBuffer mat_slots_buf;   // storage | CopyDst (material_count × u32)
    WGPUBuffer tex_info_buf;    // uniform | CopyDst (8 × vec4 : w, h, max_lod, pad)
    WGPUBindGroup tex_bg;       // group 2 (layout tex_bgl partagé)
    uint64_t tex_bg_generation; // génération tex globale à la création du bg
#endif
} SangGpuModel;

typedef struct {
    uint64_t host;
    int armed;
    int initialized;
    uint64_t last_error;

    // Soumission de la frame courante (côté CPU), consommée par la passe à chaque
    // present. La caméra, les matériaux et le clear persistent entre les frames.
    SangGpuFrame frame;
    SangGpuVertex *verts;
    uint64_t vert_count, vert_cap;
    uint32_t *indices;
    uint64_t index_count, index_cap;
    SangGpuMaterial *materials;
    uint64_t material_count, material_cap;
    uint64_t mesh_count;
    uint64_t frames_rendered;

    // ---- R2 : modèles GPU persistants + instances skinnées ----
    // Les modèles sont uploadés UNE FOIS (upload_model) et persistent jusqu'à
    // free_model ; seules les instances et les palettes de joints sont
    // re-soumises à chaque frame (begin_frame réinitialise les compteurs R2,
    // la passe NE consomme PAS les instances R2 — discipline begin_frame
    // explicite, documentée dans sang/gpu_skin.blood).
    SangGpuModel models[SANG_GPU_MAX_MODELS];
    uint64_t model_count;
    // Staging global des palettes de joints de la frame (mat4 column-major).
    float *palette_staging;
    uint64_t palette_count, palette_cap; // palette_count = matrices stagées

    // Stats de la DERNIÈRE frame passée (remises à zéro au début de chaque
    // pre-pass) + cumul statique (uploads de modèles, une fois chacun).
    uint64_t stat_draws, stat_instances, stat_indices, stat_bytes_frame;
    uint64_t stat_bytes_static;

    // ---- R3A : mode HDR deferred (côté CPU) ----
    // Activé uniquement par sang_gpu_set_hdr_enabled (flag viewer --hdr-pbr) ;
    // sinon le chemin forward R1/R2 est strictement inchangé.
    int hdr_enabled;
    SangGpuLight lights[SANG_GPU_MAX_LIGHTS];
    uint64_t light_count;
    SangGpuDeferred deferred; // params persistants (exposition, ambient, debug...)

    // ---- R4A : shadow map directionnelle (côté CPU) ----
    // Activée uniquement par sang_gpu_set_shadow_enabled (flag viewer --shadows,
    // combiné à --hdr-pbr) ; sinon tous les chemins R1/R2/R3A sont inchangés.
    int shadow_enabled;
    uint64_t shadow_caster;   // index dans lights[] — DOIT désigner une directionnelle
    SangGpuShadow shadow;     // light_vp + biais/normal_offset/near/far persistants
    uint64_t shadow_size;     // borné [256, 4096], 1024 par défaut
    uint64_t stat_shadow_draws, stat_shadow_indices; // stats passe shadow SÉPARÉES

    // ---- R5 : bloom HDR (côté CPU) ----
    // Activé uniquement par sang_gpu_set_bloom_enabled (flag viewer --bloom,
    // combiné à --hdr-pbr) ; DÉSACTIVÉ par défaut — sans activation, tous les
    // chemins R1/R2/R3A/R4A/R4B sont strictement inchangés. Ne produit d'effet
    // QUE dans le chemin HDR deferred (hdr_color n'existe que là) et SEULEMENT
    // sur la vue debug FINAL (les vues debug bypassent le bloom comme elles
    // bypassent le tonemap).
    int bloom_enabled;
    SangGpuBloom bloom;       // config stagée (seuil/knee/intensité/poids/rayons)

    // ---- R7 : environnement / détail / brouillard (côté CPU) ----
    // Tous DÉSACTIVÉS par défaut (flags = 0) → chemins existants inchangés.
    SangGpuEnv env;           // uniforme stagé (flags = bits actifs + SSAO à l'upload)
    uint32_t env_active_flags; // copie pratique de env.flags[0] côté CPU (sans bit SSAO)
    int env_any_ready;        // (inutilisé hors GPU) état logique R7 armé

    // ---- R8 : post-process (côté CPU) ----
    // Tous les flags sont dans post.flags (0 par défaut) ; bloom_quality = 0
    // (classique R5) par défaut, radius pyramide = 1.0. Sans activation, le
    // chemin R5/R3A reste strictement inchangé.
    SangGpuPost post;
    int bloom_quality;         // 0 = classique R5 (défaut), 1 = pyramide 5 niveaux
    float bloom_pyr_radius;    // rayon des taps (0.25..4.0)

    // ---- R9 : FX (particules/rubans/décalques/cutout/silhouette, CPU) ----
    // Config stagée + staging par frame (les compteurs sont remis à zéro par
    // begin_frame et consommés par le pre-pass). Capacités fixes par mode.
    int fx_ortho;
    float fx_view_dir[3];
    float fx_near, fx_far;
    float fx_soft_distance;
    float fx_decal_offset;
    int fx_cutout_enabled;
    int fx_xray;
    float fx_cutout_focus[3];
    float fx_cutout_radius_px;
    float fx_cutout_softness_px;
    uint32_t fx_cutout_mask[32];
    int fx_cutout_mask_any;
    uint64_t fx_cutout_material_count;
    int fx_silhouette_enabled;
    float fx_sil_pos[3];
    float fx_sil_hw, fx_sil_hh;
    float fx_sil_color[3];
    float fx_sil_alpha;
    SangGpuFxSprite *fx_sprites_add, *fx_sprites_pre;
    uint64_t fx_sprites_add_count, fx_sprites_pre_count;
    SangGpuFxRibbonSeg *fx_ribbons_add, *fx_ribbons_pre;
    uint64_t fx_rib_add_ribbons, fx_rib_add_points, fx_rib_add_segs;
    uint64_t fx_rib_pre_ribbons, fx_rib_pre_points, fx_rib_pre_segs;
    SangGpuFxDecal *fx_decals_add, *fx_decals_pre;
    uint64_t fx_decals_add_count, fx_decals_pre_count;
    uint64_t fx_overflow; // cumulatif (capacity rejets), remis à zéro par reset
    uint64_t stat_fx_sprite_count, stat_fx_ribbon_count, stat_fx_ribbon_point_count;
    uint64_t stat_fx_ribbon_segment_count, stat_fx_decal_count;
    uint64_t stat_fx_draws, stat_fx_sprite_draws, stat_fx_ribbon_draws, stat_fx_decal_draws;
    uint64_t stat_fx_silhouette_draws, stat_fx_cutout_active;

    // ---- R6 : textures baseColor (côté CPU) ----
    // Activé uniquement par sang_gpu_set_textures_enabled (flag viewer
    // --textures) ; DÉSACTIVÉ par défaut — sans activation, tous les chemins
    // R1..R5 sont strictement inchangés (mêmes modules WGSL, pipelines, bind
    // groups, uploads). Table de records + config R1 globale de slots.
    int tex_enabled;
    SangGpuTexture textures[SANG_GPU_MAX_TEXTURES];
    uint64_t tex_count;         // records vivants
    uint64_t tex_generation;    // incrémenté à chaque upload/free (invalide les bind groups)
    // Config R1 globale (sang_gpu_set_material_textures) : parallèle à la
    // table de matériaux R1. r1_mat_slots[m] = slot ou SANG_GPU_TEX_SLOT_NONE.
    uint32_t *r1_mat_slots;
    uint64_t r1_mat_slots_count;
    uint64_t *r1_slot_textures;
    uint64_t r1_slot_textures_count;
    uint64_t r1_tex_config_version; // incrémenté à chaque set_material_textures

#if SANG_GPU_HAS_WGPU
    // Objets GPU, créés paresseusement au premier pre-pass (on n'a le device qu'à
    // cet instant). `device` est emprunté : il appartient au host, jamais libéré
    // ici. `queue` est une référence OWNED (wgpuDeviceGetQueue est
    // ReturnedWithOwnership) : obtenue une fois à l'init, libérée dans
    // sang_gpu_release_gpu — jamais reprise à chaque frame.
    WGPUDevice device;
    WGPUQueue queue;
    WGPUTextureFormat target_fmt;
    int gpu_ready;
    WGPUShaderModule shader;
    WGPUBindGroupLayout bgl;
    WGPUPipelineLayout pipeline_layout;
    WGPURenderPipeline pipeline;
    WGPUBuffer uni_buf;
    WGPUBuffer vert_buf;
    WGPUBuffer index_buf;
    WGPUBuffer mat_buf;
    uint64_t vert_buf_cap, index_buf_cap, mat_buf_cap;
    WGPUBindGroup bind_group;
    WGPUTexture depth_tex;
    WGPUTextureView depth_view;
    uint32_t depth_w, depth_h;

    // ---- R2 GPU ----
    int skin_ready;
    WGPUShaderModule skin_shader;
    WGPUBindGroupLayout skin_bgl0;      // group 0 : uniforme frame seul
    WGPUBindGroupLayout skin_bgl1;      // group 1 : matériaux + palette + instances
    WGPUPipelineLayout skin_pl;
    WGPURenderPipeline skin_pipeline;
    WGPUBindGroup skin_frame_bg;        // group 0, référence uni_buf (partagé R1)
    WGPUBuffer palette_buf;             // storage global des matrices de joints
    // Readback compute (debug d'équivalence GPU vs CPU, créé à la demande).
    int compute_ready;
    WGPUShaderModule compute_shader;
    WGPUBindGroupLayout compute_bgl;
    WGPUPipelineLayout compute_pl;
    WGPUComputePipeline compute_pipeline;

    // ---- R3A GPU (HDR deferred) ----
    int hdr_ready;
    WGPUTextureFormat gbuf_fmt;         // RGBA16Float, fallback RGBA32Float
    WGPUTexture gbuf_tex[SANG_GPU_GBUF_COUNT];
    WGPUTextureView gbuf_view[SANG_GPU_GBUF_COUNT];
    uint32_t gbuf_w, gbuf_h;
    uint64_t gbuf_recreations;
    WGPUTextureView gbuf_bg1_depth;     // depth_view utilisé dans deferred_bg1
    WGPUShaderModule deferred_shader;
    WGPUBindGroupLayout deferred_bgl0;  // uniform deferred + lights
    WGPUBindGroupLayout deferred_bgl1;  // 3 textures G-buffer + depth
    WGPUPipelineLayout deferred_pl;
    WGPURenderPipeline deferred_pipeline;
    WGPUBuffer deferred_uni_buf;
    WGPUBuffer lights_buf;
    WGPUBindGroup deferred_bg0;
    WGPUBindGroup deferred_bg1;
    // R21 : volume de lumiere bakee (2 textures tableau 2D 128x128, 12 couches).
    WGPUTexture vol_w_tex;
    WGPUTextureView vol_w_view;
    WGPUTexture vol_d_tex;
    WGPUTextureView vol_d_view;
    WGPUSampler vol_sampler;
    WGPUShaderModule vol_shader;
    WGPUBindGroupLayout vol_bgl;
    WGPUPipelineLayout vol_pl;
    WGPURenderPipeline vol_pipeline;
    WGPUBuffer vol_uni_buf;
    WGPUBuffer vol_lights_buf;
    WGPUBuffer vol_boxes_buf;
    WGPUBindGroup vol_bg;
    WGPUTextureView vol_layer_w[SANG_GPU_VOL_LAYERS];
    WGPUTextureView vol_layer_d[SANG_GPU_VOL_LAYERS];
    float vol_ox, vol_oy, vol_oz, vol_isx, vol_isy, vol_isz, vol_noff;
    float vol_gain[4];
    float vol_col[4][3];
    float vol_wrap;
    float vol_last_ms;
    uint32_t vol_enabled;
    uint32_t vol_measure;
    WGPURenderPipeline r1_gbuf_pipeline; // geometry R1 → G-buffer (entry fs_gbuffer)
    WGPURenderPipeline r2_gbuf_pipeline; // geometry R2 → G-buffer (entry fs_gbuffer)
    // R3A révisé (review) : image hdr_color HDR linéaire persistée entre la
    // passe lighting et la passe composite (lot glow ultérieur). Jamais liée
    // en texture ET en attachment dans la même passe.
    WGPUTexture hdr_color_tex;           // RGBA16Float (fallback RGBA32Float)
    WGPUTextureView hdr_color_view;      // RenderAttachment|TextureBinding|CopySrc
    WGPUShaderModule composite_shader;
    WGPUBindGroupLayout composite_bgl0;  // uniform deferred seul
    WGPUBindGroupLayout composite_bgl1; // hdr_color + 3 G-buffer + depth
    WGPUPipelineLayout composite_pl;
    WGPURenderPipeline composite_pipeline;
    WGPUBindGroup composite_bg0;
    WGPUBindGroup composite_bg1;

    // ---- R4A GPU (shadow map directionnelle) ----
    // Group 2 partagé lighting/composite : params + shadow map + sampler_comparison.
    // Créé dans try_init_hdr_format (toujours présent, dummy quand shadows off).
    WGPUBindGroupLayout shadow_bgl;
    WGPUSampler shadow_sampler;        // comparison LessEqual, nearest, clamp
    WGPUBuffer shadow_params_buf;      // SangGpuShadow réel (écrit ssi shadow actif)
    WGPUBuffer shadow_dummy_params_buf;// zéroté à jamais (enabled = 0)
    WGPUTexture shadow_dummy_tex;      // 1×1 Depth32Float initialisée à 1.0
    WGPUTextureView shadow_dummy_view;
    WGPUBindGroup shadow_bg_dummy;     // params dummy + map dummy + sampler
    // Créés paresseusement au premier frame shadow actif (init_shadow) :
    int shadow_ready;
    WGPUTexture shadow_tex;            // Depth32Float RenderAttachment|TextureBinding
    WGPUTextureView shadow_view;
    uint32_t shadow_tex_size;
    uint64_t shadow_recreations;       // UNIQUEMENT si taille/config change (pas au resize écran)
    WGPUBuffer shadow_uni_buf;         // layout SangGpuFrame, view_proj = light_vp (VS depth-only)
    WGPUBindGroup shadow_bg_r1;        // bgl R1 : shadow_uni_buf + mat_buf
    WGPUBindGroup shadow_bg_skin0;     // skin_bgl0 : shadow_uni_buf
    WGPUBindGroup shadow_bg_deferred;  // shadow_bgl : params réel + map réelle + sampler
    WGPURenderPipeline shadow_pipeline_r1; // depth-only, VS R1 réel (vs_main)
    WGPURenderPipeline shadow_pipeline_r2; // depth-only, VS skin réel (vs_main)

    // ---- R4B GPU (timestamps GPU à la demande) ----
    // QuerySet Timestamp (5 writes : début pre-pass 3D, après shadow, après
    // G-buffer, après lighting, après composite) + buffer de resolve persistant.
    // Le buffer de READBACK est une allocation TEMPORAIRE à chaque appel
    // (pattern SangMapWait/sang_gpu_map_read éprouvé du fichier — jamais de
    // buffer MapRead persistant réutilisé, jamais d'UAF sur callback tardif).
    // Créés paresseusement (init_timing) SEULEMENT si le device a les features
    // (TimestampQuery + InsideEncoders) ET une période non nulle ; sinon
    // timing_supported = 0 et toute demande de timings → erreur explicite.
    int timing_supported;           // features présentes ET period > 0
    int timing_enabled;             // demandé par l'appelant (gpu_timing_set_enabled)
    int timing_ready;               // QuerySet + resolve buffer créés
    float timing_period_ns;         // wgpuQueueGetTimestampPeriod (ns/tick)
    WGPUQuerySet timing_query_set;  // 5 timestamps
    WGPUBuffer timing_resolve_buf;  // QueryResolve | CopySrc (5 × u64) — persistant
    uint64_t timing_last_ns[5];     // derniers ticks relus (bruts, avant ×period)
    int timing_last_valid;          // les timing_last_ns sont-ils à jour ET ordonnés ?

    // ---- R5 GPU (bloom HDR, DÉSACTIVÉ par défaut) ----
    // Créés paresseusement au premier frame bloom actif (init_bloom) puis
    // recréés au resize / quand hdr_color_view change (ensure_bloom). Jamais
    // liés quand le bloom est off : le chemin R3A/R4A/R4B garde ses modules,
    // pipelines et bind groups D'ORIGINE (non-régression SHA-256).
    // Chaîne de passes (fullscreen triangles, même encoder que le pre-pass) :
    //   bright   : hdr_color → bloom[0] (demi-résolution, seuil soft-knee)
    //   blur H   : bloom[0] → bloom[1] (demi)      blur V : bloom[1] → bloom[0]
    //   down     : bloom[0] → bloom[2] (quart, box 2×2)
    //   blur H   : bloom[2] → bloom[3] (quart)     blur V : bloom[3] → bloom[2]
    //   composite+glow : hdr_color + poids×(bloom[0], bloom[2]) AVANT
    //   exposition/tonemap → target host (pipeline SÉPARÉ bloom_composite).
    int bloom_ready;
    WGPUShaderModule bloom_shader;           // bright + blur + downsample
    WGPUShaderModule bloom_composite_shader; // composite + glow (module SÉPARÉ :
    // le module composite R3A d'origine reste intact pour le chemin bloom off)
    WGPUBindGroupLayout bloom_bgl0;          // group 0 : uniforme SangGpuBloomFrame
    WGPUBindGroupLayout bloom_bgl1;          // group 1 : UNE texture source
    WGPUBindGroupLayout bloom_composite_bgl; // group 3 composite : uniforme + 2 textures
    WGPUPipelineLayout bloom_pl;             // passes offscreen (groupes 0+1)
    WGPUPipelineLayout bloom_composite_pl;   // composite+glow (groupes 0..3)
    WGPURenderPipeline bloom_bright_pipeline;
    WGPURenderPipeline bloom_blur_h_half_pipeline;
    WGPURenderPipeline bloom_blur_v_half_pipeline;
    WGPURenderPipeline bloom_downsample_pipeline;
    WGPURenderPipeline bloom_blur_h_quarter_pipeline;
    WGPURenderPipeline bloom_blur_v_quarter_pipeline;
    WGPURenderPipeline bloom_composite_pipeline;
    WGPUBuffer bloom_frame_buf;              // uniforme SangGpuBloomFrame (64 o)
    WGPUBindGroup bloom_bg0;                 // group 0 partagé des passes offscreen
    // Cibles ping-pong : [0]/[1] = demi-résolution, [2]/[3] = quart de
    // résolution. Format = gbuf_fmt (RGBA16Float, fallback RGBA32Float).
    WGPUTexture bloom_tex[4];
    WGPUTextureView bloom_view[4];
    uint32_t bloom_w, bloom_h;               // dimensions PLEIN ÉCRAN des cibles
    WGPUTextureView bloom_src_hdr_view;      // hdr_color_view liée dans les bind groups
    WGPUBindGroup bloom_bg_bright;           // src = hdr_color_view
    WGPUBindGroup bloom_bg_blur_h0;          // src = view[0] → cible view[1]
    WGPUBindGroup bloom_bg_blur_v0;          // src = view[1] → cible view[0]
    WGPUBindGroup bloom_bg_downsample;       // src = view[0] → cible view[2]
    WGPUBindGroup bloom_bg_blur_h1;          // src = view[2] → cible view[3]
    WGPUBindGroup bloom_bg_blur_v1;          // src = view[3] → cible view[2]
    WGPUBindGroup bloom_bg_composite;        // group 3 : uniforme + view[0] + view[2]
    uint64_t bloom_recreations;              // créations/recréations des cibles

    // ---- R7 GPU (environnement analytique / détail / brouillard) ----
    // Créés paresseusement au premier frame où une option R7 est active
    // (init_env). Jamais liés quand tout est off → pipelines/modules R3A
    // d'origine intacts (non-régression byte-à-byte).
    int env_gpu_ready;
    WGPUBindGroupLayout env_bgl;      // group 3 lighting / group 1-2 geometry R1 : env uniform + AO texture
    WGPUShaderModule lighting_ext_shader;
    WGPUPipelineLayout lighting_ext_pl; // [deferred_bgl0, deferred_bgl1, shadow_bgl, env_bgl]
    WGPURenderPipeline lighting_ext_pipeline;
    WGPUBuffer env_uni_buf;           // SangGpuEnv
    WGPUShaderModule r1_detail_shader;     // R1 G-buffer + détail (sans textures)
    WGPUShaderModule r1_detail_tex_shader; // R1 G-buffer + détail + textures
    WGPUPipelineLayout r1_detail_pl;       // [bgl, env_bgl]
    WGPUPipelineLayout r1_detail_tex_pl;   // [bgl, tex_bgl, env_bgl]
    WGPURenderPipeline r1_gbuf_detail_pipeline;
    WGPURenderPipeline r1_gbuf_detail_tex_pipeline;
    WGPUBindGroup env_bg;             // group env : env_uni_buf + vue AO (dummy si SSAO off)
    WGPUTextureView env_bg_ao_view;   // vue AO liée (détection resize / SSAO)
    WGPUTexture ao_dummy_tex;         // 1×1 factice (jamais échantillonnée quand SSAO off)
    WGPUTextureView ao_dummy_view;
    WGPUSampler ao_sampler;          // linéaire (RGBA16Float) ou nearest (fallback)
    uint64_t env_bg_gbuf_w, env_bg_gbuf_h;

    // ---- R8 GPU (post-process : SSAO, bloom pyramide, FXAA, composite étendu) ----
    // Créés paresseusement au premier frame où une option R8 est active
    // (init_post / init_bloom_pyr) puis libérés par release_post (appelé par
    // release_hdr). Jamais liés quand tout est off.
    int post_ready;
    WGPUBindGroupLayout ssao_bgl0;    // group 0 : uniforme SSAO
    WGPUBindGroupLayout ssao_bgl1;    // group 1 : texture source (Float) + depth
    WGPUPipelineLayout ssao_pl;       // [ssao_bgl0, ssao_bgl1]
    WGPUShaderModule ssao_shader;
    WGPURenderPipeline ssao_pipeline;
    WGPURenderPipeline ssao_blur_pipeline;
    WGPUBuffer ssao_uni_buf;          // SangGpuSsaoFrame
    WGPUBindGroup ssao_bg0;
    WGPUTexture ssao_raw_tex, ssao_blur_tex;
    WGPUTextureView ssao_raw_view, ssao_blur_view;
    WGPUBindGroup ssao_src_bg;        // gb0 + depth
    WGPUBindGroup ssao_blur_bg;       // ssao_raw + depth
    WGPUTextureView ssao_src_gb0_view;
    WGPUTextureView ssao_src_depth_view;
    WGPUTexture ldr_tex;              // cible tonemappée offscreen pour FXAA (format target_fmt)
    WGPUTextureView ldr_view;
    uint32_t post_tex_w, post_tex_h;
    uint64_t post_epoch;              // incrémenté à chaque recréation ssao/ldr (invalide env_bg)
    uint64_t ssao_recreations;
    uint64_t env_bg_epoch;
    // Composite étendu / FXAA
    WGPUShaderModule composite_ext_shader;
    WGPUBindGroupLayout post_comp_bgl3; // group 3 : uniforme post + bloom_a + bloom_b + sampler
    WGPUPipelineLayout composite_ext_pl; // [composite_bgl0, composite_bgl1, shadow_bgl, post_comp_bgl3]
    WGPURenderPipeline composite_ext_pipeline; // cible target_fmt
    WGPUBuffer post_frame_buf;          // SangGpuPostFrame
    WGPUBindGroup post_ext_bg;
    WGPUTextureView post_ext_view_a, post_ext_view_b;
    WGPUSampler post_linear_sampler;    // linéaire si gbuf_fmt filtrable, nearest sinon
    WGPUShaderModule fxaa_shader;
    WGPUBindGroupLayout fxaa_bgl0;      // group 0 : uniforme post
    WGPUBindGroupLayout fxaa_bgl1;      // group 1 : ldr texture + sampler
    WGPUPipelineLayout fxaa_pl;
    WGPURenderPipeline fxaa_pipeline;
    WGPUBindGroup fxaa_bg0;
    WGPUBindGroup fxaa_bg1;
    WGPUTextureView fxaa_ldr_view;
    WGPUSampler fxaa_sampler;          // linéaire clamp
    // Bloom pyramide 5 niveaux
    int bloom_pyr_ready;
    WGPUShaderModule bloom_pyr_shader;
    WGPUBindGroupLayout bloom_pyr_bgl0; // uniforme
    WGPUBindGroupLayout bloom_pyr_bgl1; // 2 textures + sampler
    WGPUPipelineLayout bloom_pyr_pl;
    WGPURenderPipeline bloom_pyr_prefilter_pipeline;
    WGPURenderPipeline bloom_pyr_down_pipeline;
    WGPURenderPipeline bloom_pyr_up_pipeline;
    WGPUBuffer bloom_pyr_uni_buf;
    WGPUBindGroup bloom_pyr_bg0;
    WGPUSampler bloom_pyr_sampler;
    WGPUTexture bloom_pyr_tex[SANG_GPU_BLOOM_PYR_LEVELS];
    WGPUTextureView bloom_pyr_view[SANG_GPU_BLOOM_PYR_LEVELS];
    WGPUTexture bloom_up_tex[SANG_GPU_BLOOM_PYR_UPS];
    WGPUTextureView bloom_up_view[SANG_GPU_BLOOM_PYR_UPS];
    WGPUBindGroup bloom_pyr_bg_prefilter;
    WGPUBindGroup bloom_pyr_bg_down[SANG_GPU_BLOOM_PYR_UPS];
    WGPUBindGroup bloom_pyr_bg_up[SANG_GPU_BLOOM_PYR_UPS];
    WGPUTextureView bloom_pyr_src_hdr_view;
    uint32_t bloom_pyr_w, bloom_pyr_h;
    uint64_t bloom_pyr_recreations;

    // ---- R9 GPU (FX transparents + découpe/silhouette) ----
    int fx_gpu_ready;
    WGPUBindGroupLayout fx_bgl;
    WGPUPipelineLayout fx_pl;
    WGPUShaderModule fx_shader;
    WGPUBindGroup fx_bg;
    WGPUTextureView fx_bg_depth_view;
    WGPURenderPipeline fx_sprite_add_pipeline, fx_sprite_pre_pipeline;
    WGPURenderPipeline fx_ribbon_add_pipeline, fx_ribbon_pre_pipeline;
    WGPURenderPipeline fx_decal_add_pipeline, fx_decal_pre_pipeline;
    WGPURenderPipeline fx_silhouette_pipeline;
    WGPUBuffer fx_frame_buf;
    WGPUBuffer fx_sprites_add_buf, fx_sprites_pre_buf;
    WGPUBuffer fx_ribbons_add_buf, fx_ribbons_pre_buf;
    WGPUBuffer fx_decals_add_buf, fx_decals_pre_buf;
    int cutout_gpu_ready;
    WGPUBindGroupLayout cutout_bgl;
    WGPUBindGroup cutout_bg;
    WGPUBuffer cutout_uni_buf;
    WGPUShaderModule r1_cutout_shader, r1_cutout_tex_shader, r2_cutout_shader;
    WGPUPipelineLayout r1_cutout_pl, r1_cutout_tex_pl, r2_cutout_pl;
    WGPURenderPipeline r1_gbuf_cutout_pipeline, r1_gbuf_cutout_tex_pipeline, r2_gbuf_cutout_pipeline;

    // ---- XRAY : silhouette masquee (mode fx 7), passe a profondeur inversee ----
    int xray_enabled;
    float xray_color[3];
    float xray_params[4];
    WGPUBindGroupLayout xray_bgl;
    WGPUBindGroup xray_bg;
    WGPUBuffer xray_uni_buf;
    WGPUPipelineLayout xray_pl;
    WGPUShaderModule xray_shader;
    WGPURenderPipeline r2_gbuf_xray_pipeline;

    // ---- R6 GPU (textures baseColor, DÉSACTIVÉ par défaut) ----
    // Créés paresseusement au premier pre-pass avec tex_enabled (init_tex),
    // puis les objets GPU des textures au fur et à mesure des draws qui les
    // référencent (ensure_texture_gpu). Jamais liés quand tex_enabled = 0 :
    // les modules/pipelines/bind groups d'origine restent ceux utilisés.
    int tex_ready;
    WGPUBindGroupLayout tex_bgl;             // layout partagé (group 1 R1 / group 2 R2)
    WGPUShaderModule r1_tex_shader;          // module R1 texturé (vs_main partagé)
    WGPUShaderModule r2_tex_shader;          // module R2 texturé (vs_main partagé)
    WGPUPipelineLayout r1_tex_pl;            // [bgl R1, tex_bgl]
    WGPUPipelineLayout r2_tex_pl;            // [skin_bgl0, skin_bgl1, tex_bgl]
    WGPURenderPipeline r1_tex_pipeline;      // forward R1 texturé (fs_main_tex)
    WGPURenderPipeline r2_tex_pipeline;      // forward R2 texturé (fs_main_tex)
    WGPURenderPipeline r1_gbuf_tex_pipeline; // geometry R1 → G-buffer texturé
    WGPURenderPipeline r2_gbuf_tex_pipeline; // geometry R2 → G-buffer texturé
    int gbuf_tex_ready;                      // pipelines gbuf texturés créés (format gbuf connu)
    // Fallback blanc 1×1 INTERNE (pas dans la table d'ids) : occupe les slots
    // inutilisés des bind groups (WebGPU exige des vues valides partout) ; il
    // n'est JAMAIS échantilloné pour un slot NONE (early-return shader).
    int white_ready;
    WGPUTexture white_tex;
    WGPUTextureView white_view;
    WGPUSampler white_samp;
    // Bind group « tout NONE » partagé : mat_slots = [NONE], 8 × fallback
    // blanc. Utilisé pour les modèles SANS config de textures et pour le R1
    // sans config — à n'importe quel index de groupe (même layout).
    WGPUBuffer dummy_mat_slots_buf;
    WGPUBuffer dummy_tex_info_buf;
    WGPUBindGroup tex_bg_dummy;
    // R1 global : buffers + bind group texturé (group 1), reconstruit quand la
    // config ou la génération tex change (clé = version + génération + count).
    WGPUBuffer r1_mat_slots_buf;
    WGPUBuffer r1_tex_info_buf;
    WGPUBindGroup r1_tex_bg;
    // R6 R1 : clé de validité du bind group R1 en TROIS champs comparés
    // séparément — l'ancienne clé XOR (config_version ^ generation<<8 ^
    // material_count<<20) avait des champs qui se chevauchaient et pouvais
    // collisionner (faux « inchangé » → bind group périmé réutilisé).
    uint64_t r1_tex_bg_cfg_version;
    uint64_t r1_tex_bg_tex_generation;
    uint64_t r1_tex_bg_material_count;
#endif
    uint64_t pipelines_created;
} SangGpu;

// Compteur de pipelines : toute création passe par ce wrapper pour que les
// tests vérifient qu aucun pipeline n est créé au premier usage en jeu.
static WGPURenderPipeline sang_gpu_counted_pipeline(SangGpu *s, WGPUDevice dev,
                                                    const WGPURenderPipelineDescriptor *desc) {
    WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(dev, desc);
    if (p) s->pipelines_created += 1uLL;
    return p;
}

static SangGpu g_sang;
static int sang_gpu_ensure_vol(SangGpu *s);
static void sang_gpu_apply_vol_uniform(SangGpu *s);

static void sang_gpu_pre_pass(void *ctx, void *device, void *encoder, void *target_view,
                              uint32_t width, uint32_t height, uint32_t target_format);
static void sang_gpu_free_model_slot(SangGpuModel *m);
// R6 : helpers textures (définis plus bas ; utilisés dès sang_gpu_reset).
static SangGpuTexture *sang_gpu_tex_of(uint64_t tex_id);
static void sang_gpu_tex_free_cpu(SangGpuTexture *t);
#if SANG_GPU_HAS_WGPU
static void sang_gpu_release_gpu(SangGpu *s);
static void sang_gpu_release_skin(SangGpu *s);
static void sang_gpu_release_compute(SangGpu *s);
static void sang_gpu_invalidate_models_gpu(SangGpu *s);
static void sang_gpu_release_hdr(SangGpu *s);
static int sang_gpu_init_hdr(SangGpu *s);
static int sang_gpu_ensure_gbuf(SangGpu *s, uint32_t w, uint32_t h);
static void sang_gpu_release_shadow(SangGpu *s);
static int sang_gpu_init_shadow(SangGpu *s);
static void sang_gpu_release_bloom(SangGpu *s);
static int sang_gpu_init_bloom(SangGpu *s);
static int sang_gpu_ensure_bloom(SangGpu *s, uint32_t w, uint32_t h);
// R6 : helpers de modules/pipelines texturés (définis plus bas, utilisés par
// init_gpu/init_skin et le pre-pass).
static WGPUShaderModule sang_gpu_make_module2(WGPUDevice dev, const char *prefix, const char *src);
static char *sang_gpu_concat4(const char *a, const char *b, const char *c, const char *d);
static char *sang_gpu_concat5(const char *a, const char *b, const char *c, const char *d, const char *e);
static int sang_gpu_init_tex(SangGpu *s);
static void sang_gpu_release_tex(SangGpu *s);
static int sang_gpu_ensure_texture_gpu(SangGpu *s, SangGpuTexture *t);
static int sang_gpu_ensure_gbuf_tex_pipelines(SangGpu *s);
// R7 : helpers environnement (libérés par release_hdr).
static void sang_gpu_release_env(SangGpu *s);
static int sang_gpu_init_env(SangGpu *s);
static int sang_gpu_ensure_env_bg(SangGpu *s, WGPUTextureView ao_view);
static char *sang_gpu_concat_n(const char *const *parts, size_t count);
// R8 : helpers post-process (libérés par release_hdr).
static void sang_gpu_release_post(SangGpu *s);
static int sang_gpu_init_post(SangGpu *s);
static int sang_gpu_ensure_post_tex(SangGpu *s, uint32_t w, uint32_t h);
static int sang_gpu_ensure_post_ext_bg(SangGpu *s, WGPUTextureView a, WGPUTextureView b);
static int sang_gpu_ensure_fxaa_bg(SangGpu *s);
static void sang_gpu_release_bloom_pyr(SangGpu *s);
static int sang_gpu_init_bloom_pyr(SangGpu *s);
static int sang_gpu_ensure_bloom_pyr(SangGpu *s, uint32_t w, uint32_t h);
// R9 : FX + cutout (libérés par release_hdr).
static void sang_gpu_release_fx(SangGpu *s);
static int sang_gpu_init_fx(SangGpu *s);
static int sang_gpu_ensure_fx_bg(SangGpu *s);
static void sang_gpu_release_cutout(SangGpu *s);
static int sang_gpu_init_cutout(SangGpu *s);
static void sang_gpu_fx_clear_staging(SangGpu *s);
static int sang_gpu_fx_alloc_staging(SangGpu *s);
#endif

// ---------------------------------------------------------------------------
// WGSL du renderer : positions monde → clip via view_proj (le rasterizer fait le
// clipping near/far sur les positions clip, w inclus) ; depth test/write câblé
// côté pipeline. Shading R1 : diffus lambertien + ambient + émissif + spéculaire
// de Blinn approché piloté par metallic/roughness. Sortie linéaire : la target
// sRGB du host encode.
// Les sources WGSL ne sont utilisées que par le chemin WGPU : gardées sous
// #if pour que le build sans headers webgpu reste propre sous -Werror.
// ---------------------------------------------------------------------------
#if SANG_GPU_HAS_WGPU
static const char SANG_GPU_R1_HEAD_WGSL[] =
    "struct Frame {\n"
    "    view_proj: mat4x4<f32>,\n"
    "    eye: vec4<f32>,\n"
    "    light_dir: vec4<f32>,\n"
    "    clear_color: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "};\n"
    "struct Material {\n"
    "    base_color: vec4<f32>,\n"
    "    emissive: vec4<f32>,\n"
    "    metallic: f32,\n"
    "    roughness: f32,\n"
    "    pad0: f32,\n"
    "    pad1: f32,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> frame: Frame;\n"
    "@group(0) @binding(1) var<storage, read> materials: array<Material>;\n"
    "struct VOut {\n"
    "    @builtin(position) clip: vec4<f32>,\n"
    "    @location(0) world_pos: vec3<f32>,\n"
    "    @location(1) normal: vec3<f32>,\n"
    "    @location(2) uv: vec2<f32>,\n"
    "    @location(3) @interpolate(flat) mat_ix: u32,\n"
    "};\n"
    "@vertex\n"
    "fn vs_main(\n"
    "    @location(0) position: vec3<f32>,\n"
    "    @location(1) normal: vec3<f32>,\n"
    "    @location(2) uv: vec2<f32>,\n"
    "    @location(3) mat_ix: u32,\n"
    ") -> VOut {\n"
    "    var out: VOut;\n"
    "    out.clip = frame.view_proj * vec4<f32>(position, 1.0);\n"
    "    out.world_pos = position;\n"
    "    out.normal = normal;\n"
    "    out.uv = uv;\n"
    "    out.mat_ix = mat_ix;\n"
    "    return out;\n"
    "}\n"
    "struct FIn {\n"
    "    @location(0) world_pos: vec3<f32>,\n"
    "    @location(1) normal: vec3<f32>,\n"
    "    @location(2) uv: vec2<f32>,\n"
    "    @location(3) @interpolate(flat) mat_ix: u32,\n"
    "    @builtin(front_facing) front: bool,\n"
    "};\n";

static const char SANG_GPU_R1_FS_WGSL[] =
    "@fragment\n"
    "fn fs_main(in: FIn) -> @location(0) vec4<f32> {\n"
    "    // Clamp de l'index matériau côté shader contre le compte réel (params.y),\n"
    "    // pour qu'une soumission reste valide quel que soit l'ordre des appels.\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    // Normale dégénérée : length puis division seulement si > 0, sinon 0\n"
    "    // (jamais de NaN produit par normalize d'un vecteur nul).\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let l = normalize(frame.light_dir.xyz);\n"
    "    let v = normalize(frame.eye.xyz - in.world_pos);\n"
    "    let ndl = max(dot(n, l), 0.0);\n"
    "    let ambient = clamp(frame.params.x, 0.0, 1.0);\n"
    "    let rough = clamp(m.roughness, 0.0, 1.0);\n"
    "    let h = normalize(l + v);\n"
    "    // Anticrénelage spéculaire (R13) : élargir la rugosité selon la variation\n"
    "    // de normale à l écran — adoucit les highlights aliquotes (métal courbé).\n"
    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    let rough_aa = clamp(rough + nvar * 0.8, 0.0, 1.0);\n"

    "    let spec_power = 8.0 + 120.0 * (1.0 - rough_aa);\n"
    "    let spec = pow(max(dot(n, h), 0.0), spec_power) * clamp(m.metallic, 0.0, 1.0) * (1.0 - rough_aa);\n"
    "    let lit = m.base_color.rgb * (ambient + (1.0 - ambient) * ndl)\n"
    "        + m.emissive.rgb + vec3<f32>(spec * 0.25);\n"
    "    return vec4<f32>(lit, 1.0);\n"
    "}\n"
    // R3A : seconde entrée fragment du module R1 — écrit le G-buffer deferred
    // (3 cibles RGBA16Float) au lieu de shader en forward. Même VS, mêmes
    // bind groups ; les matériaux R1 n'ont pas de flags (g2.w = 0).
    "struct GOut {\n"
    "    @location(0) g0: vec4<f32>,\n"
    "    @location(1) g1: vec4<f32>,\n"
    "    @location(2) g2: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_gbuffer(in: FIn) -> GOut {\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(n, clamp(m.roughness, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(m.base_color.rgb, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

// ---------------------------------------------------------------------------
// WGSL R2 — skinning GPU 4 influences + instancing, en vertex pulling : le
// vertex shader lit les sommets dans un storage buffer indexé par
// @builtin(vertex_index) (qui, en draw indexé, vaut la valeur de l'index buffer
// + baseVertex). AUCUN vertex buffer / attribute layout : le layout est celui
// du struct WGSL, partagé avec le compute de readback. La fonction de skinning
// est un UNIQUE texte C inséré dans les deux modules (render et compute) : elle
// ne peut pas diverger. Elle référence un global nommé `palette`, déclaré par
// chaque module à son propre group/binding.
//
// Sémantique reproduite du CPU (sang/glb.blood skin_rigged_primitive) :
//   - influences avec poids <= 0 ignorées (l'index de joint n'est lu que si w>0) ;
//   - acc_p += (palette[base+j] * vec4(p,1)).xyz * w, idem normale avec w=0 ;
//   - wsum > 1e-6 : position = acc_p * (1/wsum), normale = normalize(acc_n/wsum) ;
//   - sinon : position et normale de BIND conservées (bit-exact).
// Différence documentée : la normalisation WGSL (length puis division) n'est pas
// bit-identique à la normalisation CPU scalée par max-composante ; l'équivalence
// est mesurée avec une tolérance (1e-4), pas prétendue bit-exacte hors cas
// poids nuls.
// ---------------------------------------------------------------------------
static const char SANG_GPU_SKIN_COMMON_WGSL[] =
    "struct SkinVertex {\n"
    "    position: vec3<f32>,\n"   // 0
    "    pad0: f32,\n"             // 12
    "    normal: vec3<f32>,\n"     // 16
    "    pad1: f32,\n"             // 28
    "    uv: vec2<f32>,\n"         // 32
    "    pad2: vec2<f32>,\n"       // 40
    "    joints: vec4<u32>,\n"     // 48
    "    weights: vec4<f32>,\n"    // 64
    "    mat_pad: vec4<u32>,\n"    // 80 (x = material_index)
    "};\n"                          // 96, align 16
    "struct ModelMaterial {\n"
    "    base_color: vec4<f32>,\n"
    "    emissive: vec4<f32>,\n"
    "    metallic: f32,\n"
    "    roughness: f32,\n"
    "    flags: u32,\n"            // bit0 = double_sided
    "    pad: u32,\n"
    "};\n"                          // 48
    "struct Instance {\n"
    "    model: mat4x4<f32>,\n"     // 0..64, appliqué APRÈS le skinning
    "    tint: vec4<f32>,\n"        // 64..80
    "    palette_base: u32,\n"      // 80
    "    pad0: u32,\n"
    "    pad1: u32,\n"
    "    pad2: u32,\n"
    "    fx0: vec4<f32>,\n"         // 96..112 (mode, cut_y, band_w, grid_freq)
    "    fx1: vec4<f32>,\n"         // 112..128 (dark_mix, scan rgb)
    "    fx2: vec4<f32>,\n"         // 128..144 (edge rgb, pad)
    "};\n"                          // 144
    "struct Frame {\n"
    "    view_proj: mat4x4<f32>,\n"
    "    eye: vec4<f32>,\n"
    "    light_dir: vec4<f32>,\n"
    "    clear_color: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "};\n"
    "struct Skinned {\n"
    "    p: vec3<f32>,\n"
    "    n: vec3<f32>,\n"
    "};\n";

// Fonction de skinning partagée (référence le global `palette`).
static const char SANG_GPU_SKIN_FN_WGSL[] =
    "fn accumulate(base: u32, j: u32, p: vec3<f32>, n: vec3<f32>, w: f32,\n"
    "    acc_p: ptr<function, vec3<f32>>, acc_n: ptr<function, vec3<f32>>,\n"
    "    wsum: ptr<function, f32>) {\n"
    "    if (w <= 0.0) { return; }\n"
    "    let m = palette[base + j];\n"
    "    *acc_p = *acc_p + (m * vec4<f32>(p, 1.0)).xyz * w;\n"
    "    *acc_n = *acc_n + (m * vec4<f32>(n, 0.0)).xyz * w;\n"
    "    *wsum = *wsum + w;\n"
    "}\n"
    "fn skin_vertex(position: vec3<f32>, normal: vec3<f32>,\n"
    "    j0: u32, j1: u32, j2: u32, j3: u32,\n"
    "    w0: f32, w1: f32, w2: f32, w3: f32, base: u32) -> Skinned {\n"
    "    var acc_p = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    var acc_n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    var wsum = 0.0;\n"
    "    accumulate(base, j0, position, normal, w0, &acc_p, &acc_n, &wsum);\n"
    "    accumulate(base, j1, position, normal, w1, &acc_p, &acc_n, &wsum);\n"
    "    accumulate(base, j2, position, normal, w2, &acc_p, &acc_n, &wsum);\n"
    "    accumulate(base, j3, position, normal, w3, &acc_p, &acc_n, &wsum);\n"
    "    var out: Skinned;\n"
    "    if (wsum > 1e-6) {\n"
    "        let inv = 1.0 / wsum;\n"
    "        out.p = acc_p * inv;\n"
    "        let nn = acc_n * inv;\n"
    "        let nl = length(nn);\n"
    "        if (nl > 0.0) { out.n = nn / nl; } else { out.n = vec3<f32>(0.0, 0.0, 0.0); }\n"
    "    } else {\n"
    "        out.p = position;\n"
    "        out.n = normal;\n"
    "    }\n"
    "    return out;\n"
    "}\n"
    "fn skin_of(v: SkinVertex, base: u32) -> Skinned {\n"
    "    return skin_vertex(v.position, v.normal,\n"
    "        v.joints.x, v.joints.y, v.joints.z, v.joints.w,\n"
    "        v.weights.x, v.weights.y, v.weights.z, v.weights.w, base);\n"
    "}\n";

// Module render R2 : group 0 = uniforme frame (partagé avec R1 via uni_buf) ;
// group 1 = matériaux du modèle (FS), palette globale (VS), instances (VS).
// Storage buffers par stage : VS lit verts+palette+instances (3 storage +
// 1 uniform), FS lit materials (1 storage + 1 uniform) — dans les limites
// WebGPU par défaut (8 storage par stage).
static const char SANG_GPU_SKIN_RENDER_HEAD_WGSL[] =
    "@group(0) @binding(0) var<uniform> frame: Frame;\n"
    "@group(1) @binding(0) var<storage, read> materials: array<ModelMaterial>;\n"
    "@group(1) @binding(1) var<storage, read> palette: array<mat4x4<f32>>;\n"
    "@group(1) @binding(2) var<storage, read> instances: array<Instance>;\n"
    "@group(1) @binding(3) var<storage, read> verts: array<SkinVertex>;\n"
    "struct VOut {\n"
    "    @builtin(position) clip: vec4<f32>,\n"
    "    @location(0) world_pos: vec3<f32>,\n"
    "    @location(1) normal: vec3<f32>,\n"
    "    @location(2) uv: vec2<f32>,\n"
    "    @location(3) @interpolate(flat) mat_ix: u32,\n"
    "    @location(4) tint: vec4<f32>,\n"
    "    @location(5) @interpolate(flat) fx0: vec4<f32>,\n"
    "    @location(6) @interpolate(flat) fx1: vec4<f32>,\n"
    "    @location(7) @interpolate(flat) fx2: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_main(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> VOut {\n"
    "    let v = verts[vi];\n"
    "    let inst = instances[ii];\n"
    "    let sk = skin_of(v, inst.palette_base);\n"
    "    // Transformation modèle APRÈS le skinning (comme le CPU : point complet,\n"
    "    // normale : partie linéaire puis renormalisée).\n"
    "    let wp4 = inst.model * vec4<f32>(sk.p, 1.0);\n"
    "    let wn4 = inst.model * vec4<f32>(sk.n, 0.0);\n"
    "    var out: VOut;\n"
    "    out.clip = frame.view_proj * wp4;\n"
    "    out.world_pos = wp4.xyz;\n"
    "    let wn = wn4.xyz;\n"
    "    let wnl = length(wn);\n"
    "    if (wnl > 0.0) { out.normal = wn / wnl; } else { out.normal = vec3<f32>(0.0, 0.0, 0.0); }\n"
    "    out.uv = v.uv;\n"
    "    out.mat_ix = v.mat_pad.x;\n"
    "    out.tint = inst.tint;\n"
    "    out.fx0 = inst.fx0;\n"
    "    out.fx1 = inst.fx1;\n"
    "    out.fx2 = inst.fx2;\n"
    "    return out;\n"
    "}\n"
    "struct FIn {\n"
    "    @location(0) world_pos: vec3<f32>,\n"
    "    @location(1) normal: vec3<f32>,\n"
    "    @location(2) uv: vec2<f32>,\n"
    "    @location(3) @interpolate(flat) mat_ix: u32,\n"
    "    @location(4) tint: vec4<f32>,\n"
    "    @location(5) @interpolate(flat) fx0: vec4<f32>,\n"
    "    @location(6) @interpolate(flat) fx1: vec4<f32>,\n"
    "    @location(7) @interpolate(flat) fx2: vec4<f32>,\n"
    "    @builtin(front_facing) front: bool,\n"
    "};\n"
    "fn skin_glow_emissive(base: vec3<f32>, flags: u32, pad: u32, pos: vec3<f32>, t: f32) -> vec3<f32> {\n"
    "    let mode = (flags >> 1u) & 3u;\n"
    "    if (mode == 0u) { return base; }\n"
    "    let ph = f32(pad) * 0.001;\n"
    "    if (mode == 1u) { return base * (0.70 + 0.30 * sin(t * 2.4 + ph)); }\n"
    "    if (mode == 2u) {\n"
    "        let flow = 0.5 + 0.5 * sin((pos.y * 4.6 + pos.x * 1.4 + pos.z * 1.0) - t * 3.6 + ph);\n"
    "        return base * (0.18 + 0.82 * flow * flow);\n"
    "    }\n"
    "    return base * (1.0 + 0.32 * sin(t * 24.0 + ph));\n"
    "}\n"
    "struct FxOut { base: vec3<f32>, glow: vec3<f32> };\n"
    "fn apply_instance_fx(base: vec3<f32>, glow: vec3<f32>, wp: vec3<f32>, fx0: vec4<f32>, fx1: vec4<f32>, fx2: vec4<f32>, t: f32) -> FxOut {\n"
    "    var out: FxOut;\n"
    "    out.base = base;\n"
    "    out.glow = glow;\n"
    "    let mode = u32(fx0.x + 0.5);\n"
    "    if (mode == 0u) { return out; }\n"
    "    if (mode == 7u) { return out; } // XRAY : silhouette masquee, dessinee par fs_gbuffer_xray\n"
    "    let cut = fx0.y;\n"
    "    let band_w = max(fx0.z, 0.01);\n"
    "    let freq = max(fx0.w, 0.01);\n"
    "    let dark_mix = clamp(fx1.x, 0.0, 1.0);\n"
    "    let scan = fx1.yzw;\n"
    "    let edge = fx2.xyz;\n"
    "    // fx2.w : multiplicateur global de l emissif du dessus (1.0 si <= 0),\n"
    "    // attenue le premier plan sans toucher au bas fini ni au volume sombre.\n"
    "    let fk = select(1.0, fx2.w, fx2.w > 0.0);\n"
    "    if (wp.y < cut) { return out; }\n"
    "    if (wp.y < cut + band_w) {\n"
    "        let k = 1.0 - (wp.y - cut) / band_w;\n"
    "        out.glow = (glow + scan * (0.5 + 1.7 * k * k)) * fk;\n"
    "        return out;\n"
    "    }\n"
    "    out.base = mix(base, vec3<f32>(0.02, 0.03, 0.05), dark_mix);\n"
    "    let gx = abs(fract(wp.x * freq) - 0.5);\n"
    "    let gy = abs(fract(wp.y * freq) - 0.5);\n"
    "    let gz = abs(fract(wp.z * freq) - 0.5);\n"
    "    var grid = 0.0;\n"
    "    if (gx > 0.46 || gy > 0.46 || gz > 0.46) { grid = 1.0; }\n"
    "    let pulse = 0.75 + 0.25 * sin(t * 2.0 + wp.y * 0.7);\n"
    "    out.glow = (glow + edge * (grid * pulse)) * fk;\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_SKIN_RENDER_FS_WGSL[] =
    "@fragment\n"
    "fn fs_main(in: FIn) -> @location(0) vec4<f32> {\n"
    "    // Clamp contre le compte réel du modèle : le bind group borne le buffer\n"
    "    // matériaux à material_count * 48 octets, arrayLength donne le compte exact.\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    // doubleSided par matériau dans un draw unique : cullMode None côté\n"
    "    // pipeline, backface discarded si le matériau est simple-face, normale\n"
    "    // inversée sinon (front_facing).\n"
    "    if ((m.flags & 1u) == 0u && !in.front) { discard; }\n"
    "    // Normale dégénérée : length puis division seulement si > 0, sinon 0.\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let l = normalize(frame.light_dir.xyz);\n"
    "    let v = normalize(frame.eye.xyz - in.world_pos);\n"
    "    let ndl = max(dot(n, l), 0.0);\n"
    "    let ambient = clamp(frame.params.x, 0.0, 1.0);\n"
    "    let rough = clamp(m.roughness, 0.0, 1.0);\n"
    "    let h = normalize(l + v);\n"
    "    // Anticrénelage spéculaire (R13) : élargir la rugosité selon la variation\n"
    "    // de normale à l écran — adoucit les highlights aliquotes (métal courbé).\n"
    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    let rough_aa = clamp(rough + nvar * 0.8, 0.0, 1.0);\n"

    "    let spec_power = 8.0 + 120.0 * (1.0 - rough_aa);\n"
    "    let spec = pow(max(dot(n, h), 0.0), spec_power) * clamp(m.metallic, 0.0, 1.0) * (1.0 - rough_aa);\n"
    "    let base = m.base_color * in.tint;\n"
    "    let emis = m.emissive * in.tint;\n"
    "    let glow = skin_glow_emissive(emis.rgb, m.flags, m.pad, in.world_pos, frame.params.z);\n"
    "    let fxr = apply_instance_fx(base.rgb, glow, in.world_pos, in.fx0, in.fx1, in.fx2, frame.params.z);\n"
    "    let lit = fxr.base * (ambient + (1.0 - ambient) * ndl)\n"
    "        + fxr.glow + vec3<f32>(spec * 0.25);\n"
    "    return vec4<f32>(lit, 1.0);\n"
    "}\n"
    // R3A : seconde entrée fragment du module skin — écrit le G-buffer deferred.
    // Même VS (skinning + instancing), même discard backface simple-face et
    // flip de normale que fs_main ; teinte d'instance appliquée à base/émissif.
    "struct GOut {\n"
    "    @location(0) g0: vec4<f32>,\n"
    "    @location(1) g1: vec4<f32>,\n"
    "    @location(2) g2: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_gbuffer(in: FIn) -> GOut {\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    if ((m.flags & 1u) == 0u && !in.front) { discard; }\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let base = m.base_color * in.tint;\n"
    "    let emis = m.emissive * in.tint;\n"
    "    let glow = skin_glow_emissive(emis.rgb, m.flags, m.pad, in.world_pos, frame.params.z);\n"
    "    let fxr = apply_instance_fx(base.rgb, glow, in.world_pos, in.fx0, in.fx1, in.fx2, frame.params.z);\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(n, clamp(m.roughness, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(fxr.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(fxr.glow, f32(m.flags));\n"
    "    return out;\n"
    "}\n";

// ---------------------------------------------------------------------------
// WGSL XRAY — silhouette masquee (mode fx 7). Redessinee dans la passe
// G-buffer avec test de profondeur INVERSE (Greater, sans ecriture) et fusion
// additive sur la seule cible emissive g2 (g0/g1 en writeMask None) : seuls
// les fragments CACHES par un decor passent, la partie visible reste normale.
// Grille stable a l'ecran, contour par Fresnel, balayage lent d'une ligne de
// scan. Parametres globaux dans xray (group 2) ; opacite/densite par instance
// dans fx0.y / fx0.z (mode 7, pose par sang_gpu_submit_instance_fx).
// ---------------------------------------------------------------------------
static const char SANG_GPU_XRAY_FS_WGSL[] =
    "struct XrayParams {\n"
    "    color: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "};\n"
    "@group(2) @binding(0) var<uniform> xray: XrayParams;\n"
    "@fragment\n"
    "fn fs_gbuffer_xray(in: FIn, @builtin(position) pf: vec4<f32>) -> GOut {\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(0.0, 0.0, 0.0, 0.0);\n"
    "    out.g1 = vec4<f32>(0.0, 0.0, 0.0, 0.0);\n"
    "    out.g2 = vec4<f32>(0.0, 0.0, 0.0, 0.0);\n"
    "    if (xray.color.w < 0.5) { return out; }\n"
    "    let mode = u32(in.fx0.x + 0.5);\n"
    "    if (mode != 7u) { return out; }\n"
    "    let op = clamp(in.fx0.y, 0.0, 1.0);\n"
    "    if (op <= 0.004) { return out; }\n"
    "    let dens = max(in.fx0.z, 0.05);\n"
    "    let pitch = max(2.0, xray.params.x / dens);\n"
    "    let gx = abs(fract(pf.x / pitch) - 0.5);\n"
    "    let gy = abs(fract(pf.y / pitch) - 0.5);\n"
    "    let line = smoothstep(0.38, 0.47, max(gx, gy));\n"
    "    var n = in.normal;\n"
    "    let nl = length(n);\n"
    "    if (nl > 0.0001) { n = n / nl; } else { n = vec3<f32>(0.0, 1.0, 0.0); }\n"
    "    let v = normalize(frame.eye.xyz - in.world_pos);\n"
    "    let fres = pow(1.0 - abs(dot(n, v)), max(xray.params2.z, 0.5));\n"
    "    let scan_y = fract(xray.params.w * xray.params.y) * xray.params2.y;\n"
    "    let scan = 1.0 - smoothstep(0.0, 24.0, abs(pf.y - scan_y));\n"
    "    let pattern = clamp(line * 0.95 + fres * xray.params.z + scan * 0.40, 0.0, 1.0) * op;\n"
    "    out.g1 = vec4<f32>(0.0, 0.0, 0.0, pattern);\n"
    "    out.g2 = vec4<f32>(xray.color.rgb * pattern, 0.0);\n"
    "    return out;\n"
    "}\n";

// ---------------------------------------------------------------------------
// WGSL R6 — groupe de textures partagé (R1 : group 1 / R2 : group 2) + fonction
// d'échantillonnage baseColor. Le numéro de groupe est injecté par la macro
// SANG_TEX_GROUP_WGSL(G). Contenu du groupe :
//   binding 0       : uniform TexInfo (8 × vec4 : w, h, max_lod, pad par slot)
//   binding 1       : storage mat_slots (1 u32 par matériau ; 0xFFFFFFFF=NONE)
//   bindings 2..9   : 8 samplers (un par slot, mappés depuis les params glTF)
//   bindings 10..17 : 8 textures 2D RGBA8UnormSrgb (décodage sRGB MATERIAL)
// L'échantillonnage utilise textureSampleLevel à LOD EXPLICITE (calculé en tête
// de shader depuis dpdx/dpdy en flux UNIFORME) : autorisé en flux de contrôle
// non uniforme (le slot varie par matériau dans un même draw), contrairement à
// textureSample à dérivés implicites. Slot NONE → early-return (1,1,1) SANS
// échantillonner : base_color × 1.0 est bit-identique (IEEE 754) au chemin sans
// textures — prouvé par A/B SHA-256 dans le script de preuves R6.
// ---------------------------------------------------------------------------
#define SANG_TEX_GROUP_WGSL(G) \
    "struct TexInfo { sizes: array<vec4<f32>, 8> };\n" \
    "@group(" #G ") @binding(0) var<uniform> tex_info: TexInfo;\n" \
    "@group(" #G ") @binding(1) var<storage, read> mat_slots: array<u32>;\n" \
    "@group(" #G ") @binding(2) var samp0: sampler;\n" \
    "@group(" #G ") @binding(3) var samp1: sampler;\n" \
    "@group(" #G ") @binding(4) var samp2: sampler;\n" \
    "@group(" #G ") @binding(5) var samp3: sampler;\n" \
    "@group(" #G ") @binding(6) var samp4: sampler;\n" \
    "@group(" #G ") @binding(7) var samp5: sampler;\n" \
    "@group(" #G ") @binding(8) var samp6: sampler;\n" \
    "@group(" #G ") @binding(9) var samp7: sampler;\n" \
    "@group(" #G ") @binding(10) var tex0: texture_2d<f32>;\n" \
    "@group(" #G ") @binding(11) var tex1: texture_2d<f32>;\n" \
    "@group(" #G ") @binding(12) var tex2: texture_2d<f32>;\n" \
    "@group(" #G ") @binding(13) var tex3: texture_2d<f32>;\n" \
    "@group(" #G ") @binding(14) var tex4: texture_2d<f32>;\n" \
    "@group(" #G ") @binding(15) var tex5: texture_2d<f32>;\n" \
    "@group(" #G ") @binding(16) var tex6: texture_2d<f32>;\n" \
    "@group(" #G ") @binding(17) var tex7: texture_2d<f32>;\n"

static const char SANG_GPU_TEX_SAMPLE_WGSL[] =
    "fn sample_base_color(mat_ix: u32, uv: vec2<f32>, dx: vec2<f32>, dy: vec2<f32>) -> vec3<f32> {\n"
    "    let slot_count = max(arrayLength(&mat_slots), 1u);\n"
    "    let raw_slot = mat_slots[min(mat_ix, slot_count - 1u)];\n"
    "    if (raw_slot == 0xFFFFFFFFu) {\n"
    "        return vec3<f32>(1.0, 1.0, 1.0);\n"
    "    }\n"
    "    let slot = min(raw_slot, 7u);\n"
    "    let info = tex_info.sizes[slot];\n"
    "    let scale = max(info.x, info.y);\n"
    "    let lod = clamp(log2(max(length(dx), length(dy)) * scale), 0.0, info.z);\n"
    "    var c = textureSampleLevel(tex0, samp0, uv, lod);\n"
    "    if (slot == 1u) { c = textureSampleLevel(tex1, samp1, uv, lod); }\n"
    "    if (slot == 2u) { c = textureSampleLevel(tex2, samp2, uv, lod); }\n"
    "    if (slot == 3u) { c = textureSampleLevel(tex3, samp3, uv, lod); }\n"
    "    if (slot == 4u) { c = textureSampleLevel(tex4, samp4, uv, lod); }\n"
    "    if (slot == 5u) { c = textureSampleLevel(tex5, samp5, uv, lod); }\n"
    "    if (slot == 6u) { c = textureSampleLevel(tex6, samp6, uv, lod); }\n"
    "    if (slot == 7u) { c = textureSampleLevel(tex7, samp7, uv, lod); }\n"
    "    return c.rgb;\n"
    "}\n";

// FS texturé R1 : mêmes calculs que fs_main/fs_gbuffer, avec la baseColor
// multipliée par l'échantillon de texture. Slot NONE → tex = (1,1,1) et
// fl(a × 1.0) = a (IEEE) : sortie bit-identique au chemin sans textures.
static const char SANG_GPU_R1_TEX_FS_WGSL[] =
    "@fragment\n"
    "fn fs_main_tex(in: FIn) -> @location(0) vec4<f32> {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let l = normalize(frame.light_dir.xyz);\n"
    "    let v = normalize(frame.eye.xyz - in.world_pos);\n"
    "    let ndl = max(dot(n, l), 0.0);\n"
    "    let ambient = clamp(frame.params.x, 0.0, 1.0);\n"
    "    let rough = clamp(m.roughness, 0.0, 1.0);\n"
    "    let h = normalize(l + v);\n"
    "    // Anticrénelage spéculaire (R13) : élargir la rugosité selon la variation\n"
    "    // de normale à l écran — adoucit les highlights aliquotes (métal courbé).\n"
    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    let rough_aa = clamp(rough + nvar * 0.8, 0.0, 1.0);\n"

    "    let spec_power = 8.0 + 120.0 * (1.0 - rough_aa);\n"
    "    let spec = pow(max(dot(n, h), 0.0), spec_power) * clamp(m.metallic, 0.0, 1.0) * (1.0 - rough_aa);\n"
    "    let tex = sample_base_color(in.mat_ix, in.uv, dx, dy);\n"
    "    let lit = (m.base_color.rgb * tex) * (ambient + (1.0 - ambient) * ndl)\n"
    "        + m.emissive.rgb + vec3<f32>(spec * 0.25);\n"
    "    return vec4<f32>(lit, 1.0);\n"
    "}\n"
    "struct GOut {\n"
    "    @location(0) g0: vec4<f32>,\n"
    "    @location(1) g1: vec4<f32>,\n"
    "    @location(2) g2: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_gbuffer_tex(in: FIn) -> GOut {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let tex = sample_base_color(in.mat_ix, in.uv, dx, dy);\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(n, clamp(m.roughness, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(m.base_color.rgb * tex, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

// FS texturé R2 : mêmes calculs que fs_main/fs_gbuffer du module skin
// (discard backface simple-face + flip de normale + teinte d'instance), avec
// la baseColor multipliée par l'échantillon. dx/dy sont calculés AVANT le
// discard (flux uniforme pour les dérivées). Slot NONE → bit-identique.
static const char SANG_GPU_SKIN_RENDER_TEX_FS_WGSL[] =
    "@fragment\n"
    "fn fs_main_tex(in: FIn) -> @location(0) vec4<f32> {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    if ((m.flags & 1u) == 0u && !in.front) { discard; }\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let l = normalize(frame.light_dir.xyz);\n"
    "    let v = normalize(frame.eye.xyz - in.world_pos);\n"
    "    let ndl = max(dot(n, l), 0.0);\n"
    "    let ambient = clamp(frame.params.x, 0.0, 1.0);\n"
    "    let rough = clamp(m.roughness, 0.0, 1.0);\n"
    "    let h = normalize(l + v);\n"
    "    // Anticrénelage spéculaire (R13) : élargir la rugosité selon la variation\n"
    "    // de normale à l écran — adoucit les highlights aliquotes (métal courbé).\n"
    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    let rough_aa = clamp(rough + nvar * 0.8, 0.0, 1.0);\n"

    "    let spec_power = 8.0 + 120.0 * (1.0 - rough_aa);\n"
    "    let spec = pow(max(dot(n, h), 0.0), spec_power) * clamp(m.metallic, 0.0, 1.0) * (1.0 - rough_aa);\n"
    "    let tex = sample_base_color(in.mat_ix, in.uv, dx, dy);\n"
    "    let base = m.base_color * in.tint * vec4<f32>(tex, 1.0);\n"
    "    let emis = m.emissive * in.tint;\n"
    "    let glow = skin_glow_emissive(emis.rgb, m.flags, m.pad, in.world_pos, frame.params.z);\n"
    "    let fxr = apply_instance_fx(base.rgb, glow, in.world_pos, in.fx0, in.fx1, in.fx2, frame.params.z);\n"
    "    let lit = fxr.base * (ambient + (1.0 - ambient) * ndl)\n"
    "        + fxr.glow + vec3<f32>(spec * 0.25);\n"
    "    return vec4<f32>(lit, 1.0);\n"
    "}\n"
    "struct GOut {\n"
    "    @location(0) g0: vec4<f32>,\n"
    "    @location(1) g1: vec4<f32>,\n"
    "    @location(2) g2: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_gbuffer_tex(in: FIn) -> GOut {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    if ((m.flags & 1u) == 0u && !in.front) { discard; }\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let tex = sample_base_color(in.mat_ix, in.uv, dx, dy);\n"
    "    let base = m.base_color * in.tint * vec4<f32>(tex, 1.0);\n"
    "    let emis = m.emissive * in.tint;\n"
    "    let glow = skin_glow_emissive(emis.rgb, m.flags, m.pad, in.world_pos, frame.params.z);\n"
    "    let fxr = apply_instance_fx(base.rgb, glow, in.world_pos, in.fx0, in.fx1, in.fx2, frame.params.z);\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(n, clamp(m.roughness, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(fxr.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(fxr.glow, f32(m.flags));\n"
    "    return out;\n"
    "}\n";

// Module compute R2 (debug d'équivalence) : réapplique le MÊME skinning que le
// vertex shader (même texte de fonction) et écrit positions/normales monde
// skinnées dans des storage buffers relus par sang_gpu_debug_skinned.
static const char SANG_GPU_SKIN_COMPUTE_WGSL[] =
    "struct CsParams {\n"
    "    instance_ix: u32,\n"
    "    vertex_count: u32,\n"
    "    pad0: u32,\n"
    "    pad1: u32,\n"
    "};\n"
    "@group(0) @binding(0) var<storage, read> verts: array<SkinVertex>;\n"
    "@group(0) @binding(1) var<storage, read> palette: array<mat4x4<f32>>;\n"
    "@group(0) @binding(2) var<storage, read> instances: array<Instance>;\n"
    "@group(0) @binding(3) var<storage, read_write> out_pos: array<vec4<f32>>;\n"
    "@group(0) @binding(4) var<storage, read_write> out_nrm: array<vec4<f32>>;\n"
    "@group(0) @binding(5) var<uniform> cs_params: CsParams;\n"
    "@compute @workgroup_size(64)\n"
    "fn cs_main(@builtin(global_invocation_id) gid: vec3<u32>) {\n"
    "    let vi = gid.x;\n"
    "    if (vi >= cs_params.vertex_count) { return; }\n"
    "    let v = verts[vi];\n"
    "    let inst = instances[cs_params.instance_ix];\n"
    "    let sk = skin_of(v, inst.palette_base);\n"
    "    let wp = inst.model * vec4<f32>(sk.p, 1.0);\n"
    "    let wn = (inst.model * vec4<f32>(sk.n, 0.0)).xyz;\n"
    "    let wnl = length(wn);\n"
    "    out_pos[vi] = vec4<f32>(wp.xyz, 1.0);\n"
    "    if (wnl > 0.0) { out_nrm[vi] = vec4<f32>(wn / wnl, 0.0); }\n"
    "    else { out_nrm[vi] = vec4<f32>(0.0, 0.0, 0.0, 0.0); }\n"
    "}\n";
// ---------------------------------------------------------------------------
// WGSL R3A — DEUX modules séparés (review orchestrateur : image hdr_color
// HDR linéaire persistée entre lighting et composite, pour le lot glow).
//   1. SANG_GPU_LIGHTING_WGSL : fullscreen, lit le G-buffer + depth par
//      textureLoad (aucun sampler), reconstruction position monde via
//      inv_view_proj, lighting direct PBR (GGX/Smith/Schlick, attenuation
//      1/d² + fenêtre de range, cone spot smoothstep), ambient diffus,
//      émissif HDR ajouté -> écrit la couleur LINÉAIRE HDR dans hdr_color
//      (RGBA16Float, fallback RGBA32Float), SANS exposition ni tonemap.
//      Le fond (depth == 1) y écrit clear_color linéaire : le composite
//      tonemap TOUTE l'image, y compris le fond (exposition cohérente —
//      choix documenté, révisé en review).
//   2. SANG_GPU_COMPOSITE_WGSL : fullscreen, lit hdr_color (+ G-buffer
//      pour les vues debug) -> exposition + tonemap ACES fitted puis
//      sortie LINÉAIRE vers la vue sRGB du host (encodage matériel une
//      seule fois). Les vues debug lisent le G-buffer directement et
//      BYPASSENT le tonemap. hdr_color n'est jamais lié en texture ET
//      en attachment dans la même passe (lighting l'écrit, composite le
//      lit) — pas de conflit d'usage.
// Les maths sont le MIROIR de sang/hdr_math.blood (testé contre des
// valeurs Python indépendantes) ; non-divergence prouvée par les sondes
// de pixels end-to-end du viewer --hdr-pbr et le readback hdr_color.
// ---------------------------------------------------------------------------
// R4A : chunk WGSL shadow PARTAGÉ entre les modules lighting et composite
// (concaténé à la création des modules — UNE seule source de vérité).
// Group 2 : params shadow + shadow map Depth32Float + sampler_comparison.
// La visibility ne multiplie QUE la contribution directe de la lumière caster
// désignée (index dans params2.z) ; ambient/émissif/autres lumières inchangés.
static const char SANG_GPU_SHADOW_WGSL[] =
    "struct ShadowParams {\n"
    "    light_vp: mat4x4<f32>,\n"
    "    params: vec4<f32>,   // x = biais constant, y = normal_offset, z = texel_size, w = enabled\n"
    "    params2: vec4<f32>,  // x = near, y = far, z = index caster, w = taille map\n"
    "    params3: vec4<f32>,  // R4B PCSS : x = mode (0=PCF,1=PCSS), y = softness,\n"
    "                         // z = monde_par_texel, w = max_radius_texels\n"
    "};\n"
    "@group(2) @binding(0) var<uniform> sh: ShadowParams;\n"
    "@group(2) @binding(1) var shadow_map: texture_depth_2d;\n"
    "@group(2) @binding(2) var shadow_sampler: sampler_comparison;\n"
    "fn shadow_norm(v: vec3<f32>) -> vec3<f32> {\n"
    "    let l = length(v);\n"
    "    if (l > 0.0) { return v / l; }\n"
    "    return vec3<f32>(0.0, 0.0, 0.0);\n"
    "}\n"
    // ---- R4B PCSS (Percentage-Closer Soft Shadows, directionnel ORTHO) ----
    // Miroir EXACT des maths pures Blood sang::gpu_pcss (testées vs Python).
    // Lecture de profondeur BRUTE par textureLoad (nearest, coords clampées) :
    // pas de sampler_comparison ici — on compare manuellement z_ref <= d,
    // comme le pur. textureLoad est exempt de flux uniforme (fs_lighting a
    // des early-returns non uniformes sur le fond).
    "fn pcss_load(ouv: vec2<f32>) -> f32 {\n"
    "    let dims = vec2<i32>(textureDimensions(shadow_map));\n"
    "    let coord = clamp(vec2<i32>(ouv * vec2<f32>(dims)), vec2<i32>(0), dims - vec2<i32>(1));\n"
    "    return textureLoad(shadow_map, coord, 0);\n"
    "}\n"
    // Table de disque unité (8 échantillons) — IDENTIQUE à gpu_pcss_disk.
    "const PCSS_DISK = array<vec2<f32>, 8>(\n"
    "    vec2<f32>(-0.326, -0.406), vec2<f32>(-0.840, -0.074),\n"
    "    vec2<f32>(-0.696, 0.457), vec2<f32>(-0.203, 0.621),\n"
    "    vec2<f32>(0.962, -0.195), vec2<f32>(0.473, -0.480),\n"
    "    vec2<f32>(0.519, 0.767), vec2<f32>(0.185, -0.893),\n"
    ");\n"
    // Rayon de filtrage en texels — ORTHOGRAPHIQUE : PAS de (zr−zb)/zb
    // perspective. Δd_monde = max(z_ref−avg_zb,0)×(far−near) ; pénombre =
    // Δd×softness ; rayon = clamp(pénombre/monde_par_texel, 1, max_radius).
    "fn pcss_radius(z_ref: f32, avg_zb: f32) -> f32 {\n"
    "    let mpt = sh.params3.z;\n"
    "    let maxr = sh.params3.w;\n"
    "    if (mpt <= 0.0 || sh.params2.y <= sh.params2.x || maxr < 1.0) { return 1.0; }\n"
    "    let dz = max(z_ref - avg_zb, 0.0);\n"
    "    let dist_monde = dz * (sh.params2.y - sh.params2.x);\n"
    "    let r = dist_monde * sh.params3.y / mpt;\n"
    "    return clamp(r, 1.0, maxr);\n"
    "}\n"
    // PCSS complet : blocker search (grille 4×4 dans le carré de rayon
    // max_radius texels) → profondeur moyenne des blockers → rayon variable →
    // filtrage centre + 8 disque. Aucun blocker → 1.0 EXACT. Contact (dz→0) →
    // rayon min 1 texel (net) ; blocker lointain → rayon plus grand (doux).
    "fn shadow_visibility_pcss(wp: vec3<f32>, n: vec3<f32>) -> f32 {\n"
    "    if (sh.params.w < 0.5) { return 1.0; }\n"
    "    let offset_pos = wp + n * sh.params.y;\n"
    "    let lp = sh.light_vp * vec4<f32>(offset_pos, 1.0);\n"
    "    if (lp.w <= 0.0) { return 1.0; }\n"
    "    let ndc = lp.xyz / lp.w;\n"
    "    if (ndc.x < -1.0 || ndc.x > 1.0 || ndc.y < -1.0 || ndc.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) {\n"
    "        return 1.0;\n"
    "    }\n"
    "    let uv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);\n"
    "    let z_ref = ndc.z - sh.params.x;\n"
    "    if (z_ref < 0.0 || z_ref > 1.0) { return 1.0; }\n"
    "    let texel = sh.params.z;\n"
    "    let search_uv = sh.params3.w * texel;\n"
    // Blocker search : grille 4×4 ; taps hors map ignorés (pas des blockers).
    "    var sum = 0.0;\n"
    "    var count = 0.0;\n"
    "    for (var j = 0; j < 4; j = j + 1) {\n"
    "        for (var i = 0; i < 4; i = i + 1) {\n"
    "            let fu = ((f32(i) + 0.5) / 4.0) * 2.0 - 1.0;\n"
    "            let fv = ((f32(j) + 0.5) / 4.0) * 2.0 - 1.0;\n"
    "            let ouv = uv + vec2<f32>(fu, fv) * search_uv;\n"
    "            if (ouv.x >= 0.0 && ouv.x <= 1.0 && ouv.y >= 0.0 && ouv.y <= 1.0) {\n"
    "                let d = pcss_load(ouv);\n"
    "                if (d < z_ref) { sum = sum + d; count = count + 1.0; }\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    if (count < 0.5) { return 1.0; }\n"
    "    let avg_zb = sum / count;\n"
    "    let radius = pcss_radius(z_ref, avg_zb);\n"
    // Filtrage : centre + 8 disque à l'échelle du rayon variable.
    "    var fs = 0.0;\n"
    "    let dc = pcss_load(uv);\n"
    "    if (z_ref <= dc) { fs = fs + 1.0; }\n"
    "    for (var k = 0; k < 8; k = k + 1) {\n"
    "        let ouv = uv + PCSS_DISK[k] * radius * texel;\n"
    // R4A review (conservée en PCSS) : CHAQUE tap hors [0,1] → 1.0 (éclairé),
    // JAMAIS de clamp-to-edge réutilisant la depth du bord.
    "        if (ouv.x < 0.0 || ouv.x > 1.0 || ouv.y < 0.0 || ouv.y > 1.0) {\n"
    "            fs = fs + 1.0;\n"
    "        } else {\n"
    "            let d = pcss_load(ouv);\n"
    "            if (z_ref <= d) { fs = fs + 1.0; }\n"
    "        }\n"
    "    }\n"
    "    return fs / 9.0;\n"
    "}\n"
    // Visibilité PCF 3×3 du caster. Comportement EXPLICITE et sûr hors map :
    // derrière la light camera (w <= 0) ou hors [0,1]³ en ndc → 1.0 (éclairé),
    // jamais de NaN. textureSampleCompareLevel (level explicite 0) : exempt de
    // l'exigence de flux uniforme (fs_lighting a des early-returns non
    // uniformes sur le fond). Biais CONSTANT soustrait à la référence +
    // normal-offset monde appliqué à la position (slope-scale non implémenté
    // en R4A — limite documentée).
    "fn shadow_visibility(wp: vec3<f32>, n: vec3<f32>) -> f32 {\n"
    // R4B : dispatch de mode EN TÊTE — quand le mode est PCF (params3.x = 0,
    // défaut), ce if est faux et le code PCF R4A ci-dessous s'exécute
    // TEXTUELLEMENT IDENTIQUE (non-régression byte-à-byte prouvée par SHA-256
    // dans scripts/verify — leçon fma R4A : ne jamais modifier l'expression
    // PCF elle-même). fs_lighting et fs_composite sont INCHANGÉS.
    "    if (sh.params3.x > 0.5) { return shadow_visibility_pcss(wp, n); }\n"
    "    if (sh.params.w < 0.5) { return 1.0; }\n"
    "    let offset_pos = wp + n * sh.params.y;\n"
    "    let lp = sh.light_vp * vec4<f32>(offset_pos, 1.0);\n"
    "    if (lp.w <= 0.0) { return 1.0; }\n"
    "    let ndc = lp.xyz / lp.w;\n"
    "    if (ndc.x < -1.0 || ndc.x > 1.0 || ndc.y < -1.0 || ndc.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) {\n"
    "        return 1.0;\n"
    "    }\n"
    "    let uv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);\n"
    "    let z_ref = ndc.z - sh.params.x;\n"
    // R4A review : z_ref hors [0,1] APRÈS biais → éclairé explicite (1.0),
    // jamais de comparaison dégénérée.
    "    if (z_ref < 0.0 || z_ref > 1.0) { return 1.0; }\n"
    "    let t = sh.params.z;\n"
    "    var sum = 0.0;\n"
    "    for (var dy = -1; dy <= 1; dy = dy + 1) {\n"
    "        for (var dx = -1; dx <= 1; dx = dx + 1) {\n"
    "            let ouv = uv + vec2<f32>(f32(dx), f32(dy)) * t;\n"
    // R4A review : CHAQUE tap hors [0,1] contribue 1.0 (éclairé) — JAMAIS de
    // clamp-to-edge qui réutiliserait la depth du bord et créerait une fausse
    // ombre hors map. Le centre est déjà validé au-dessus ; ici ce sont les
    // 8 taps voisins près des bords/coins de la light camera.
    "            if (ouv.x < 0.0 || ouv.x > 1.0 || ouv.y < 0.0 || ouv.y > 1.0) {\n"
    "                sum = sum + 1.0;\n"
    "            } else {\n"
    "                sum = sum + textureSampleCompareLevel(shadow_map, shadow_sampler, ouv, z_ref);\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    return sum / 9.0;\n"
    "}\n";

static const char SANG_GPU_LIGHTING_WGSL[] =
    "struct DefParams {\n"
    "    inv_view_proj: mat4x4<f32>,\n"
    "    eye: vec4<f32>,\n"
    "    ambient: vec4<f32>,\n"
    "    clear_color: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "    vol_xform: vec4<f32>,\n"
    "    vol_inv: vec4<f32>,\n"
    "    vol_gain: vec4<f32>,\n"
    "    vol_col0: vec4<f32>,\n"
    "    vol_col1: vec4<f32>,\n"
    "    vol_col2: vec4<f32>,\n"
    "    vol_col3: vec4<f32>,\n"
    "};\n"
    "struct Light {\n"
    "    pos_range: vec4<f32>,\n"
    "    dir_cone: vec4<f32>,\n"
    "    color_intensity: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> def: DefParams;\n"
    "@group(0) @binding(1) var<storage, read> lights: array<Light>;\n"
    "@group(1) @binding(0) var gb0: texture_2d<f32>;\n"
    "@group(1) @binding(1) var gb1: texture_2d<f32>;\n"
    "@group(1) @binding(2) var gb2: texture_2d<f32>;\n"
    "@group(1) @binding(3) var gb_depth: texture_depth_2d;\n"
    "@group(1) @binding(4) var vol_w: texture_2d_array<f32>;\n"
    "@group(1) @binding(5) var vol_samp: sampler;\n"
    "@group(1) @binding(6) var vol_d: texture_2d_array<f32>;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "fn clamp01(x: f32) -> f32 {\n"
    "    return clamp(x, 0.0, 1.0);\n"
    "}\n"
    "fn attenuation(d_in: f32, range: f32) -> f32 {\n"
    "    let dd = max(d_in, 0.0001);\n"
    "    var att = 1.0 / (dd * dd);\n"
    "    if (range > 0.0) {\n"
    "        let r = dd / range;\n"
    "        let r2 = r * r;\n"
    "        let t = clamp01(1.0 - r2 * r2);\n"
    "        att = att * t * t;\n"
    "    }\n"
    "    return att;\n"
    "}\n"
    "fn spot_cone(cos_angle: f32, cos_inner: f32, cos_outer: f32) -> f32 {\n"
    "    let den = cos_inner - cos_outer;\n"
    "    if (abs(den) <= 0.000001) {\n"
    "        if (cos_angle >= cos_inner) { return 1.0; }\n"
    "        return 0.0;\n"
    "    }\n"
    "    let t = clamp01((cos_angle - cos_outer) / den);\n"
    "    return t * t * (3.0 - 2.0 * t);\n"
    "}\n"
    "fn ggx_d(n_dot_h: f32, alpha: f32) -> f32 {\n"
    "    let a2 = alpha * alpha;\n"
    "    let nh = clamp01(n_dot_h);\n"
    "    let denom = nh * nh * (a2 - 1.0) + 1.0;\n"
    "    return a2 / (3.14159265 * denom * denom);\n"
    "}\n"
    "fn smith_g1(x_in: f32, k: f32) -> f32 {\n"
    "    let x = max(x_in, 0.0);\n"
    "    return x / (x * (1.0 - k) + k);\n"
    "}\n"
    "fn smith_g(n_dot_v: f32, n_dot_l: f32, alpha: f32) -> f32 {\n"
    "    let k = alpha * 0.5;\n"
    "    return smith_g1(n_dot_v, k) * smith_g1(n_dot_l, k);\n"
    "}\n"
    "fn fresnel_schlick(f0: vec3<f32>, v_dot_h: f32) -> vec3<f32> {\n"
    "    let vh = clamp01(v_dot_h);\n"
    "    let m = 1.0 - vh;\n"
    "    let m5 = m * m * m * m * m;\n"
    "    return f0 + (vec3<f32>(1.0) - f0) * m5;\n"
    "}\n"
    "fn alpha_of(roughness: f32) -> f32 {\n"
    "    let r = clamp01(roughness);\n"
    "    return max(r * r, 0.0001);\n"
    "}\n"
    "fn norm_guard(v: vec3<f32>) -> vec3<f32> {\n"
    "    let l = length(v);\n"
    "    if (l > 0.0) { return v / l; }\n"
    "    return vec3<f32>(0.0, 0.0, 0.0);\n"
    "}\n"
    "fn brdf_direct(n_in: vec3<f32>, v_in: vec3<f32>, l_in: vec3<f32>, base: vec3<f32>, metallic_in: f32, rough: f32) -> vec3<f32> {\n"
    "    let n = norm_guard(n_in);\n"
    "    let v = norm_guard(v_in);\n"
    "    let l = norm_guard(l_in);\n"
    "    let metallic = clamp01(metallic_in);\n"
    "    let nv = max(dot(n, v), 0.0001);\n"
    "    let nl = dot(n, l);\n"
    "    if (nl <= 0.0) { return vec3<f32>(0.0, 0.0, 0.0); }\n"
    "    let h = norm_guard(v + l);\n"
    "    let nh = dot(n, h);\n"
    "    let vh = dot(v, h);\n"
    "    let alpha = alpha_of(rough);\n"
    "    let d = ggx_d(nh, alpha);\n"
    "    let g = smith_g(nv, nl, alpha);\n"
    "    let f0 = vec3<f32>(0.04) * (1.0 - metallic) + base * metallic;\n"
    "    let f = fresnel_schlick(f0, vh);\n"
    "    let spec_scale = d * g / (4.0 * nv * nl);\n"
    "    let kd = (vec3<f32>(1.0) - f) * (1.0 - metallic);\n"
    "    let diff = kd * base * (1.0 / 3.14159265);\n"
    "    return (diff + f * spec_scale) * nl;\n"
    "}\n"
    "@fragment\n"
    "fn fs_lighting(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(def.params2.x), i32(def.params2.y));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || coord.x >= dims.x || coord.y >= dims.y) {\n"
    "        return vec4<f32>(def.clear_color.rgb, 1.0);\n"
    "    }\n"
    "    let g0 = textureLoad(gb0, coord, 0);\n"
    "    let g1 = textureLoad(gb1, coord, 0);\n"
    "    let g2 = textureLoad(gb2, coord, 0);\n"
    "    let depth = textureLoad(gb_depth, coord, 0);\n"
    "    if (depth >= 1.0) {\n"
    "        return vec4<f32>(def.clear_color.rgb, 1.0);\n"
    "    }\n"
    "    let uv = vec2<f32>(fc.x / def.params2.x, fc.y / def.params2.y);\n"
    "    let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);\n"
    "    let wp4 = def.inv_view_proj * ndc;\n"
    "    let wp = wp4.xyz / wp4.w;\n"
    "    let n = norm_guard(g0.xyz);\n"
    "    let rough = clamp01(g0.a);\n"

    "    // Anticrénelage spéculaire (R13) : rugosité élargie par la variation de\n"
    "    // normale écran lue dans le G-buffer.\n"

    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    let rough_aa = clamp01(rough + nvar * 0.8);\n"
    "    let base = g1.rgb;\n"
    "    let metallic = clamp01(g1.a);\n"
    "    let v = norm_guard(def.eye.xyz - wp);\n"
    "    var col = base * def.ambient.rgb * (def.ambient.a * (1.0 - metallic));\n"
    "    var vol = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    if (def.vol_col1.w > 0.5) {\n"
    "        let rel = wp + n * def.vol_inv.w - def.vol_xform.xyz;\n"
    "        let ux = rel.x * def.vol_inv.x;\n"
    "        let uy = rel.y * def.vol_inv.y;\n"
    "        let uz = rel.z * def.vol_inv.z;\n"
    "        if (ux >= 0.0 && ux <= 1.0 && uy >= 0.0 && uy <= 1.0 && uz >= 0.0 && uz <= 1.0) {\n"
    "            let lz = uy * 11.0;\n"
    "            let z0 = floor(lz);\n"
    "            let z1 = min(z0 + 1.0, 11.0);\n"
    "            let fz = lz - z0;\n"
    "            let w0 = textureSampleLevel(vol_w, vol_samp, vec2<f32>(ux, uz), i32(z0), 0.0);\n"
    "            let w1 = textureSampleLevel(vol_w, vol_samp, vec2<f32>(ux, uz), i32(z1), 0.0);\n"
    "            let ww = mix(w0, w1, fz);\n"
    "            let d0 = textureSampleLevel(vol_d, vol_samp, vec2<f32>(ux, uz), i32(z0), 0.0);\n"
    "            let d1 = textureSampleLevel(vol_d, vol_samp, vec2<f32>(ux, uz), i32(z1), 0.0);\n"
    "            let dm = mix(d0, d1, fz);\n"
    "            let dirv = normalize(dm.xyz * 2.0 - vec3<f32>(1.0, 1.0, 1.0) + vec3<f32>(0.0001, 0.0001, 0.0001));\n"
    "            let lc = ww.x * def.vol_gain.x * def.vol_col0.rgb\n"
    "                   + ww.y * def.vol_gain.y * def.vol_col1.rgb\n"
    "                   + ww.z * def.vol_gain.z * def.vol_col2.rgb\n"
    "                   + ww.w * def.vol_gain.w * def.vol_col3.rgb;\n"
    "            let wrap = def.vol_col0.w;\n"
    "            let ndl = dot(n, dirv);\n"
    "            vol = lc * (wrap + (1.0 - wrap) * max(ndl, 0.0)) * (1.0 - metallic);\n"
    "        }\n"
    "    }\n"
    "    if (u32(def.params.z) == 10u) { return vec4<f32>(vol * base, 1.0); }\n"
    "    let count = min(u32(def.params.w), arrayLength(&lights));\n"
    "    for (var i = 0u; i < count; i = i + 1u) {\n"
    "        let L = lights[i];\n"
    "        if (L.params.z < 0.5) { continue; }\n"
    "        let ltype = u32(L.params.x);\n"
    "        var l_dir = vec3<f32>(0.0, 1.0, 0.0);\n"
    "        var att = 1.0;\n"
    "        if (ltype == 1u) {\n"
    "            l_dir = norm_guard(L.dir_cone.xyz);\n"
    "        } else {\n"
    "            let to_light = L.pos_range.xyz - wp;\n"
    "            let dist = length(to_light);\n"
    "            let rng = L.pos_range.w;\n"
    "            let dd = max(dist, 0.0001);\n"
    "            if (rng > 0.0 && dd >= rng) { continue; }\n"
    "            l_dir = to_light / max(dist, 0.0001);\n"
    "            att = attenuation(dist, L.pos_range.w);\n"
    "            if (ltype == 2u) {\n"
    "                let axis = norm_guard(L.dir_cone.xyz);\n"
    "                let cos_a = dot(axis, -l_dir);\n"
    "                att = att * spot_cone(cos_a, L.dir_cone.w, L.params.y);\n"
    "            }\n"
    "        }\n"
    "        if (att <= 0.0) { continue; }\n"
    "        let radiance = L.color_intensity.rgb * (L.color_intensity.a * att);\n"
    // R4A : la visibility PCF ne multiplie QUE la contribution directe de la
    // lumière caster désignée (index params2.z). vis = 1.0 exact quand les
    // shadows sont off → multiplication par 1.0 bit-identique en f32 (les
    // preuves R3A restent strictement inchangées).
    // R4A review fix 3 : le chemin SANS ombre garde l'expression R3A
    // TEXTUELLEMENT IDENTIQUE (branche else) — la non-régression byte-à-byte
    // est prouvée par SHA-256 dans scripts/verify (un simple « × vis » avec
    // vis=1.0 changeait 1 octet sur 1,2 M par contraction fma différente).
    "        if (sh.params.w > 0.5 && i == u32(sh.params2.z)) {\n"
    "            let vis = shadow_visibility(wp, n);\n"
    "            col = col + brdf_direct(n, v, l_dir, base, metallic, rough_aa) * radiance * vis;\n"
    "        } else {\n"
    "            col = col + brdf_direct(n, v, l_dir, base, metallic, rough_aa) * radiance;\n"
    "        }\n"
    "    }\n"
    "    col = col + vol * base;\n"
    "    col = col + g2.rgb;\n"
    "    return vec4<f32>(col, 1.0);\n"
    "}\n";

static const char SANG_GPU_COMPOSITE_WGSL[] =
    "struct DefParams {\n"
    "    inv_view_proj: mat4x4<f32>,\n"
    "    eye: vec4<f32>,\n"
    "    ambient: vec4<f32>,\n"
    "    clear_color: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> def: DefParams;\n"
    "@group(1) @binding(0) var hdr_color: texture_2d<f32>;\n"
    "@group(1) @binding(1) var gb0: texture_2d<f32>;\n"
    "@group(1) @binding(2) var gb1: texture_2d<f32>;\n"
    "@group(1) @binding(3) var gb2: texture_2d<f32>;\n"
    "@group(1) @binding(4) var gb_depth: texture_depth_2d;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "fn clamp01(x: f32) -> f32 {\n"
    "    return clamp(x, 0.0, 1.0);\n"
    "}\n"
    "fn aces_fit(x_in: f32) -> f32 {\n"
    "    let x = max(x_in, 0.0);\n"
    "    let num = x * (2.51 * x + 0.03);\n"
    "    let den = x * (2.43 * x + 0.59) + 0.14;\n"
    "    return clamp01(num / den);\n"
    "}\n"
    "@fragment\n"
    "fn fs_composite(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(def.params2.x), i32(def.params2.y));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || coord.x >= dims.x || coord.y >= dims.y) {\n"
    "        return vec4<f32>(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    let debug_view = u32(def.params.z);\n"
    "    if (debug_view == 1u) {\n"
    "        let g0 = textureLoad(gb0, coord, 0);\n"
    "        return vec4<f32>(g0.xyz * 0.5 + vec3<f32>(0.5), 1.0);\n"
    "    }\n"
    "    if (debug_view == 2u) {\n"
    "        let g1 = textureLoad(gb1, coord, 0);\n"
    "        return vec4<f32>(g1.rgb, 1.0);\n"
    "    }\n"
    "    if (debug_view == 3u) {\n"
    "        // Depth PERSPECTIVE linéarisée : lin = (n·f)/(f − z·(f−n)).\n"
    "        let z = textureLoad(gb_depth, coord, 0);\n"
    "        let n = def.params2.z;\n"
    "        let f = def.params2.w;\n"
    "        let lin = (n * f) / max(f - z * (f - n), 1e-6);\n"
    "        return vec4<f32>(vec3<f32>(clamp01(lin / f)), 1.0);\n"
    "    }\n"
    "    if (debug_view == 7u) {\n"
    "        // Depth ORTHOGRAPHIQUE : déjà linéaire, lin = n + z·(f−n).\n"
    "        // Formule EXPLICITE choisie par l'appelant (caméra iso/Directive) —\n"
    "        // jamais déduite silencieusement de la matrice.\n"
    "        let z = textureLoad(gb_depth, coord, 0);\n"
    "        let n = def.params2.z;\n"
    "        let f = def.params2.w;\n"
    "        let lin = n + z * (f - n);\n"
    "        return vec4<f32>(vec3<f32>(clamp01(lin / f)), 1.0);\n"
    "    }\n"
    "    if (debug_view == 4u) {\n"
    "        let g2 = textureLoad(gb2, coord, 0);\n"
    "        return vec4<f32>(g2.rgb * 0.25, 1.0);\n"
    "    }\n"
    "    if (debug_view == 5u) {\n"
    "        let g1 = textureLoad(gb1, coord, 0);\n"
    "        return vec4<f32>(vec3<f32>(g1.a), 1.0);\n"
    "    }\n"
    "    if (debug_view == 6u) {\n"
    "        let g0 = textureLoad(gb0, coord, 0);\n"
    "        return vec4<f32>(vec3<f32>(g0.a), 1.0);\n"
    "    }\n"
    // R4A vue 8 : shadow map (depth lumière linéarisée ORTHO near/far — la
    // light camera est orthographique, depth déjà linéaire). Noire si off.
    "    if (debug_view == 8u) {\n"
    "        if (sh.params.w < 0.5) { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }\n"
    "        let size = sh.params2.w;\n"
    "        let suv = vec2<f32>(fc.x / def.params2.x, fc.y / def.params2.y);\n"
    "        let scoord = vec2<i32>(i32(suv.x * size), i32(suv.y * size));\n"
    "        let d = textureLoad(shadow_map, scoord, 0);\n"
    "        let sn = sh.params2.x;\n"
    "        let sf = sh.params2.y;\n"
    "        let lin = sn + d * (sf - sn);\n"
    "        return vec4<f32>(vec3<f32>(clamp01(lin / sf)), 1.0);\n"
    "    }\n"
    // R4A vue 9 : visibilité PCF du caster recalculée ici (MÊME fonction que
    // le lighting). Fond (depth >= 1) = éclairé (1.0). Blanche si off.
    "    if (debug_view == 9u) {\n"
    "        if (sh.params.w < 0.5) { return vec4<f32>(1.0, 1.0, 1.0, 1.0); }\n"
    "        let g0 = textureLoad(gb0, coord, 0);\n"
    "        let depth = textureLoad(gb_depth, coord, 0);\n"
    "        if (depth >= 1.0) { return vec4<f32>(1.0, 1.0, 1.0, 1.0); }\n"
    "        let uv = vec2<f32>(fc.x / def.params2.x, fc.y / def.params2.y);\n"
    "        let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);\n"
    "        let wp4 = def.inv_view_proj * ndc;\n"
    "        let wp = wp4.xyz / wp4.w;\n"
    "        let vis = shadow_visibility(wp, shadow_norm(g0.xyz));\n"
    "        return vec4<f32>(vec3<f32>(vis), 1.0);\n"
    "    }\n"
    "    let hdr = textureLoad(hdr_color, coord, 0);\n"
    "    let exposed = hdr.rgb * def.params.x;\n"
    "    return vec4<f32>(aces_fit(exposed.r), aces_fit(exposed.g), aces_fit(exposed.b), 1.0);\n"
    "}\n";

// WGSL R5 — bloom HDR (DÉSACTIVÉ par défaut). Module unique pour les passes
// offscreen (bright / flou séparable 9 taps / downsample box 2×2). La direction
// H/V et l'échelle demi/quart sont des ENTRY POINTS distincts : les queue
// writes sont ordonnés AVANT la soumission du command buffer, on ne peut donc
// PAS re-écrire un uniforme entre deux passes du même encoder. Miroir exact
// des maths pures sang::gpu_bloom (seuil soft-knee, poids du flou) — testées
// contre des valeurs Python indépendantes dans sang/gpu_bloom_tests.blood.
static const char SANG_GPU_BLOOM_WGSL[] =
    "struct BloomFrame {\n"
    "    params: vec4<f32>,\n"   // seuil, knee, intensité, enabled
    "    params2: vec4<f32>,\n"  // poids_demi, poids_quart, pleine_w, pleine_h
    "    params3: vec4<f32>,\n"  // demi_w, demi_h, quart_w, quart_h
    "    params4: vec4<f32>,\n"  // rayon_demi, rayon_quart, pad, pad
    "};\n"
    "@group(0) @binding(0) var<uniform> bl: BloomFrame;\n"
    "@group(1) @binding(0) var src: texture_2d<f32>;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    // Seuil soft-knee — MIROIR EXACT de sang::gpu_bloom_soft_knee :
    //   soft = clamp(b − seuil + knee, 0, 2·knee)² / (4·knee + 1e-5)
    //   contribution = clamp(max(soft, b − seuil) / max(b, 1e-4), 0, 1)
    // b et knee bornés à >= 0 (gardes identiques côté Blood).
    "fn bloom_soft_knee(b_in: f32, threshold: f32, knee_in: f32) -> f32 {\n"
    "    let b = max(b_in, 0.0);\n"
    "    let knee = max(knee_in, 0.0);\n"
    "    var soft = clamp(b - threshold + knee, 0.0, 2.0 * knee);\n"
    "    soft = soft * soft / (4.0 * knee + 0.00001);\n"
    "    let contrib = max(soft, b - threshold) / max(b, 0.0001);\n"
    "    return clamp(contrib, 0.0, 1.0);\n"
    "}\n"
    // Passe BRIGHT (cible demi-résolution, source hdr_color pleine résolution) :
    // brightness = canal max (préserve la teinte par mise à l'échelle).
    "@fragment\n"
    "fn fs_bright(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dst_dims = vec2<f32>(bl.params3.x, bl.params3.y);\n"
    "    let src_dims = vec2<f32>(bl.params2.z, bl.params2.w);\n"
    "    let uv = (vec2<f32>(fc.x, fc.y) + vec2<f32>(0.5, 0.5)) / dst_dims;\n"
    "    let maxc = vec2<i32>(src_dims) - vec2<i32>(1, 1);\n"
    "    let scoord = clamp(vec2<i32>(floor(uv * src_dims)), vec2<i32>(0, 0), maxc);\n"
    "    let c = textureLoad(src, scoord, 0);\n"
    "    let brightness = max(c.r, max(c.g, c.b));\n"
    "    let contrib = bloom_soft_knee(brightness, bl.params.x, bl.params.y);\n"
    "    return vec4<f32>(c.rgb * contrib, 1.0);\n"
    "}\n"
    // Flou gaussien séparable 9 taps (poids classiques, somme = 1) — MIROIR de
    // sang::gpu_bloom_convolve9. textureLoad + clamp aux bords : AUCUN sampler
    // (fonctionne aussi sur le fallback RGBA32Float non filtrable).
    "fn blur9(coord: vec2<i32>, dims: vec2<i32>, step: vec2<i32>) -> vec3<f32> {\n"
    "    var w = array<f32, 5>(0.2270270270, 0.1945945946, 0.1216216216, 0.0540540541, 0.0162162162);\n"
    "    let maxc = dims - vec2<i32>(1, 1);\n"
    "    var sum = textureLoad(src, coord, 0).rgb * w[0];\n"
    "    for (var i = 1; i < 5; i = i + 1) {\n"
    "        let off = step * i;\n"
    "        let wp = clamp(coord + off, vec2<i32>(0, 0), maxc);\n"
    "        let wm = clamp(coord - off, vec2<i32>(0, 0), maxc);\n"
    "        sum = sum + (textureLoad(src, wp, 0).rgb + textureLoad(src, wm, 0).rgb) * w[i];\n"
    "    }\n"
    "    return sum;\n"
    "}\n"
    // QUATRE entry points de flou : direction (H/V) × échelle (demi/quart).
    // dims et rayon lus dans l'uniforme de frame (UNE écriture par frame).
    "@fragment\n"
    "fn fs_blur_h_half(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(bl.params3.x), i32(bl.params3.y));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    let r = i32(bl.params4.x);\n"
    "    return vec4<f32>(blur9(coord, dims, vec2<i32>(r, 0)), 1.0);\n"
    "}\n"
    "@fragment\n"
    "fn fs_blur_v_half(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(bl.params3.x), i32(bl.params3.y));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    let r = i32(bl.params4.x);\n"
    "    return vec4<f32>(blur9(coord, dims, vec2<i32>(0, r)), 1.0);\n"
    "}\n"
    "@fragment\n"
    "fn fs_blur_h_quarter(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(bl.params3.z), i32(bl.params3.w));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    let r = i32(bl.params4.y);\n"
    "    return vec4<f32>(blur9(coord, dims, vec2<i32>(r, 0)), 1.0);\n"
    "}\n"
    "@fragment\n"
    "fn fs_blur_v_quarter(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(bl.params3.z), i32(bl.params3.w));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    let r = i32(bl.params4.y);\n"
    "    return vec4<f32>(blur9(coord, dims, vec2<i32>(0, r)), 1.0);\n"
    "}\n"
    // Downsample demi → quart : box 2×2 bornée aux bords (textureLoad, aucun
    // sampler). La source est le résultat FLOUTÉ de l'échelle demi (pyramide).
    "@fragment\n"
    "fn fs_downsample(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dst_dims = vec2<f32>(bl.params3.z, bl.params3.w);\n"
    "    let src_dims = vec2<f32>(bl.params3.x, bl.params3.y);\n"
    "    let uv = (vec2<f32>(fc.x, fc.y) + vec2<f32>(0.5, 0.5)) / dst_dims;\n"
    "    let maxc = vec2<i32>(src_dims) - vec2<i32>(1, 1);\n"
    "    let base = clamp(vec2<i32>(floor(uv * src_dims)), vec2<i32>(0, 0), maxc);\n"
    "    let c00 = textureLoad(src, base, 0).rgb;\n"
    "    let c10 = textureLoad(src, clamp(base + vec2<i32>(1, 0), vec2<i32>(0, 0), maxc), 0).rgb;\n"
    "    let c01 = textureLoad(src, clamp(base + vec2<i32>(0, 1), vec2<i32>(0, 0), maxc), 0).rgb;\n"
    "    let c11 = textureLoad(src, clamp(base + vec2<i32>(1, 1), vec2<i32>(0, 0), maxc), 0).rgb;\n"
    "    return vec4<f32>((c00 + c10 + c01 + c11) * 0.25, 1.0);\n"
    "}\n";

// WGSL R5 — composite + glow (module SÉPARÉ du composite R3A d'origine, qui
// reste intact pour le chemin bloom off — non-régression byte-à-byte). UTILISÉ
// UNIQUEMENT quand le bloom est actif ET la vue debug FINAL (sélection du
// pipeline côté pre-pass) : les vues debug gardent le pipeline R3A (elles
// bypassent tonemap ET bloom). Le glow est ajouté AVANT exposition/tonemap :
// col = hdr + (glow_demi×poids_demi + glow_quart×poids_quart) × intensité —
// MIROIR exact de sang::gpu_bloom_combine. Groupes : 0 = uniforme deferred
// (réutilisé), 1 = hdr_color + G-buffer (réutilisé), 2 = bloom (uniforme +
// les DEUX échelles floutées).
static const char SANG_GPU_COMPOSITE_BLOOM_WGSL[] =
    "struct DefParams {\n"
    "    inv_view_proj: mat4x4<f32>,\n"
    "    eye: vec4<f32>,\n"
    "    ambient: vec4<f32>,\n"
    "    clear_color: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "};\n"
    "struct BloomFrame {\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "    params3: vec4<f32>,\n"
    "    params4: vec4<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> def: DefParams;\n"
    "@group(1) @binding(0) var hdr_color: texture_2d<f32>;\n"
    "@group(2) @binding(0) var<uniform> bl: BloomFrame;\n"
    "@group(2) @binding(1) var bloom_half: texture_2d<f32>;\n"
    "@group(2) @binding(2) var bloom_quarter: texture_2d<f32>;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "fn clamp01(x: f32) -> f32 {\n"
    "    return clamp(x, 0.0, 1.0);\n"
    "}\n"
    "fn aces_fit(x_in: f32) -> f32 {\n"
    "    let x = max(x_in, 0.0);\n"
    "    let num = x * (2.51 * x + 0.03);\n"
    "    let den = x * (2.43 * x + 0.59) + 0.14;\n"
    "    return clamp01(num / den);\n"
    "}\n"
    "@fragment\n"
    "fn fs_composite_bloom(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(def.params2.x), i32(def.params2.y));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || coord.x >= dims.x || coord.y >= dims.y) {\n"
    "        return vec4<f32>(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    let hdr = textureLoad(hdr_color, coord, 0);\n"
    "    let full = vec2<f32>(bl.params2.z, bl.params2.w);\n"
    "    let uv = (vec2<f32>(fc.x, fc.y) + vec2<f32>(0.5, 0.5)) / full;\n"
    "    let half_dims = vec2<f32>(bl.params3.x, bl.params3.y);\n"
    "    let quart_dims = vec2<f32>(bl.params3.z, bl.params3.w);\n"
    "    let hmax = vec2<i32>(half_dims) - vec2<i32>(1, 1);\n"
    "    let qmax = vec2<i32>(quart_dims) - vec2<i32>(1, 1);\n"
    "    let hcoord = clamp(vec2<i32>(floor(uv * half_dims)), vec2<i32>(0, 0), hmax);\n"
    "    let qcoord = clamp(vec2<i32>(floor(uv * quart_dims)), vec2<i32>(0, 0), qmax);\n"
    "    let glow = textureLoad(bloom_half, hcoord, 0).rgb * bl.params2.x\n"
    "             + textureLoad(bloom_quarter, qcoord, 0).rgb * bl.params2.y;\n"
    "    let col = hdr.rgb + glow * bl.params.z;\n"
    "    let exposed = col * def.params.x;\n"
    "    return vec4<f32>(aces_fit(exposed.r), aces_fit(exposed.g), aces_fit(exposed.b), 1.0);\n"
    "}\n";

// R7 — WGSL : struct Env (uniforme 208 o, miroir exact de SangGpuEnv).
static const char SANG_GPU_ENV_TYPES_WGSL[] =
    "struct Env {\n"
    "    sky: vec4<f32>,\n"
    "    horizon: vec4<f32>,\n"
    "    ground: vec4<f32>,\n"
    "    neon_color: vec4<f32>,\n"
    "    neon_dir: vec4<f32>,\n"
    "    env_params: vec4<f32>,\n"
    "    view_dir: vec4<f32>,\n"
    "    detail: vec4<f32>,\n"
    "    wet: vec4<f32>,\n"
    "    fog_color: vec4<f32>,\n"
    "    fog_params: vec4<f32>,\n"
    "    fog_focus: vec4<f32>,\n"
    "    flags: vec4<u32>,\n"
    "};\n";

// R7 — WGSL : environnement analytique (dégradé ciel/horizon/sol, néon, irradiance, EnvBRDFApprox de Karis, brouillard). Miroir des fonctions pures de sang/gpu_env.blood.
static const char SANG_GPU_ENV_FN_WGSL[] =
    "fn env_norm(v: vec3<f32>) -> vec3<f32> {\n"
    "    let l = length(v);\n"
    "    if (l > 0.0) { return v / l; }\n"
    "    return vec3<f32>(0.0, 0.0, 0.0);\n"
    "}\n"
    "fn env_smoothstep(e0: f32, e1: f32, x: f32) -> f32 {\n"
    "    let d = e1 - e0;\n"
    "    if (abs(d) <= 0.000001) {\n"
    "        if (x >= e1) { return 1.0; }\n"
    "        return 0.0;\n"
    "    }\n"
    "    let t = clamp((x - e0) / d, 0.0, 1.0);\n"
    "    return t * t * (3.0 - 2.0 * t);\n"
    "}\n"
    "fn env_gradient(dir: vec3<f32>, blur: f32) -> vec3<f32> {\n"
    "    let y = clamp(dir.y, -1.0, 1.0);\n"
    "    let soft = mix(0.04, 1.0, clamp(blur, 0.0, 1.0));\n"
    "    let up = env_smoothstep(0.0, soft, y);\n"
    "    let dn = env_smoothstep(0.0, soft, -y);\n"
    "    return env.horizon.rgb + (env.sky.rgb - env.horizon.rgb) * up + (env.ground.rgb - env.horizon.rgb) * dn;\n"
    "}\n"
    "fn env_neon_az(dir: vec3<f32>, sharp: f32) -> f32 {\n"
    "    let az = length(dir.xz);\n"
    "    if (az < 0.0001) { return 0.0; }\n"
    "    let c = dot(dir.xz / az, env.neon_dir.xz);\n"
    "    return pow(clamp(c, 0.0, 1.0), max(sharp, 0.01));\n"
    "}\n"
    "fn env_neon_radiance(dir: vec3<f32>, blur: f32) -> vec3<f32> {\n"
    "    if ((env.flags.x & 64u) == 0u) { return vec3<f32>(0.0, 0.0, 0.0); }\n"
    "    let b = clamp(blur, 0.0, 1.0);\n"
    "    let sharp = max(env.neon_dir.y, 0.01) / (1.0 + b * 3.0);\n"
    "    let az = env_neon_az(dir, sharp);\n"
    "    let bw = mix(0.10, 0.65, b);\n"
    "    let yb = (dir.y - 0.06) / bw;\n"
    "    let band = exp(-yb * yb);\n"
    "    let atten = 1.0 / (1.0 + b * 2.0);\n"
    "    return env.neon_color.rgb * (env.env_params.y * atten * az * band);\n"
    "}\n"
    "fn env_radiance(dir_in: vec3<f32>, blur: f32) -> vec3<f32> {\n"
    "    let dir = env_norm(dir_in);\n"
    "    return env_gradient(dir, blur) * env.env_params.x + env_neon_radiance(dir, blur);\n"
    "}\n"
    "fn env_irradiance(n_in: vec3<f32>) -> vec3<f32> {\n"
    "    let n = env_norm(n_in);\n"
    "    let t = clamp(n.y * 0.5 + 0.5, 0.0, 1.0);\n"
    "    let w_sky = t * t;\n"
    "    let w_gnd = (1.0 - t) * (1.0 - t);\n"
    "    let w_hor = 1.0 - w_sky - w_gnd;\n"
    "    var e = (env.sky.rgb * w_sky + env.horizon.rgb * w_hor + env.ground.rgb * w_gnd) * env.env_params.x;\n"
    "    if ((env.flags.x & 64u) != 0u) {\n"
    "        let azn = env_neon_az(n, max(env.neon_dir.y, 0.01) * 0.5);\n"
    "        e = e + env.neon_color.rgb * (env.env_params.y * 0.03 * azn * (0.25 + 0.75 * t));\n"
    "    }\n"
    "    return e;\n"
    "}\n"
    "fn env_brdf_approx(f0: vec3<f32>, roughness: f32, n_dot_v: f32) -> vec3<f32> {\n"
    "    let c0 = vec4<f32>(-1.0, -0.0275, -0.572, 0.022);\n"
    "    let c1 = vec4<f32>(1.0, 0.0425, 1.04, -0.04);\n"
    "    let r = vec4<f32>(roughness) * c0 + c1;\n"
    "    let a004 = min(r.x * r.x, exp2(-9.28 * clamp(n_dot_v, 0.0, 1.0))) * r.x + r.y;\n"
    "    let ab = vec2<f32>(-1.04, 1.04) * a004 + r.zw;\n"
    "    return f0 * ab.x + vec3<f32>(ab.y);\n"
    "}\n"
    "fn env_fog_factor(wp: vec3<f32>, eye_pos: vec3<f32>) -> f32 {\n"
    "    if ((env.flags.x & 8u) == 0u) { return 0.0; }\n"
    "    let density = max(env.fog_color.w, 0.0);\n"
    "    if (density <= 0.0) { return 0.0; }\n"
    "    let start = env.fog_params.x;\n"
    "    let end = env.fog_params.y;\n"
    "    var d = length(wp - eye_pos);\n"
    "    if (env.fog_focus.w > 0.5) {\n"
    "        d = length(wp.xz - env.fog_focus.xz);\n"
    "    }\n"
    "    let span = end - start;\n"
    "    var tdist = 0.0;\n"
    "    if (span > 0.0001) {\n"
    "        tdist = clamp((d - start) / span, 0.0, 1.0);\n"
    "    } else if (d >= end) {\n"
    "        tdist = 1.0;\n"
    "    }\n"
    "    let fdist = 1.0 - exp(-density * tdist);\n"
    "    let falloff = max(env.fog_params.w, 0.0001);\n"
    "    let hgt = exp(-max(wp.y - env.fog_params.z, 0.0) / falloff);\n"
    "    let fh = 1.0 - exp(-density * 0.5 * hgt * tdist);\n"
    "    return clamp(1.0 - (1.0 - fdist) * (1.0 - fh), 0.0, 1.0);\n"
    "}\n";

// R7 — WGSL : détail procédural triplanaire (value/fBm), micro-relief, flaques (wetness) — appliqué dans le G-buffer R1 seulement (jamais les meshes skinnés R2).
static const char SANG_GPU_ENV_DETAIL_FN_WGSL[] =
    "fn env_hash21(p: vec2<f32>) -> f32 {\n"
    "    let q = fract(p * vec2<f32>(0.1031, 0.1030));\n"
    "    let a = fract(q.x * 12.9898 + q.y * 78.233);\n"
    "    let b = fract(q.y * 39.346 + q.x * 11.135);\n"
    "    return fract(a * 13.17 + b * 7.91);\n"
    "}\n"
    "fn env_noise2(p: vec2<f32>) -> f32 {\n"
    "    let i = floor(p);\n"
    "    let f = fract(p);\n"
    "    let u = f * f * (3.0 - 2.0 * f);\n"
    "    let a = env_hash21(i);\n"
    "    let b = env_hash21(i + vec2<f32>(1.0, 0.0));\n"
    "    let c = env_hash21(i + vec2<f32>(0.0, 1.0));\n"
    "    let d = env_hash21(i + vec2<f32>(1.0, 1.0));\n"
    "    let k0 = a;\n"
    "    let k1 = b - a;\n"
    "    let k2 = c - a;\n"
    "    let k3 = a - b - c + d;\n"
    "    return k0 + k1 * u.x + k2 * u.y + k3 * u.x * u.y;\n"
    "}\n"
    "fn env_noise2_d(p: vec2<f32>) -> vec3<f32> {\n"
    "    let i = floor(p);\n"
    "    let f = fract(p);\n"
    "    let u = f * f * (3.0 - 2.0 * f);\n"
    "    let du = f * (1.0 - f) * 6.0;\n"
    "    let a = env_hash21(i);\n"
    "    let b = env_hash21(i + vec2<f32>(1.0, 0.0));\n"
    "    let c = env_hash21(i + vec2<f32>(0.0, 1.0));\n"
    "    let d = env_hash21(i + vec2<f32>(1.0, 1.0));\n"
    "    let k0 = a;\n"
    "    let k1 = b - a;\n"
    "    let k2 = c - a;\n"
    "    let k3 = a - b - c + d;\n"
    "    let val = k0 + k1 * u.x + k2 * u.y + k3 * u.x * u.y;\n"
    "    let ddx = (k1 + k3 * u.y) * du.x;\n"
    "    let ddy = (k2 + k3 * u.x) * du.y;\n"
    "    return vec3<f32>(val, ddx, ddy);\n"
    "}\n"
    "fn env_tri_weights(n: vec3<f32>) -> vec3<f32> {\n"
    "    let w = abs(n);\n"
    "    let w2 = w * w;\n"
    "    return w2 / vec3<f32>(max(w2.x + w2.y + w2.z, 0.0001));\n"
    "}\n"
    "struct EnvTri {\n"
    "    v: f32,\n"
    "    g: vec3<f32>,\n"
    "};\n"
    "fn env_triplanar_d(p: vec3<f32>, n: vec3<f32>, octaves: u32) -> EnvTri {\n"
    "    let ws = env_tri_weights(n);\n"
    "    var sum = 0.0;\n"
    "    var grad = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    var amp = 1.0;\n"
    "    var freq = 1.0;\n"
    "    var norm = 0.0;\n"
    "    for (var o = 0u; o < octaves; o = o + 1u) {\n"
    "        let q = p * freq;\n"
    "        let ofs = f32(o + 1u);\n"
    "        var v = 0.0;\n"
    "        var g = vec3<f32>(0.0, 0.0, 0.0);\n"
    "        if (ws.x > 0.05) {\n"
    "            let r = env_noise2_d(vec2<f32>(q.z, q.y) + vec2<f32>(13.1, 7.7) * ofs);\n"
    "            v = v + r.x * ws.x;\n"
    "            g = g + vec3<f32>(0.0, r.z, r.y) * (ws.x * freq);\n"
    "        }\n"
    "        if (ws.y > 0.05) {\n"
    "            let r = env_noise2_d(vec2<f32>(q.x, q.z) + vec2<f32>(3.7, 21.3) * ofs);\n"
    "            v = v + r.x * ws.y;\n"
    "            g = g + vec3<f32>(r.y, 0.0, r.z) * (ws.y * freq);\n"
    "        }\n"
    "        if (ws.z > 0.05) {\n"
    "            let r = env_noise2_d(vec2<f32>(q.x, q.y) + vec2<f32>(9.2, 17.4) * ofs);\n"
    "            v = v + r.x * ws.z;\n"
    "            g = g + vec3<f32>(r.y, r.z, 0.0) * (ws.z * freq);\n"
    "        }\n"
    "        sum = sum + v * amp;\n"
    "        grad = grad + g * amp;\n"
    "        norm = norm + amp;\n"
    "        amp = amp * 0.5;\n"
    "        freq = freq * 2.03;\n"
    "    }\n"
    "    return EnvTri(sum / max(norm, 0.0001), grad / max(norm, 0.0001));\n"
    "}\n"
    "fn env_detail_albedo_factor(noise: f32, amount: f32) -> f32 {\n"
    "    return mix(1.0, 0.82 + 0.36 * clamp(noise, 0.0, 1.0), clamp(amount, 0.0, 1.0));\n"
    "}\n"
    "fn env_puddle_mask(wp: vec3<f32>, n: vec3<f32>, wetness: f32) -> f32 {\n"
    "    if (wetness <= 0.0) { return 0.0; }\n"
    "    let up = env_smoothstep(0.15, 0.75, env_norm(n).y);\n"
    "    if (up <= 0.0) { return 0.0; }\n"
    "    let scale = max(env.detail.w, 0.0001);\n"
    "    // Grandes flaques irrégulières : bruit basse fréquence déformé par un warp,\n"
    "    // deux octaves, seuil haut et transition large (bord doux irrégulier).\n"
    "    let p = vec2<f32>(wp.x, wp.z) * (scale * 0.06);\n"
    "    let q = vec2<f32>(p.x * 0.92 + p.y * 0.39, p.y * 0.88 - p.x * 0.28) + vec2<f32>(11.3, 5.1);\n"
    "    let nz = env_noise2(q);\n"
    "    let w = clamp(wetness, 0.0, 1.0);\n"
    "    let th = mix(0.80, 0.34, w);\n"
    "    let strength = mix(0.40, 1.0, w);\n"
    "    return up * env_smoothstep(th, th + 0.32, nz) * strength;\n"
    "}\n"
    "struct EnvSurf {\n"
    "    base: vec3<f32>,\n"
    "    rough: f32,\n"
    "    n: vec3<f32>,\n"
    "};\n"
    "fn env_tri_v(p: vec3<f32>, n: vec3<f32>) -> f32 {\n"
    "    let ws = env_tri_weights(n);\n"
    "    var v = 0.0;\n"
    "    if (ws.x > 0.05) { v = v + env_noise2(vec2<f32>(p.z, p.y) + vec2<f32>(13.1, 7.7)) * ws.x; }\n"
    "    if (ws.y > 0.05) { v = v + env_noise2(vec2<f32>(p.x, p.z) + vec2<f32>(3.7, 21.3)) * ws.y; }\n"
    "    if (ws.z > 0.05) { v = v + env_noise2(vec2<f32>(p.x, p.y) + vec2<f32>(9.2, 17.4)) * ws.z; }\n"
    "    return v;\n"
    "}\n"
    "fn env_apply_detail(wp: vec3<f32>, n_in: vec3<f32>, base_in: vec3<f32>, rough_in: f32) -> EnvSurf {\n"
    "    var n = env_norm(n_in);\n"
    "    var base = base_in;\n"
    "    var rough = clamp(rough_in, 0.0, 1.0);\n"
    "    if ((env.flags.x & 2u) != 0u) {\n"
    "        let p = wp * (max(env.detail.w, 0.0001) * 2.4);\n"
    "        let tv = env_tri_v(p, n);\n"
    "        base = base * env_detail_albedo_factor(tv, env.detail.x);\n"
    "        rough = clamp(rough + (tv - 0.5) * env.detail.y * 0.25, 0.04, 1.0);\n"
    "    }\n"
    "    if ((env.flags.x & 4u) != 0u) {\n"
    "        let puddle = env_puddle_mask(wp, n, env.wet.x);\n"
    "        base = mix(base, base * 0.38, puddle);\n"
    "        rough = mix(rough, 0.16, puddle);\n"
    "        n = env_norm(mix(n, vec3<f32>(0.0, 1.0, 0.0), puddle * 0.72));\n"
    "    }\n"
    "    return EnvSurf(base, rough, n);\n"
    "}\n";

static const char SANG_GPU_R1_DETAIL_BIND1_WGSL[] =
    "@group(1) @binding(0) var<uniform> env: Env;\n";

static const char SANG_GPU_R1_DETAIL_BIND2_WGSL[] =
    "@group(2) @binding(0) var<uniform> env: Env;\n";

static const char SANG_GPU_R1_DETAIL_FS_WGSL[] =
    "struct GOut {\n"
    "    @location(0) g0: vec4<f32>,\n"
    "    @location(1) g1: vec4<f32>,\n"
    "    @location(2) g2: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_gbuffer_detail(in: FIn) -> GOut {\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let surf = env_apply_detail(in.world_pos, n, m.base_color.rgb, clamp(m.roughness, 0.0, 1.0));\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(surf.n, clamp(surf.rough, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(surf.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_R1_DETAIL_TEX_FS_WGSL[] =
    "struct GOut {\n"
    "    @location(0) g0: vec4<f32>,\n"
    "    @location(1) g1: vec4<f32>,\n"
    "    @location(2) g2: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_gbuffer_detail_tex(in: FIn) -> GOut {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let tex = sample_base_color(in.mat_ix, in.uv, dx, dy);\n"
    "    let base = m.base_color.rgb * tex;\n"
    "    let surf = env_apply_detail(in.world_pos, n, base, clamp(m.roughness, 0.0, 1.0));\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(surf.n, clamp(surf.rough, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(surf.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_LIGHTING_EXT_HEAD_WGSL[] =
    "struct DefParams {\n"
    "    inv_view_proj: mat4x4<f32>,\n"
    "    eye: vec4<f32>,\n"
    "    ambient: vec4<f32>,\n"
    "    clear_color: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "    vol_xform: vec4<f32>,\n"
    "    vol_inv: vec4<f32>,\n"
    "    vol_gain: vec4<f32>,\n"
    "    vol_col0: vec4<f32>,\n"
    "    vol_col1: vec4<f32>,\n"
    "    vol_col2: vec4<f32>,\n"
    "    vol_col3: vec4<f32>,\n"
    "};\n"
    "struct Light {\n"
    "    pos_range: vec4<f32>,\n"
    "    dir_cone: vec4<f32>,\n"
    "    color_intensity: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> def: DefParams;\n"
    "@group(0) @binding(1) var<storage, read> lights: array<Light>;\n"
    "@group(1) @binding(0) var gb0: texture_2d<f32>;\n"
    "@group(1) @binding(1) var gb1: texture_2d<f32>;\n"
    "@group(1) @binding(2) var gb2: texture_2d<f32>;\n"
    "@group(1) @binding(3) var gb_depth: texture_depth_2d;\n"
    "@group(1) @binding(4) var vol_w: texture_2d_array<f32>;\n"
    "@group(1) @binding(5) var vol_samp: sampler;\n"
    "@group(1) @binding(6) var vol_d: texture_2d_array<f32>;\n"
    "@group(3) @binding(0) var<uniform> env: Env;\n"
    "@group(3) @binding(1) var ao_tex: texture_2d<f32>;\n"
    "@group(3) @binding(2) var ao_samp: sampler;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_LIGHTING_EXT_FS_WGSL[] =
    "fn clamp01(x: f32) -> f32 {\n"
    "    return clamp(x, 0.0, 1.0);\n"
    "}\n"
    "fn attenuation(d_in: f32, range: f32) -> f32 {\n"
    "    let dd = max(d_in, 0.0001);\n"
    "    var att = 1.0 / (dd * dd);\n"
    "    if (range > 0.0) {\n"
    "        let r = dd / range;\n"
    "        let r2 = r * r;\n"
    "        let t = clamp01(1.0 - r2 * r2);\n"
    "        att = att * t * t;\n"
    "    }\n"
    "    return att;\n"
    "}\n"
    "fn spot_cone(cos_angle: f32, cos_inner: f32, cos_outer: f32) -> f32 {\n"
    "    let den = cos_inner - cos_outer;\n"
    "    if (abs(den) <= 0.000001) {\n"
    "        if (cos_angle >= cos_inner) { return 1.0; }\n"
    "        return 0.0;\n"
    "    }\n"
    "    let t = clamp01((cos_angle - cos_outer) / den);\n"
    "    return t * t * (3.0 - 2.0 * t);\n"
    "}\n"
    "fn ggx_d(n_dot_h: f32, alpha: f32) -> f32 {\n"
    "    let a2 = alpha * alpha;\n"
    "    let nh = clamp01(n_dot_h);\n"
    "    let denom = nh * nh * (a2 - 1.0) + 1.0;\n"
    "    return a2 / (3.14159265 * denom * denom);\n"
    "}\n"
    "fn smith_g1(x_in: f32, k: f32) -> f32 {\n"
    "    let x = max(x_in, 0.0);\n"
    "    return x / (x * (1.0 - k) + k);\n"
    "}\n"
    "fn smith_g(n_dot_v: f32, n_dot_l: f32, alpha: f32) -> f32 {\n"
    "    let k = alpha * 0.5;\n"
    "    return smith_g1(n_dot_v, k) * smith_g1(n_dot_l, k);\n"
    "}\n"
    "fn fresnel_schlick(f0: vec3<f32>, v_dot_h: f32) -> vec3<f32> {\n"
    "    let vh = clamp01(v_dot_h);\n"
    "    let m = 1.0 - vh;\n"
    "    let m5 = m * m * m * m * m;\n"
    "    return f0 + (vec3<f32>(1.0) - f0) * m5;\n"
    "}\n"
    "fn alpha_of(roughness: f32) -> f32 {\n"
    "    let r = clamp01(roughness);\n"
    "    return max(r * r, 0.0001);\n"
    "}\n"
    "fn norm_guard(v: vec3<f32>) -> vec3<f32> {\n"
    "    let l = length(v);\n"
    "    if (l > 0.0) { return v / l; }\n"
    "    return vec3<f32>(0.0, 0.0, 0.0);\n"
    "}\n"
    "fn brdf_direct(n_in: vec3<f32>, v_in: vec3<f32>, l_in: vec3<f32>, base: vec3<f32>, metallic_in: f32, rough: f32) -> vec3<f32> {\n"
    "    let n = norm_guard(n_in);\n"
    "    let v = norm_guard(v_in);\n"
    "    let l = norm_guard(l_in);\n"
    "    let metallic = clamp01(metallic_in);\n"
    "    let nv = max(dot(n, v), 0.0001);\n"
    "    let nl = dot(n, l);\n"
    "    if (nl <= 0.0) { return vec3<f32>(0.0, 0.0, 0.0); }\n"
    "    let h = norm_guard(v + l);\n"
    "    let nh = dot(n, h);\n"
    "    let vh = dot(v, h);\n"
    "    let alpha = alpha_of(rough);\n"
    "    let d = ggx_d(nh, alpha);\n"
    "    let g = smith_g(nv, nl, alpha);\n"
    "    let f0 = vec3<f32>(0.04) * (1.0 - metallic) + base * metallic;\n"
    "    let f = fresnel_schlick(f0, vh);\n"
    "    let spec_scale = d * g / (4.0 * nv * nl);\n"
    "    let kd = (vec3<f32>(1.0) - f) * (1.0 - metallic);\n"
    "    let diff = kd * base * (1.0 / 3.14159265);\n"
    "    return (diff + f * spec_scale) * nl;\n"
    "}\n"
    "@fragment\n"
    "fn fs_lighting_ext(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(def.params2.x), i32(def.params2.y));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || coord.x >= dims.x || coord.y >= dims.y) {\n"
    "        return vec4<f32>(def.clear_color.rgb, 1.0);\n"
    "    }\n"
    "    let g0 = textureLoad(gb0, coord, 0);\n"
    "    let g1 = textureLoad(gb1, coord, 0);\n"
    "    let g2 = textureLoad(gb2, coord, 0);\n"
    "    let depth = textureLoad(gb_depth, coord, 0);\n"
    "    if (depth >= 1.0) {\n"
    "        return vec4<f32>(def.clear_color.rgb, 1.0);\n"
    "    }\n"
    "    let uv = vec2<f32>(fc.x / def.params2.x, fc.y / def.params2.y);\n"
    "    let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);\n"
    "    let wp4 = def.inv_view_proj * ndc;\n"
    "    let wp = wp4.xyz / wp4.w;\n"
    "    let n = norm_guard(g0.xyz);\n"
    "    let rough = clamp01(g0.a);\n"

    "    // Anticrénelage spéculaire (R13) : rugosité élargie par la variation de\n"
    "    // normale écran lue dans le G-buffer.\n"

    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    let rough_aa = clamp01(rough + nvar * 0.8);\n"
    "    let base = g1.rgb;\n"
    "    let metallic = clamp01(g1.a);\n"
    "    var v = norm_guard(def.eye.xyz - wp);\n"
    "    if ((env.flags.x & 16u) != 0u) {\n"
    "        let vd = norm_guard(env.view_dir.xyz);\n"
    "        if (dot(vd, vd) > 0.5) { v = vd; }\n"
    "    }\n"
    "    let nv = max(dot(n, v), 0.0);\n"
    "    var ao = 1.0;\n"
    "    if ((env.flags.x & 32u) != 0u) {\n"
    "        ao = clamp(textureSampleLevel(ao_tex, ao_samp, uv, 0.0).r, 0.0, 1.0);\n"
    "    }\n"
    "    var col = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    var vol = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    if (def.vol_col1.w > 0.5) {\n"
    "        let rel = wp + n * def.vol_inv.w - def.vol_xform.xyz;\n"
    "        let ux = rel.x * def.vol_inv.x;\n"
    "        let uy = rel.y * def.vol_inv.y;\n"
    "        let uz = rel.z * def.vol_inv.z;\n"
    "        if (ux >= 0.0 && ux <= 1.0 && uy >= 0.0 && uy <= 1.0 && uz >= 0.0 && uz <= 1.0) {\n"
    "            let lz = uy * 11.0;\n"
    "            let z0 = floor(lz);\n"
    "            let z1 = min(z0 + 1.0, 11.0);\n"
    "            let fz = lz - z0;\n"
    "            let w0 = textureSampleLevel(vol_w, vol_samp, vec2<f32>(ux, uz), i32(z0), 0.0);\n"
    "            let w1 = textureSampleLevel(vol_w, vol_samp, vec2<f32>(ux, uz), i32(z1), 0.0);\n"
    "            let ww = mix(w0, w1, fz);\n"
    "            let d0 = textureSampleLevel(vol_d, vol_samp, vec2<f32>(ux, uz), i32(z0), 0.0);\n"
    "            let d1 = textureSampleLevel(vol_d, vol_samp, vec2<f32>(ux, uz), i32(z1), 0.0);\n"
    "            let dm = mix(d0, d1, fz);\n"
    "            let dirv = normalize(dm.xyz * 2.0 - vec3<f32>(1.0, 1.0, 1.0) + vec3<f32>(0.0001, 0.0001, 0.0001));\n"
    "            let lc = ww.x * def.vol_gain.x * def.vol_col0.rgb\n"
    "                   + ww.y * def.vol_gain.y * def.vol_col1.rgb\n"
    "                   + ww.z * def.vol_gain.z * def.vol_col2.rgb\n"
    "                   + ww.w * def.vol_gain.w * def.vol_col3.rgb;\n"
    "            let wrap = def.vol_col0.w;\n"
    "            let ndl = dot(n, dirv);\n"
    "            vol = lc * (wrap + (1.0 - wrap) * max(ndl, 0.0)) * (1.0 - metallic);\n"
    "        }\n"
    "    }\n"
    "    if (u32(def.params.z) == 10u) { return vec4<f32>(vol * base, 1.0); }\n"
    "    if ((env.flags.x & 1u) != 0u) {\n"
    "        let f0 = vec3<f32>(0.04) * (1.0 - metallic) + base * metallic;\n"
    "        let r = norm_guard(reflect(-v, n));\n"
    "        let f_env = fresnel_schlick(f0, nv);\n"
    "        let kd = (vec3<f32>(1.0) - f_env) * (1.0 - metallic);\n"
    "        let diffuse_ibl = env_irradiance(n) * base * kd;\n"
    "        let spec_ibl = env_radiance(r, rough_aa) * env_brdf_approx(f0, rough_aa, nv);\n"
    "        col = (diffuse_ibl + spec_ibl) * ao;\n"
    "    } else {\n"
    "        col = base * def.ambient.rgb * (def.ambient.a * (1.0 - metallic)) * ao;\n"
    "    }\n"
    "    let count = min(u32(def.params.w), arrayLength(&lights));\n"
    "    for (var i = 0u; i < count; i = i + 1u) {\n"
    "        let L = lights[i];\n"
    "        if (L.params.z < 0.5) { continue; }\n"
    "        let ltype = u32(L.params.x);\n"
    "        var l_dir = vec3<f32>(0.0, 1.0, 0.0);\n"
    "        var att = 1.0;\n"
    "        if (ltype == 1u) {\n"
    "            l_dir = norm_guard(L.dir_cone.xyz);\n"
    "        } else {\n"
    "            let to_light = L.pos_range.xyz - wp;\n"
    "            let dist = length(to_light);\n"
    "            let rng = L.pos_range.w;\n"
    "            let dd = max(dist, 0.0001);\n"
    "            if (rng > 0.0 && dd >= rng) { continue; }\n"
    "            l_dir = to_light / max(dist, 0.0001);\n"
    "            att = attenuation(dist, L.pos_range.w);\n"
    "            if (ltype == 2u) {\n"
    "                let axis = norm_guard(L.dir_cone.xyz);\n"
    "                let cos_a = dot(axis, -l_dir);\n"
    "                att = att * spot_cone(cos_a, L.dir_cone.w, L.params.y);\n"
    "            }\n"
    "        }\n"
    "        if (att <= 0.0) { continue; }\n"
    "        let radiance = L.color_intensity.rgb * (L.color_intensity.a * att);\n"
    "        if (sh.params.w > 0.5 && i == u32(sh.params2.z)) {\n"
    "            let vis = shadow_visibility(wp, n);\n"
    "            col = col + brdf_direct(n, v, l_dir, base, metallic, rough_aa) * radiance * vis;\n"
    "        } else {\n"
    "            col = col + brdf_direct(n, v, l_dir, base, metallic, rough_aa) * radiance;\n"
    "        }\n"
    "    }\n"
    "    col = col + vol * base;\n"
    "    col = col + g2.rgb;\n"
    "    if ((env.flags.x & 8u) != 0u) {\n"
    "        let fg = env_fog_factor(wp, def.eye.xyz);\n"
    "        col = mix(col, env.fog_color.rgb, fg);\n"
    "    }\n"
    "    return vec4<f32>(col, 1.0);\n"
    "}\n";

// R8 — WGSL : SSAO demi-résolution 12 échantillons spirale + rotation bruit (monde, ortho ou perspective explicite) + flou bilatéral 3×3 sensible à la profondeur.
static const char SANG_GPU_SSAO_WGSL[] =
    "struct SsaoFrame {\n"
    "    view_proj: mat4x4<f32>,\n"
    "    inv_view_proj: mat4x4<f32>,\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "    params3: vec4<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> sp: SsaoFrame;\n"
    "@group(1) @binding(0) var src_tex: texture_2d<f32>;\n"
    "@group(1) @binding(1) var depth_tex: texture_depth_2d;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "const SSAO_SPIRAL = array<vec3<f32>, 8>(vec3<f32>(0.250000, 0.000000, 0.968246), vec3<f32>(-0.319290, 0.292496, 0.901388), vec3<f32>(0.048872, -0.556877, 0.829156), vec3<f32>(0.402444, 0.524918, 0.750000), vec3<f32>(-0.738535, -0.130636, 0.661438), vec3<f32>(0.699605, -0.445031, 0.559017), vec3<f32>(-0.234004, 0.870484, 0.433013), vec3<f32>(-0.446271, -0.859268, 0.250000));\n"
    "fn ssao_norm(v: vec3<f32>) -> vec3<f32> {\n"
    "    let l = length(v);\n"
    "    if (l > 0.0) { return v / l; }\n"
    "    return vec3<f32>(0.0, 0.0, 0.0);\n"
    "}\n"
    "fn ssao_hash(p: vec2<f32>) -> f32 {\n"
    "    let q = fract(p * vec2<f32>(0.1031, 0.1030));\n"
    "    let a = fract(q.x * 12.9898 + q.y * 78.233);\n"
    "    let b = fract(q.y * 39.346 + q.x * 11.135);\n"
    "    return fract(a * 13.17 + b * 7.91);\n"
    "}\n"
    "fn ssao_depth_linear(z: f32) -> f32 {\n"
    "    let n = sp.params.w;\n"
    "    let f = sp.params2.x;\n"
    "    if (sp.params2.y > 0.5) { return n + z * (f - n); }\n"
    "    let den = f - z * (f - n);\n"
    "    return (n * f) / max(den, 0.000001);\n"
    "}\n"
    "fn ssao_full_of(hc: vec2<i32>) -> vec2<i32> {\n"
    "    let fwd = vec2<i32>(i32(sp.params2.z), i32(sp.params2.w));\n"
    "    return clamp(hc * 2 + vec2<i32>(1, 1), vec2<i32>(0, 0), fwd - vec2<i32>(1, 1));\n"
    "}\n"
    "@fragment\n"
    "fn fs_ssao(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let hw = i32(sp.params3.x);\n"
    "    let hh = i32(sp.params3.y);\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || coord.x >= hw || coord.y >= hh) {\n"
    "        return vec4<f32>(1.0, 1.0, 1.0, 1.0);\n"
    "    }\n"
    "    let full_w = i32(sp.params2.z);\n"
    "    let full_h = i32(sp.params2.w);\n"
    "    let full = ssao_full_of(coord);\n"
    "    let depth = textureLoad(depth_tex, full, 0);\n"
    "    if (depth >= 1.0) { return vec4<f32>(1.0, 1.0, 1.0, 1.0); }\n"
    "    let g0 = textureLoad(src_tex, full, 0);\n"
    "    let n = ssao_norm(g0.xyz);\n"
    "    if (dot(n, n) < 0.5) { return vec4<f32>(1.0, 1.0, 1.0, 1.0); }\n"
    "    let uv = vec2<f32>((f32(full.x) + 0.5) / f32(full_w), (f32(full.y) + 0.5) / f32(full_h));\n"
    "    let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);\n"
    "    let wp4 = sp.inv_view_proj * ndc;\n"
    "    let wp = wp4.xyz / wp4.w;\n"
    "    let up = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), abs(n.y) > 0.99);\n"
    "    let tx = ssao_norm(cross(up, n));\n"
    "    let ty = cross(n, tx);\n"
    "    let rot = ssao_hash(vec2<f32>(f32(coord.x), f32(coord.y))) * 6.2831853;\n"
    "    let cr = cos(rot);\n"
    "    let sr = sin(rot);\n"
    "    let radius = max(sp.params.x, 0.0001);\n"
    "    let bias = max(sp.params.y, 0.0);\n"
    "    let fw = vec2<f32>(f32(full_w), f32(full_h));\n"
    "    let fw_i = vec2<i32>(full_w, full_h);\n"
    "    let scene_lin = ssao_depth_linear(depth);\n"
    "    let zn = sp.params.w;\n"
    "    let zf = sp.params2.x;\n"
    "    let v0 = sp.view_proj[0].xyz;\n"
    "    let v1 = sp.view_proj[1].xyz;\n"
    "    let v2 = sp.view_proj[2].xyz;\n"
    "    let v3 = sp.view_proj[3].xyz;\n"
    "    let clip_wp = sp.view_proj * vec4<f32>(wp, 1.0);\n"
    "    var slope = zf - zn;\n"
    "    if (sp.params2.y < 0.5) {\n"
    "        slope = scene_lin * scene_lin * (zf - zn) / max(zn * zf, 0.000001);\n"
    "    }\n"
    "    var occ = 0.0;\n"
    "    if (sp.params2.y > 0.5) {\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[0];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.2031250);\n"
    "        let sndc = vec3<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off));\n"
    "        let cw_ok = true;\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[1];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.3093750);\n"
    "        let sndc = vec3<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off));\n"
    "        let cw_ok = true;\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[2];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.4156250);\n"
    "        let sndc = vec3<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off));\n"
    "        let cw_ok = true;\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[3];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.5218750);\n"
    "        let sndc = vec3<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off));\n"
    "        let cw_ok = true;\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[4];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.6281250);\n"
    "        let sndc = vec3<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off));\n"
    "        let cw_ok = true;\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[5];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.7343750);\n"
    "        let sndc = vec3<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off));\n"
    "        let cw_ok = true;\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[6];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.8406250);\n"
    "        let sndc = vec3<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off));\n"
    "        let cw_ok = true;\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[7];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.9468750);\n"
    "        let sndc = vec3<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off));\n"
    "        let cw_ok = true;\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    } else {\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[0];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.2031250);\n"
    "        let clip = vec4<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off), clip_wp.w + dot(v3, off));\n"
    "        let cw_ok = clip.w > 0.00001;\n"
    "        let sndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[1];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.3093750);\n"
    "        let clip = vec4<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off), clip_wp.w + dot(v3, off));\n"
    "        let cw_ok = clip.w > 0.00001;\n"
    "        let sndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[2];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.4156250);\n"
    "        let clip = vec4<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off), clip_wp.w + dot(v3, off));\n"
    "        let cw_ok = clip.w > 0.00001;\n"
    "        let sndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[3];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.5218750);\n"
    "        let clip = vec4<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off), clip_wp.w + dot(v3, off));\n"
    "        let cw_ok = clip.w > 0.00001;\n"
    "        let sndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[4];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.6281250);\n"
    "        let clip = vec4<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off), clip_wp.w + dot(v3, off));\n"
    "        let cw_ok = clip.w > 0.00001;\n"
    "        let sndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[5];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.7343750);\n"
    "        let clip = vec4<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off), clip_wp.w + dot(v3, off));\n"
    "        let cw_ok = clip.w > 0.00001;\n"
    "        let sndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[6];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.8406250);\n"
    "        let clip = vec4<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off), clip_wp.w + dot(v3, off));\n"
    "        let cw_ok = clip.w > 0.00001;\n"
    "        let sndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    {\n"
    "        let sp3 = SSAO_SPIRAL[7];\n"
    "        let rx = sp3.x * cr - sp3.y * sr;\n"
    "        let ry = sp3.x * sr + sp3.y * cr;\n"
    "        let dir_w = tx * rx + ty * ry + n * sp3.z;\n"
    "        let off = dir_w * (radius * 0.9468750);\n"
    "        let clip = vec4<f32>(clip_wp.x + dot(v0, off), clip_wp.y + dot(v1, off), clip_wp.z + dot(v2, off), clip_wp.w + dot(v3, off));\n"
    "        let cw_ok = clip.w > 0.00001;\n"
    "        let sndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        let suv = vec2<f32>(sndc.x * 0.5 + 0.5, 0.5 - sndc.y * 0.5);\n"
    "        let scoord = clamp(vec2<i32>(floor(suv * fw)), vec2<i32>(0, 0), fw_i - vec2<i32>(1, 1));\n"
    "        let sdepth = textureLoad(depth_tex, scoord, 0);\n"
    "        let inb = cw_ok && sndc.z >= 0.0 && sndc.z <= 1.0 && suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sdepth < 1.0;\n"
    "        let dlt = (sndc.z - sdepth) * slope;\n"
    "        let wgt = clamp(1.0 - (dlt - bias) / (radius * 1.5), 0.0, 1.0);\n"
    "        occ = occ + select(0.0, wgt, inb && dlt > bias);\n"
    "    }\n"
    "    }\n"
    "    let ao = clamp(1.0 - (occ / 8.0) * max(sp.params.z, 0.0), 0.0, 1.0);\n"
    "    return vec4<f32>(ao, ao, ao, 1.0);\n"
    "}\n"
    "@fragment\n"
    "fn fs_ssao_blur(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let hw = i32(sp.params3.x);\n"
    "    let hh = i32(sp.params3.y);\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || coord.x >= hw || coord.y >= hh) {\n"
    "        return vec4<f32>(1.0, 1.0, 1.0, 1.0);\n"
    "    }\n"
    "    let cfd = textureLoad(depth_tex, ssao_full_of(coord), 0);\n"
    "    if (cfd >= 1.0) { return vec4<f32>(1.0, 1.0, 1.0, 1.0); }\n"
    "    let center_d = ssao_depth_linear(cfd);\n"
    "    let zn = sp.params.w;\n"
    "    let zf = sp.params2.x;\n"
    "    var slope = zf - zn;\n"
    "    if (sp.params2.y < 0.5) {\n"
    "        slope = center_d * center_d * (zf - zn) / max(zn * zf, 0.000001);\n"
    "    }\n"
    "    let radius = max(sp.params.x, 0.0001);\n"
    "    let sigma = max(radius * 0.15, 0.002);\n"
    "    var sum = textureLoad(src_tex, coord, 0).r * 2.0;\n"
    "    var wsum = 2.0;\n"
    "    let c1 = clamp(coord + vec2<i32>(1, 0), vec2<i32>(0, 0), vec2<i32>(hw - 1, hh - 1));\n"
    "    let c2 = clamp(coord + vec2<i32>(-1, 0), vec2<i32>(0, 0), vec2<i32>(hw - 1, hh - 1));\n"
    "    let c3 = clamp(coord + vec2<i32>(0, 1), vec2<i32>(0, 0), vec2<i32>(hw - 1, hh - 1));\n"
    "    let c4 = clamp(coord + vec2<i32>(0, -1), vec2<i32>(0, 0), vec2<i32>(hw - 1, hh - 1));\n"
    "    let f1 = textureLoad(depth_tex, ssao_full_of(c1), 0);\n"
    "    let f2 = textureLoad(depth_tex, ssao_full_of(c2), 0);\n"
    "    let f3 = textureLoad(depth_tex, ssao_full_of(c3), 0);\n"
    "    let f4 = textureLoad(depth_tex, ssao_full_of(c4), 0);\n"
    "    let x1 = abs(f1 - cfd) * slope / sigma;\n"
    "    let x2 = abs(f2 - cfd) * slope / sigma;\n"
    "    let x3 = abs(f3 - cfd) * slope / sigma;\n"
    "    let x4 = abs(f4 - cfd) * slope / sigma;\n"
    "    let w1 = select(0.0, 1.0 / (1.0 + x1 * x1), f1 < 1.0);\n"
    "    let w2 = select(0.0, 1.0 / (1.0 + x2 * x2), f2 < 1.0);\n"
    "    let w3 = select(0.0, 1.0 / (1.0 + x3 * x3), f3 < 1.0);\n"
    "    let w4 = select(0.0, 1.0 / (1.0 + x4 * x4), f4 < 1.0);\n"
    "    let a1 = textureLoad(src_tex, c1, 0).r;\n"
    "    let a2 = textureLoad(src_tex, c2, 0).r;\n"
    "    let a3 = textureLoad(src_tex, c3, 0).r;\n"
    "    let a4 = textureLoad(src_tex, c4, 0).r;\n"
    "    let ao = (sum + a1 * w1 + a2 * w2 + a3 * w3 + a4 * w4) / max(2.0 + w1 + w2 + w3 + w4, 0.0001);\n"
    "    return vec4<f32>(ao, ao, ao, 1.0);\n"
    "}\n";

// R8 — WGSL : composite étendu (bloom classique ou pyramide, ACES, étalonnage contraste/saturation/teintes ombres-hautes/vignette, dithering) + toutes les vues debug R3A/R4A.
static const char SANG_GPU_COMPOSITE_EXT_WGSL[] =
    "struct DefParams {\n"
    "    inv_view_proj: mat4x4<f32>,\n"
    "    eye: vec4<f32>,\n"
    "    ambient: vec4<f32>,\n"
    "    clear_color: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "};\n"
    "struct PostParams {\n"
    "    params: vec4<f32>,          // x contraste, y saturation, z vignette, w dither\n"
    "    shadows_tint: vec4<f32>,    // rgb, w grade\n"
    "    highlights_tint: vec4<f32>, // rgb, w pad\n"
    "    bloom: vec4<f32>,           // x intensité, y poids_a, z poids_b, w mode\n"
    "    fxaa: vec4<f32>,            // x seuil, y subpix, z actif, w pad\n"
    "    dither: vec4<f32>,          // x force\n"
    "    dims: vec4<f32>,            // x w, y h, z 1/w, w 1/h\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> def: DefParams;\n"
    "@group(1) @binding(0) var hdr_color: texture_2d<f32>;\n"
    "@group(1) @binding(1) var gb0: texture_2d<f32>;\n"
    "@group(1) @binding(2) var gb1: texture_2d<f32>;\n"
    "@group(1) @binding(3) var gb2: texture_2d<f32>;\n"
    "@group(1) @binding(4) var gb_depth: texture_depth_2d;\n"
    "@group(3) @binding(0) var<uniform> post: PostParams;\n"
    "@group(3) @binding(1) var bloom_a: texture_2d<f32>;\n"
    "@group(3) @binding(2) var bloom_b: texture_2d<f32>;\n"
    "@group(3) @binding(3) var bloom_samp: sampler;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "fn clamp01(x: f32) -> f32 {\n"
    "    return clamp(x, 0.0, 1.0);\n"
    "}\n"
    "fn aces_fit(x_in: f32) -> f32 {\n"
    "    let x = max(x_in, 0.0);\n"
    "    let num = x * (2.51 * x + 0.03);\n"
    "    let den = x * (2.43 * x + 0.59) + 0.14;\n"
    "    return clamp01(num / den);\n"
    "}\n"
    "fn post_hash12(p: vec2<f32>) -> f32 {\n"
    "    let q = fract(p * vec2<f32>(0.1031, 0.1030));\n"
    "    let a = fract(q.x * 12.9898 + q.y * 78.233);\n"
    "    let b = fract(q.y * 39.346 + q.x * 11.135);\n"
    "    return fract(a * 13.17 + b * 7.91);\n"
    "}\n"
    "fn post_lin_to_srgb(x_in: f32) -> f32 {\n"
    "    let x = clamp(x_in, 0.0, 1.0);\n"
    "    if (x <= 0.0031308) { return x * 12.92; }\n"
    "    return 1.055 * pow(x, 0.4166667) - 0.055;\n"
    "}\n"
    "fn post_srgb_to_lin(x_in: f32) -> f32 {\n"
    "    let x = clamp(x_in, 0.0, 1.0);\n"
    "    if (x <= 0.04045) { return x / 12.92; }\n"
    "    return pow((x + 0.055) / 1.055, 2.4);\n"
    "}\n"
    "fn post_dither(c: vec3<f32>, pixel: vec2<f32>, strength: f32) -> vec3<f32> {\n"
    "    let n1 = post_hash12(pixel);\n"
    "    let n2 = post_hash12(pixel + vec2<f32>(17.0, 31.0));\n"
    "    let d = (n1 + n2 - 1.0) * (0.5 / 255.0) * max(strength, 0.0);\n"
    "    let sr = clamp(post_lin_to_srgb(c.r) + d, 0.0, 1.0);\n"
    "    let sg = clamp(post_lin_to_srgb(c.g) + d, 0.0, 1.0);\n"
    "    let sb = clamp(post_lin_to_srgb(c.b) + d, 0.0, 1.0);\n"
    "    return vec3<f32>(post_srgb_to_lin(sr), post_srgb_to_lin(sg), post_srgb_to_lin(sb));\n"
    "}\n"
    "@fragment\n"
    "fn fs_composite_ext(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(def.params2.x), i32(def.params2.y));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || coord.x >= dims.x || coord.y >= dims.y) {\n"
    "        return vec4<f32>(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    let debug_view = u32(def.params.z);\n"
    "    if (debug_view == 1u) {\n"
    "        let g0 = textureLoad(gb0, coord, 0);\n"
    "        return vec4<f32>(g0.xyz * 0.5 + vec3<f32>(0.5), 1.0);\n"
    "    }\n"
    "    if (debug_view == 2u) {\n"
    "        let g1 = textureLoad(gb1, coord, 0);\n"
    "        return vec4<f32>(g1.rgb, 1.0);\n"
    "    }\n"
    "    if (debug_view == 3u) {\n"
    "        let z = textureLoad(gb_depth, coord, 0);\n"
    "        let n = def.params2.z;\n"
    "        let f = def.params2.w;\n"
    "        let lin = (n * f) / max(f - z * (f - n), 1e-6);\n"
    "        return vec4<f32>(vec3<f32>(clamp01(lin / f)), 1.0);\n"
    "    }\n"
    "    if (debug_view == 7u) {\n"
    "        let z = textureLoad(gb_depth, coord, 0);\n"
    "        let n = def.params2.z;\n"
    "        let f = def.params2.w;\n"
    "        let lin = n + z * (f - n);\n"
    "        return vec4<f32>(vec3<f32>(clamp01(lin / f)), 1.0);\n"
    "    }\n"
    "    if (debug_view == 4u) {\n"
    "        let g2 = textureLoad(gb2, coord, 0);\n"
    "        return vec4<f32>(g2.rgb * 0.25, 1.0);\n"
    "    }\n"
    "    if (debug_view == 5u) {\n"
    "        let g1 = textureLoad(gb1, coord, 0);\n"
    "        return vec4<f32>(vec3<f32>(g1.a), 1.0);\n"
    "    }\n"
    "    if (debug_view == 6u) {\n"
    "        let g0 = textureLoad(gb0, coord, 0);\n"
    "        return vec4<f32>(vec3<f32>(g0.a), 1.0);\n"
    "    }\n"
    "    if (debug_view == 8u) {\n"
    "        if (sh.params.w < 0.5) { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }\n"
    "        let size = sh.params2.w;\n"
    "        let suv = vec2<f32>(fc.x / def.params2.x, fc.y / def.params2.y);\n"
    "        let scoord = vec2<i32>(i32(suv.x * size), i32(suv.y * size));\n"
    "        let d = textureLoad(shadow_map, scoord, 0);\n"
    "        let sn = sh.params2.x;\n"
    "        let sf = sh.params2.y;\n"
    "        let lin = sn + d * (sf - sn);\n"
    "        return vec4<f32>(vec3<f32>(clamp01(lin / sf)), 1.0);\n"
    "    }\n"
    "    if (debug_view == 9u) {\n"
    "        if (sh.params.w < 0.5) { return vec4<f32>(1.0, 1.0, 1.0, 1.0); }\n"
    "        let g0 = textureLoad(gb0, coord, 0);\n"
    "        let depth = textureLoad(gb_depth, coord, 0);\n"
    "        if (depth >= 1.0) { return vec4<f32>(1.0, 1.0, 1.0, 1.0); }\n"
    "        let uv = vec2<f32>(fc.x / def.params2.x, fc.y / def.params2.y);\n"
    "        let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);\n"
    "        let wp4 = def.inv_view_proj * ndc;\n"
    "        let wp = wp4.xyz / wp4.w;\n"
    "        let vis = shadow_visibility(wp, shadow_norm(g0.xyz));\n"
    "        return vec4<f32>(vec3<f32>(vis), 1.0);\n"
    "    }\n"
    "    let hdr = textureLoad(hdr_color, coord, 0);\n"
    "    var col = hdr.rgb;\n"
    "    let full = vec2<f32>(post.dims.x, post.dims.y);\n"
    "    let uv = fc.xy / full;\n"
    "    if (post.bloom.w > 0.5) {\n"
    "        if (post.bloom.w > 1.5) {\n"
    "            let g = textureSampleLevel(bloom_a, bloom_samp, uv, 0.0).rgb;\n"
    "            col = col + g * post.bloom.x;\n"
    "        } else {\n"
    "            let hw = max(i32(post.dims.x) / 2, 1);\n"
    "            let hh = max(i32(post.dims.y) / 2, 1);\n"
    "            let qw = max(i32(post.dims.x) / 4, 1);\n"
    "            let qh = max(i32(post.dims.y) / 4, 1);\n"
    "            let hcoord = clamp(vec2<i32>(floor(uv * vec2<f32>(f32(hw), f32(hh)))),\n"
    "                               vec2<i32>(0, 0), vec2<i32>(hw - 1, hh - 1));\n"
    "            let qcoord = clamp(vec2<i32>(floor(uv * vec2<f32>(f32(qw), f32(qh)))),\n"
    "                               vec2<i32>(0, 0), vec2<i32>(qw - 1, qh - 1));\n"
    "            let glow = textureLoad(bloom_a, hcoord, 0).rgb * post.bloom.y\n"
    "                     + textureLoad(bloom_b, qcoord, 0).rgb * post.bloom.z;\n"
    "            col = col + glow * post.bloom.x;\n"
    "        }\n"
    "    }\n"
    "    let exposed = col * def.params.x;\n"
    "    var ldr = vec3<f32>(aces_fit(exposed.r), aces_fit(exposed.g), aces_fit(exposed.b));\n"
    "    if (post.shadows_tint.w > 0.5) {\n"
    "        ldr = (ldr - vec3<f32>(0.5)) * post.params.x + vec3<f32>(0.5);\n"
    "        let luma = dot(ldr, vec3<f32>(0.2126, 0.7152, 0.0722));\n"
    "        ldr = mix(vec3<f32>(luma), ldr, post.params.y);\n"
    "        let l2 = clamp(dot(ldr, vec3<f32>(0.2126, 0.7152, 0.0722)), 0.0, 1.0);\n"
    "        let ws = (1.0 - l2) * (1.0 - l2);\n"
    "        let wh = l2 * l2;\n"
    "        ldr = ldr + post.shadows_tint.rgb * ws + post.highlights_tint.rgb * wh;\n"
    "        if (post.params.z > 0.0) {\n"
    "            let d2 = length(uv - vec2<f32>(0.5, 0.5)) * 1.41421356;\n"
    "            let vg = 1.0 - clamp(post.params.z, 0.0, 1.0) * smoothstep(0.35, 1.0, d2);\n"
    "            ldr = ldr * max(vg, 0.0);\n"
    "        }\n"
    "        ldr = clamp(ldr, vec3<f32>(0.0), vec3<f32>(1.0));\n"
    "    }\n"
    "    if (post.params.w > 0.5 && post.fxaa.z < 0.5) {\n"
    "        ldr = post_dither(ldr, fc.xy, post.dither.x);\n"
    "    }\n"
    "    return vec4<f32>(ldr, 1.0);\n"
    "}\n";

// R8 — WGSL : FXAA (luma sqrt, 5 taps + recherche directionnelle + mélange subpix) + dithering final.
static const char SANG_GPU_FXAA_WGSL[] =
    "struct PostParams {\n"
    "    params: vec4<f32>,\n"
    "    shadows_tint: vec4<f32>,\n"
    "    highlights_tint: vec4<f32>,\n"
    "    bloom: vec4<f32>,\n"
    "    fxaa: vec4<f32>,\n"
    "    dither: vec4<f32>,\n"
    "    dims: vec4<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> post: PostParams;\n"
    "@group(1) @binding(0) var ldr_tex: texture_2d<f32>;\n"
    "@group(1) @binding(1) var ldr_samp: sampler;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "fn post_hash12(p: vec2<f32>) -> f32 {\n"
    "    let q = fract(p * vec2<f32>(0.1031, 0.1030));\n"
    "    let a = fract(q.x * 12.9898 + q.y * 78.233);\n"
    "    let b = fract(q.y * 39.346 + q.x * 11.135);\n"
    "    return fract(a * 13.17 + b * 7.91);\n"
    "}\n"
    "fn post_lin_to_srgb(x_in: f32) -> f32 {\n"
    "    let x = clamp(x_in, 0.0, 1.0);\n"
    "    if (x <= 0.0031308) { return x * 12.92; }\n"
    "    return 1.055 * pow(x, 0.4166667) - 0.055;\n"
    "}\n"
    "fn post_srgb_to_lin(x_in: f32) -> f32 {\n"
    "    let x = clamp(x_in, 0.0, 1.0);\n"
    "    if (x <= 0.04045) { return x / 12.92; }\n"
    "    return pow((x + 0.055) / 1.055, 2.4);\n"
    "}\n"
    "fn post_dither(c: vec3<f32>, pixel: vec2<f32>, strength: f32) -> vec3<f32> {\n"
    "    let n1 = post_hash12(pixel);\n"
    "    let n2 = post_hash12(pixel + vec2<f32>(17.0, 31.0));\n"
    "    let d = (n1 + n2 - 1.0) * (0.5 / 255.0) * max(strength, 0.0);\n"
    "    let sr = clamp(post_lin_to_srgb(c.r) + d, 0.0, 1.0);\n"
    "    let sg = clamp(post_lin_to_srgb(c.g) + d, 0.0, 1.0);\n"
    "    let sb = clamp(post_lin_to_srgb(c.b) + d, 0.0, 1.0);\n"
    "    return vec3<f32>(post_srgb_to_lin(sr), post_srgb_to_lin(sg), post_srgb_to_lin(sb));\n"
    "}\n"
    "fn fxaa_luma(c: vec3<f32>) -> f32 {\n"
    "    let s = vec3<f32>(sqrt(max(c.r, 0.0)), sqrt(max(c.g, 0.0)), sqrt(max(c.b, 0.0)));\n"
    "    return dot(s, vec3<f32>(0.299, 0.587, 0.114));\n"
    "}\n"
    "@fragment\n"
    "fn fs_fxaa(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || f32(coord.x) >= post.dims.x || f32(coord.y) >= post.dims.y) {\n"
    "        return vec4<f32>(0.0, 0.0, 0.0, 1.0);\n"
    "    }\n"
    "    let inv = vec2<f32>(post.dims.z, post.dims.w);\n"
    "    let uv = fc.xy * inv;\n"
    "    let rgbM = textureSampleLevel(ldr_tex, ldr_samp, uv, 0.0).rgb;\n"
    "    let lumaM = fxaa_luma(rgbM);\n"
    "    let rgbNW = textureSampleLevel(ldr_tex, ldr_samp, uv + vec2<f32>(-1.0, -1.0) * inv, 0.0).rgb;\n"
    "    let rgbNE = textureSampleLevel(ldr_tex, ldr_samp, uv + vec2<f32>(1.0, -1.0) * inv, 0.0).rgb;\n"
    "    let rgbSW = textureSampleLevel(ldr_tex, ldr_samp, uv + vec2<f32>(-1.0, 1.0) * inv, 0.0).rgb;\n"
    "    let rgbSE = textureSampleLevel(ldr_tex, ldr_samp, uv + vec2<f32>(1.0, 1.0) * inv, 0.0).rgb;\n"
    "    let lumaNW = fxaa_luma(rgbNW);\n"
    "    let lumaNE = fxaa_luma(rgbNE);\n"
    "    let lumaSW = fxaa_luma(rgbSW);\n"
    "    let lumaSE = fxaa_luma(rgbSE);\n"
    "    let lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));\n"
    "    let lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));\n"
    "    var col = rgbM;\n"
    "    let edge_th = max(post.fxaa.x, 0.0001);\n"
    "    if ((lumaMax - lumaMin) >= edge_th) {\n"
    "        let dir0 = vec2<f32>(\n"
    "            -((lumaNW + lumaNE) - (lumaSW + lumaSE)),\n"
    "            (lumaNW + lumaSW) - (lumaNE + lumaSE),\n"
    "        );\n"
    "        let dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 * 0.125), 0.0078125);\n"
    "        let rcp = 1.0 / (min(abs(dir0.x), abs(dir0.y)) + dirReduce);\n"
    "        let dir = clamp(dir0 * rcp, vec2<f32>(-8.0, -8.0), vec2<f32>(8.0, 8.0)) * inv;\n"
    "        let rgbA = 0.5 * (\n"
    "            textureSampleLevel(ldr_tex, ldr_samp, uv + dir * (1.0 / 3.0 - 0.5), 0.0).rgb +\n"
    "            textureSampleLevel(ldr_tex, ldr_samp, uv + dir * (2.0 / 3.0 - 0.5), 0.0).rgb\n"
    "        );\n"
    "        let rgbB = rgbA * 0.5 + 0.25 * (\n"
    "            textureSampleLevel(ldr_tex, ldr_samp, uv + dir * -0.5, 0.0).rgb +\n"
    "            textureSampleLevel(ldr_tex, ldr_samp, uv + dir * 0.5, 0.0).rgb\n"
    "        );\n"
    "        let lumaB = fxaa_luma(rgbB);\n"
    "        if (lumaB < lumaMin || lumaB > lumaMax) { col = rgbA; } else { col = rgbB; }\n"
    "        let sp = clamp(post.fxaa.y, 0.0, 1.0);\n"
    "        if (sp > 0.0) {\n"
    "            let avg = (rgbNW + rgbNE + rgbSW + rgbSE + rgbM) * 0.2;\n"
    "            col = mix(col, avg, sp * 0.35);\n"
    "        }\n"
    "    }\n"
    "    if (post.params.w > 0.5) {\n"
    "        col = post_dither(col, fc.xy, post.dither.x);\n"
    "    }\n"
    "    return vec4<f32>(col, 1.0);\n"
    "}\n";

// R8 — WGSL : bloom pyramide 5 niveaux — prefilter/downsample 13 taps + upsample tent 3×3 additif (sampler linéaire fourni, format RGBA16Float filtrable).
static const char SANG_GPU_BLOOM_PYR_WGSL[] =
    "struct BloomPyr {\n"
    "    params: vec4<f32>, // x threshold, y knee, z radius, w pad\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> bp: BloomPyr;\n"
    "@group(1) @binding(0) var src_tex: texture_2d<f32>;\n"
    "@group(1) @binding(1) var base_tex: texture_2d<f32>;\n"
    "@group(1) @binding(2) var lin_samp: sampler;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "fn bp_soft_knee(b_in: f32, threshold: f32, knee_in: f32) -> f32 {\n"
    "    let b = max(b_in, 0.0);\n"
    "    let knee = max(knee_in, 0.0);\n"
    "    var soft = clamp(b - threshold + knee, 0.0, 2.0 * knee);\n"
    "    soft = soft * soft / (4.0 * knee + 0.00001);\n"
    "    let contrib = max(soft, b - threshold) / max(b, 0.0001);\n"
    "    return clamp(contrib, 0.0, 1.0);\n"
    "}\n"
    "fn bp_bright(c: vec3<f32>, threshold: f32, knee: f32) -> vec3<f32> {\n"
    "    let b = max(c.r, max(c.g, c.b));\n"
    "    return c * bp_soft_knee(b, threshold, knee);\n"
    "}\n"
    "fn bp_tap(uv: vec2<f32>) -> vec3<f32> {\n"
    "    return textureSampleLevel(src_tex, lin_samp, uv, 0.0).rgb;\n"
    "}\n"
    "fn bp_down13(uv: vec2<f32>, t: vec2<f32>) -> vec3<f32> {\n"
    "    let A = bp_tap(uv + vec2<f32>(-2.0, -2.0) * t);\n"
    "    let B = bp_tap(uv + vec2<f32>(0.0, -2.0) * t);\n"
    "    let C = bp_tap(uv + vec2<f32>(2.0, -2.0) * t);\n"
    "    let D = bp_tap(uv + vec2<f32>(-2.0, 0.0) * t);\n"
    "    let E = bp_tap(uv);\n"
    "    let F = bp_tap(uv + vec2<f32>(2.0, 0.0) * t);\n"
    "    let G = bp_tap(uv + vec2<f32>(-2.0, 2.0) * t);\n"
    "    let H = bp_tap(uv + vec2<f32>(0.0, 2.0) * t);\n"
    "    let I = bp_tap(uv + vec2<f32>(2.0, 2.0) * t);\n"
    "    let J = bp_tap(uv + vec2<f32>(-1.0, -1.0) * t);\n"
    "    let K = bp_tap(uv + vec2<f32>(1.0, -1.0) * t);\n"
    "    let L = bp_tap(uv + vec2<f32>(-1.0, 1.0) * t);\n"
    "    let M = bp_tap(uv + vec2<f32>(1.0, 1.0) * t);\n"
    "    return E * 0.125 + (A + C + G + I) * 0.03125 + (B + D + F + H) * 0.0625 + (J + K + L + M) * 0.125;\n"
    "}\n"
    "@fragment\n"
    "fn fs_prefilter(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let src_dims = vec2<f32>(textureDimensions(src_tex, 0));\n"
    "    let dst_dims = max(floor(src_dims * 0.5), vec2<f32>(1.0, 1.0));\n"
    "    let uv = fc.xy / dst_dims;\n"
    "    let t = (vec2<f32>(1.0, 1.0) / src_dims) * max(bp.params.z, 0.01);\n"
    "    let col = bp_down13(uv, t);\n"
    "    return vec4<f32>(bp_bright(col, bp.params.x, bp.params.y), 1.0);\n"
    "}\n"
    "@fragment\n"
    "fn fs_down(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let src_dims = vec2<f32>(textureDimensions(src_tex, 0));\n"
    "    let dst_dims = max(floor(src_dims * 0.5), vec2<f32>(1.0, 1.0));\n"
    "    let uv = fc.xy / dst_dims;\n"
    "    let t = (vec2<f32>(1.0, 1.0) / src_dims) * max(bp.params.z, 0.01);\n"
    "    return vec4<f32>(bp_down13(uv, t), 1.0);\n"
    "}\n"
    "@fragment\n"
    "fn fs_up(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dst_dims = vec2<f32>(textureDimensions(base_tex, 0));\n"
    "    let src_dims = vec2<f32>(textureDimensions(src_tex, 0));\n"
    "    let uv = fc.xy / dst_dims;\n"
    "    let rad = max(bp.params.z, 0.01);\n"
    "    let t = (vec2<f32>(1.0, 1.0) / src_dims) * rad;\n"
    "    var g = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    if (abs(rad - 1.0) < 0.001) {\n"
    "        let h = t * 0.5;\n"
    "        let c00 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(-h.x, -h.y), 0.0).rgb;\n"
    "        let c10 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(h.x, -h.y), 0.0).rgb;\n"
    "        let c01 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(-h.x, h.y), 0.0).rgb;\n"
    "        let c11 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(h.x, h.y), 0.0).rgb;\n"
    "        g = (c00 + c10 + c01 + c11) * 0.25;\n"
    "    } else {\n"
    "        let c00 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(-t.x, -t.y), 0.0).rgb;\n"
    "        let c10 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(0.0, -t.y), 0.0).rgb;\n"
    "        let c20 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(t.x, -t.y), 0.0).rgb;\n"
    "        let c01 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(-t.x, 0.0), 0.0).rgb;\n"
    "        let c11 = textureSampleLevel(src_tex, lin_samp, uv, 0.0).rgb;\n"
    "        let c21 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(t.x, 0.0), 0.0).rgb;\n"
    "        let c02 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(-t.x, t.y), 0.0).rgb;\n"
    "        let c12 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(0.0, t.y), 0.0).rgb;\n"
    "        let c22 = textureSampleLevel(src_tex, lin_samp, uv + vec2<f32>(t.x, t.y), 0.0).rgb;\n"
    "        g = (c00 + c20 + c02 + c22 + 2.0 * (c10 + c01 + c21 + c12) + 4.0 * c11) / 16.0;\n"
    "    }\n"
    "    let base = textureSampleLevel(base_tex, lin_samp, uv, 0.0).rgb;\n"
    "    return vec4<f32>(base + g, 1.0);\n"
    "}\n";

// R9 — WGSL : uniforme de découpe d'occlusion (176 o, miroir SangGpuCutoutParams).
static const char SANG_GPU_CUTOUT_TYPES_WGSL[] =
    "struct CutoutParams {\n"
    "    focus: vec4<f32>,   // xyz point focal monde, w enabled\n"
    "    params: vec4<f32>,  // x radius_px, y softness_px, z viewport_w, w viewport_h\n"
    "    params2: vec4<f32>, // x enabled (0/1), y,z,w pad\n"
    "    mask: array<vec4<u32>, 8>,\n"
    "};\n";

static const char SANG_GPU_CUTOUT_BIND_G2_WGSL[] =
    "@group(2) @binding(0) var<uniform> cut: CutoutParams;\n";

static const char SANG_GPU_CUTOUT_BIND_G3_WGSL[] =
    "@group(3) @binding(0) var<uniform> cut: CutoutParams;\n";

// R9 — WGSL : tramage ordonné Bayer 4x4 + découpe des fragments statiques R1 entre caméra et point focal dans un rayon écran (mode projection quelconque via view_proj).
static const char SANG_GPU_CUTOUT_FN_WGSL[] =
    "fn fx_cut_sstep(e0: f32, e1: f32, x: f32) -> f32 {\n"
    "    let d = e1 - e0;\n"
    "    if (abs(d) <= 0.000001) {\n"
    "        if (x >= e1) { return 1.0; }\n"
    "        return 0.0;\n"
    "    }\n"
    "    let t = clamp((x - e0) / d, 0.0, 1.0);\n"
    "    return t * t * (3.0 - 2.0 * t);\n"
    "}\n"
    "const FX_BAYER = array<f32, 16>(\n"
    "    0.5 / 16.0, 8.5 / 16.0, 2.5 / 16.0, 10.5 / 16.0,\n"
    "    12.5 / 16.0, 4.5 / 16.0, 14.5 / 16.0, 6.5 / 16.0,\n"
    "    3.5 / 16.0, 11.5 / 16.0, 1.5 / 16.0, 9.5 / 16.0,\n"
    "    15.5 / 16.0, 7.5 / 16.0, 13.5 / 16.0, 5.5 / 16.0);\n"
    "fn fx_bayer_threshold(x: i32, y: i32) -> f32 {\n"
    "    let ux = u32(x) & 3u;\n"
    "    let uy = u32(y) & 3u;\n"
    "    return FX_BAYER[uy * 4u + ux];\n"
    "}\n"
    "fn fx_cutout_threshold(p: vec2<f32>) -> f32 {\n"
    "    let v = fract(0.06711056 * p.x + 0.00583715 * p.y);\n"
    "    return fract(52.9829189 * v);\n"
    "}\n"
    "fn fx_cutout_word(mi: u32) -> u32 {\n"
    "    let wi = mi >> 5u;\n"
    "    let v = cut.mask[wi >> 2u];\n"
    "    let k = wi & 3u;\n"
    "    if (k == 0u) { return v.x; }\n"
    "    if (k == 1u) { return v.y; }\n"
    "    if (k == 2u) { return v.z; }\n"
    "    return v.w;\n"
    "}\n"
    "fn fx_cutout_maybe_discard(wp: vec3<f32>, mat_ix: u32) {\n"
    "    if (cut.params2.x < 0.5) { return; }\n"
    "    let mi = min(mat_ix, 1023u);\n"
    "    let word = fx_cutout_word(mi);\n"
    "    if (((word >> (mi & 31u)) & 1u) == 0u) { return; }\n"
    "    let clip_f = frame.view_proj * vec4<f32>(wp, 1.0);\n"
    "    let clip_c = frame.view_proj * vec4<f32>(cut.focus.xyz, 1.0);\n"
    "    if (clip_f.w <= 0.00001 || clip_c.w <= 0.00001) { return; }\n"
    "    let ndc_f = clip_f.xy / clip_f.w;\n"
    "    let ndc_c = clip_c.xy / clip_c.w;\n"
    "    let zf = clip_f.z / clip_f.w;\n"
    "    let zc = clip_c.z / clip_c.w;\n"
    "    if (!(zf < zc - 0.0001)) { return; }\n"
    "    let vw = vec2<f32>(cut.params.z, cut.params.w);\n"
    "    let pf = vec2<f32>((ndc_f.x * 0.5 + 0.5) * vw.x, (0.5 - ndc_f.y * 0.5) * vw.y);\n"
    "    let pc = vec2<f32>((ndc_c.x * 0.5 + 0.5) * vw.x, (0.5 - ndc_c.y * 0.5) * vw.y);\n"
    "    let dist = length(pf - pc);\n"
    "    let radius = max(cut.params.x, 0.0);\n"
    "    var cov = 0.0;\n"
    "    if (radius > 0.0) {\n"
    "        if (cut.params.y <= 0.0001) {\n"
    "            if (dist <= radius) { cov = 1.0; }\n"
    "        } else {\n"
    "            let soft = clamp(cut.params.y, 0.0, radius);\n"
    "            cov = 1.0 - fx_cut_sstep(max(radius - soft, 0.0), radius, dist);\n"
    "        }\n"
    "    }\n"
    "    // Base des murs conservee dans la bulle : pas d'interieur vide.\n"
    "    cov = cov * fx_cut_sstep(0.30, 0.95, wp.y);\n"
    "    if (cov <= 0.0) { return; }\n"
    "    if (fx_cutout_threshold(vec2<f32>(floor(pf.x), floor(pf.y))) < cov) { discard; }\n"
    "}\n";

static const char SANG_GPU_R2_CUTOUT_FS_WGSL[] =
    "@fragment\n"
    "fn fs_gbuffer_cutout_skin(in: FIn) -> GOut {\n"
    "    if (cut.params2.x >= 0.5) {\n"
    "        let clip_f = frame.view_proj * vec4<f32>(in.world_pos, 1.0);\n"
    "        let clip_c = frame.view_proj * vec4<f32>(cut.focus.xyz, 1.0);\n"
    "        if (clip_f.w > 0.00001 && clip_c.w > 0.00001) {\n"
    "            let ndc_f = clip_f.xy / clip_f.w;\n"
    "            let ndc_c = clip_c.xy / clip_c.w;\n"
    "            let zf = clip_f.z / clip_f.w;\n"
    "            let zc = clip_c.z / clip_c.w;\n"
    "            if (zf < zc - 0.0001) {\n"
    "                let vw = vec2<f32>(cut.params.z, cut.params.w);\n"
    "                let pf = vec2<f32>((ndc_f.x * 0.5 + 0.5) * vw.x, (0.5 - ndc_f.y * 0.5) * vw.y);\n"
    "                let pc = vec2<f32>((ndc_c.x * 0.5 + 0.5) * vw.x, (0.5 - ndc_c.y * 0.5) * vw.y);\n"
    "                let dist = length(pf - pc);\n"
    "                let radius = max(cut.params.x, 0.0);\n"
    "                var cov = 0.0;\n"
    "                if (radius > 0.0) {\n"
    "                    if (cut.params.y <= 0.0001) { if (dist <= radius) { cov = 1.0; } }\n"
    "                    else { let soft = clamp(cut.params.y, 0.0, radius); cov = 1.0 - fx_cut_sstep(max(radius - soft, 0.0), radius, dist); }\n"
    "                }\n"
    "                if (cov > 0.0 && fx_cutout_threshold(vec2<f32>(floor(pf.x), floor(pf.y))) < cov) { discard; }\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    if ((m.flags & 1u) == 0u && !in.front) { discard; }\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let base = m.base_color * in.tint;\n"
    "    let emis = m.emissive * in.tint;\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(n, clamp(m.roughness, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(base.rgb, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(emis.rgb, f32(m.flags));\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_R1_CUTOUT_FS_WGSL[] =
    "struct GOut {\n"
    "    @location(0) g0: vec4<f32>,\n"
    "    @location(1) g1: vec4<f32>,\n"
    "    @location(2) g2: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_gbuffer_cutout(in: FIn) -> GOut {\n"
    "    fx_cutout_maybe_discard(in.world_pos, in.mat_ix);\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let surf = env_apply_detail(in.world_pos, n, m.base_color.rgb, clamp(m.roughness, 0.0, 1.0));\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(surf.n, clamp(surf.rough, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(surf.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_R1_CUTOUT_TEX_FS_WGSL[] =
    "struct GOut {\n"
    "    @location(0) g0: vec4<f32>,\n"
    "    @location(1) g1: vec4<f32>,\n"
    "    @location(2) g2: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_gbuffer_cutout_tex(in: FIn) -> GOut {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    fx_cutout_maybe_discard(in.world_pos, in.mat_ix);\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let tex = sample_base_color(in.mat_ix, in.uv, dx, dy);\n"
    "    let base = m.base_color.rgb * tex;\n"
    "    let surf = env_apply_detail(in.world_pos, n, base, clamp(m.roughness, 0.0, 1.0));\n"
    "    var out: GOut;\n"
    "    out.g0 = vec4<f32>(surf.n, clamp(surf.rough, 0.0, 1.0));\n"
    "    out.g1 = vec4<f32>(surf.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

// R9 — WGSL : particules procédurales (7 formes), rubans, décalques au sol (5 formes), silhouette de repli ; depth test sans écriture + soft fade via depth G-buffer, modes additif/prémultiplié via pipelines séparés.
static const char SANG_GPU_FX_WGSL[] =
    "struct FxSprite {\n"
    "    pos: vec4<f32>,   // xyz position monde, w seed\n"
    "    size: vec4<f32>,  // x half_w, y half_h, z rotation, w shape\n"
    "    color: vec4<f32>, // rgb HDR, w alpha\n"
    "    dir: vec4<f32>,   // xyz direction, w orientation (0 billboard,1 ground,2 dir)\n"
    "};\n"
    "struct FxRibbonSeg {\n"
    "    p0: vec4<f32>,\n"
    "    p1: vec4<f32>,\n"
    "    alpha_seed: vec4<f32>,\n"
    "    color: vec4<f32>,\n"
    "};\n"
    "struct FxDecal {\n"
    "    pos_seed: vec4<f32>,\n"
    "    size: vec4<f32>,   // half_w, half_h, rotation, shape\n"
    "    color: vec4<f32>,  // rgb, alpha\n"
    "    params: vec4<f32>, // fill\n"
    "};\n"
    "struct FxFrame {\n"
    "    view_proj: mat4x4<f32>,\n"
    "    eye: vec4<f32>,\n"
    "    view_dir: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "    params2: vec4<f32>,\n"
    "    sil_pos: vec4<f32>,\n"
    "    sil_params: vec4<f32>,\n"
    "    sil_color: vec4<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> fx: FxFrame;\n"
    "@group(0) @binding(1) var scene_depth: texture_depth_2d;\n"
    "@group(0) @binding(2) var<storage, read> sprites_a: array<FxSprite>;\n"
    "@group(0) @binding(3) var<storage, read> sprites_p: array<FxSprite>;\n"
    "@group(0) @binding(4) var<storage, read> ribbons_a: array<FxRibbonSeg>;\n"
    "@group(0) @binding(5) var<storage, read> ribbons_p: array<FxRibbonSeg>;\n"
    "@group(0) @binding(6) var<storage, read> decals_a: array<FxDecal>;\n"
    "@group(0) @binding(7) var<storage, read> decals_p: array<FxDecal>;\n"
    "const FX_QUAD = array<vec2<f32>, 6>(\n"
    "    vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, -1.0), vec2<f32>(1.0, 1.0),\n"
    "    vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, 1.0), vec2<f32>(-1.0, 1.0));\n"
    "fn fx_norm(v: vec3<f32>) -> vec3<f32> {\n"
    "    let l = length(v);\n"
    "    if (l > 0.0) { return v / l; }\n"
    "    return vec3<f32>(0.0, 0.0, 0.0);\n"
    "}\n"
    "fn fx_sat(x: f32) -> f32 {\n"
    "    return clamp(x, 0.0, 1.0);\n"
    "}\n"
    "fn fx_smoothstep(e0: f32, e1: f32, x: f32) -> f32 {\n"
    "    let d = e1 - e0;\n"
    "    if (abs(d) <= 0.000001) {\n"
    "        if (x >= e1) { return 1.0; }\n"
    "        return 0.0;\n"
    "    }\n"
    "    let t = fx_sat((x - e0) / d);\n"
    "    return t * t * (3.0 - 2.0 * t);\n"
    "}\n"
    "fn fx_mixf(a: f32, b: f32, t: f32) -> f32 { return a + (b - a) * t; }\n"
    "fn fx_hash2(px: f32, py: f32) -> f32 {\n"
    "    let qx = fract(px * 0.1031);\n"
    "    let qy = fract(py * 0.1030);\n"
    "    return fract((qx + qy * 0.37) * (qx * 0.71 + qy) * 57.31);\n"
    "}\n"
    "fn fx_noise2(px: f32, py: f32) -> f32 {\n"
    "    let ix = floor(px);\n"
    "    let iy = floor(py);\n"
    "    let fxv = px - ix;\n"
    "    let fyv = py - iy;\n"
    "    let ux = fxv * fxv * (3.0 - 2.0 * fxv);\n"
    "    let uy = fyv * fyv * (3.0 - 2.0 * fyv);\n"
    "    let a = fx_hash2(ix, iy);\n"
    "    let b = fx_hash2(ix + 1.0, iy);\n"
    "    let c = fx_hash2(ix, iy + 1.0);\n"
    "    let d = fx_hash2(ix + 1.0, iy + 1.0);\n"
    "    return fx_mixf(fx_mixf(a, b, ux), fx_mixf(c, d, ux), uy);\n"
    "}\n"
    "fn fx_noise1(px: f32, salt: f32) -> f32 {\n"
    "    let ix = floor(px);\n"
    "    let t = px - ix;\n"
    "    let u = t * t * (3.0 - 2.0 * t);\n"
    "    let a = fx_hash2(ix, salt);\n"
    "    let b = fx_hash2(ix + 1.0, salt);\n"
    "    return fx_mixf(a, b, u);\n"
    "}\n"
    "fn fx_fbm2(px: f32, py: f32) -> f32 {\n"
    "    let n0 = fx_noise2(px, py);\n"
    "    let n1 = fx_noise2(px * 2.03 + 11.3, py * 2.03 + 5.7);\n"
    "    return 0.65 * n0 + 0.35 * n1;\n"
    "}\n"
    "fn fx_shape_alpha(shape: u32, u: f32, v: f32, seed: f32) -> f32 {\n"
    "    if (shape == 0u) {\n"
    "        let r = sqrt(u * u + v * v);\n"
    "        if (r >= 1.0) { return 0.0; }\n"
    "        let t = 1.0 - r;\n"
    "        return t * t;\n"
    "    }\n"
    "    if (shape == 1u) {\n"
    "        let ax = fx_sat(1.0 - abs(u));\n"
    "        let ay = fx_sat(1.0 - abs(v));\n"
    "        let c2 = ax * ax;\n"
    "        let fade = ay * ay * (3.0 - 2.0 * ay);\n"
    "        return c2 * c2 * fade;\n"
    "    }\n"
    "    if (shape == 2u) {\n"
    "        let r = sqrt(u * u + v * v);\n"
    "        if (r <= 0.55) { return 0.0; }\n"
    "        if (r >= 0.95) { return 0.0; }\n"
    "        let inner = fx_smoothstep(0.55, 0.72, r);\n"
    "        let outer = 1.0 - fx_smoothstep(0.78, 0.95, r);\n"
    "        return inner * outer;\n"
    "    }\n"
    "    if (shape == 3u) {\n"
    "        let r = sqrt(u * u + v * v);\n"
    "        if (r >= 1.0) { return 0.0; }\n"
    "        let rad = 1.0 - r;\n"
    "        let n = fx_fbm2(u * 2.3 + seed * 1.37 + 5.0, v * 2.3 - seed * 0.91 + 2.0);\n"
    "        return rad * rad * fx_smoothstep(0.25, 0.80, n);\n"
    "    }\n"
    "    if (shape == 4u) {\n"
    "        let t = fx_sat((v + 1.0) * 0.5);\n"
    "        let w = fx_mixf(0.85, 0.18, t);\n"
    "        let fl = fx_noise1(v * 2.5 + seed * 1.7 + 3.0, seed * 0.7);\n"
    "        let nx = u + (fl - 0.5) * 0.35 * t;\n"
    "        let dx = abs(nx) / max(w, 0.001);\n"
    "        let side = 1.0 - fx_smoothstep(0.45, 1.0, dx);\n"
    "        let body = 1.0 - fx_smoothstep(0.72, 1.0, t);\n"
    "        let bottom = fx_smoothstep(0.0, 0.06, t);\n"
    "        let base = side * body * bottom;\n"
    "        if (base <= 0.0001) { return 0.0; }\n"
    "        let n = fx_fbm2(u * 2.5 + seed * 0.9, v * 2.2 + seed * 1.3);\n"
    "        let nz = fx_smoothstep(0.2, 0.8, n);\n"
    "        return base * (0.55 + 0.45 * nz);\n"
    "    }\n"
    "    if (shape == 5u) {\n"
    "        if (abs(u) > 0.875) { return 0.0; }\n"
    "        let j = (fx_noise1(v * 2.4 + seed * 3.1 + 1.0, seed * 1.9) - 0.5) * 0.65;\n"
    "        let off = abs(u - j);\n"
    "        let core = 1.0 - fx_smoothstep(0.0, 0.16, off);\n"
    "        let glow = 1.0 - fx_smoothstep(0.0, 0.55, off);\n"
    "        let ends = 1.0 - fx_smoothstep(0.82, 1.0, abs(v));\n"
    "        let base = (core + 0.25 * glow) * ends;\n"
    "        if (base <= 0.00001) { return 0.0; }\n"
    "        let n = 0.65 + 0.35 * fx_noise1(v * 5.0 + seed * 2.0, 3.7);\n"
    "        return fx_sat(base * n);\n"
    "    }\n"
    "    if (shape == 6u) {\n"
    "        let r = sqrt(u * u + v * v);\n"
    "        let au = abs(u);\n"
    "        let av = abs(v);\n"
    "        let bar_h = exp(-au * 14.0) * (1.0 - fx_smoothstep(0.7, 1.0, av));\n"
    "        let bar_v = exp(-av * 14.0) * (1.0 - fx_smoothstep(0.7, 1.0, au));\n"
    "        let core = exp(-r * 7.0);\n"
    "        return fx_sat(bar_h + bar_v + core * 0.6);\n"
    "    }\n"
    "    return 0.0;\n"
    "}\n"
    "fn fx_decal_alpha(shape: u32, u: f32, v: f32, fill: f32, seed: f32) -> f32 {\n"
    "    let r = sqrt(u * u + v * v);\n"
    "    let fr = fx_sat(fill);\n"
    "    if (shape == 0u) {\n"
    "        let edge = 1.0 - fx_smoothstep(0.92, 1.0, r);\n"
    "        let rev = 1.0 - fx_smoothstep(fr - 0.03, fr, r);\n"
    "        return edge * rev;\n"
    "    }\n"
    "    if (shape == 1u) {\n"
    "        let band = fx_smoothstep(0.90, 0.95, r) * (1.0 - fx_smoothstep(0.985, 1.0, r));\n"
    "        var rev = 1.0;\n"
    "        if (fr < 0.999) {\n"
    "            let ang = atan2(v, u);\n"
    "            let a01 = ang / 6.2831853 + 0.5;\n"
    "            rev = 1.0 - fx_smoothstep(fr - 0.02, fr, a01);\n"
    "        }\n"
    "        return band * rev;\n"
    "    }\n"
    "    if (shape == 2u) {\n"
    "        let t = fx_sat((u + 1.0) * 0.5);\n"
    "        let vv = abs(v);\n"
    "        let edge_side = fx_smoothstep(0.0, 0.08, t - vv);\n"
    "        let rev = 1.0 - fx_smoothstep(fr - 0.04, fr, t);\n"
    "        let far_edge = 1.0 - fx_smoothstep(0.94, 1.0, t);\n"
    "        let apex_fade = fx_smoothstep(0.0, 0.04, t);\n"
    "        return edge_side * rev * far_edge * apex_fade;\n"
    "    }\n"
    "    if (shape == 3u) {\n"
    "        let t = fx_sat((u + 1.0) * 0.5);\n"
    "        let edge_v = 1.0 - fx_smoothstep(0.78, 1.0, abs(v));\n"
    "        let rev = 1.0 - fx_smoothstep(fr - 0.03, fr, t);\n"
    "        let edge_u = 1.0 - fx_smoothstep(0.94, 1.0, t);\n"
    "        return edge_v * rev * edge_u;\n"
    "    }\n"
    "    if (shape == 4u) {\n"
    "        let n1 = fx_fbm2(u * 2.6 + seed * 1.3, v * 2.6 - seed * 0.7);\n"
    "        let rad = 0.75 + 0.2 * n1;\n"
    "        let shape_a = 1.0 - fx_smoothstep(rad * 0.72, rad, r);\n"
    "        let grow = 1.0 - fx_smoothstep(fr - 0.04, fr, r);\n"
    "        let dens = 0.55 + 0.45 * fx_smoothstep(0.25, 0.75, n1);\n"
    "        return shape_a * grow * dens;\n"
    "    }\n"
    "    return 0.0;\n"
    "}\n"
    "fn fx_silhouette_alpha(u: f32, v: f32) -> f32 {\n"
    "    let r = sqrt(u * u + v * v);\n"
    "    return fx_smoothstep(0.78, 0.86, r) * (1.0 - fx_smoothstep(0.94, 1.0, r));\n"
    "}\n"
    "fn fx_to_view(pos: vec3<f32>) -> vec3<f32> {\n"
    "    if (fx.view_dir.w > 0.5) { return fx_norm(fx.view_dir.xyz); }\n"
    "    return fx_norm(fx.eye.xyz - pos);\n"
    "}\n"
    "fn fx_lin_depth(z: f32) -> f32 {\n"
    "    let n = fx.params.x;\n"
    "    let f = fx.params.y;\n"
    "    if (fx.view_dir.w > 0.5) { return n + z * (f - n); }\n"
    "    let den = f - z * (f - n);\n"
    "    return (n * f) / max(den, 0.000001);\n"
    "}\n"
    "fn fx_scene_z(coord: vec2<i32>) -> f32 {\n"
    "    return textureLoad(scene_depth, coord, 0);\n"
    "}\n"
    "fn fx_soft_fade(zf: f32, zs: f32) -> f32 {\n"
    "    let n = fx.params.x;\n"
    "    let f = fx.params.y;\n"
    "    let soft = max(fx.params.z, 0.0001);\n"
    "    if (fx.view_dir.w > 0.5) {\n"
    "        return clamp((zs - zf) * (f - n) / soft, 0.0, 1.0);\n"
    "    }\n"
    "    let df = f - zf * (f - n);\n"
    "    let ds = f - zs * (f - n);\n"
    "    let den = max(df * ds * soft, 0.000001);\n"
    "    return clamp((n * f * (df - ds)) / den, 0.0, 1.0);\n"
    "}\n"
    "// ---- sprites ----\n"
    "struct SpriteOut {\n"
    "    @builtin(position) clip: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "    @location(1) color: vec4<f32>,\n"
    "    @location(2) seed: f32,\n"
    "    @location(3) @interpolate(flat) shape: f32,\n"
    "};\n"
    "struct SpriteIn {\n"
    "    @builtin(position) fc: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "    @location(1) color: vec4<f32>,\n"
    "    @location(2) seed: f32,\n"
    "    @location(3) @interpolate(flat) shape: f32,\n"
    "};\n"
    "fn sprite_vertex(s: FxSprite, vi: u32) -> SpriteOut {\n"
    "    let q = FX_QUAD[vi];\n"
    "    let pos = s.pos.xyz;\n"
    "    let hw = s.size.x;\n"
    "    let hh = s.size.y;\n"
    "    let rot = s.size.z;\n"
    "    let orient = u32(s.dir.w + 0.5);\n"
    "    var world = pos;\n"
    "    if (orient == 1u) {\n"
    "        let cr = cos(rot);\n"
    "        let sr = sin(rot);\n"
    "        let right = vec3<f32>(cr, 0.0, -sr);\n"
    "        let fwd = vec3<f32>(sr, 0.0, cr);\n"
    "        world = pos + right * (q.x * hw) + fwd * (q.y * hh);\n"
    "    } else if (orient == 2u) {\n"
    "        let axis = fx_norm(s.dir.xyz);\n"
    "        let tv = fx_to_view(pos);\n"
    "        var side = cross(axis, tv);\n"
    "        if (dot(side, side) < 0.0001) { side = cross(axis, vec3<f32>(0.0, 1.0, 0.0)); }\n"
    "        if (dot(side, side) < 0.0001) { side = cross(axis, vec3<f32>(1.0, 0.0, 0.0)); }\n"
    "        side = fx_norm(side);\n"
    "        world = pos + side * (q.x * hw) + axis * (q.y * hh);\n"
    "    } else {\n"
    "        let view = fx_to_view(pos);\n"
    "        let basis = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), abs(view.y) > 0.99);\n"
    "        let right = fx_norm(cross(basis, view));\n"
    "        let up = cross(view, right);\n"
    "        let cr = cos(rot);\n"
    "        let sr = sin(rot);\n"
    "        let r2 = right * cr + up * sr;\n"
    "        let u2 = up * cr - right * sr;\n"
    "        world = pos + r2 * (q.x * hw) + u2 * (q.y * hh);\n"
    "    }\n"
    "    var out: SpriteOut;\n"
    "    out.clip = fx.view_proj * vec4<f32>(world, 1.0);\n"
    "    out.uv = q;\n"
    "    out.color = s.color;\n"
    "    out.seed = s.pos.w;\n"
    "    out.shape = s.size.w;\n"
    "    return out;\n"
    "}\n"
    "@vertex\n"
    "fn vs_sprite_add(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> SpriteOut {\n"
    "    return sprite_vertex(sprites_a[ii], vi);\n"
    "}\n"
    "@vertex\n"
    "fn vs_sprite_pre(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> SpriteOut {\n"
    "    return sprite_vertex(sprites_p[ii], vi);\n"
    "}\n"
    "fn fx_xray_hidden(fc: vec4<f32>, rgb: vec3<f32>, a: f32) -> vec4<f32> {\n"
    "    // FX cache par un decor : visible a travers, trame stable a l ecran\n"
    "    // (hash par pixel), dans sa propre couleur, attenue.\n"
    "    let d = fx_hash2(floor(fc.x), floor(fc.y));\n"
    "    if (d > 0.30) { return vec4<f32>(0.0, 0.0, 0.0, 0.0); }\n"
    "    return vec4<f32>(rgb * a * 0.85, a * 0.85);\n"
    "}\n"
    "@fragment\n"
    "fn fs_sprite(in: SpriteIn) -> @location(0) vec4<f32> {\n"
    "    let shape = u32(in.shape + 0.5);\n"
    "    let base = fx_shape_alpha(shape, in.uv.x, in.uv.y, in.seed) * in.color.a;\n"
    "    if (base <= 0.0001) { discard; }\n"
    "    let coord = vec2<i32>(i32(in.fc.x), i32(in.fc.y));\n"
    "    let scene_z = fx_scene_z(coord);\n"
    "    if (in.fc.z > scene_z) { discard; }\n"
    "    let fade = fx_soft_fade(in.fc.z, scene_z);\n"
    "    let a = base * fade;\n"
    "    if (a <= 0.0001) { discard; }\n"
    "    return vec4<f32>(in.color.rgb * a, a);\n"
    "}\n"
    "// ---- rubans ----\n"
    "struct RibbonOut {\n"
    "    @builtin(position) clip: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "    @location(1) color: vec4<f32>,\n"
    "    @location(2) seed: f32,\n"
    "    @location(3) alpha: f32,\n"
    "};\n"
    "struct RibbonIn {\n"
    "    @builtin(position) fc: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "    @location(1) color: vec4<f32>,\n"
    "    @location(2) seed: f32,\n"
    "    @location(3) alpha: f32,\n"
    "};\n"
    "fn ribbon_vertex(seg: FxRibbonSeg, vi: u32) -> RibbonOut {\n"
    "    let q = FX_QUAD[vi];\n"
    "    let t = clamp(q.y * 0.5 + 0.5, 0.0, 1.0);\n"
    "    let p = mix(seg.p0.xyz, seg.p1.xyz, t);\n"
    "    let wdt = mix(seg.p0.w, seg.p1.w, t);\n"
    "    let tangent = fx_norm(seg.p1.xyz - seg.p0.xyz);\n"
    "    let tv = fx_to_view(p);\n"
    "    var side = cross(tangent, tv);\n"
    "    if (dot(side, side) < 0.0001) { side = cross(tangent, vec3<f32>(0.0, 1.0, 0.0)); }\n"
    "    if (dot(side, side) < 0.0001) { side = cross(tangent, vec3<f32>(1.0, 0.0, 0.0)); }\n"
    "    side = fx_norm(side);\n"
    "    let world = p + side * (q.x * wdt * 0.5);\n"
    "    var out: RibbonOut;\n"
    "    out.clip = fx.view_proj * vec4<f32>(world, 1.0);\n"
    "    out.uv = vec2<f32>(q.x, t);\n"
    "    out.color = seg.color;\n"
    "    out.seed = seg.alpha_seed.z;\n"
    "    out.alpha = mix(seg.alpha_seed.x, seg.alpha_seed.y, t);\n"
    "    return out;\n"
    "}\n"
    "@vertex\n"
    "fn vs_ribbon_add(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> RibbonOut {\n"
    "    return ribbon_vertex(ribbons_a[ii], vi);\n"
    "}\n"
    "@vertex\n"
    "fn vs_ribbon_pre(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> RibbonOut {\n"
    "    return ribbon_vertex(ribbons_p[ii], vi);\n"
    "}\n"
    "@fragment\n"
    "fn fs_ribbon(in: RibbonIn) -> @location(0) vec4<f32> {\n"
    "    let across = abs(in.uv.x);\n"
    "    let edge = 1.0 - fx_smoothstep(0.35, 1.0, across);\n"
    "    if (edge <= 0.0001) { discard; }\n"
    "    let core = 1.0 - fx_smoothstep(0.0, 0.5, across);\n"
    "    let n = 0.8 + 0.2 * fx_noise2(in.uv.y * 12.0 + in.seed * 7.0, in.seed * 3.0 + in.uv.x * 1.5);\n"
    "    let base = edge * (0.65 + 0.35 * core) * n * in.alpha;\n"
    "    if (base <= 0.0001) { discard; }\n"
    "    let coord = vec2<i32>(i32(in.fc.x), i32(in.fc.y));\n"
    "    let scene_z = fx_scene_z(coord);\n"
    "    if (in.fc.z > scene_z) { discard; }\n"
    "    let fade = fx_soft_fade(in.fc.z, scene_z);\n"
    "    let a = base * fade;\n"
    "    if (a <= 0.0001) { discard; }\n"
    "    return vec4<f32>(in.color.rgb * a, a);\n"
    "}\n"
    "// ---- décalques ----\n"
    "struct DecalOut {\n"
    "    @builtin(position) clip: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "    @location(1) color: vec4<f32>,\n"
    "    @location(2) seed: f32,\n"
    "    @location(3) shape: f32,\n"
    "    @location(4) fill: f32,\n"
    "};\n"
    "struct DecalIn {\n"
    "    @builtin(position) fc: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "    @location(1) color: vec4<f32>,\n"
    "    @location(2) seed: f32,\n"
    "    @location(3) shape: f32,\n"
    "    @location(4) fill: f32,\n"
    "};\n"
    "fn decal_vertex(d: FxDecal, vi: u32) -> DecalOut {\n"
    "    let q = FX_QUAD[vi];\n"
    "    let rot = d.size.z;\n"
    "    let cr = cos(rot);\n"
    "    let sr = sin(rot);\n"
    "    let right = vec3<f32>(cr, 0.0, -sr);\n"
    "    let fwd = vec3<f32>(sr, 0.0, cr);\n"
    "    let world = d.pos_seed.xyz + right * (q.x * d.size.x) + fwd * (q.y * d.size.y) +\n"
    "        vec3<f32>(0.0, fx.params.w, 0.0);\n"
    "    var out: DecalOut;\n"
    "    out.clip = fx.view_proj * vec4<f32>(world, 1.0);\n"
    "    out.uv = q;\n"
    "    out.color = d.color;\n"
    "    out.seed = d.pos_seed.w;\n"
    "    out.shape = d.size.w;\n"
    "    out.fill = d.params.x;\n"
    "    return out;\n"
    "}\n"
    "@vertex\n"
    "fn vs_decal_add(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> DecalOut {\n"
    "    return decal_vertex(decals_a[ii], vi);\n"
    "}\n"
    "@vertex\n"
    "fn vs_decal_pre(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> DecalOut {\n"
    "    return decal_vertex(decals_p[ii], vi);\n"
    "}\n"
    "@fragment\n"
    "fn fs_decal(in: DecalIn) -> @location(0) vec4<f32> {\n"
    "    let shape = u32(in.shape + 0.5);\n"
    "    let a = fx_decal_alpha(shape, in.uv.x, in.uv.y, in.fill, in.seed) * in.color.a;\n"
    "    if (a <= 0.0001) { discard; }\n"
    "    let coord = vec2<i32>(i32(in.fc.x), i32(in.fc.y));\n"
    "    let scene_z = fx_scene_z(coord);\n"
    "    if (scene_z >= 0.99999) { discard; }\n"
    "    let fl = fx_lin_depth(in.fc.z);\n"
    "    let sl = fx_lin_depth(scene_z);\n"
    "    if (fl > sl + max(fx.params.w, 0.0001)) {\n"
    "        if (fx.params2.z < 0.5) { discard; }\n"
    "        return fx_xray_hidden(in.fc, in.color.rgb, a);\n"
    "    }\n"
    "    return vec4<f32>(in.color.rgb * a, a);\n"
    "}\n"
    "// ---- silhouette de repli ----\n"
    "struct SilOut {\n"
    "    @builtin(position) clip: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "};\n"
    "struct SilIn {\n"
    "    @builtin(position) fc: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_silhouette(@builtin(vertex_index) vi: u32) -> SilOut {\n"
    "    let q = FX_QUAD[vi];\n"
    "    let pos = fx.sil_pos.xyz;\n"
    "    let view = fx_to_view(pos);\n"
    "    let basis = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), abs(view.y) > 0.99);\n"
    "    let right = fx_norm(cross(basis, view));\n"
    "    let up = cross(view, right);\n"
    "    let world = pos + right * (q.x * fx.sil_pos.w) + up * (q.y * fx.sil_params.x);\n"
    "    var out: SilOut;\n"
    "    out.clip = fx.view_proj * vec4<f32>(world, 1.0);\n"
    "    out.uv = q;\n"
    "    return out;\n"
    "}\n"
    "@fragment\n"
    "fn fs_silhouette(in: SilIn) -> @location(0) vec4<f32> {\n"
    "    if (fx.sil_params.z < 0.5) { discard; }\n"
    "    let cclip = fx.view_proj * vec4<f32>(fx.sil_pos.xyz, 1.0);\n"
    "    if (cclip.w <= 0.00001) { discard; }\n"
    "    let cndc = cclip.xyz / cclip.w;\n"
    "    let dims = vec2<f32>(fx.params2.x, fx.params2.y);\n"
    "    let cuv = vec2<f32>(cndc.x * 0.5 + 0.5, 0.5 - cndc.y * 0.5);\n"
    "    let sdims = vec2<i32>(textureDimensions(scene_depth));\n"
    "    let cc = clamp(vec2<i32>(floor(cuv * dims)), vec2<i32>(0, 0), sdims - vec2<i32>(1, 1));\n"
    "    let csz = textureLoad(scene_depth, cc, 0);\n"
    "    let center_lin = fx_lin_depth(cndc.z);\n"
    "    let center_scene_lin = fx_lin_depth(csz);\n"
    "    if (!(center_scene_lin < center_lin - 0.02)) { discard; }\n"
    "    let scene_z = fx_scene_z(vec2<i32>(i32(in.fc.x), i32(in.fc.y)));\n"
    "    if (scene_z >= 0.99999) { discard; }\n"
    "    let fl = fx_lin_depth(in.fc.z);\n"
    "    let sl = fx_lin_depth(scene_z);\n"
    "    if (!(sl < fl - 0.002)) { discard; }\n"
    "    let a = fx_silhouette_alpha(in.uv.x, in.uv.y) * fx.sil_params.y;\n"
    "    if (a <= 0.0001) { discard; }\n"
    "    return vec4<f32>(fx.sil_color.rgb * a, a);\n"
    "}\n";

#endif // SANG_GPU_HAS_WGPU (sources WGSL)

// Valeur par défaut des uniformes : view-projection identité, caméra à l'origine
// regardant -Z, lumière directionnelle haut-droite-devant, clear sombre opaque.
// Valeurs par défaut des paramètres deferred R3A : inv_view_proj identité,
// ambient blanc faible (0.08), exposition 1, tonemap ACES, vue debug finale.
// R9 : défauts FX (tout OFF) + paramètres caméra/découpe/silhouette.
static void sang_gpu_reset_fx(SangGpu *s) {
    s->fx_ortho = 0;
    s->fx_view_dir[0] = 0.0f; s->fx_view_dir[1] = 0.0f; s->fx_view_dir[2] = 1.0f;
    s->fx_near = 0.1f;
    s->fx_far = 100.0f;
    s->fx_xray = 0;
    s->fx_soft_distance = 0.5f;
    s->fx_decal_offset = 0.02f;
    s->fx_cutout_enabled = 0;
    s->fx_cutout_focus[0] = 0.0f; s->fx_cutout_focus[1] = 0.0f; s->fx_cutout_focus[2] = 0.0f;
    s->fx_cutout_radius_px = 120.0f;
    s->fx_cutout_softness_px = 30.0f;
    memset(s->fx_cutout_mask, 0, sizeof(s->fx_cutout_mask));
    s->fx_cutout_mask_any = 0;
    s->fx_cutout_material_count = 0u;
    s->fx_silhouette_enabled = 0;
    s->fx_sil_pos[0] = 0.0f; s->fx_sil_pos[1] = 1.0f; s->fx_sil_pos[2] = 0.0f;
    s->fx_sil_hw = 0.5f; s->fx_sil_hh = 0.9f;
    s->fx_sil_color[0] = 0.3f; s->fx_sil_color[1] = 0.8f; s->fx_sil_color[2] = 1.0f;
    s->fx_sil_alpha = 0.7f;
    sang_gpu_fx_clear_staging(s);
    s->fx_overflow = 0u;
    s->stat_fx_sprite_count = 0u;
    s->stat_fx_ribbon_count = 0u;
    s->stat_fx_ribbon_point_count = 0u;
    s->stat_fx_ribbon_segment_count = 0u;
    s->stat_fx_decal_count = 0u;
    s->stat_fx_draws = 0u;
    s->stat_fx_sprite_draws = 0u;
    s->stat_fx_ribbon_draws = 0u;
    s->stat_fx_decal_draws = 0u;
    s->stat_fx_silhouette_draws = 0u;
    s->stat_fx_cutout_active = 0u;
}

static void sang_gpu_fx_clear_staging(SangGpu *s) {
    s->fx_sprites_add_count = 0u;
    s->fx_sprites_pre_count = 0u;
    s->fx_rib_add_ribbons = 0u; s->fx_rib_add_points = 0u; s->fx_rib_add_segs = 0u;
    s->fx_rib_pre_ribbons = 0u; s->fx_rib_pre_points = 0u; s->fx_rib_pre_segs = 0u;
    s->fx_decals_add_count = 0u;
    s->fx_decals_pre_count = 0u;
}

static int sang_gpu_fx_alloc_staging(SangGpu *s) {
    if (!s->fx_sprites_add) s->fx_sprites_add = (SangGpuFxSprite *)calloc(SANG_GPU_FX_MAX_SPRITES, sizeof(SangGpuFxSprite));
    if (!s->fx_sprites_pre) s->fx_sprites_pre = (SangGpuFxSprite *)calloc(SANG_GPU_FX_MAX_SPRITES, sizeof(SangGpuFxSprite));
    if (!s->fx_ribbons_add) s->fx_ribbons_add = (SangGpuFxRibbonSeg *)calloc(SANG_GPU_FX_MAX_RIBBON_SEGMENTS, sizeof(SangGpuFxRibbonSeg));
    if (!s->fx_ribbons_pre) s->fx_ribbons_pre = (SangGpuFxRibbonSeg *)calloc(SANG_GPU_FX_MAX_RIBBON_SEGMENTS, sizeof(SangGpuFxRibbonSeg));
    if (!s->fx_decals_add) s->fx_decals_add = (SangGpuFxDecal *)calloc(SANG_GPU_FX_MAX_DECALS, sizeof(SangGpuFxDecal));
    if (!s->fx_decals_pre) s->fx_decals_pre = (SangGpuFxDecal *)calloc(SANG_GPU_FX_MAX_DECALS, sizeof(SangGpuFxDecal));
    return s->fx_sprites_add && s->fx_sprites_pre && s->fx_ribbons_add && s->fx_ribbons_pre &&
           s->fx_decals_add && s->fx_decals_pre;
}

// R8 : défauts (tout OFF) du post-process. bloom_quality = classique R5.
static void sang_gpu_reset_post(SangGpu *s) {
    memset(&s->post, 0, sizeof(s->post));
    s->post.ssao_ortho = 0;
    s->post.ssao_radius = 0.6f;
    s->post.ssao_intensity = 1.0f;
    s->post.ssao_bias = 0.02f;
    s->post.fxaa_threshold = 0.05f;
    s->post.fxaa_subpix = 0.25f;
    s->post.grade_contrast = 1.0f;
    s->post.grade_saturation = 1.0f;
    s->post.grade_vignette = 0.0f;
    s->post.dither_strength = 1.0f;
    s->bloom_quality = SANG_GPU_BLOOM_QUALITY_CLASSIC;
    s->bloom_pyr_radius = 1.0f;
}

// R7 : défauts (tout OFF) de l'environnement / détail / brouillard.
static void sang_gpu_reset_env(SangGpu *s) {
    memset(&s->env, 0, sizeof(s->env));
    s->env.sky[0] = 0.12f; s->env.sky[1] = 0.16f; s->env.sky[2] = 0.28f;
    s->env.horizon[0] = 0.35f; s->env.horizon[1] = 0.30f; s->env.horizon[2] = 0.45f;
    s->env.ground[0] = 0.05f; s->env.ground[1] = 0.05f; s->env.ground[2] = 0.07f;
    s->env.neon_color[0] = 1.0f; s->env.neon_color[1] = 0.15f; s->env.neon_color[2] = 0.75f;
    s->env.neon_dir[0] = 1.0f; s->env.neon_dir[1] = 0.0f; s->env.neon_dir[2] = 0.0f; s->env.neon_dir[3] = 0.0f;
    s->env.env_params[0] = 1.0f; s->env.env_params[1] = 0.0f;
    s->env.view_dir[0] = 0.0f; s->env.view_dir[1] = 0.0f; s->env.view_dir[2] = 1.0f; s->env.view_dir[3] = 0.0f;
    s->env.detail[0] = 0.5f; s->env.detail[1] = 0.5f; s->env.detail[2] = 0.5f; s->env.detail[3] = 1.0f;
    s->env.wet[0] = 0.0f;
    s->env.fog_color[0] = 0.15f; s->env.fog_color[1] = 0.20f; s->env.fog_color[2] = 0.35f; s->env.fog_color[3] = 0.02f;
    s->env.fog_params[0] = 1.0f; s->env.fog_params[1] = 40.0f; s->env.fog_params[2] = 0.0f; s->env.fog_params[3] = 2.0f;
    s->env.fog_focus[0] = 0.0f; s->env.fog_focus[1] = 0.0f; s->env.fog_focus[2] = 0.0f; s->env.fog_focus[3] = 0.0f;
    s->env.flags[0] = 0u;
    s->env_active_flags = 0u;
}

static void sang_gpu_reset_deferred(SangGpu *s) {
    memset(&s->deferred, 0, sizeof(s->deferred));
    s->deferred.inv_view_proj[0] = 1.0f;
    s->deferred.inv_view_proj[5] = 1.0f;
    s->deferred.inv_view_proj[10] = 1.0f;
    s->deferred.inv_view_proj[15] = 1.0f;
    s->deferred.ambient[0] = 1.0f;
    s->deferred.ambient[1] = 1.0f;
    s->deferred.ambient[2] = 1.0f;
    s->deferred.ambient[3] = 0.08f;
    s->deferred.params[0] = 1.0f; // exposition
    s->deferred.params[1] = 0.0f; // tonemap ACES (seul implémenté en R3A)
    s->deferred.params[2] = 0.0f; // vue debug finale
    s->deferred.params2[2] = 0.1f;   // near (linéarisation vue debug depth)
    s->deferred.params2[3] = 100.0f; // far

    // R4A : défauts shadow CPU (biais/normal_offset justifiés par le sweep
    // mesuré du viewer --shadows — voir docs/API.md section R4A).
    s->shadow_enabled = 0;
    s->shadow_caster = 0u;
    s->shadow_size = SANG_GPU_SHADOW_SIZE_DEFAULT;
    memset(&s->shadow, 0, sizeof(s->shadow));
    s->shadow.light_vp[0] = 1.0f;
    s->shadow.light_vp[5] = 1.0f;
    s->shadow.light_vp[10] = 1.0f;
    s->shadow.light_vp[15] = 1.0f;
    s->shadow.params[0] = 0.002f;  // biais constant (défaut mesuré, sweep R4A)
    s->shadow.params[1] = 0.02f;   // normal_offset monde (défaut mesuré)
    s->shadow.params2[0] = 0.5f;   // near lumière (défaut démo)
    s->shadow.params2[1] = 20.0f;  // far lumière
    // R4B : défauts PCSS — mode PCF (R4A inchangé), softness réaliste
    // softness = tan(demi-angle source) : 0.01 ≈ demi-angle 0.573° ;
    // monde_par_texel de la démo (half_extents 4/1024),
    // max_radius 8 texels. Tant que le mode est PCF, params3 n'est pas lu par
    // le chemin PCF (non-régression byte-à-byte prouvée par SHA-256).
    s->shadow.params3[0] = 0.0f;   // mode 0 = PCF (défaut R4A)
    s->shadow.params3[1] = 0.01f;  // softness
    s->shadow.params3[2] = 0.0078125f; // monde_par_texel (2*4/1024)
    s->shadow.params3[3] = 8.0f;   // max_radius_texels
    s->stat_shadow_draws = 0u;
    s->stat_shadow_indices = 0u;

    // R5 : défauts bloom — OFF par défaut (non-régression byte-à-byte des
    // gates R3A/R4A/R4B prouvée par SHA-256 dans scripts/verify ; l'activation
    // se fait par --bloom). Seuil 1.0 (seul le HDR > 1 glow), knee 0.5,
    // intensité 1.0, poids 0.6 (demi) / 0.4 (quart), rayons 2 texels.
    s->bloom_enabled = 0;
    memset(&s->bloom, 0, sizeof(s->bloom));
    s->bloom.params[0] = 1.0f;   // threshold
    s->bloom.params[1] = 0.5f;   // knee
    s->bloom.params[2] = 1.0f;   // intensity
    s->bloom.params2[0] = 0.6f;  // poids demi-résolution
    s->bloom.params2[1] = 0.4f;  // poids quart de résolution
    s->bloom.params2[2] = 2.0f;  // rayon flou demi (texels)
    s->bloom.params2[3] = 2.0f;  // rayon flou quart (texels)
}

static void sang_gpu_reset_frame(SangGpu *s) {
    memset(&s->frame, 0, sizeof(s->frame));
    // Identité column-major.
    s->frame.view_proj[0] = 1.0f;
    s->frame.view_proj[5] = 1.0f;
    s->frame.view_proj[10] = 1.0f;
    s->frame.view_proj[15] = 1.0f;
    s->frame.eye[2] = 1.0f;
    s->frame.light_dir[0] = 0.4f;
    s->frame.light_dir[1] = 0.8f;
    s->frame.light_dir[2] = 0.6f;
    s->frame.clear_color[0] = 0.015f;
    s->frame.clear_color[1] = 0.020f;
    s->frame.clear_color[2] = 0.045f;
    s->frame.clear_color[3] = 1.0f;
    s->frame.params[0] = 0.35f; // ambient
}

static void sang_gpu_init_state(SangGpu *s) {
    if (s->initialized) return;
    memset(s, 0, sizeof(*s));
    s->initialized = 1;
    s->vert_cap = 4096u;
    s->index_cap = 8192u;
    s->material_cap = 64u;
    s->verts = (SangGpuVertex *)calloc((size_t)s->vert_cap, sizeof(SangGpuVertex));
    s->indices = (uint32_t *)calloc((size_t)s->index_cap, sizeof(uint32_t));
    s->materials = (SangGpuMaterial *)calloc((size_t)s->material_cap, sizeof(SangGpuMaterial));
    // Matériau 0 par défaut : blanc diffus, pour qu'une soumission sans table de
    // matériaux reste visible et que le buffer matériaux ne soit jamais vide.
    s->material_count = 1u;
    s->materials[0].base_color[0] = 1.0f;
    s->materials[0].base_color[1] = 1.0f;
    s->materials[0].base_color[2] = 1.0f;
    s->materials[0].base_color[3] = 1.0f;
    s->materials[0].roughness = 0.9f;
    (void)sang_gpu_fx_alloc_staging(s);
    sang_gpu_reset_frame(s);
    sang_gpu_reset_deferred(s);
    sang_gpu_reset_env(s);
    sang_gpu_reset_post(s);
    sang_gpu_reset_fx(s);
}

uint64_t sang_gpu_attach(uint64_t host) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    if (host == 0uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    sang_gpu_init_state(&g_sang);
    if (!g_sang.verts || !g_sang.indices || !g_sang.materials || !sang_gpu_fx_alloc_staging(&g_sang)) {
        g_sang.last_error = SANG_GPU_ERR_CAPACITY;
        return 0uLL;
    }
    g_sang.host = host;
    if (!blood_linux_pre_next(host, sang_gpu_pre_pass, &g_sang)) {
        g_sang.last_error = SANG_GPU_ERR_NO_HOST;
        g_sang.host = 0uLL;
        return 0uLL;
    }
    g_sang.armed = 1;
    return 1uLL;
}

uint64_t sang_gpu_attached(void) {
    return g_sang.armed ? 1uLL : 0uLL;
}

uint64_t sang_gpu_detach(void) {
    if (g_sang.host != 0uLL && g_sang.armed) {
        (void)blood_linux_pre_next(g_sang.host, NULL, NULL);
    }
    g_sang.armed = 0;
    g_sang.host = 0uLL;
#if SANG_GPU_HAS_WGPU
    sang_gpu_release_gpu(&g_sang);
#endif
    return 1uLL;
}

void sang_gpu_begin_frame(void) {
    // Réinitialise la soumission de la frame (sommets, indices, meshes). La caméra,
    // les matériaux et le clear persistent jusqu'à leur prochain set. La passe
    // consomme aussi la soumission après chaque present : begin_frame est donc
    // idempotent et optionnel si chaque frame présente exactement une fois.
    g_sang.vert_count = 0u;
    g_sang.index_count = 0u;
    g_sang.mesh_count = 0u;
    // R2 : réinitialise les instances et les palettes stagées. CONTRAIREMENT à la
    // soumission R1, la passe NE consomme pas les instances R2 (sinon le debug
    // readback après present ne retrouverait plus la frame dessinée) : le chemin
    // R2 EXIGE un begin_frame par frame — documenté dans sang/gpu_skin.blood.
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        g_sang.models[i].instance_count = 0u;
        g_sang.models[i].has_xray = 0;
    }
    g_sang.palette_count = 0u;
    // R9 : soumissions FX consommées par frame (comme R1).
    sang_gpu_fx_clear_staging(&g_sang);
}

// Reset complet de l'état CPU (soumission, uniformes, matériaux, compteurs) ;
// libère aussi les modèles R2 (copies CPU et buffers GPU). Sans effet sur les
// autres objets GPU déjà créés ni sur l'attache. Surtout pour les tests.
// Note : sang_gpu_init_state ne memsets que lors du tout premier appel, où rien
// n'est encore attaché ni créé — rien à préserver dans ce cas.
void sang_gpu_reset(void) {
    sang_gpu_init_state(&g_sang);
    g_sang.vert_count = 0u;
    g_sang.index_count = 0u;
    g_sang.mesh_count = 0u;
    g_sang.frames_rendered = 0u;
    g_sang.material_count = 1u;
    memset(&g_sang.materials[0], 0, sizeof(SangGpuMaterial));
    g_sang.materials[0].base_color[0] = 1.0f;
    g_sang.materials[0].base_color[1] = 1.0f;
    g_sang.materials[0].base_color[2] = 1.0f;
    g_sang.materials[0].base_color[3] = 1.0f;
    g_sang.materials[0].roughness = 0.9f;
    sang_gpu_reset_frame(&g_sang);
    sang_gpu_reset_deferred(&g_sang);
    sang_gpu_reset_env(&g_sang);
    sang_gpu_reset_post(&g_sang);
    sang_gpu_reset_fx(&g_sang);
    g_sang.hdr_enabled = 0;
    g_sang.light_count = 0u;
    g_sang.last_error = SANG_GPU_ERR_NONE;
    // R2 : libère tous les modèles et remet les compteurs à zéro.
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        sang_gpu_free_model_slot(&g_sang.models[i]);
    }
    g_sang.model_count = 0u;
    g_sang.palette_count = 0u;
    g_sang.stat_draws = 0u;
    g_sang.stat_instances = 0u;
    g_sang.stat_indices = 0u;
    g_sang.stat_bytes_frame = 0u;
    g_sang.stat_bytes_static = 0u;
    // R6 : libère toutes les textures et la config de slots R1.
    for (uint64_t i = 0u; i < SANG_GPU_MAX_TEXTURES; i++) {
        SangGpuTexture *t = &g_sang.textures[i];
        if (!t->used) continue;
#if SANG_GPU_HAS_WGPU
        if (t->view) wgpuTextureViewRelease(t->view);
        if (t->samp) wgpuSamplerRelease(t->samp);
        if (t->tex) wgpuTextureRelease(t->tex);
#endif
        sang_gpu_tex_free_cpu(t);
        uint32_t gen = t->generation;
        memset(t, 0, sizeof(*t));
        t->generation = gen;
    }
    g_sang.tex_count = 0u;
    g_sang.tex_generation += 1u;
    g_sang.tex_enabled = 0;
    free(g_sang.r1_mat_slots);
    free(g_sang.r1_slot_textures);
    g_sang.r1_mat_slots = NULL;
    g_sang.r1_slot_textures = NULL;
    g_sang.r1_mat_slots_count = 0u;
    g_sang.r1_slot_textures_count = 0u;
    g_sang.r1_tex_config_version += 1u;
}

void sang_gpu_set_view_proj(const float *m, uint64_t n) {
    if (!m || n != 16uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.frame.view_proj, m, 16u * sizeof(float));
}

void sang_gpu_set_eye(const float *v, uint64_t n) {
    if (!v || n < 3uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.frame.eye, v, 3u * sizeof(float));
}

void sang_gpu_set_light_dir(const float *v, uint64_t n) {
    if (!v || n < 3uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.frame.light_dir, v, 3u * sizeof(float));
}

void sang_gpu_set_clear_color(const float *v, uint64_t n) {
    if (!v || n < 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.frame.clear_color, v, 4u * sizeof(float));
}

void sang_gpu_set_ambient(float ambient) {
    g_sang.frame.params[0] = isfinite(ambient) ? ambient : 0.35f;
}

// R11 : horloge visuelle globale pour les modes de lueur R2 (BREATHE/FLOW/
// OVERDRIVE). Stockée dans frame.params.z (libre dans les shaders R1/R2).
void sang_gpu_set_visual_time(float t) {
    if (!isfinite(t)) { g_sang.frame.params[2] = 0.0f; return; }
    double d = fmod((double)t, 3600.0);
    if (d < 0.0) { d += 3600.0; }
    g_sang.frame.params[2] = (float)d;
}

uint64_t sang_gpu_set_materials(const SangGpuMaterial *mats, uint64_t count) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    if (!mats || count == 0uLL || count > SANG_GPU_MAX_MATERIALS) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    sang_gpu_init_state(&g_sang);
    if (count > g_sang.material_cap) {
        uint64_t cap = g_sang.material_cap;
        while (cap < count) cap *= 2u;
        SangGpuMaterial *next = (SangGpuMaterial *)realloc(g_sang.materials, (size_t)cap * sizeof(SangGpuMaterial));
        if (!next) { g_sang.last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
        g_sang.materials = next;
        g_sang.material_cap = cap;
    }
    memcpy(g_sang.materials, mats, (size_t)count * sizeof(SangGpuMaterial));
    g_sang.material_count = count;
    return count;
}

uint64_t sang_gpu_submit_mesh(const SangGpuVertex *verts, uint64_t vert_count,
                              const uint32_t *indices, uint64_t index_count,
                              uint32_t material_index) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    if ((!verts && vert_count > 0uLL) || (!indices && index_count > 0uLL) || (index_count % 3uLL) != 0uLL) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    sang_gpu_init_state(&g_sang);
    if (vert_count > SANG_GPU_MAX_VERTS - g_sang.vert_count ||
        index_count > SANG_GPU_MAX_INDICES - g_sang.index_count) {
        g_sang.last_error = SANG_GPU_ERR_CAPACITY;
        return 0uLL;
    }
    if (g_sang.vert_count + vert_count > g_sang.vert_cap) {
        uint64_t cap = g_sang.vert_cap;
        while (cap < g_sang.vert_count + vert_count) cap *= 2u;
        SangGpuVertex *next = (SangGpuVertex *)realloc(g_sang.verts, (size_t)cap * sizeof(SangGpuVertex));
        if (!next) { g_sang.last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
        g_sang.verts = next;
        g_sang.vert_cap = cap;
    }
    if (g_sang.index_count + index_count > g_sang.index_cap) {
        uint64_t cap = g_sang.index_cap;
        while (cap < g_sang.index_count + index_count) cap *= 2u;
        uint32_t *next = (uint32_t *)realloc(g_sang.indices, (size_t)cap * sizeof(uint32_t));
        if (!next) { g_sang.last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
        g_sang.indices = next;
        g_sang.index_cap = cap;
    }
    uint32_t base = (uint32_t)g_sang.vert_count;
    for (uint64_t i = 0u; i < vert_count; i++) {
        SangGpuVertex v = verts[i];
        // Pas de clamp CPU de material_index : le shader le borne contre le compte
        // réel de la table (frame.params.y), quel que soit l'ordre set_materials /
        // submit_mesh. Seul le stamp explicite remplace la valeur des vertices.
        if (material_index != SANG_GPU_KEEP_MATERIAL) v.material_index = material_index;
        g_sang.verts[g_sang.vert_count + i] = v;
    }
    for (uint64_t i = 0u; i < index_count; i++) {
        uint32_t ix = indices[i];
        if (ix >= vert_count) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
        g_sang.indices[g_sang.index_count + i] = base + ix;
    }
    g_sang.vert_count += vert_count;
    g_sang.index_count += index_count;
    g_sang.mesh_count += 1u;
    return 1uLL;
}

// Stats de la frame courante + compteurs globaux, pour les tests sans GPU :
// out[0]=vertices, out[1]=indices, out[2]=meshes, out[3]=matériaux,
// out[4]=frames rendues par la passe GPU, out[5]=gpu_ready.
uint64_t sang_gpu_frame_stats(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 6uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    out[0] = g_sang.vert_count;
    out[1] = g_sang.index_count;
    out[2] = g_sang.mesh_count;
    out[3] = g_sang.material_count;
    out[4] = g_sang.frames_rendered;
#if SANG_GPU_HAS_WGPU
    out[5] = g_sang.gpu_ready ? 1uLL : 0uLL;
#else
    out[5] = 0uLL;
#endif
    return 6uLL;
}

uint64_t sang_gpu_last_error(void) {
    return g_sang.last_error;
}

// Lectures de debug pour les tests de layout Blood (aucun GPU requis) : rendent
// les mots u32 bruts du vertex/matériau stocké (un float par mot u64, bits dans
// les 32 bits bas), prouvant que le layout @repr(C) Blood correspond octet pour
// octet au layout C.
static uint64_t sang_f32_word(float f) {
    uint32_t u = 0u;
    memcpy(&u, &f, 4u);
    return (uint64_t)u;
}

uint64_t sang_gpu_debug_read_vertex(uint64_t i, uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 9uLL || i >= g_sang.vert_count) return 0uLL;
    const SangGpuVertex *v = &g_sang.verts[i];
    out[0] = sang_f32_word(v->position.x);
    out[1] = sang_f32_word(v->position.y);
    out[2] = sang_f32_word(v->position.z);
    out[3] = sang_f32_word(v->normal.x);
    out[4] = sang_f32_word(v->normal.y);
    out[5] = sang_f32_word(v->normal.z);
    out[6] = sang_f32_word(v->uv.x);
    out[7] = sang_f32_word(v->uv.y);
    out[8] = (uint64_t)v->material_index;
    return 9uLL;
}

uint64_t sang_gpu_debug_read_material(uint64_t i, uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 12uLL || i >= g_sang.material_count) return 0uLL;
    const SangGpuMaterial *m = &g_sang.materials[i];
    for (int k = 0; k < 4; k++) out[k] = sang_f32_word(m->base_color[k]);
    for (int k = 0; k < 4; k++) out[4 + k] = sang_f32_word(m->emissive[k]);
    out[8] = sang_f32_word(m->metallic);
    out[9] = sang_f32_word(m->roughness);
    out[10] = sang_f32_word(m->pad0);
    out[11] = sang_f32_word(m->pad1);
    return 12uLL;
}

// Index rebasé stocké d'index `i` (prouve le rebasing des indices locaux au mesh).
uint64_t sang_gpu_debug_read_index(uint64_t i) {
    if (i >= g_sang.index_count) return UINT64_MAX;
    return (uint64_t)g_sang.indices[i];
}

// Mots u32 bruts des uniformes frame (32 mots = 128 octets, un float par mot) :
// prouve le packing column-major de la view-projection et la place de chaque
// uniforme.
uint64_t sang_gpu_debug_read_frame(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 32uLL) return 0uLL;
    const float *f = (const float *)&g_sang.frame;
    for (int k = 0; k < 32; k++) out[k] = sang_f32_word(f[k]);
    return 32uLL;
}

// ---------------------------------------------------------------------------
// R3A — mode HDR deferred : activation, lumières, paramètres deferred, debug.
// Les setters CPU fonctionnent SANS GPU (staging relu par les debug_*).
// ---------------------------------------------------------------------------

void sang_gpu_set_hdr_enabled(uint64_t enabled) {
    g_sang.hdr_enabled = enabled ? 1 : 0;
}

uint64_t sang_gpu_set_lights(const SangGpuLight *lights, uint64_t count) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    if (count > (uint64_t)SANG_GPU_MAX_LIGHTS || (count > 0uLL && !lights)) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    if (count > 0uLL) memcpy(g_sang.lights, lights, (size_t)count * sizeof(SangGpuLight));
    g_sang.light_count = count;
    return count;
}

void sang_gpu_set_inv_view_proj(const float *m, uint64_t n) {
    if (!m || n != 16uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.deferred.inv_view_proj, m, 16u * sizeof(float));
}

void sang_gpu_set_exposure(float e) {
    g_sang.deferred.params[0] = (isfinite(e) && e > 0.0f) ? e : 1.0f;
}

void sang_gpu_set_clip_planes(float near_plane, float far_plane) {
    // Utilisé UNIQUEMENT par la vue debug depth (linéarisation de z_ndc).
    // Borné pour éviter une division dégénérée dans le shader ; sans effet
    // sur le lighting (qui ne reconstruct pas la position depuis la depth).
    if (!isfinite(near_plane) || !isfinite(far_plane)) return;
    if (!(near_plane > 0.0f) || !(far_plane > near_plane)) return;
    g_sang.deferred.params2[2] = near_plane;
    g_sang.deferred.params2[3] = far_plane;
}

// ---------------------------------------------------------------------------
// R4A — shadow map directionnelle : API CPU (état stagé, relu mot à mot par
// sang_gpu_debug_read_shadow pour les tests de layout SANS GPU).
// ---------------------------------------------------------------------------

void sang_gpu_set_shadow_enabled(uint64_t on) {
    g_sang.shadow_enabled = on ? 1 : 0;
}

void sang_gpu_set_shadow_caster(uint64_t index) {
    // Validé à la frame : doit désigner une lumière DIRECTIONNELLE existante,
    // sinon la passe shadow est sautée (fail-closed documenté).
    g_sang.shadow_caster = index;
}

void sang_gpu_set_shadow_light_vp(const float *m, uint64_t n) {
    // light_vp calculée côté Blood (gpu_shadow_light_vp, pur) — le C ne
    // duplique pas la maths de matrice.
    if (!m || n != 16uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.shadow.light_vp, m, 16u * sizeof(float));
}

void sang_gpu_set_shadow_params(float bias, float normal_offset, float near_plane, float far_plane) {
    if (!isfinite(bias) || !isfinite(normal_offset) || !isfinite(near_plane) || !isfinite(far_plane)) return;
    if (bias < 0.0f || normal_offset < 0.0f) return;
    if (!(near_plane > 0.0f) || !(far_plane > near_plane)) return;
    g_sang.shadow.params[0] = bias;
    g_sang.shadow.params[1] = normal_offset;
    g_sang.shadow.params2[0] = near_plane;
    g_sang.shadow.params2[1] = far_plane;
}

void sang_gpu_set_shadow_size(uint64_t size) {
    // Borné : hors bornes la demande est ignorée (défaut conservé).
    if (size < (uint64_t)SANG_GPU_SHADOW_SIZE_MIN || size > (uint64_t)SANG_GPU_SHADOW_SIZE_MAX) return;
    g_sang.shadow_size = size;
}

// R4B — mode de filtrage shadow : 0 = PCF 3×3 (défaut R4A inchangé),
// 1 = PCSS (blocker search + pénombre orthographique + rayon variable).
// Toute autre valeur retombe sur PCF (défaut sûr).
void sang_gpu_set_shadow_mode(uint64_t mode) {
    g_sang.shadow.params3[0] = (mode == 1uLL) ? 1.0f : 0.0f;
}

// R4B — réglages PCSS : softness (largeur de pénombre monde par unité de
// distance receiver↔blocker le long de la dir lumière ; softness =
// tan(demi-angle source)), monde_par_texel (largeur monde couverte par 1 texel de shadow map
// = 2·half_extents/taille, PRÉCALCULÉ côté appelant), max_radius_texels
// (borne sup du rayon de filtrage ; min = 1 texel fixe, contact net).
// Entrées non finies ou dégénérées ignorées (défauts conservés).
void sang_gpu_set_shadow_pcss(float softness, float monde_par_texel, float max_radius_texels) {
    if (!isfinite(softness) || !isfinite(monde_par_texel) || !isfinite(max_radius_texels)) return;
    if (softness < 0.0f || !(monde_par_texel > 0.0f) || max_radius_texels < 1.0f) return;
    g_sang.shadow.params3[1] = softness;
    g_sang.shadow.params3[2] = monde_par_texel;
    g_sang.shadow.params3[3] = max_radius_texels;
}

// Mots u32 bruts de l'état shadow stagé — prouve le layout Blood ↔ C SANS GPU.
// R4A (27 mots, positions PRÉSERVÉES en R4B) : out[0..15] = light_vp,
// out[16..19] = params, out[20..23] = params2, out[24] = enabled,
// out[25] = caster, out[26] = size.
// R4B (4 mots ajoutés À LA FIN) : out[27..30] = params3 (mode, softness,
// monde_par_texel, max_radius_texels). Rend 31.
uint64_t sang_gpu_debug_read_shadow(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 31uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    const float *f = (const float *)&g_sang.shadow;
    for (uint64_t k = 0u; k < 24uLL; k++) {
        uint32_t w;
        memcpy(&w, &f[k], 4u);
        out[k] = (uint64_t)w;
    }
    out[24] = (uint64_t)g_sang.shadow_enabled;
    out[25] = g_sang.shadow_caster;
    out[26] = g_sang.shadow_size;
    // R4B : params3 (4 floats aux offsets 96..112 de SangGpuShadow).
    for (uint64_t k = 0u; k < 4uLL; k++) {
        uint32_t w;
        memcpy(&w, &g_sang.shadow.params3[k], 4u);
        out[27uLL + k] = (uint64_t)w;
    }
    return 31uLL;
}

// Stats de la passe shadow SÉPARÉES des draws couleur (jamais cachées dans
// draw_stats) : out[0] = shadow_draws, out[1] = shadow_indices,
// out[2] = taille map, out[3] = recreations, out[4] = ready, out[5] = enabled,
// out[6] = caster, out[7] = last_error (détecte l'échec explicite R4A review).
// Rend 8.
uint64_t sang_gpu_shadow_stats(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 8uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    out[0] = g_sang.stat_shadow_draws;
    out[1] = g_sang.stat_shadow_indices;
    out[2] = g_sang.shadow_size;
#if SANG_GPU_HAS_WGPU
    out[3] = g_sang.shadow_recreations;
    out[4] = (uint64_t)g_sang.shadow_ready;
#else
    out[3] = 0uLL;
    out[4] = 0uLL;
#endif
    out[5] = (uint64_t)g_sang.shadow_enabled;
    out[6] = g_sang.shadow_caster;
    out[7] = g_sang.last_error;
    return 8uLL;
}

// ---------------------------------------------------------------------------
// R4B — timestamps GPU à la demande. Mesure les passes 3D du pre-pass HDR
// (shadow, G-buffer, lighting, composite + total) via un QuerySet Timestamp.
// Les writes ont lieu dans l'encoder du pre-pass (features TimestampQuery +
// InsideEncoders) ; le resolve est encodé en fin de pre-pass. Le READBACK
// (mapAsync) ne se fait QU'à la demande (sang_gpu_timing_read), APRÈS present,
// ordered sur la queue — jamais dans les frames normales (pas de stall).
// Le temps mesuré est le temps GPU des passes 3D, SANS le pass UI ni le
// present (qui viennent après le pre-pass dans le même encoder).
// ---------------------------------------------------------------------------

#define SANG_GPU_TIMING_QUERIES 5u // début, après shadow, après G-buffer, après lighting, après composite

#if SANG_GPU_HAS_WGPU
static void sang_gpu_release_timing(SangGpu *s) {
    if (s->timing_query_set) { wgpuQuerySetRelease(s->timing_query_set); s->timing_query_set = NULL; }
    if (s->timing_resolve_buf) { wgpuBufferRelease(s->timing_resolve_buf); s->timing_resolve_buf = NULL; }
    s->timing_ready = 0;
    s->timing_last_valid = 0;
}

static int sang_gpu_init_timing(SangGpu *s) {
    if (s->timing_ready) return 1;
    // supported exige features PRÉSENTES et période NON NULLE (review R4B).
    if (!s->timing_supported || !(s->timing_period_ns > 0.0f) || !s->device) {
        s->last_error = SANG_GPU_ERR_TIMING;
        return 0;
    }
    WGPUQuerySetDescriptor qd = WGPU_QUERY_SET_DESCRIPTOR_INIT;
    qd.type = WGPUQueryType_Timestamp;
    qd.count = SANG_GPU_TIMING_QUERIES;
    s->timing_query_set = wgpuDeviceCreateQuerySet(s->device, &qd);
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.size = SANG_GPU_TIMING_QUERIES * sizeof(uint64_t);
    bd.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
    s->timing_resolve_buf = wgpuDeviceCreateBuffer(s->device, &bd);
    if (!s->timing_query_set || !s->timing_resolve_buf) {
        sang_gpu_release_timing(s);
        s->last_error = SANG_GPU_ERR_TIMING;
        return 0;
    }
    s->timing_ready = 1;
    return 1;
}
#endif

// Active/désactive l'écriture des timestamps dans le pre-pass. Si demandé
// alors que le device n'a PAS les features → last_error = SANG_GPU_ERR_TIMING
// (fail-closed explicite, jamais de temps simulé). L'écriture effective est
// paresseuse (init_timing au premier pre-pass HDR où c'est activé).
void sang_gpu_set_timing_enabled(uint64_t on) {
#if SANG_GPU_HAS_WGPU
    g_sang.timing_enabled = on ? 1 : 0;
    if (on && g_sang.gpu_ready && !g_sang.timing_supported) {
        g_sang.last_error = SANG_GPU_ERR_TIMING;
    }
#else
    (void)on;
    if (on) g_sang.last_error = SANG_GPU_ERR_TIMING;
#endif
}

// Info timestamps : out[0]=supported, out[1]=enabled, out[2]=ready,
// out[3]=period_ns (bits f32), out[4]=last_valid, out[5..9]=derniers ticks
// bruts relus (avant ×period). Rend 10. SANS GPU → supported=0.
uint64_t sang_gpu_timing_info(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 10uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
#if SANG_GPU_HAS_WGPU
    out[0] = (uint64_t)g_sang.timing_supported;
    out[1] = (uint64_t)g_sang.timing_enabled;
    out[2] = (uint64_t)g_sang.timing_ready;
    uint32_t pw;
    memcpy(&pw, &g_sang.timing_period_ns, 4u);
    out[3] = (uint64_t)pw;
    out[4] = (uint64_t)g_sang.timing_last_valid;
    for (int k = 0; k < 5; k++) out[5u + (uint64_t)k] = g_sang.timing_last_ns[k];
#else
    for (int k = 0; k < 10; k++) out[k] = 0uLL;
#endif
    return 10uLL;
}

// Readback À LA DEMANDE : sang_gpu_timing_read est défini APRÈS les helpers
// sang_gpu_map_read / sang_map_wait_release (pattern 2-propriétaires éprouvé
// du fichier) qu'il réutilise — voir plus bas, section « R4B readback ».

void sang_gpu_hdr_set_ambient(const float *v, uint64_t n) {
    if (!v || n < 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.deferred.ambient, v, 4u * sizeof(float));
}

void sang_gpu_set_debug_view(uint64_t view) {
    // 0..6 = vues G-buffer + FINAL, 7 = depth ortho, 8 = shadow map, 9 =
    // visibilite PCF (R4A), 10 = contribution du volume de lumiere seul (R21).
    // La projection depth n'est jamais deduite.
    if (view == 10u) {
        g_sang.deferred.params[2] = 10.0f;
        return;
    }
    g_sang.deferred.params[2] = (float)(view > (uint64_t)SANG_GPU_DEBUG_SHADOW_VIS ? SANG_GPU_DEBUG_FINAL : view);
}

void sang_gpu_set_tonemap(uint64_t mode) {
    // R3A : UN seul tonemap implémenté (0 = ACES fitted, Narkowicz). Toute
    // autre valeur retombe sur ACES — documenté, pas de pseudo-AgX silencieux.
    (void)mode;
    g_sang.deferred.params[1] = 0.0f;
}

// ---------------------------------------------------------------------------
// R5 — bloom HDR : API CPU (état stagé, relu mot à mot par
// sang_gpu_debug_read_bloom pour les tests de layout SANS GPU). Le bloom ne
// produit d'effet QUE dans le chemin HDR deferred, vue debug FINAL ; DÉSACTIVÉ
// par défaut (tous les chemins existants strictement inchangés sans activation).
// ---------------------------------------------------------------------------

void sang_gpu_set_bloom_enabled(uint64_t on) {
    g_sang.bloom_enabled = on ? 1 : 0;
}

// Seuil / knee / intensité du glow. Entrées non finies ou négatives ignorées
// (défauts conservés) — jamais de NaN injecté dans l'uniforme GPU.
void sang_gpu_set_bloom_params(float threshold, float knee, float intensity) {
    if (!isfinite(threshold) || !isfinite(knee) || !isfinite(intensity)) return;
    if (threshold < 0.0f || knee < 0.0f || intensity < 0.0f) return;
    g_sang.bloom.params[0] = threshold;
    g_sang.bloom.params[1] = knee;
    g_sang.bloom.params[2] = intensity;
}

// Poids des deux échelles + rayons du flou (texels, ENTIERS bornés [1, 8]).
// Mêmes gardes : non fini / négatif / hors bornes → ignoré.
void sang_gpu_set_bloom_shape(float weight_half, float weight_quarter, float radius_half, float radius_quarter) {
    if (!isfinite(weight_half) || !isfinite(weight_quarter) ||
        !isfinite(radius_half) || !isfinite(radius_quarter)) return;
    if (weight_half < 0.0f || weight_quarter < 0.0f) return;
    if (radius_half < SANG_GPU_BLOOM_RADIUS_MIN || radius_half > SANG_GPU_BLOOM_RADIUS_MAX ||
        radius_quarter < SANG_GPU_BLOOM_RADIUS_MIN || radius_quarter > SANG_GPU_BLOOM_RADIUS_MAX) return;
    // Le contrat est « rayon entier en texels » : refuser une valeur
    // fractionnaire au lieu de la tronquer silencieusement dans WGSL.
    // Le cast est sûr ici car les bornes ci-dessus garantissent 1..8.
    if ((float)(uint32_t)radius_half != radius_half ||
        (float)(uint32_t)radius_quarter != radius_quarter) return;
    g_sang.bloom.params2[0] = weight_half;
    g_sang.bloom.params2[1] = weight_quarter;
    g_sang.bloom.params2[2] = radius_half;
    g_sang.bloom.params2[3] = radius_quarter;
}

// Mots u32 bruts de la config bloom stagée — prouve le layout Blood ↔ C SANS
// GPU. out[0..3] = params (seuil, knee, intensité, pad), out[4..7] = params2
// (poids_demi, poids_quart, rayon_demi, rayon_quart), out[8] = enabled,
// out[9] = ready GPU. Rend 10.
uint64_t sang_gpu_debug_read_bloom(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 10uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    const float *f = (const float *)&g_sang.bloom;
    for (uint64_t k = 0u; k < 8uLL; k++) {
        out[k] = sang_f32_word(f[k]);
    }
    out[8] = (uint64_t)g_sang.bloom_enabled;
#if SANG_GPU_HAS_WGPU
    out[9] = (g_sang.bloom_ready || g_sang.bloom_pyr_ready) ? 1uLL : 0uLL;
#else
    out[9] = 0uLL;
#endif
    // R8 : compatibilité ascendante — les 10 premiers mots sont inchangés ;
    // quality (0 classique / 1 pyramide) et rayon pyramide s'ajoutent à partir
    // de out[10]/out[11] quand l'appelant fournit 12 mots.
    if (out_cap >= 12uLL) {
        out[10] = (uint64_t)g_sang.bloom_quality;
        out[11] = sang_f32_word(g_sang.bloom_pyr_radius);
        return 12uLL;
    }
    return 10uLL;
}


// ---------------------------------------------------------------------------
// R7 — environnement analytique / détail / brouillard (API CPU stagée, relue
// par sang_gpu_debug_read_env / sang_gpu_env_info pour les tests SANS GPU).
// Tous les bits sont DÉSACTIVÉS par défaut (reset → flags = 0).
// ---------------------------------------------------------------------------

static void sang_gpu_env_sync(SangGpu *s) {
    s->env.flags[0] = (uint32_t)s->env_active_flags;
}

static void sang_gpu_env_toggle(SangGpu *s, uint32_t bit, uint64_t on) {
    if (on) s->env_active_flags |= bit; else s->env_active_flags &= ~bit;
    sang_gpu_env_sync(s);
}

void sang_gpu_set_env_enabled(uint64_t on) { sang_gpu_env_toggle(&g_sang, SANG_GPU_ENV_FLAG_ENV, on); }
void sang_gpu_set_env_neon_enabled(uint64_t on) { sang_gpu_env_toggle(&g_sang, SANG_GPU_ENV_FLAG_NEON, on); }
void sang_gpu_set_env_detail_enabled(uint64_t on) { sang_gpu_env_toggle(&g_sang, SANG_GPU_ENV_FLAG_DETAIL, on); }
void sang_gpu_set_env_wet_enabled(uint64_t on) { sang_gpu_env_toggle(&g_sang, SANG_GPU_ENV_FLAG_WET, on); }
void sang_gpu_set_env_fog_enabled(uint64_t on) { sang_gpu_env_toggle(&g_sang, SANG_GPU_ENV_FLAG_FOG, on); }
void sang_gpu_set_env_view_directional(uint64_t on) {
    sang_gpu_env_toggle(&g_sang, SANG_GPU_ENV_FLAG_VIEWDIR, on);
    g_sang.env.view_dir[3] = on ? 1.0f : 0.0f;
}

// 10 flottants : sky.rgb, horizon.rgb, ground.rgb, intensité. Non finis ou
// négatifs → appel ignoré (défauts conservés). n < 10 → BAD_ARG.
void sang_gpu_set_env_colors(const float *v, uint64_t n) {
    if (!v || n < 10uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 10; i++) {
        if (!isfinite(v[i]) || v[i] < 0.0f) return;
    }
    for (int i = 0; i < 3; i++) {
        g_sang.env.sky[i] = v[i];
        g_sang.env.horizon[i] = v[3 + i];
        g_sang.env.ground[i] = v[6 + i];
    }
    g_sang.env.env_params[0] = v[9];
}

// 7 flottants : couleur.rgb, dir_x, dir_z, intensité, netteté. La direction
// horizontale est normalisée (garde : longueur nulle → appel ignoré).
void sang_gpu_set_env_neon(const float *v, uint64_t n) {
    if (!v || n < 7uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 7; i++) {
        if (!isfinite(v[i]) || v[i] < 0.0f) return;
    }
    float dx = v[3], dz = v[4];
    float l = sqrtf(dx * dx + dz * dz);
    if (!(l > 0.000001f)) return;
    for (int i = 0; i < 3; i++) g_sang.env.neon_color[i] = v[i];
    g_sang.env.neon_dir[0] = dx / l;
    g_sang.env.neon_dir[1] = dz / l;
    g_sang.env.neon_dir[2] = v[6]; // netteté
    g_sang.env.neon_dir[3] = 0.0f;
    g_sang.env.env_params[1] = v[5];
}

// 3 flottants : direction VERS l'observateur (normalisée avec garde).
void sang_gpu_set_env_view_dir(const float *v, uint64_t n) {
    if (!v || n < 3uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    if (!isfinite(v[0]) || !isfinite(v[1]) || !isfinite(v[2])) return;
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 0.000001f)) return;
    g_sang.env.view_dir[0] = v[0] / l;
    g_sang.env.view_dir[1] = v[1] / l;
    g_sang.env.view_dir[2] = v[2] / l;
}

// 4 flottants : force albedo [0,1], force roughness [0,1], force normale
// [0,1], échelle > 0. Tout le lot est ignoré si une valeur est invalide.
void sang_gpu_set_env_detail(const float *v, uint64_t n) {
    if (!v || n < 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 4; i++) {
        if (!isfinite(v[i]) || v[i] < 0.0f) return;
    }
    if (v[0] > 1.0f || v[1] > 1.0f || v[2] > 1.0f || !(v[3] > 0.0f)) return;
    for (int i = 0; i < 4; i++) g_sang.env.detail[i] = v[i];
}

void sang_gpu_set_env_wetness(float w) {
    if (!isfinite(w) || w < 0.0f || w > 1.0f) return;
    g_sang.env.wet[0] = w;
}

// 4 flottants : rgb linéaire + densité (>= 0). Ignoré si invalide.
void sang_gpu_set_env_fog_color(const float *v, uint64_t n) {
    if (!v || n < 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 4; i++) {
        if (!isfinite(v[i]) || v[i] < 0.0f) return;
    }
    for (int i = 0; i < 4; i++) g_sang.env.fog_color[i] = v[i];
}

// start/end : fin > début (sinon ignoré).
void sang_gpu_set_env_fog_span(float start, float end) {
    if (!isfinite(start) || !isfinite(end) || !(end > start)) return;
    g_sang.env.fog_params[0] = start;
    g_sang.env.fog_params[1] = end;
}

// base = hauteur de référence, falloff > 0 (décroissance verticale).
void sang_gpu_set_env_fog_height(float base, float falloff) {
    if (!isfinite(base) || !isfinite(falloff) || !(falloff > 0.0f)) return;
    g_sang.env.fog_params[2] = base;
    g_sang.env.fog_params[3] = falloff;
}

// 3 flottants : point focal (joueur) du brouillard ortho.
void sang_gpu_set_env_fog_focus(const float *v, uint64_t n) {
    if (!v || n < 3uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    if (!isfinite(v[0]) || !isfinite(v[1]) || !isfinite(v[2])) return;
    for (int i = 0; i < 3; i++) g_sang.env.fog_focus[i] = v[i];
}

// Mode de distance du brouillard : 1 = distance horizontale au point focal
// (caméra orthographique), 0 = distance 3D à l'œil (perspective). Explicite.
void sang_gpu_set_env_fog_ortho(uint64_t on) {
    g_sang.env.fog_focus[3] = on ? 1.0f : 0.0f;
}

// 12 mots : flags, env, neon, viewdir, detail, wet, fog, fog_ortho, puis bits
// des flottants wetness, intensité env, échelle détail, densité fog. Rend 12.
uint64_t sang_gpu_env_info(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 12uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    uint32_t fl = (uint32_t)g_sang.env_active_flags;
    out[0] = (uint64_t)fl;
    out[1] = (fl & SANG_GPU_ENV_FLAG_ENV) ? 1uLL : 0uLL;
    out[2] = (fl & SANG_GPU_ENV_FLAG_NEON) ? 1uLL : 0uLL;
    out[3] = (fl & SANG_GPU_ENV_FLAG_VIEWDIR) ? 1uLL : 0uLL;
    out[4] = (fl & SANG_GPU_ENV_FLAG_DETAIL) ? 1uLL : 0uLL;
    out[5] = (fl & SANG_GPU_ENV_FLAG_WET) ? 1uLL : 0uLL;
    out[6] = (fl & SANG_GPU_ENV_FLAG_FOG) ? 1uLL : 0uLL;
    out[7] = g_sang.env.fog_focus[3] > 0.5f ? 1uLL : 0uLL;
    out[8] = sang_f32_word(g_sang.env.wet[0]);
    out[9] = sang_f32_word(g_sang.env.env_params[0]);
    out[10] = sang_f32_word(g_sang.env.detail[3]);
    out[11] = sang_f32_word(g_sang.env.fog_color[3]);
    return 12uLL;
}


// ---------------------------------------------------------------------------
// R8 — post-process : SSAO, FXAA, étalonnage, dithering, bloom pyramide.
// Config stagée côté CPU, relue par sang_gpu_post_info / debug_read_post.
// ---------------------------------------------------------------------------

static void sang_gpu_post_toggle(SangGpu *s, uint32_t bit, uint64_t on) {
    if (on) s->post.flags |= bit; else s->post.flags &= ~bit;
}

void sang_gpu_set_post_ssao_enabled(uint64_t on) { sang_gpu_post_toggle(&g_sang, SANG_GPU_POST_FLAG_SSAO, on); }
void sang_gpu_set_post_fxaa_enabled(uint64_t on) { sang_gpu_post_toggle(&g_sang, SANG_GPU_POST_FLAG_FXAA, on); }
void sang_gpu_set_post_grade_enabled(uint64_t on) { sang_gpu_post_toggle(&g_sang, SANG_GPU_POST_FLAG_GRADE, on); }
void sang_gpu_set_post_dither_enabled(uint64_t on) { sang_gpu_post_toggle(&g_sang, SANG_GPU_POST_FLAG_DITHER, on); }

// SSAO : rayon monde > 0, intensité >= 0, biais >= 0 (non finis ignorés).
void sang_gpu_set_post_ssao(float radius, float intensity, float bias) {
    if (!isfinite(radius) || !isfinite(intensity) || !isfinite(bias)) return;
    if (!(radius > 0.0f) || intensity < 0.0f || bias < 0.0f) return;
    g_sang.post.ssao_radius = radius;
    g_sang.post.ssao_intensity = intensity;
    g_sang.post.ssao_bias = bias;
}

// Projection SSAO explicite : 1 = orthographique, 0 = perspective.
void sang_gpu_set_post_ssao_ortho(uint64_t on) {
    g_sang.post.ssao_ortho = on ? 1 : 0;
}

// FXAA : seuil de range luma [0,1] et subpix [0,1].
void sang_gpu_set_post_fxaa(float threshold, float subpix) {
    if (!isfinite(threshold) || !isfinite(subpix)) return;
    if (threshold < 0.0f || threshold > 1.0f || subpix < 0.0f || subpix > 1.0f) return;
    g_sang.post.fxaa_threshold = threshold;
    g_sang.post.fxaa_subpix = subpix;
}

// Étalonnage : contraste > 0, saturation >= 0, vignette [0,1].
void sang_gpu_set_post_grade(float contrast, float saturation, float vignette) {
    if (!isfinite(contrast) || !isfinite(saturation) || !isfinite(vignette)) return;
    if (!(contrast > 0.0f) || saturation < 0.0f || vignette < 0.0f || vignette > 1.0f) return;
    g_sang.post.grade_contrast = contrast;
    g_sang.post.grade_saturation = saturation;
    g_sang.post.grade_vignette = vignette;
}

// 6 flottants : teinte linéaire ajoutée aux ombres (rgb) puis hautes lumières (rgb).
void sang_gpu_set_post_grade_tints(const float *v, uint64_t n) {
    if (!v || n < 6uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 6; i++) {
        if (!isfinite(v[i])) return;
    }
    for (int i = 0; i < 3; i++) {
        g_sang.post.shadows_tint[i] = v[i];
        g_sang.post.highlights_tint[i] = v[3 + i];
    }
}

// Force du dithering [0, 4].
void sang_gpu_set_post_dither(float strength) {
    if (!isfinite(strength) || strength < 0.0f || strength > 4.0f) return;
    g_sang.post.dither_strength = strength;
}

// Bloom : mode qualité explicite (0 = classique 2 échelles R5, 1 = pyramide
// 5 niveaux R8). Toute autre valeur est ignorée (défaut conservé).
void sang_gpu_set_bloom_quality(uint64_t mode) {
    if (mode > 1uLL) return;
    g_sang.bloom_quality = (int)mode;
}

// Rayon des taps de la pyramide bloom [0.25, 4.0] (entrées hors bornes/non
// finies ignorées — jamais de troncature).
void sang_gpu_set_bloom_pyramid_radius(float radius) {
    if (!isfinite(radius)) return;
    if (radius < SANG_GPU_BLOOM_PYR_RADIUS_MIN || radius > SANG_GPU_BLOOM_PYR_RADIUS_MAX) return;
    g_sang.bloom_pyr_radius = radius;
}

// 10 mots : flags, ssao, fxaa, grade, dither, ssao_ortho, post_ready,
// bloom_pyr_ready, bloom_quality, rayon pyramide (bits f32).
uint64_t sang_gpu_post_info(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 10uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    uint32_t fl = g_sang.post.flags;
    out[0] = (uint64_t)fl;
    out[1] = (fl & SANG_GPU_POST_FLAG_SSAO) ? 1uLL : 0uLL;
    out[2] = (fl & SANG_GPU_POST_FLAG_FXAA) ? 1uLL : 0uLL;
    out[3] = (fl & SANG_GPU_POST_FLAG_GRADE) ? 1uLL : 0uLL;
    out[4] = (fl & SANG_GPU_POST_FLAG_DITHER) ? 1uLL : 0uLL;
    out[5] = g_sang.post.ssao_ortho ? 1uLL : 0uLL;
#if SANG_GPU_HAS_WGPU
    out[6] = g_sang.post_ready ? 1uLL : 0uLL;
    out[7] = g_sang.bloom_pyr_ready ? 1uLL : 0uLL;
#else
    out[6] = 0uLL;
    out[7] = 0uLL;
#endif
    out[8] = (uint64_t)g_sang.bloom_quality;
    out[9] = sang_f32_word(g_sang.bloom_pyr_radius);
    return 10uLL;
}

// 20 mots : flags, ortho, puis bits f32 (rayon, intensité, biais, fxaa seuil,
// subpix, contraste, saturation, vignette, ombres rgb, hautes lumières rgb,
// dither force). Preuve de config SANS GPU. Rend 20.
uint64_t sang_gpu_debug_read_post(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 20uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    const SangGpuPost *p = &g_sang.post;
    out[0] = (uint64_t)p->flags;
    out[1] = (uint64_t)p->ssao_ortho;
    out[2] = sang_f32_word(p->ssao_radius);
    out[3] = sang_f32_word(p->ssao_intensity);
    out[4] = sang_f32_word(p->ssao_bias);
    out[5] = sang_f32_word(p->fxaa_threshold);
    out[6] = sang_f32_word(p->fxaa_subpix);
    out[7] = sang_f32_word(p->grade_contrast);
    out[8] = sang_f32_word(p->grade_saturation);
    out[9] = sang_f32_word(p->grade_vignette);
    for (int i = 0; i < 3; i++) {
        out[10 + i] = sang_f32_word(p->shadows_tint[i]);
        out[13 + i] = sang_f32_word(p->highlights_tint[i]);
    }
    out[16] = sang_f32_word(p->dither_strength);
    out[17] = 0uLL;
    out[18] = 0uLL;
    out[19] = 0uLL;
    return 20uLL;
}


// ---------------------------------------------------------------------------
// R9 — API FX (particules/rubans/décalques/cutout/silhouette). Validation
// stricte : non fini/invalide → BAD_ARG (2) sans écriture ; budget → rejet du
// lot entier + FX_CAPACITY (19) + overflow++; jamais de troncature silencieuse.
// ---------------------------------------------------------------------------

static int sang_gpu_fx_int_range(float x, int lo, int hi) {
    if (!isfinite(x)) return 0;
    if (x < (float)lo || x > (float)hi) return 0;
    return (float)(int)x == x;
}

static void sang_gpu_fx_recompute_mask(SangGpu *s) {
    uint64_t cnt = 0u;
    for (int i = 0; i < 32; i++) {
        uint32_t w = s->fx_cutout_mask[i];
        while (w) { cnt += (uint64_t)(w & 1u); w >>= 1; }
    }
    s->fx_cutout_material_count = cnt;
    s->fx_cutout_mask_any = cnt > 0u ? 1 : 0;
}

uint64_t sang_gpu_fx_submit_sprites(const float *data, uint64_t n, uint64_t additive) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    if (!data || n < 16uLL || (n % 16uLL) != 0uLL) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    uint64_t count = n / 16uLL;
    SangGpuFxSprite *dst = additive ? g_sang.fx_sprites_add : g_sang.fx_sprites_pre;
    uint64_t *cnt = additive ? &g_sang.fx_sprites_add_count : &g_sang.fx_sprites_pre_count;
    if (!dst) { g_sang.last_error = SANG_GPU_ERR_FX; return 0uLL; }
    if (count > (uint64_t)SANG_GPU_FX_MAX_SPRITES || *cnt > (uint64_t)SANG_GPU_FX_MAX_SPRITES - count) {
        g_sang.last_error = SANG_GPU_ERR_FX_CAPACITY;
        g_sang.fx_overflow += 1u;
        return 0uLL;
    }
    for (uint64_t i = 0u; i < count; i++) {
        const float *f = data + i * 16uLL;
        int ok = 1;
        for (int k = 0; k < 4; k++) ok = ok && isfinite(f[k]); // pos+seed
        ok = ok && isfinite(f[4]) && f[4] >= 0.0f; // half_w
        ok = ok && isfinite(f[5]) && f[5] >= 0.0f; // half_h
        ok = ok && isfinite(f[6]); // rotation
        ok = ok && sang_gpu_fx_int_range(f[7], 0, 6); // shape
        ok = ok && isfinite(f[8]) && f[8] >= 0.0f; // color r
        ok = ok && isfinite(f[9]) && f[9] >= 0.0f;
        ok = ok && isfinite(f[10]) && f[10] >= 0.0f;
        ok = ok && isfinite(f[11]) && f[11] >= 0.0f && f[11] <= 1.0f; // alpha
        ok = ok && isfinite(f[12]) && isfinite(f[13]) && isfinite(f[14]); // dir
        ok = ok && sang_gpu_fx_int_range(f[15], 0, 2); // orientation
        if (ok && (int)f[15] == 2) {
            float l2 = f[12] * f[12] + f[13] * f[13] + f[14] * f[14];
            if (!(l2 > 0.000001f)) ok = 0;
        }
        if (!ok) {
            g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
            return 0uLL;
        }
    }
    memcpy(dst + *cnt, data, (size_t)count * sizeof(SangGpuFxSprite));
    *cnt += count;
    return 1uLL;
}

uint64_t sang_gpu_fx_submit_ribbon(const float *points, uint64_t n, const float *color, uint64_t n_color, uint64_t additive) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    if (!points || !color || n < 10uLL || (n % 5uLL) != 0uLL || n_color < 3uLL) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    for (int k = 0; k < 3; k++) {
        if (!isfinite(color[k]) || color[k] < 0.0f) {
            g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
            return 0uLL;
        }
    }
    uint64_t npoints = n / 5uLL;
    if (npoints < 2uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    uint64_t segs = npoints - 1u;
    SangGpuFxRibbonSeg *dst = additive ? g_sang.fx_ribbons_add : g_sang.fx_ribbons_pre;
    uint64_t *ribs = additive ? &g_sang.fx_rib_add_ribbons : &g_sang.fx_rib_pre_ribbons;
    uint64_t *pts = additive ? &g_sang.fx_rib_add_points : &g_sang.fx_rib_pre_points;
    uint64_t *sc = additive ? &g_sang.fx_rib_add_segs : &g_sang.fx_rib_pre_segs;
    if (!dst) { g_sang.last_error = SANG_GPU_ERR_FX; return 0uLL; }
    if (npoints > (uint64_t)SANG_GPU_FX_MAX_RIBBON_POINTS || segs > (uint64_t)SANG_GPU_FX_MAX_RIBBON_SEGMENTS ||
        *pts > (uint64_t)SANG_GPU_FX_MAX_RIBBON_POINTS - npoints ||
        *sc > (uint64_t)SANG_GPU_FX_MAX_RIBBON_SEGMENTS - segs) {
        g_sang.last_error = SANG_GPU_ERR_FX_CAPACITY;
        g_sang.fx_overflow += 1u;
        return 0uLL;
    }
    for (uint64_t i = 0u; i < npoints; i++) {
        const float *p = points + i * 5uLL;
        int ok = isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]) &&
                 isfinite(p[3]) && p[3] >= 0.0f &&
                 isfinite(p[4]) && p[4] >= 0.0f && p[4] <= 1.0f;
        if (!ok) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    }
    float seed_base = 0.37f * (float)(*ribs + 1u) + 0.11f;
    for (uint64_t i = 0u; i < segs; i++) {
        SangGpuFxRibbonSeg seg;
        memset(&seg, 0, sizeof(seg));
        const float *a = points + i * 5uLL;
        const float *b = points + (i + 1u) * 5uLL;
        seg.p0[0] = a[0]; seg.p0[1] = a[1]; seg.p0[2] = a[2]; seg.p0[3] = a[3];
        seg.p1[0] = b[0]; seg.p1[1] = b[1]; seg.p1[2] = b[2]; seg.p1[3] = b[3];
        seg.alpha_seed[0] = a[4]; seg.alpha_seed[1] = b[4];
        seg.alpha_seed[2] = seed_base + 0.11f * (float)i;
        seg.color[0] = color[0]; seg.color[1] = color[1]; seg.color[2] = color[2];
        dst[*sc + i] = seg;
    }
    *sc += segs;
    *pts += npoints;
    *ribs += 1u;
    return 1uLL;
}

uint64_t sang_gpu_fx_submit_decals(const float *data, uint64_t n, uint64_t additive) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    if (!data || n < 16uLL || (n % 16uLL) != 0uLL) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    uint64_t count = n / 16uLL;
    SangGpuFxDecal *dst = additive ? g_sang.fx_decals_add : g_sang.fx_decals_pre;
    uint64_t *cnt = additive ? &g_sang.fx_decals_add_count : &g_sang.fx_decals_pre_count;
    if (!dst) { g_sang.last_error = SANG_GPU_ERR_FX; return 0uLL; }
    if (count > (uint64_t)SANG_GPU_FX_MAX_DECALS || *cnt > (uint64_t)SANG_GPU_FX_MAX_DECALS - count) {
        g_sang.last_error = SANG_GPU_ERR_FX_CAPACITY;
        g_sang.fx_overflow += 1u;
        return 0uLL;
    }
    for (uint64_t i = 0u; i < count; i++) {
        const float *f = data + i * 16uLL;
        int ok = 1;
        for (int k = 0; k < 4; k++) ok = ok && isfinite(f[k]); // pos+seed
        ok = ok && isfinite(f[4]) && f[4] >= 0.0f; // half_w
        ok = ok && isfinite(f[5]) && f[5] >= 0.0f; // half_h
        ok = ok && isfinite(f[6]); // rotation
        ok = ok && sang_gpu_fx_int_range(f[7], 0, 4); // shape
        ok = ok && isfinite(f[8]) && f[8] >= 0.0f;
        ok = ok && isfinite(f[9]) && f[9] >= 0.0f;
        ok = ok && isfinite(f[10]) && f[10] >= 0.0f;
        ok = ok && isfinite(f[11]) && f[11] >= 0.0f && f[11] <= 1.0f;
        ok = ok && isfinite(f[12]) && f[12] >= 0.0f && f[12] <= 1.0f; // fill
        ok = ok && isfinite(f[13]) && isfinite(f[14]) && isfinite(f[15]);
        if (!ok) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    }
    memcpy(dst + *cnt, data, (size_t)count * sizeof(SangGpuFxDecal));
    *cnt += count;
    return 1uLL;
}

void sang_gpu_set_fx_camera(const float *v, uint64_t n) {
    if (!v || n < 5uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 5; i++) {
        if (!isfinite(v[i])) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    }
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 0.000001f) || !(v[3] > 0.0f) || !(v[4] > v[3])) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return;
    }
    g_sang.fx_view_dir[0] = v[0] / l;
    g_sang.fx_view_dir[1] = v[1] / l;
    g_sang.fx_view_dir[2] = v[2] / l;
    g_sang.fx_near = v[3];
    g_sang.fx_far = v[4];
}

void sang_gpu_set_fx_orthographic(uint64_t on) { g_sang.fx_ortho = on ? 1 : 0; }

void sang_gpu_set_fx_soft_distance(float d) {
    if (!isfinite(d) || !(d > 0.0f)) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    g_sang.fx_soft_distance = d;
}

void sang_gpu_set_fx_decal_offset(float y) {
    if (!isfinite(y) || y < 0.0f) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    g_sang.fx_decal_offset = y;
}

void sang_gpu_set_fx_cutout_enabled(uint64_t on) { g_sang.fx_cutout_enabled = on ? 1 : 0; }

// XRAY : passe de silhouettes masquees (mode fx 7). color = rgb (3 flottants),
// params = pitch_px, scan_speed, contour, time (4 flottants).
void sang_gpu_xray_set_enabled(uint64_t on) { g_sang.xray_enabled = on ? 1 : 0; }
void sang_gpu_set_fx_xray(uint64_t on) { g_sang.fx_xray = on ? 1 : 0; }
void sang_gpu_xray_set_params(const float *color, uint64_t color_n, const float *params, uint64_t params_n) {
    if (!color || color_n < 3uLL || !params || params_n < 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.xray_color, color, 3u * sizeof(float));
    memcpy(g_sang.xray_params, params, 4u * sizeof(float));
}

void sang_gpu_set_fx_cutout(const float *v, uint64_t n) {
    if (!v || n < 5uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 5; i++) {
        if (!isfinite(v[i])) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    }
    if (!(v[3] > 0.0f) || v[4] < 0.0f) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 3; i++) g_sang.fx_cutout_focus[i] = v[i];
    g_sang.fx_cutout_radius_px = v[3];
    g_sang.fx_cutout_softness_px = v[4];
}

uint64_t sang_gpu_set_fx_cutout_material(uint64_t index, uint64_t on) {
    if (index >= (uint64_t)SANG_GPU_FX_MAX_CUTOUT_MATERIALS) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    uint32_t bit = 1u << (uint32_t)(index & 31u);
    uint32_t wi = (uint32_t)(index >> 5u);
    if (on) g_sang.fx_cutout_mask[wi] |= bit;
    else g_sang.fx_cutout_mask[wi] &= ~bit;
    sang_gpu_fx_recompute_mask(&g_sang);
    return 1uLL;
}

static SangGpuModel *sang_gpu_model_of(uint64_t model_id);

// R9 : opt-in découpe pour un modèle statique persistant (bâtiment/prop).
uint64_t sang_gpu_set_fx_cutout_model(uint64_t model_id, uint64_t on) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || !m->is_static) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    m->cutout_enabled = on ? 1 : 0;
    return 1uLL;
}

void sang_gpu_set_fx_silhouette_enabled(uint64_t on) { g_sang.fx_silhouette_enabled = on ? 1 : 0; }

void sang_gpu_set_fx_silhouette(const float *v, uint64_t n) {
    if (!v || n < 9uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 9; i++) {
        if (!isfinite(v[i])) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    }
    if (!(v[3] > 0.0f) || !(v[4] > 0.0f) || v[5] < 0.0f || v[6] < 0.0f || v[7] < 0.0f ||
        v[8] < 0.0f || v[8] > 1.0f) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return;
    }
    for (int i = 0; i < 3; i++) g_sang.fx_sil_pos[i] = v[i];
    g_sang.fx_sil_hw = v[3];
    g_sang.fx_sil_hh = v[4];
    for (int i = 0; i < 3; i++) g_sang.fx_sil_color[i] = v[5 + i];
    g_sang.fx_sil_alpha = v[8];
}

// 24 mots : flags/états + bits f32 des paramètres (layout documenté).
uint64_t sang_gpu_fx_info(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 24uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    out[0] = (uint64_t)g_sang.fx_ortho;
    out[1] = (uint64_t)g_sang.fx_cutout_enabled;
    out[2] = g_sang.fx_cutout_material_count;
    out[3] = (uint64_t)g_sang.fx_silhouette_enabled;
    out[4] = sang_f32_word(g_sang.fx_near);
    out[5] = sang_f32_word(g_sang.fx_far);
    out[6] = sang_f32_word(g_sang.fx_soft_distance);
    out[7] = sang_f32_word(g_sang.fx_decal_offset);
    for (int i = 0; i < 3; i++) out[8 + i] = sang_f32_word(g_sang.fx_view_dir[i]);
    for (int i = 0; i < 3; i++) out[11 + i] = sang_f32_word(g_sang.fx_cutout_focus[i]);
    out[14] = sang_f32_word(g_sang.fx_cutout_radius_px);
    out[15] = sang_f32_word(g_sang.fx_cutout_softness_px);
    out[16] = sang_f32_word(g_sang.fx_sil_hw);
    out[17] = sang_f32_word(g_sang.fx_sil_hh);
    for (int i = 0; i < 3; i++) out[18 + i] = sang_f32_word(g_sang.fx_sil_color[i]);
    out[21] = sang_f32_word(g_sang.fx_sil_alpha);
    out[22] = 0uLL;
    out[23] = 0uLL;
    return 24uLL;
}

uint64_t sang_gpu_fx_stats(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 12uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    out[0] = g_sang.stat_fx_sprite_count;
    out[1] = g_sang.stat_fx_ribbon_count;
    out[2] = g_sang.stat_fx_ribbon_point_count;
    out[3] = g_sang.stat_fx_ribbon_segment_count;
    out[4] = g_sang.stat_fx_decal_count;
    out[5] = g_sang.stat_fx_draws;
    out[6] = g_sang.stat_fx_sprite_draws;
    out[7] = g_sang.stat_fx_ribbon_draws;
    out[8] = g_sang.stat_fx_decal_draws;
    out[9] = g_sang.stat_fx_silhouette_draws;
    out[10] = g_sang.stat_fx_cutout_active;
    out[11] = g_sang.fx_overflow;
    return 12uLL;
}

// 52 mots u32 bruts de l'uniforme SangGpuEnv stagé (208 o) — preuve de layout
// Blood ↔ C SANS GPU. Rend 52 (ou 0 si cap < 52).
uint64_t sang_gpu_debug_read_env(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 52uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    const uint32_t *w = (const uint32_t *)&g_sang.env;
    for (uint64_t k = 0u; k < 52uLL; k++) out[k] = (uint64_t)w[k];
    return 52uLL;
}

// Mots u32 bruts de la lumière stagée d'index i (16 mots = 64 octets) — prouve
// le layout @repr(C) Blood ↔ C sans GPU.
uint64_t sang_gpu_debug_read_light(uint64_t i, uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 16uLL || i >= g_sang.light_count) return 0uLL;
    const float *f = (const float *)&g_sang.lights[i];
    for (int k = 0; k < 16; k++) out[k] = sang_f32_word(f[k]);
    return 16uLL;
}

// Info HDR de debug (resize/lifetime) : [enabled, ready, gbuf_w, gbuf_h,
// recreations, gbuf_format, light_count, debug_view, hdr_color_ready,
// hdr_color_format].
uint64_t sang_gpu_debug_hdr_info(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 10uLL) return 0uLL;
    out[0] = g_sang.hdr_enabled ? 1uLL : 0uLL;
#if SANG_GPU_HAS_WGPU
    out[1] = g_sang.hdr_ready ? 1uLL : 0uLL;
    out[2] = (uint64_t)g_sang.gbuf_w;
    out[3] = (uint64_t)g_sang.gbuf_h;
    out[4] = g_sang.gbuf_recreations;
    out[5] = (uint64_t)g_sang.gbuf_fmt;
    out[8] = (g_sang.hdr_color_view != NULL) ? 1uLL : 0uLL;
    out[9] = (g_sang.hdr_color_view != NULL) ? (uint64_t)g_sang.gbuf_fmt : 0uLL;
#else
    out[1] = 0uLL;
    out[2] = 0uLL;
    out[3] = 0uLL;
    out[4] = 0uLL;
    out[5] = 0uLL;
    out[8] = 0uLL;
    out[9] = 0uLL;
#endif
    out[6] = g_sang.light_count;
    out[7] = (uint64_t)g_sang.deferred.params[2];
    return 10uLL;
}

// ---------------------------------------------------------------------------
// R2 — modèles GPU persistants, instances skinnées, stats. Les fonctions CPU
// (upload/free/submit/stats/debug layout) fonctionnent SANS GPU : les copies CPU
// sont relues mot à mot par les debug_read_* pour les tests de layout.
// ---------------------------------------------------------------------------

#if SANG_GPU_HAS_WGPU
// Libère les objets GPU d'un modèle (buffers + bind group) sans toucher aux
// copies CPU : le modèle sera recréé paresseusement au prochain draw.
static void sang_gpu_release_model_gpu(SangGpuModel *m) {
    if (m->bg) wgpuBindGroupRelease(m->bg);
    if (m->inst_buf) wgpuBufferRelease(m->inst_buf);
    if (m->mat_buf) wgpuBufferRelease(m->mat_buf);
    if (m->index_buf) wgpuBufferRelease(m->index_buf);
    if (m->vert_buf) wgpuBufferRelease(m->vert_buf);
    // R6 : objets GPU texturés du modèle.
    if (m->tex_bg) wgpuBindGroupRelease(m->tex_bg);
    if (m->mat_slots_buf) wgpuBufferRelease(m->mat_slots_buf);
    if (m->tex_info_buf) wgpuBufferRelease(m->tex_info_buf);
    m->bg = NULL;
    m->inst_buf = NULL;
    m->mat_buf = NULL;
    m->index_buf = NULL;
    m->vert_buf = NULL;
    m->tex_bg = NULL;
    m->mat_slots_buf = NULL;
    m->tex_info_buf = NULL;
    m->tex_bg_generation = 0u;
    m->inst_buf_cap = 0u;
    m->gpu_ready = 0;
    m->frame_ok = 0;
}
#endif

// Libère un slot modèle (copies CPU + buffers GPU le cas échéant) et le remet
// à zéro, EN PRÉSERVANT la génération : un model_id déjà émis reste invalide
// jusqu'à ce que la génération boucle (2^32 uploads du même slot).
static void sang_gpu_free_model_slot(SangGpuModel *m) {
    if (!m || !m->used) return;
    uint32_t gen = m->generation;
#if SANG_GPU_HAS_WGPU
    sang_gpu_release_model_gpu(m);
#endif
    free(m->cpu_verts);
    free(m->cpu_indices);
    free(m->cpu_materials);
    free(m->cpu_instances);
    free(m->cpu_mat_slots);      // R6
    free(m->cpu_slot_textures);  // R6
    memset(m, 0, sizeof(*m));
    m->generation = gen;
}

// Décode et valide un model_id générationnel : (génération << 8) | (slot + 1).
// Rend NULL si le slot est hors plage, si la génération est nulle, si le slot
// est libre, ou si la génération ne correspond pas (ancien id après free +
// réupload : refusé).
static SangGpuModel *sang_gpu_model_of(uint64_t model_id) {
    uint64_t slot_part = model_id & 0xFFuLL;
    uint64_t gen = model_id >> 8u;
    if (slot_part == 0uLL || slot_part > SANG_GPU_MAX_MODELS || gen == 0uLL || gen > 0xFFFFFFFFuLL) return NULL;
    SangGpuModel *m = &g_sang.models[slot_part - 1u];
    if (!m->used || m->generation != (uint32_t)gen) return NULL;
    return m;
}

// R11 : met à jour la lueur d'un matériau d'un modèle R2 (copie CPU + buffer
// GPU si déjà créé). Validation stricte : aucune écriture partielle en cas
// d'argument invalide. Le GPU write est ordonné sur la queue avant le present.
uint64_t sang_gpu_model_set_material_glow(uint64_t model_id, uint64_t index,
                                          const float *emissive, uint64_t n,
                                          uint64_t mode, float phase) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || !emissive || n < 4uLL || index >= m->material_count ||
        mode > 3uLL || !isfinite(phase)) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    for (int i = 0; i < 4; i++) {
        if (!isfinite(emissive[i]) || emissive[i] < 0.0f) {
            g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
            return 0uLL;
        }
    }
    SangGpuModelMaterial *mm = &m->cpu_materials[index];
    for (int i = 0; i < 4; i++) mm->emissive[i] = emissive[i];
    // flags : bit0 double_sided conservé, bits 1..2 = mode de lueur.
    mm->flags = (mm->flags & ~6u) | ((uint32_t)(mode & 3uLL) << 1u);
    // pad : phase en milliradians (0..6283), lue par le shader via f32(pad)*0.001.
    double ph = fmod((double)phase, 6.283185307179586);
    if (ph < 0.0) ph += 6.283185307179586;
    mm->pad = (uint32_t)lround(ph * 1000.0);
#if SANG_GPU_HAS_WGPU
    if (m->gpu_ready && g_sang.queue && m->mat_buf) {
        wgpuQueueWriteBuffer(g_sang.queue, m->mat_buf,
                             (uint64_t)index * sizeof(SangGpuModelMaterial),
                             mm, sizeof(SangGpuModelMaterial));
    }
#endif
    return 1uLL;
}

// Upload UNIQUE d'un modèle : copie les vertices de bind (position, normale, UV,
// joints, 4 poids, index matériau), les indices et les matériaux dans un slot
// persistant. Les buffers GPU sont créés paresseusement au premier draw et ne
// sont JAMAIS re-uploadés par frame. Rend le model_id générationnel
// ((génération << 8) | (slot + 1)), 0 si erreur — un ancien id est refusé
// après free + réupload du même slot.
static uint64_t sang_gpu_upload_model_impl(const SangGpuSkinVertex *verts, uint64_t vert_count,
                               const uint32_t *indices, uint64_t index_count,
                               const SangGpuModelMaterial *mats, uint64_t mat_count,
                               uint64_t joint_count,
                               const uint32_t *mat_slots, uint64_t slots_count,
                               const uint64_t *slot_textures, uint64_t textures_count,
                               int allow_static) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    sang_gpu_init_state(&g_sang);
    if ((!verts && vert_count > 0uLL) || (!indices && index_count > 0uLL) ||
        (!mats && mat_count > 0uLL) || vert_count == 0uLL || index_count == 0uLL ||
        mat_count == 0uLL || (!allow_static && joint_count == 0uLL) ||
        (allow_static && joint_count != 0uLL) ||
        (index_count % 3uLL) != 0uLL ||
        vert_count > SANG_GPU_MAX_MODEL_VERTS || index_count > SANG_GPU_MAX_MODEL_INDICES ||
        mat_count > SANG_GPU_MAX_MATERIALS || joint_count > SANG_GPU_MAX_PALETTE) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    for (uint64_t i = 0u; i < index_count; i++) {
        if (indices[i] >= vert_count) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    }
    // Validation des index de joints : seuls comptes les influences à poids > 0
    // (même règle que le CPU, qui ne lit l'index que si w > 0).
    for (uint64_t i = 0u; i < vert_count; i++) {
        for (int k = 0; k < 4; k++) {
            if (verts[i].weights[k] > 0.0f && (allow_static || verts[i].joints[k] >= joint_count)) {
                g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
                return 0uLL;
            }
        }
    }
    // R6 : validation EXPLICITE de la configuration de slots de textures.
    // slots_count == 0 → aucun slot (comportement avant-R6 strictement
    // préservé). Sinon : slots_count doit égaler mat_count, chaque slot dans
    // [0, SANG_GPU_TEX_MAX_SLOTS) ou NONE, au plus MAX_SLOTS textures, et
    // chaque id doit résoudre vers une texture VIVANTE (génération valide) —
    // jamais de texture factice ni d'id périmé accepté silencieusement.
    if (slots_count > 0uLL || textures_count > 0uLL) {
        if (!mat_slots || slots_count != mat_count ||
            textures_count > SANG_GPU_TEX_MAX_SLOTS ||
            (!slot_textures && textures_count > 0uLL)) {
            g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS;
            return 0uLL;
        }
        for (uint64_t i = 0u; i < slots_count; i++) {
            // Slot hors plage OU référençant un slot sans texture associée
            // (slot >= textures_count) → erreur explicite, jamais de slot
            // factice retombant silencieusement sur le fallback blanc.
            if (mat_slots[i] != SANG_GPU_TEX_SLOT_NONE &&
                (mat_slots[i] >= SANG_GPU_TEX_MAX_SLOTS || mat_slots[i] >= textures_count)) {
                g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS;
                return 0uLL;
            }
        }
        for (uint64_t i = 0u; i < textures_count; i++) {
            if (!sang_gpu_tex_of(slot_textures[i])) {
                g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS;
                return 0uLL;
            }
        }
    }
    uint64_t slot = 0uLL;
    int found = 0;
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        if (!g_sang.models[i].used) { slot = i; found = 1; break; }
    }
    if (!found) { g_sang.last_error = SANG_GPU_ERR_MODEL_SLOTS; return 0uLL; }
    SangGpuModel *m = &g_sang.models[slot];
    m->cpu_verts = (SangGpuSkinVertex *)malloc((size_t)vert_count * sizeof(SangGpuSkinVertex));
    m->cpu_indices = (uint32_t *)malloc((size_t)index_count * sizeof(uint32_t));
    m->cpu_materials = (SangGpuModelMaterial *)malloc((size_t)mat_count * sizeof(SangGpuModelMaterial));
    if (!m->cpu_verts || !m->cpu_indices || !m->cpu_materials) {
        // used pas encore à 1 : free_model_slot retournerait tôt — libérer ici.
        free(m->cpu_verts);
        free(m->cpu_indices);
        free(m->cpu_materials);
        m->cpu_verts = NULL;
        m->cpu_indices = NULL;
        m->cpu_materials = NULL;
        g_sang.last_error = SANG_GPU_ERR_CAPACITY;
        return 0uLL;
    }
    memcpy(m->cpu_verts, verts, (size_t)vert_count * sizeof(SangGpuSkinVertex));
    memcpy(m->cpu_indices, indices, (size_t)index_count * sizeof(uint32_t));
    memcpy(m->cpu_materials, mats, (size_t)mat_count * sizeof(SangGpuModelMaterial));
    // R6 : copie des slots de textures (NULL si aucune config).
    m->cpu_mat_slots = NULL;
    m->cpu_slot_textures = NULL;
    m->slot_textures_count = 0u;
    m->has_tex_config = 0;
    if (slots_count > 0uLL) {
        m->cpu_mat_slots = (uint32_t *)malloc((size_t)slots_count * sizeof(uint32_t));
        m->cpu_slot_textures = (uint64_t *)malloc((size_t)(textures_count > 0uLL ? textures_count : 1uLL) * sizeof(uint64_t));
        if (!m->cpu_mat_slots || !m->cpu_slot_textures) {
            free(m->cpu_verts); free(m->cpu_indices); free(m->cpu_materials);
            free(m->cpu_mat_slots); free(m->cpu_slot_textures);
            m->cpu_verts = NULL; m->cpu_indices = NULL; m->cpu_materials = NULL;
            m->cpu_mat_slots = NULL; m->cpu_slot_textures = NULL;
            g_sang.last_error = SANG_GPU_ERR_CAPACITY;
            return 0uLL;
        }
        memcpy(m->cpu_mat_slots, mat_slots, (size_t)slots_count * sizeof(uint32_t));
        if (textures_count > 0uLL) {
            memcpy(m->cpu_slot_textures, slot_textures, (size_t)textures_count * sizeof(uint64_t));
        }
        m->slot_textures_count = textures_count;
        m->has_tex_config = 1;
    }
    m->used = 1;
    // Génération incrémentée à chaque upload (jamais 0 : 0 est invalide) ;
    // préservée par free, donc un ancien id reste refusé après free + réupload.
    m->generation += 1u;
    if (m->generation == 0u) m->generation = 1u;
    m->joint_count = joint_count;
    m->is_static = allow_static ? 1 : 0;
    m->vertex_count = vert_count;
    m->index_count = index_count;
    m->material_count = mat_count;
    m->instance_count = 0u;
    m->instance_cap = 0u;
    m->cpu_instances = NULL;
    m->frame_ok = 0;
    g_sang.model_count += 1u;
    // model_id = (génération << 8) | (slot + 1).
    return ((uint64_t)m->generation << 8u) | (slot + 1u);
}

// API historique R2 : upload SANS slots de textures (comportement avant-R6).
uint64_t sang_gpu_upload_model(const SangGpuSkinVertex *verts, uint64_t vert_count,
                               const uint32_t *indices, uint64_t index_count,
                               const SangGpuModelMaterial *mats, uint64_t mat_count,
                               uint64_t joint_count) {
    return sang_gpu_upload_model_impl(verts, vert_count, indices, index_count, mats, mat_count,
                                      joint_count, NULL, 0uLL, NULL, 0uLL, 0);
}

// R9 : upload d'un modèle statique (joint_count = 0, poids nuls, aucune palette).
uint64_t sang_gpu_upload_static_model(const SangGpuSkinVertex *verts, uint64_t vert_count,
                                      const uint32_t *indices, uint64_t index_count,
                                      const SangGpuModelMaterial *mats, uint64_t mat_count) {
    return sang_gpu_upload_model_impl(verts, vert_count, indices, index_count, mats, mat_count,
                                      0uLL, NULL, 0uLL, NULL, 0uLL, 1);
}

// R6 : upload AVEC slots de textures (mat_slots par matériau + ids par slot).
uint64_t sang_gpu_upload_model_ex(const SangGpuSkinVertex *verts, uint64_t vert_count,
                                  const uint32_t *indices, uint64_t index_count,
                                  const SangGpuModelMaterial *mats, uint64_t mat_count,
                                  uint64_t joint_count,
                                  const uint32_t *mat_slots, uint64_t slots_count,
                                  const uint64_t *slot_textures, uint64_t textures_count) {
    return sang_gpu_upload_model_impl(verts, vert_count, indices, index_count, mats, mat_count,
                                      joint_count, mat_slots, slots_count, slot_textures, textures_count, 0);
}

// Libère un modèle (copies CPU + buffers GPU). Rend 1 si le modèle existait.
uint64_t sang_gpu_free_model(uint64_t model_id) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m) { g_sang.last_error = SANG_GPU_ERR_BAD_MODEL; return 0uLL; }
    sang_gpu_free_model_slot(m);
    if (g_sang.model_count > 0u) g_sang.model_count -= 1u;
    return 1uLL;
}

// Soumet une instance skinnée de la frame courante : transformation modèle
// (appliquée APRÈS le skinning), teinte, et palette de joints DE CETTE instance
// (palette_base dans l'instance). La palette est copiée dans le staging global ;
// seuls instances + palettes + uniformes sont re-uploadés par frame. Rend 1 si
// accepté, 0 si erreur (voir sang_gpu_last_error).
// ---------------------------------------------------------------------------
// R6 — API textures (côté CPU ; les objets GPU sont créés paresseusement au
// pre-pass). Le décodage et les mipmaps sont délégués aux fonctions pures de
// gpu_textures.c ; ici : table de records, ids générationnels, debug sans GPU.
// ---------------------------------------------------------------------------

static SangGpuTexture *sang_gpu_tex_of(uint64_t tex_id) {
    uint64_t slot_part = tex_id & 0xFFuLL;
    uint64_t gen = tex_id >> 8u;
    if (slot_part == 0uLL || slot_part > SANG_GPU_MAX_TEXTURES || gen == 0uLL || gen > 0xFFFFFFFFuLL) return NULL;
    SangGpuTexture *t = &g_sang.textures[slot_part - 1u];
    if (!t->used || t->generation != (uint32_t)gen) return NULL;
    return t;
}

// Validation défensive des params de sampler glTF (déjà validés côté Blood
// par glb_sampler — double contrôle, jamais de valeur invalide silencieuse).
static int sang_gpu_tex_sampler_ok(uint64_t mag, uint64_t minf, uint64_t ws, uint64_t wt) {
    int mag_ok = (mag == 9728uLL || mag == 9729uLL);
    int min_ok = (minf == 9728uLL || minf == 9729uLL || minf == 9984uLL || minf == 9985uLL ||
                  minf == 9986uLL || minf == 9987uLL);
    int wrap_ok = (ws == 33071uLL || ws == 33648uLL || ws == 10497uLL) &&
                  (wt == 33071uLL || wt == 33648uLL || wt == 10497uLL);
    return mag_ok && min_ok && wrap_ok;
}

// Libère les copies CPU d'un record de texture (tous les niveaux).
static void sang_gpu_tex_free_cpu(SangGpuTexture *t) {
    for (uint64_t i = 0u; i < SANG_GPU_TEX_MAX_LEVELS; i++) {
        free(t->cpu_levels[i]);
        t->cpu_levels[i] = NULL;
    }
}

// Upload d'une texture depuis les octets d'une image PNG/JPEG embarquée.
// Décodage RÉEL (gpu_textures.c) + chaîne de mipmaps COMPLÈTE générée en
// espace linéaire ; copies CPU conservées pour le debug et l'upload GPU
// paresseux. Rend l'id générationnel ou 0 (last_error : 13 = décodage/format,
// 14 = plus de slot, 2 = argument invalide).
uint64_t sang_gpu_upload_texture(const uint8_t *bytes, uint64_t len, uint64_t declared_format,
                                 uint64_t mag_filter, uint64_t min_filter,
                                 uint64_t wrap_s, uint64_t wrap_t) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    sang_gpu_init_state(&g_sang);
    if (!bytes || len == 0uLL ||
        !sang_gpu_tex_sampler_ok(mag_filter, min_filter, wrap_s, wrap_t)) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    uint64_t slot = 0uLL;
    int found = 0;
    for (uint64_t i = 0u; i < SANG_GPU_MAX_TEXTURES; i++) {
        if (!g_sang.textures[i].used) { slot = i; found = 1; break; }
    }
    if (!found) { g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS; return 0uLL; }
    SangGpuTexture *t = &g_sang.textures[slot];

    // Probe (en-têtes) puis décodage complet en RGBA8.
    uint64_t info[4] = { 0u, 0u, 0u, 0u };
    uint64_t rc = sang_gpu_tex_probe(bytes, len, info, 4u);
    if (rc != 0uLL) { g_sang.last_error = SANG_GPU_ERR_TEX; return 0uLL; }
    uint64_t w = info[0], h = info[1];
    uint64_t need = w * h * 4u;
    // R6 R2 : plafond d'octets AVANT toute allocation (le probe refuse déjà
    // les dimensions au-delà de SANG_TEX_MAX_DIM / SANG_TEX_MAX_LEVEL0_BYTES ;
    // double contrôle ici avant le malloc du niveau 0).
    if (need == 0uLL || need > SANG_TEX_MAX_LEVEL0_BYTES) {
        g_sang.last_error = SANG_GPU_ERR_TEX;
        return 0uLL;
    }
    uint8_t *level0 = (uint8_t *)malloc((size_t)need);
    if (!level0) { g_sang.last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
    uint64_t oinfo[4] = { 0u, 0u, 0u, 0u };
    rc = sang_gpu_tex_decode(bytes, len, level0, need, declared_format, oinfo, 4u);
    if (rc != 0uLL) {
        free(level0);
        g_sang.last_error = SANG_GPU_ERR_TEX;
        return 0uLL;
    }
    uint64_t levels = sang_gpu_tex_mip_levels(w, h);
    if (levels == 0uLL || levels > SANG_GPU_TEX_MAX_LEVELS) {
        free(level0);
        g_sang.last_error = SANG_GPU_ERR_TEX;
        return 0uLL;
    }
    // Remplit le record : niveau 0 + chaque niveau généré (box 2×2 linéaire).
    memset(t->cpu_levels, 0, sizeof(t->cpu_levels));
    t->cpu_levels[0] = level0;
    t->level_w[0] = w;
    t->level_h[0] = h;
    uint64_t cw = w, ch = h;
    for (uint64_t lv = 1u; lv < levels; lv++) {
        uint64_t dw = cw > 1u ? cw / 2u : 1u;
        uint64_t dh = ch > 1u ? ch / 2u : 1u;
        uint8_t *next = (uint8_t *)malloc((size_t)(dw * dh * 4u));
        if (!next) {
            sang_gpu_tex_free_cpu(t);
            g_sang.last_error = SANG_GPU_ERR_CAPACITY;
            return 0uLL;
        }
        rc = sang_gpu_tex_generate_mip(t->cpu_levels[lv - 1u], cw * ch * 4u, cw, ch, next, dw * dh * 4u);
        if (rc != 0uLL) {
            free(next);
            sang_gpu_tex_free_cpu(t);
            g_sang.last_error = SANG_GPU_ERR_TEX;
            return 0uLL;
        }
        t->cpu_levels[lv] = next;
        t->level_w[lv] = dw;
        t->level_h[lv] = dh;
        cw = dw;
        ch = dh;
    }
    t->used = 1;
    t->generation += 1u;
    if (t->generation == 0u) t->generation = 1u;
    t->width = w;
    t->height = h;
    t->levels = levels;
    t->format = oinfo[2];
    t->sampler.mag_filter = (uint32_t)mag_filter;
    t->sampler.min_filter = (uint32_t)min_filter;
    t->sampler.wrap_s = (uint32_t)wrap_s;
    t->sampler.wrap_t = (uint32_t)wrap_t;
#if SANG_GPU_HAS_WGPU
    t->gpu_ready = 0;
    t->tex = NULL;
    t->view = NULL;
    t->samp = NULL;
#endif
    g_sang.tex_count += 1u;
    g_sang.tex_generation += 1u; // invalide les bind groups texturés existants
    return ((uint64_t)t->generation << 8u) | (slot + 1u);
}

// Libère une texture (copies CPU + objets GPU le cas échéant).
uint64_t sang_gpu_free_texture(uint64_t tex_id) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    sang_gpu_init_state(&g_sang);
    SangGpuTexture *t = sang_gpu_tex_of(tex_id);
    if (!t) { g_sang.last_error = SANG_GPU_ERR_BAD_MODEL; return 0uLL; }
#if SANG_GPU_HAS_WGPU
    if (t->view) wgpuTextureViewRelease(t->view);
    if (t->samp) wgpuSamplerRelease(t->samp);
    if (t->tex) wgpuTextureRelease(t->tex);
    t->view = NULL;
    t->samp = NULL;
    t->tex = NULL;
    t->gpu_ready = 0;
#endif
    sang_gpu_tex_free_cpu(t);
    uint32_t gen = t->generation;
    memset(t, 0, sizeof(*t));
    t->generation = gen; // préservée : un ancien id reste refusé
    g_sang.tex_count -= 1u;
    g_sang.tex_generation += 1u;
    return 1uLL;
}

// Arme/désarme les pipelines texturés (défaut : désactivé).
void sang_gpu_set_textures_enabled(uint64_t on) {
    sang_gpu_init_state(&g_sang);
    g_sang.tex_enabled = on ? 1 : 0;
#if SANG_GPU_HAS_WGPU
    if (!g_sang.tex_enabled) {
        // Libère les objets GPU texturés : retour exact aux pipelines d'origine.
        sang_gpu_release_tex(&g_sang);
    }
#endif
}

// Configure les slots de texture du chemin R1 (table globale parallèle aux
// matériaux). Validation explicite ; rend 1 si accepté, 0 sinon (last_error).
uint64_t sang_gpu_set_material_textures(const uint32_t *mat_slots, uint64_t slots_count,
                                        const uint64_t *slot_textures, uint64_t textures_count) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    sang_gpu_init_state(&g_sang);
    if (slots_count > 0uLL || textures_count > 0uLL) {
        if (!mat_slots || textures_count > SANG_GPU_TEX_MAX_SLOTS ||
            (!slot_textures && textures_count > 0uLL)) {
            g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS;
            return 0uLL;
        }
        for (uint64_t i = 0u; i < slots_count; i++) {
            if (mat_slots[i] != SANG_GPU_TEX_SLOT_NONE &&
                (mat_slots[i] >= SANG_GPU_TEX_MAX_SLOTS || mat_slots[i] >= textures_count)) {
                g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS;
                return 0uLL;
            }
        }
        for (uint64_t i = 0u; i < textures_count; i++) {
            if (!sang_gpu_tex_of(slot_textures[i])) {
                g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS;
                return 0uLL;
            }
        }
    }
    free(g_sang.r1_mat_slots);
    free(g_sang.r1_slot_textures);
    g_sang.r1_mat_slots = NULL;
    g_sang.r1_slot_textures = NULL;
    g_sang.r1_mat_slots_count = 0u;
    g_sang.r1_slot_textures_count = 0u;
    if (slots_count > 0uLL) {
        g_sang.r1_mat_slots = (uint32_t *)malloc((size_t)slots_count * sizeof(uint32_t));
        g_sang.r1_slot_textures = (uint64_t *)malloc((size_t)(textures_count > 0uLL ? textures_count : 1uLL) * sizeof(uint64_t));
        if (!g_sang.r1_mat_slots || !g_sang.r1_slot_textures) {
            free(g_sang.r1_mat_slots);
            free(g_sang.r1_slot_textures);
            g_sang.r1_mat_slots = NULL;
            g_sang.r1_slot_textures = NULL;
            g_sang.last_error = SANG_GPU_ERR_CAPACITY;
            return 0uLL;
        }
        memcpy(g_sang.r1_mat_slots, mat_slots, (size_t)slots_count * sizeof(uint32_t));
        if (textures_count > 0uLL) {
            memcpy(g_sang.r1_slot_textures, slot_textures, (size_t)textures_count * sizeof(uint64_t));
        }
        g_sang.r1_mat_slots_count = slots_count;
        g_sang.r1_slot_textures_count = textures_count;
    }
    g_sang.r1_tex_config_version += 1u;
    return 1uLL;
}

// Nombre de textures vivantes.
uint64_t sang_gpu_tex_count(void) {
    sang_gpu_init_state(&g_sang);
    return g_sang.tex_count;
}

// Debug SANS GPU : infos d'une texture (w, h, levels, format, gpu_ready,
// génération). Rend 6 si trouvé, 0 sinon.
uint64_t sang_gpu_tex_debug_info(uint64_t tex_id, uint64_t *out, uint64_t out_cap) {
    sang_gpu_init_state(&g_sang);
    if (!out || out_cap < 6uLL) return 0uLL;
    SangGpuTexture *t = sang_gpu_tex_of(tex_id);
    if (!t) return 0uLL;
    out[0] = t->width;
    out[1] = t->height;
    out[2] = t->levels;
    out[3] = t->format;
#if SANG_GPU_HAS_WGPU
    out[4] = t->gpu_ready ? 1uLL : 0uLL;
#else
    out[4] = 0uLL;
#endif
    out[5] = (uint64_t)t->generation;
    return 6uLL;
}

// Debug SANS GPU : relit les 4 octets RGBA d'un texel d'un niveau de mip
// (copie CPU). Rend 4 si dans les bornes, 0 sinon (fail-closed).
uint64_t sang_gpu_tex_debug_read_pixel(uint64_t tex_id, uint64_t level, uint64_t x, uint64_t y,
                                       uint64_t *out, uint64_t out_cap) {
    sang_gpu_init_state(&g_sang);
    if (!out || out_cap < 4uLL) return 0uLL;
    SangGpuTexture *t = sang_gpu_tex_of(tex_id);
    if (!t || level >= t->levels || level >= SANG_GPU_TEX_MAX_LEVELS) return 0uLL;
    if (x >= t->level_w[level] || y >= t->level_h[level]) return 0uLL;
    const uint8_t *px = t->cpu_levels[level] + (y * t->level_w[level] + x) * 4u;
    out[0] = (uint64_t)px[0];
    out[1] = (uint64_t)px[1];
    out[2] = (uint64_t)px[2];
    out[3] = (uint64_t)px[3];
    return 4uLL;
}

// Debug SANS GPU : relit la configuration de slots d'un modèle uploadé.
// Layout de sortie : [0]=count mat_slots, puis les slots u32, puis
// [base]=count slot_textures, puis les ids u64. Rend le nombre de mots
// écrits (borné à out_cap), 0 si modèle inconnu.
uint64_t sang_gpu_debug_read_model_tex_slots(uint64_t model_id, uint64_t *out, uint64_t out_cap) {
    sang_gpu_init_state(&g_sang);
    if (!out || out_cap == 0uLL) return 0uLL;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m) return 0uLL;
    uint64_t mc = m->has_tex_config ? m->material_count : 0uLL;
    // D3 : capacité calculée AVANT toute écriture. Si le layout requis
    // dépasse out_cap → échec EXPLICITE (last_error + retour 0, AUCUNE
    // écriture) : jamais de dépassement de buffer, jamais de n gonflé au-delà
    // des écritures réelles (l'ancien code incrémentait n même quand
    // l'écriture était sautée → lecture hors buffer côté appelant).
    uint64_t needed = 2uLL + mc + m->slot_textures_count;
    if (needed > out_cap) {
        g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS;
        return 0uLL;
    }
    uint64_t n = 0u;
    out[n++] = mc;
    for (uint64_t i = 0u; i < mc; i++) out[n++] = (uint64_t)m->cpu_mat_slots[i];
    out[n++] = m->slot_textures_count;
    for (uint64_t i = 0u; i < m->slot_textures_count; i++) out[n++] = m->cpu_slot_textures[i];
    return n;
}

uint64_t sang_gpu_submit_instance(uint64_t model_id,
                                  const float *model, uint64_t model_n,
                                  const float *tint, uint64_t tint_n,
                                  const float *palette, uint64_t palette_count) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || !model || model_n != 16uLL || !tint || tint_n < 4uLL || !palette) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    if (m->is_static || palette_count != m->joint_count) {
        g_sang.last_error = SANG_GPU_ERR_BAD_PALETTE;
        return 0uLL;
    }
    if (m->instance_count >= SANG_GPU_MAX_INSTANCES ||
        g_sang.palette_count + m->joint_count > SANG_GPU_MAX_PALETTE) {
        g_sang.last_error = SANG_GPU_ERR_INSTANCE_CAP;
        return 0uLL;
    }
    // Staging palette global (capacité croissante, jamais rétrécie).
    if (g_sang.palette_count + m->joint_count > g_sang.palette_cap) {
        uint64_t cap = g_sang.palette_cap ? g_sang.palette_cap : 1024u;
        while (cap < g_sang.palette_count + m->joint_count) cap *= 2u;
        float *next = (float *)realloc(g_sang.palette_staging, (size_t)cap * 16u * sizeof(float));
        if (!next) { g_sang.last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
        g_sang.palette_staging = next;
        g_sang.palette_cap = cap;
    }
    // Staging instances du modèle.
    if (m->instance_count >= m->instance_cap) {
        uint64_t cap = m->instance_cap ? m->instance_cap * 2u : 16u;
        SangGpuInstance *next = (SangGpuInstance *)realloc(m->cpu_instances, (size_t)cap * sizeof(SangGpuInstance));
        if (!next) { g_sang.last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
        m->cpu_instances = next;
        m->instance_cap = cap;
    }
    SangGpuInstance *inst = &m->cpu_instances[m->instance_count];
    memset(inst, 0, sizeof(*inst));
    memcpy(inst->model, model, 16u * sizeof(float));
    memcpy(inst->tint, tint, 4u * sizeof(float));
    inst->palette_base = (uint32_t)g_sang.palette_count;
    memcpy(g_sang.palette_staging + g_sang.palette_count * 16u, palette,
           (size_t)m->joint_count * 16u * sizeof(float));
    g_sang.palette_count += m->joint_count;
    m->instance_count += 1u;
    return 1uLL;
}

// XRAY : soumission skinnée avec effets par instance — même contrat que
// sang_gpu_submit_instance, plus 12 flottants fx copiés dans l'instance
// (mode 7 = silhouette masquée, opacité fx[1], densité fx[2]).
uint64_t sang_gpu_submit_instance_fx(uint64_t model_id,
                                     const float *model, uint64_t model_n,
                                     const float *tint, uint64_t tint_n,
                                     const float *palette, uint64_t palette_count,
                                     const float *fx, uint64_t fx_n) {
    if (fx && fx_n != 12uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    uint64_t ok = sang_gpu_submit_instance(model_id, model, model_n, tint, tint_n, palette, palette_count);
    if (!ok) { return 0uLL; }
    if (fx) {
        SangGpuModel *m = sang_gpu_model_of(model_id);
        if (m && m->instance_count > 0u) {
            memcpy(m->cpu_instances[m->instance_count - 1u].fx, fx, 12u * sizeof(float));
            if (fx[0] > 6.5f && fx[0] < 7.5f) { m->has_xray = 1; }
        }
    }
    return 1uLL;
}

// R12 : soumission statique avec effets par instance. fx = 12 flottants
// (layout documenté sur SangGpuInstance) ; fx nul ou fx_n == 0 = aucun effet.
uint64_t sang_gpu_submit_static_instance_fx(uint64_t model_id,
                                            const float *model, uint64_t model_n,
                                            const float *tint, uint64_t tint_n,
                                            const float *fx, uint64_t fx_n) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || !m->is_static || !model || model_n != 16uLL || !tint || tint_n < 4uLL) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    if (fx && fx_n != 12uLL) {
        g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    if (m->instance_count >= SANG_GPU_MAX_INSTANCES) {
        g_sang.last_error = SANG_GPU_ERR_INSTANCE_CAP;
        return 0uLL;
    }
    if (m->instance_count >= m->instance_cap) {
        uint64_t cap = m->instance_cap ? m->instance_cap * 2u : 16u;
        SangGpuInstance *next = (SangGpuInstance *)realloc(m->cpu_instances, (size_t)cap * sizeof(SangGpuInstance));
        if (!next) { g_sang.last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
        m->cpu_instances = next;
        m->instance_cap = cap;
    }
    SangGpuInstance *inst = &m->cpu_instances[m->instance_count];
    memset(inst, 0, sizeof(*inst));
    memcpy(inst->model, model, 16u * sizeof(float));
    memcpy(inst->tint, tint, 4u * sizeof(float));
    inst->palette_base = 0u;
    if (fx) { memcpy(inst->fx, fx, 12u * sizeof(float)); }
    m->instance_count += 1u;
    return 1uLL;
}
// R9 : soumet une instance de modèle statique (aucune palette). Même budget
// de 256 instances par modèle ; bytes_frame ne contient que l'instance (96 o).
uint64_t sang_gpu_submit_static_instance(uint64_t model_id,
                                         const float *model, uint64_t model_n,
                                         const float *tint, uint64_t tint_n) {
    return sang_gpu_submit_static_instance_fx(model_id, model, model_n, tint, tint_n, 0, 0uLL);
}
// Stats de la DERNIÈRE frame passée + cumul statique :
// out[0]=draws, out[1]=instances, out[2]=indices dessinés, out[3]=octets uploadés
// pendant la frame (uniformes + instances + palettes + soumission R1),
// out[4]=octets statiques cumulés (uploads de modèles, une fois chacun),
// out[5]=modèles vivants, out[6]=frames rendues.
uint64_t sang_gpu_draw_stats(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 7uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    out[0] = g_sang.stat_draws;
    out[1] = g_sang.stat_instances;
    out[2] = g_sang.stat_indices;
    out[3] = g_sang.stat_bytes_frame;
    out[4] = g_sang.stat_bytes_static;
    out[5] = g_sang.model_count;
    out[6] = g_sang.frames_rendered;
    return 7uLL;
}

// Infos d'un modèle : out[0]=vertices, out[1]=indices, out[2]=matériaux,
// out[3]=joints, out[4]=gpu_ready, out[5]=instances de la frame courante.
uint64_t sang_gpu_model_info(uint64_t model_id, uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 6uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m) { g_sang.last_error = SANG_GPU_ERR_BAD_MODEL; return 0uLL; }
    out[0] = m->vertex_count;
    out[1] = m->index_count;
    out[2] = m->material_count;
    out[3] = m->joint_count;
#if SANG_GPU_HAS_WGPU
    out[4] = m->gpu_ready ? 1uLL : 0uLL;
#else
    out[4] = 0uLL;
#endif
    out[5] = m->instance_count;
    return 6uLL;
}

// Relit les 24 mots u32 du vertex de bind stocké d'index `i` d'un modèle (96
// octets) : position[3], pad0, normal[3], pad1, uv[2], pad2[2], joints[4],
// weights[4], mat_pad[4]. Prouve le layout Blood ↔ C ↔ WGSL octet par octet,
// SANS GPU (lecture de la copie CPU).
uint64_t sang_gpu_debug_read_skin_vertex(uint64_t model_id, uint64_t i, uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 24uLL) return 0uLL;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || i >= m->vertex_count) return 0uLL;
    const SangGpuSkinVertex *v = &m->cpu_verts[i];
    out[0] = sang_f32_word(v->position[0]);
    out[1] = sang_f32_word(v->position[1]);
    out[2] = sang_f32_word(v->position[2]);
    out[3] = sang_f32_word(v->pad0);
    out[4] = sang_f32_word(v->normal[0]);
    out[5] = sang_f32_word(v->normal[1]);
    out[6] = sang_f32_word(v->normal[2]);
    out[7] = sang_f32_word(v->pad1);
    out[8] = sang_f32_word(v->uv[0]);
    out[9] = sang_f32_word(v->uv[1]);
    out[10] = sang_f32_word(v->pad2[0]);
    out[11] = sang_f32_word(v->pad2[1]);
    out[12] = (uint64_t)v->joints[0];
    out[13] = (uint64_t)v->joints[1];
    out[14] = (uint64_t)v->joints[2];
    out[15] = (uint64_t)v->joints[3];
    out[16] = sang_f32_word(v->weights[0]);
    out[17] = sang_f32_word(v->weights[1]);
    out[18] = sang_f32_word(v->weights[2]);
    out[19] = sang_f32_word(v->weights[3]);
    out[20] = (uint64_t)v->mat_pad[0];
    out[21] = (uint64_t)v->mat_pad[1];
    out[22] = (uint64_t)v->mat_pad[2];
    out[23] = (uint64_t)v->mat_pad[3];
    return 24uLL;
}

// Relit les 12 mots u32 du matériau stocké d'index `i` d'un modèle (48 octets) :
// base_color[4], emissive[4], metallic, roughness, flags, pad.
uint64_t sang_gpu_debug_read_model_material(uint64_t model_id, uint64_t i, uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 12uLL) return 0uLL;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || i >= m->material_count) return 0uLL;
    const SangGpuModelMaterial *mm = &m->cpu_materials[i];
    for (int k = 0; k < 4; k++) out[k] = sang_f32_word(mm->base_color[k]);
    for (int k = 0; k < 4; k++) out[4 + k] = sang_f32_word(mm->emissive[k]);
    out[8] = sang_f32_word(mm->metallic);
    out[9] = sang_f32_word(mm->roughness);
    out[10] = (uint64_t)mm->flags;
    out[11] = (uint64_t)mm->pad;
    return 12uLL;
}

// Index stocké d'index `i` d'un modèle (u64 max si hors limites).
uint64_t sang_gpu_debug_read_model_index(uint64_t model_id, uint64_t i) {
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || i >= m->index_count) return UINT64_MAX;
    return (uint64_t)m->cpu_indices[i];
}

#if SANG_GPU_HAS_WGPU

static void sang_gpu_release_gpu(SangGpu *s) {
    // R6 : libère d'abord les objets texturés (ils référencent le device/queue).
    sang_gpu_release_tex(s);
    if (s->queue) wgpuQueueRelease(s->queue);
    if (s->bind_group) wgpuBindGroupRelease(s->bind_group);
    if (s->depth_view) wgpuTextureViewRelease(s->depth_view);
    if (s->depth_tex) wgpuTextureRelease(s->depth_tex);
    if (s->mat_buf) wgpuBufferRelease(s->mat_buf);
    if (s->index_buf) wgpuBufferRelease(s->index_buf);
    if (s->vert_buf) wgpuBufferRelease(s->vert_buf);
    if (s->uni_buf) wgpuBufferRelease(s->uni_buf);
    if (s->pipeline) wgpuRenderPipelineRelease(s->pipeline);
    if (s->pipeline_layout) wgpuPipelineLayoutRelease(s->pipeline_layout);
    if (s->bgl) wgpuBindGroupLayoutRelease(s->bgl);
    if (s->shader) wgpuShaderModuleRelease(s->shader);
    // R2 : pipeline skin, palette globale, compute de readback, buffers des modèles.
    sang_gpu_release_compute(s);
    sang_gpu_release_skin(s);
    // R3A : G-buffer, passe deferred, pipelines geometry → G-buffer.
    sang_gpu_release_hdr(s);
    // R4B : QuerySet/buffers de timestamps (device change / detach).
    sang_gpu_release_timing(s);
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        SangGpuModel *m = &s->models[i];
        if (!m->used) continue;
        sang_gpu_release_model_gpu(m); // recréé paresseusement depuis les copies CPU
    }
    s->bind_group = NULL;
    s->depth_view = NULL;
    s->depth_tex = NULL;
    s->mat_buf = NULL;
    s->index_buf = NULL;
    s->vert_buf = NULL;
    s->uni_buf = NULL;
    s->pipeline = NULL;
    s->pipeline_layout = NULL;
    s->bgl = NULL;
    s->shader = NULL;
    s->queue = NULL;
    s->device = NULL;
    s->gpu_ready = 0;
    s->vert_buf_cap = s->index_buf_cap = s->mat_buf_cap = 0u;
    s->depth_w = s->depth_h = 0u;
    // Les champs R2 sont déjà nullifiés par sang_gpu_release_skin /
    // sang_gpu_release_compute / sang_gpu_release_model_gpu ci-dessus.
}

static WGPUBuffer sang_gpu_make_buffer(WGPUDevice dev, WGPUBufferUsage usage, uint64_t size) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = usage | WGPUBufferUsage_CopyDst;
    bd.size = size;
    return wgpuDeviceCreateBuffer(dev, &bd);
}

// Encode une passe qui ne fait que clearer la couleur (fail-closed : utilisée
// quand les ressources GPU ne sont pas prêtes, pour ne jamais laisser de contenu
// périmé sous la passe UI qui charge la target).
static void sang_gpu_encode_clear_only(SangGpu *s, WGPUCommandEncoder enc, WGPUTextureView view) {
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = (WGPUColor){
        s->frame.clear_color[0], s->frame.clear_color[1],
        s->frame.clear_color[2], s->frame.clear_color[3]
    };
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1u;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) return;
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
}

// Crée le shader, le pipeline (depth Depth32Float, test Less, write activé) et les
// buffers pour le format de target reçu du hook. Échoue proprement (gpu_ready = 0).
static int sang_gpu_init_gpu(SangGpu *s, WGPUDevice dev, WGPUTextureFormat fmt) {
    sang_gpu_release_gpu(s);
    s->device = dev;
    s->target_fmt = fmt;
    // Référence owned, conservée pour toutes les frames jusqu'à release_gpu.
    s->queue = wgpuDeviceGetQueue(dev);
    if (!s->queue) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    // R4B : détection du support des timestamps GPU sur CE device (le host ui
    // active les features conditionnellement — voir vendor/wgpu_linux.c).
    // writeTimestamp sur l'encoder exige TimestampQuery + InsideEncoders
    // (wgpu-native 29). Review R4B : supported exige AUSSI une période NON
    // NULLE (period == 0 → pas de conversion ticks→ns possible → non supporté).
    s->timing_supported = 0;
    s->timing_period_ns = 0.0f;
    s->timing_ready = 0;
    s->timing_last_valid = 0;
    if (wgpuDeviceHasFeature(dev, WGPUFeatureName_TimestampQuery) &&
        wgpuDeviceHasFeature(dev, (WGPUFeatureName)WGPUNativeFeature_TimestampQueryInsideEncoders)) {
        float period = wgpuQueueGetTimestampPeriod(s->queue);
        if (period > 0.0f) {
            s->timing_supported = 1;
            s->timing_period_ns = period;
        }
    }
    // Review R4B : si les timings ont été demandés AVANT l'init du device et
    // que CE device n'a pas les features (ou une période nulle) → fail
    // EXPLICITE posé ici (le viewer sort non zéro via gpu_last_error).
    if (s->timing_enabled && !s->timing_supported) {
        s->last_error = SANG_GPU_ERR_TIMING;
    }

    // R6 : le module R1 est assemblé depuis DEUX chunks (HEAD = structs +
    // vs_main + FIn, FS = fs_main + fs_gbuffer) dont la concaténation est
    // byte-identique à l'ancien SANG_GPU_WGSL monolithique — le chunk HEAD est
    // réutilisé tel quel par le module TEXTURÉ R6 (même vs_main, une seule
    // source de vérité).
    s->shader = sang_gpu_make_module2(dev, SANG_GPU_R1_HEAD_WGSL, SANG_GPU_R1_FS_WGSL);
    if (!s->shader) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    WGPUBindGroupLayoutEntry entries[2];
    memset(entries, 0, sizeof(entries));
    entries[0].binding = 0u;
    entries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[0].buffer.type = WGPUBufferBindingType_Uniform;
    entries[1].binding = 1u;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.entryCount = 2u;
    bld.entries = entries;
    s->bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);

    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1u;
    pld.bindGroupLayouts = &s->bgl;
    s->pipeline_layout = wgpuDeviceCreatePipelineLayout(dev, &pld);
    if (!s->bgl || !s->pipeline_layout) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    // Vertex layout : 36 octets, position/normal/uv/material_index.
    WGPUVertexAttribute attrs[4];
    memset(attrs, 0, sizeof(attrs));
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0u;  attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12u; attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 24u; attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Uint32;    attrs[3].offset = 32u; attrs[3].shaderLocation = 3u;
    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof(vbl));
    vbl.arrayStride = sizeof(SangGpuVertex);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.attributeCount = 4u;
    vbl.attributes = attrs;

    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;

    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = fmt;
    target.writeMask = WGPUColorWriteMask_All;
    // R1 : pas de blend (sortie opaque, alpha forcé à 1 dans le shader).

    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = s->shader;
    frag.entryPoint = (WGPUStringView){ .data = "fs_main", .length = 7u };
    frag.targetCount = 1u;
    frag.targets = &target;

    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = s->pipeline_layout;
    desc.vertex.module = s->shader;
    desc.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    desc.vertex.bufferCount = 1u;
    desc.vertex.buffers = &vbl;
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None; // R1 : pas de culling configuré
    desc.depthStencil = &ds;
    desc.multisample.count = 1u;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    s->pipeline = sang_gpu_counted_pipeline(s, dev, &desc);
    if (!s->pipeline) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    s->uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuFrame));
    s->vert_buf_cap = s->vert_cap;
    s->vert_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Vertex, s->vert_cap * sizeof(SangGpuVertex));
    s->index_buf_cap = s->index_cap;
    s->index_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Index, s->index_cap * sizeof(uint32_t));
    s->mat_buf_cap = s->material_cap;
    s->mat_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage, s->material_cap * sizeof(SangGpuMaterial));
    if (!s->uni_buf || !s->vert_buf || !s->index_buf || !s->mat_buf) {
        s->last_error = SANG_GPU_ERR_GPU_INIT;
        return 0;
    }

    WGPUBindGroupEntry be[2];
    memset(be, 0, sizeof(be));
    be[0].binding = 0u;
    be[0].buffer = s->uni_buf;
    be[0].size = sizeof(SangGpuFrame);
    be[1].binding = 1u;
    be[1].buffer = s->mat_buf;
    be[1].size = s->material_cap * sizeof(SangGpuMaterial);
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = s->bgl;
    bgd.entryCount = 2u;
    bgd.entries = be;
    s->bind_group = wgpuDeviceCreateBindGroup(dev, &bgd);
    if (!s->bind_group) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    s->gpu_ready = 1;
    return 1;
}

// (Re)crée la texture de profondeur aux dimensions de la target.
static int sang_gpu_ensure_depth(SangGpu *s, uint32_t w, uint32_t h) {
    if (s->depth_view && s->depth_w == w && s->depth_h == h) return 1;
    if (s->depth_view) wgpuTextureViewRelease(s->depth_view);
    if (s->depth_tex) wgpuTextureRelease(s->depth_tex);
    s->depth_view = NULL;
    s->depth_tex = NULL;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    // R3A : TextureBinding en plus — la passe deferred relit la depth par
    // textureLoad (reconstruction de la position monde + vue debug depth).
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.size = (WGPUExtent3D){ w, h, 1u };
    td.format = WGPUTextureFormat_Depth32Float;
    s->depth_tex = wgpuDeviceCreateTexture(s->device, &td);
    s->depth_view = s->depth_tex ? wgpuTextureCreateView(s->depth_tex, NULL) : NULL;
    if (!s->depth_view) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    s->depth_w = w;
    s->depth_h = h;
    return 1;
}

// Grossit les buffers GPU si la soumission CPU a grandi depuis leur création.
static int sang_gpu_ensure_capacity(SangGpu *s) {
    if (s->vert_count > s->vert_buf_cap) {
        uint64_t cap = s->vert_buf_cap;
        while (cap < s->vert_count) cap *= 2u;
        if (s->vert_buf) wgpuBufferRelease(s->vert_buf);
        s->vert_buf = sang_gpu_make_buffer(s->device, WGPUBufferUsage_Vertex, cap * sizeof(SangGpuVertex));
        if (!s->vert_buf) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        s->vert_buf_cap = cap;
    }
    if (s->index_count > s->index_buf_cap) {
        uint64_t cap = s->index_buf_cap;
        while (cap < s->index_count) cap *= 2u;
        if (s->index_buf) wgpuBufferRelease(s->index_buf);
        s->index_buf = sang_gpu_make_buffer(s->device, WGPUBufferUsage_Index, cap * sizeof(uint32_t));
        if (!s->index_buf) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        s->index_buf_cap = cap;
    }
    if (s->material_count > s->mat_buf_cap) {
        // Le bind group référence mat_buf : il faut le recréer avec le bind group.
        uint64_t cap = s->mat_buf_cap;
        while (cap < s->material_count) cap *= 2u;
        if (s->mat_buf) wgpuBufferRelease(s->mat_buf);
        s->mat_buf = sang_gpu_make_buffer(s->device, WGPUBufferUsage_Storage, cap * sizeof(SangGpuMaterial));
        if (!s->mat_buf) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        s->mat_buf_cap = cap;
        if (s->bind_group) wgpuBindGroupRelease(s->bind_group);
        WGPUBindGroupEntry be[2];
        memset(be, 0, sizeof(be));
        be[0].binding = 0u;
        be[0].buffer = s->uni_buf;
        be[0].size = sizeof(SangGpuFrame);
        be[1].binding = 1u;
        be[1].buffer = s->mat_buf;
        be[1].size = cap * sizeof(SangGpuMaterial);
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = s->bgl;
        bgd.entryCount = 2u;
        bgd.entries = be;
        s->bind_group = wgpuDeviceCreateBindGroup(s->device, &bgd);
        if (!s->bind_group) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        // R4A : shadow_bg_r1 référence mat_buf — le recréer aussi.
        if (s->shadow_bg_r1) {
            wgpuBindGroupRelease(s->shadow_bg_r1);
            WGPUBindGroupEntry rbe[2];
            memset(rbe, 0, sizeof(rbe));
            rbe[0].binding = 0u;
            rbe[0].buffer = s->shadow_uni_buf;
            rbe[0].size = sizeof(SangGpuFrame);
            rbe[1].binding = 1u;
            rbe[1].buffer = s->mat_buf;
            rbe[1].size = cap * sizeof(SangGpuMaterial);
            WGPUBindGroupDescriptor rbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            rbgd.layout = s->bgl;
            rbgd.entryCount = 2u;
            rbgd.entries = rbe;
            s->shadow_bg_r1 = wgpuDeviceCreateBindGroup(s->device, &rbgd);
            if (!s->shadow_bg_r1) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        }
    }
    return 1;
}

// ---------------------------------------------------------------------------
// R2 GPU — pipeline skin (vertex pulling), buffers de modèle persistants,
// readback compute pour la preuve d'équivalence GPU vs CPU.
// ---------------------------------------------------------------------------

// Concatène trois textes WGSL en un module (sources statiques, pas de format).
static char *sang_gpu_concat3(const char *a, const char *b, const char *c) {
    size_t la = strlen(a), lb = strlen(b), lc = strlen(c);
    char *out = (char *)malloc(la + lb + lc + 1u);
    if (!out) return NULL;
    memcpy(out, a, la);
    memcpy(out + la, b, lb);
    memcpy(out + la + lb, c, lc);
    out[la + lb + lc] = '\0';
    return out;
}

// R6 : concaténation de 4 chunks WGSL (modules texturés : COMMON + FN + HEAD
// + groupe de textures + FS texturé se fait en deux appels imbriqués).
static char *sang_gpu_concat5(const char *a, const char *b, const char *c, const char *d, const char *e) {
    size_t la = strlen(a), lb = strlen(b), lc = strlen(c), ld = strlen(d), le = strlen(e);
    char *out = (char *)malloc(la + lb + lc + ld + le + 1u);
    if (!out) { return NULL; }
    memcpy(out, a, la);
    memcpy(out + la, b, lb);
    memcpy(out + la + lb, c, lc);
    memcpy(out + la + lb + lc, d, ld);
    memcpy(out + la + lb + lc + ld, e, le);
    out[la + lb + lc + ld + le] = '\0';
    return out;
}

static char *sang_gpu_concat4(const char *a, const char *b, const char *c, const char *d) {
    size_t la = strlen(a), lb = strlen(b), lc = strlen(c), ld = strlen(d);
    char *out = (char *)malloc(la + lb + lc + ld + 1u);
    if (!out) return NULL;
    memcpy(out, a, la);
    memcpy(out + la, b, lb);
    memcpy(out + la + lb, c, lc);
    memcpy(out + la + lb + lc, d, ld);
    out[la + lb + lc + ld] = '\0';
    return out;
}

// Concatène N chunks WGSL (assemblage des modules étendus R7/R8).
static char *sang_gpu_concat_n(const char *const *parts, size_t count) {
    size_t total = 0u;
    for (size_t i = 0u; i < count; i++) total += parts[i] ? strlen(parts[i]) : 0u;
    char *out = (char *)malloc(total + 1u);
    if (!out) return NULL;
    size_t off = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (!parts[i]) continue;
        size_t l = strlen(parts[i]);
        memcpy(out + off, parts[i], l);
        off += l;
    }
    out[off] = '\0';
    return out;
}

static WGPUShaderModule sang_gpu_make_module(WGPUDevice dev, const char *src) {
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = (WGPUStringView){ .data = src, .length = strlen(src) };
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    smd.nextInChain = &wgsl.chain;
    return wgpuDeviceCreateShaderModule(dev, &smd);
}

// Module = chunk partagé + source propre (UNE source de vérité pour le chunk
// shadow R4A, concaténé aux modules lighting et composite à la création).
static WGPUShaderModule sang_gpu_make_module2(WGPUDevice dev, const char *prefix, const char *src) {
    size_t lp = strlen(prefix);
    size_t ls = strlen(src);
    char *buf = (char *)malloc(lp + ls + 1u);
    if (!buf) return NULL;
    memcpy(buf, prefix, lp);
    memcpy(buf + lp, src, ls + 1u);
    WGPUShaderModule m = sang_gpu_make_module(dev, buf);
    free(buf);
    return m;
}

// Crée le pipeline skin R2 (vertex pulling, depth Less + write, cullMode None :
// le doubleSided par matériau est géré dans le shader par discard + flip de
// normale), le bind group du group 0 (uniforme frame partagé avec R1) et le
// buffer global de palettes de joints. Échoue proprement (skin_ready = 0) SANS
// fuiter les objets déjà créés : tout échec passe par sang_gpu_release_skin,
// et un retry à la frame suivante repart d'un état propre.

// Libère tous les objets R2 « skin » (pipeline, layouts, palette). Idempotent.
// Les modèles référencent palette_buf dans leur bind group : l'appelant doit
// les invalider (sang_gpu_release_model_gpu) après un release skin.
static void sang_gpu_release_skin(SangGpu *s) {
    if (s->skin_frame_bg) wgpuBindGroupRelease(s->skin_frame_bg);
    if (s->skin_pipeline) wgpuRenderPipelineRelease(s->skin_pipeline);
    if (s->skin_pl) wgpuPipelineLayoutRelease(s->skin_pl);
    if (s->skin_bgl1) wgpuBindGroupLayoutRelease(s->skin_bgl1);
    if (s->skin_bgl0) wgpuBindGroupLayoutRelease(s->skin_bgl0);
    if (s->skin_shader) wgpuShaderModuleRelease(s->skin_shader);
    if (s->palette_buf) wgpuBufferRelease(s->palette_buf);
    s->skin_frame_bg = NULL;
    s->skin_pipeline = NULL;
    s->skin_pl = NULL;
    s->skin_bgl1 = NULL;
    s->skin_bgl0 = NULL;
    s->skin_shader = NULL;
    s->palette_buf = NULL;
    s->skin_ready = 0;
}

// Libère tous les objets du compute de readback. Idempotent.
static void sang_gpu_release_compute(SangGpu *s) {
    if (s->compute_pipeline) wgpuComputePipelineRelease(s->compute_pipeline);
    if (s->compute_pl) wgpuPipelineLayoutRelease(s->compute_pl);
    if (s->compute_bgl) wgpuBindGroupLayoutRelease(s->compute_bgl);
    if (s->compute_shader) wgpuShaderModuleRelease(s->compute_shader);
    s->compute_pipeline = NULL;
    s->compute_pl = NULL;
    s->compute_bgl = NULL;
    s->compute_shader = NULL;
    s->compute_ready = 0;
}

// Invalide l'état GPU de tous les modèles (ils seront recréés depuis leurs
// copies CPU au prochain draw) — nécessaire après un (re)create du pipeline
// skin, car leurs bind groups référencent palette_buf.
static void sang_gpu_invalidate_models_gpu(SangGpu *s) {
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        if (s->models[i].used) sang_gpu_release_model_gpu(&s->models[i]);
    }
}

static int sang_gpu_init_skin(SangGpu *s) {
    WGPUDevice dev = s->device;
    sang_gpu_release_skin(s); // retry propre : rien de fuité d'un essai précédent
    // R6 : module assemblé depuis 4 chunks (COMMON + FN + RENDER_HEAD +
    // RENDER_FS) — concaténation byte-identique à l'ancien module monolithique
    // (le split R6 préserve le texte exact ; RENDER_HEAD est réutilisé tel
    // quel par le module texturé, même vs_main).
    char *src = sang_gpu_concat4(SANG_GPU_SKIN_COMMON_WGSL, SANG_GPU_SKIN_FN_WGSL,
                                 SANG_GPU_SKIN_RENDER_HEAD_WGSL, SANG_GPU_SKIN_RENDER_FS_WGSL);
    if (!src) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    s->skin_shader = sang_gpu_make_module(dev, src);
    free(src);
    if (!s->skin_shader) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    // Group 0 : uniforme frame seul (même contenu que R1, uni_buf partagé).
    WGPUBindGroupLayoutEntry e0[1];
    memset(e0, 0, sizeof(e0));
    e0[0].binding = 0u;
    e0[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    e0[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor bld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld0.entryCount = 1u;
    bld0.entries = e0;
    s->skin_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &bld0);

    // Group 1 : matériaux (FS), palette (VS), instances (VS), vertices (VS).
    WGPUBindGroupLayoutEntry e1[4];
    memset(e1, 0, sizeof(e1));
    e1[0].binding = 0u;
    e1[0].visibility = WGPUShaderStage_Fragment;
    e1[0].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    e1[1].binding = 1u;
    e1[1].visibility = WGPUShaderStage_Vertex;
    e1[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    e1[2].binding = 2u;
    e1[2].visibility = WGPUShaderStage_Vertex;
    e1[2].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    e1[3].binding = 3u;
    e1[3].visibility = WGPUShaderStage_Vertex;
    e1[3].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    WGPUBindGroupLayoutDescriptor bld1 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld1.entryCount = 4u;
    bld1.entries = e1;
    s->skin_bgl1 = wgpuDeviceCreateBindGroupLayout(dev, &bld1);
    if (!s->skin_bgl0 || !s->skin_bgl1) { sang_gpu_release_skin(s); s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    WGPUBindGroupLayout layouts[2] = { s->skin_bgl0, s->skin_bgl1 };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 2u;
    pld.bindGroupLayouts = layouts;
    s->skin_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    if (!s->skin_pl) { sang_gpu_release_skin(s); s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;

    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = s->target_fmt;
    target.writeMask = WGPUColorWriteMask_All;

    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = s->skin_shader;
    frag.entryPoint = (WGPUStringView){ .data = "fs_main", .length = 7u };
    frag.targetCount = 1u;
    frag.targets = &target;

    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = s->skin_pl;
    desc.vertex.module = s->skin_shader;
    desc.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    desc.vertex.bufferCount = 0u; // vertex pulling : aucun vertex buffer
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None; // doubleSided géré dans le shader
    desc.depthStencil = &ds;
    desc.multisample.count = 1u;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    s->skin_pipeline = sang_gpu_counted_pipeline(s, dev, &desc);
    if (!s->skin_pipeline) { sang_gpu_release_skin(s); s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    WGPUBindGroupEntry be0[1];
    memset(be0, 0, sizeof(be0));
    be0[0].binding = 0u;
    be0[0].buffer = s->uni_buf;
    be0[0].size = sizeof(SangGpuFrame);
    WGPUBindGroupDescriptor bgd0 = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd0.layout = s->skin_bgl0;
    bgd0.entryCount = 1u;
    bgd0.entries = be0;
    s->skin_frame_bg = wgpuDeviceCreateBindGroup(dev, &bgd0);

    s->palette_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage,
                                          (uint64_t)SANG_GPU_MAX_PALETTE * 16u * sizeof(float));
    if (!s->skin_frame_bg || !s->palette_buf) { sang_gpu_release_skin(s); s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    // Les bind groups des modèles référencent palette_buf : on les invalide
    // pour qu'ils soient recréés contre CE buffer (retry après échec, ou
    // recréation du pipeline sur un device qui change).
    sang_gpu_invalidate_models_gpu(s);
    s->skin_ready = 1;
    return 1;
}

// (Re)crée le bind group group 1 d'un modèle (matériaux + palette globale +
// instances + vertices). À rappeler quand inst_buf change de taille.
static int sang_gpu_model_bind_group(SangGpu *s, SangGpuModel *m) {
    if (m->bg) wgpuBindGroupRelease(m->bg);
    m->bg = NULL;
    WGPUBindGroupEntry be[4];
    memset(be, 0, sizeof(be));
    be[0].binding = 0u;
    be[0].buffer = m->mat_buf;
    be[0].size = m->material_count * sizeof(SangGpuModelMaterial); // compte exact → arrayLength
    be[1].binding = 1u;
    be[1].buffer = s->palette_buf;
    be[1].size = (uint64_t)SANG_GPU_MAX_PALETTE * 16u * sizeof(float);
    be[2].binding = 2u;
    be[2].buffer = m->inst_buf;
    be[2].size = m->inst_buf_cap * sizeof(SangGpuInstance);
    be[3].binding = 3u;
    be[3].buffer = m->vert_buf;
    be[3].size = m->vertex_count * sizeof(SangGpuSkinVertex);
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = s->skin_bgl1;
    bgd.entryCount = 4u;
    bgd.entries = be;
    m->bg = wgpuDeviceCreateBindGroup(s->device, &bgd);
    if (!m->bg) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    return 1;
}

// Crée et upload UNE FOIS les buffers GPU d'un modèle depuis ses copies CPU
// (vertices de bind, indices, matériaux), puis son bind group. Compte les
// octets statiques uploadés. Sans effet si déjà prêt. Les buffers sont créés
// dans des LOCALES puis assignés d'un bloc : aucun état partiel ne fuit en
// cas d'échec (retry propre à la frame suivante).
static int sang_gpu_ensure_model_gpu(SangGpu *s, SangGpuModel *m) {
    if (m->gpu_ready) return 1;
    WGPUDevice dev = s->device;
    WGPUBuffer vb = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage,
                                         m->vertex_count * sizeof(SangGpuSkinVertex));
    WGPUBuffer ib = sang_gpu_make_buffer(dev, WGPUBufferUsage_Index,
                                         m->index_count * sizeof(uint32_t));
    WGPUBuffer mb = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage,
                                         m->material_count * sizeof(SangGpuModelMaterial));
    uint64_t inst_cap = 16u;
    WGPUBuffer nb = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage,
                                         inst_cap * sizeof(SangGpuInstance));
    if (!vb || !ib || !mb || !nb) {
        if (vb) wgpuBufferRelease(vb);
        if (ib) wgpuBufferRelease(ib);
        if (mb) wgpuBufferRelease(mb);
        if (nb) wgpuBufferRelease(nb);
        s->last_error = SANG_GPU_ERR_GPU_INIT;
        return 0;
    }
    WGPUQueue q = s->queue;
    wgpuQueueWriteBuffer(q, vb, 0u, m->cpu_verts, (size_t)m->vertex_count * sizeof(SangGpuSkinVertex));
    wgpuQueueWriteBuffer(q, ib, 0u, m->cpu_indices, (size_t)m->index_count * sizeof(uint32_t));
    wgpuQueueWriteBuffer(q, mb, 0u, m->cpu_materials, (size_t)m->material_count * sizeof(SangGpuModelMaterial));
    m->vert_buf = vb;
    m->index_buf = ib;
    m->mat_buf = mb;
    m->inst_buf = nb;
    m->inst_buf_cap = inst_cap;
    if (!sang_gpu_model_bind_group(s, m)) {
        sang_gpu_release_model_gpu(m); // rien ne reste référé à moitié
        s->last_error = SANG_GPU_ERR_GPU_INIT;
        return 0;
    }
    s->stat_bytes_static += m->vertex_count * sizeof(SangGpuSkinVertex)
                          + m->index_count * sizeof(uint32_t)
                          + m->material_count * sizeof(SangGpuModelMaterial);
    m->gpu_ready = 1;
    return 1;
}

// Grossit le buffer d'instances d'un modèle si la frame en demande plus.
// Crée le NOUVEAU buffer avant de libérer l'ancien : en cas d'échec, l'ancien
// état (buffer + bind group) reste intact et valide, et l'appelant saute le
// draw du modèle pour cette frame (frame_ok = 0) au lieu de dessiner hors
// plage.
static int sang_gpu_ensure_instance_capacity(SangGpu *s, SangGpuModel *m) {
    if (m->instance_count <= m->inst_buf_cap) return 1;
    uint64_t cap = m->inst_buf_cap;
    while (cap < m->instance_count) cap *= 2u;
    WGPUBuffer nb = sang_gpu_make_buffer(s->device, WGPUBufferUsage_Storage, cap * sizeof(SangGpuInstance));
    if (!nb) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    if (m->inst_buf) wgpuBufferRelease(m->inst_buf);
    m->inst_buf = nb;
    m->inst_buf_cap = cap;
    if (!sang_gpu_model_bind_group(s, m)) { // le bind group référence inst_buf
        sang_gpu_release_model_gpu(m);
        s->last_error = SANG_GPU_ERR_GPU_INIT;
        return 0;
    }
    return 1;
}

// Crée le pipeline compute de readback (même fonction de skinning que le VS).
// Retry propre : release préalable + release sur tout échec (rien ne fuite).
static int sang_gpu_init_compute(SangGpu *s) {
    WGPUDevice dev = s->device;
    sang_gpu_release_compute(s);
    char *src = sang_gpu_concat3(SANG_GPU_SKIN_COMMON_WGSL, SANG_GPU_SKIN_FN_WGSL, SANG_GPU_SKIN_COMPUTE_WGSL);
    if (!src) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    s->compute_shader = sang_gpu_make_module(dev, src);
    free(src);
    if (!s->compute_shader) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    WGPUBindGroupLayoutEntry e[6];
    memset(e, 0, sizeof(e));
    for (uint32_t k = 0u; k < 5u; k++) {
        e[k].binding = k;
        e[k].visibility = WGPUShaderStage_Compute;
        e[k].buffer.type = (k == 3u || k == 4u) ? WGPUBufferBindingType_Storage
                                                : WGPUBufferBindingType_ReadOnlyStorage;
    }
    e[5].binding = 5u;
    e[5].visibility = WGPUShaderStage_Compute;
    e[5].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.entryCount = 6u;
    bld.entries = e;
    s->compute_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);

    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1u;
    pld.bindGroupLayouts = &s->compute_bgl;
    s->compute_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    if (!s->compute_bgl || !s->compute_pl) { sang_gpu_release_compute(s); s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    WGPUComputePipelineDescriptor desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = s->compute_pl;
    desc.compute.module = s->compute_shader;
    desc.compute.entryPoint = (WGPUStringView){ .data = "cs_main", .length = 7u };
    s->compute_pipeline = wgpuDeviceCreateComputePipeline(dev, &desc);
    if (!s->compute_pipeline) { sang_gpu_release_compute(s); s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    s->compute_ready = 1;
    return 1;
}

// Attente de map async (pattern 2-propriétaires du host ui, simplifié : les
// buffers de readback sont créés à chaque appel debug, jamais réutilisés).
typedef struct {
    atomic_uint refs;
    atomic_bool done;
    WGPUMapAsyncStatus status;
    WGPUBuffer buf;
} SangMapWait;

static void sang_map_wait_release(SangMapWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1u, memory_order_acq_rel) == 1u) {
        if (w->buf) {
            if (w->status == WGPUMapAsyncStatus_Success) wgpuBufferUnmap(w->buf);
            wgpuBufferRelease(w->buf);
        }
        free(w);
    }
}

static void sang_on_map(WGPUMapAsyncStatus st, WGPUStringView msg, void *u1, void *u2) {
    (void)msg; (void)u2;
    SangMapWait *w = (SangMapWait *)u1;
    if (!w) return;
    w->status = st;
    atomic_store_explicit(&w->done, true, memory_order_release);
    sang_map_wait_release(w);
}

// Mappe un buffer en lecture et attend le callback (poll device). PREND
// ownership de la référence `buf` dans TOUS les chemins : l'appelant ne doit
// plus la libérer lui-même. En succès, rend le pointeur mappé et *out_wait
// (à passer à sang_map_wait_release, qui unmappe et libère le buffer) ; sinon
// rend NULL (le buffer sera libéré par le wait state, potentiellement via le
// callback tardif en cas de timeout — jamais de double release ni d'UAF).
static const uint8_t *sang_gpu_map_read(WGPUDevice dev, WGPUBuffer buf, uint64_t size, SangMapWait **out_wait) {
    *out_wait = NULL;
    SangMapWait *mw = (SangMapWait *)calloc(1u, sizeof(*mw));
    if (!mw) { wgpuBufferRelease(buf); return NULL; }
    atomic_init(&mw->refs, 2u);
    atomic_init(&mw->done, false);
    mw->status = WGPUMapAsyncStatus_Error;
    mw->buf = buf; // le wait state possède la référence du buffer
    WGPUBufferMapCallbackInfo mci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mci.mode = WGPUCallbackMode_AllowSpontaneous;
    mci.callback = sang_on_map;
    mci.userdata1 = mw;
    wgpuBufferMapAsync(buf, WGPUMapMode_Read, 0u, (size_t)size, mci);
    wgpuDevicePoll(dev, 1u, NULL);
    for (int i = 0; i < 64 && !atomic_load_explicit(&mw->done, memory_order_acquire); i++) {
        wgpuDevicePoll(dev, 1u, NULL);
    }
    if (!atomic_load_explicit(&mw->done, memory_order_acquire)) {
        // Timeout : on droppe la réf appelant ; le callback tardif libérera.
        sang_map_wait_release(mw);
        return NULL;
    }
    if (mw->status != WGPUMapAsyncStatus_Success) {
        sang_map_wait_release(mw);
        return NULL;
    }
    const uint8_t *mapped = (const uint8_t *)wgpuBufferGetConstMappedRange(buf, 0u, (size_t)size);
    if (!mapped) {
        sang_map_wait_release(mw);
        return NULL;
    }
    *out_wait = mw; // refs = 1 (appelant) ; le release final unmappe + libère buf
    return mapped;
}

// ---------------------------------------------------------------------------
// R4B readback timestamps — RÉUTILISE le pattern sang_gpu_map_read /
// sang_map_wait_release éprouvé ci-dessus (wait state HEAP à 2 refs, buffer
// MapRead TEMPORAIRE créé à chaque appel, callback tardif/timeout gérés sans
// UAF ni double release). Le resolve_buf persistant reste ; le buffer de
// readback est jetable (debug à la demande, allocation acceptable).
//
// À appeler APRÈS le present de la frame mesurée : la copie resolve→readback
// est soumise MAINTENANT, ordered sur la queue APRÈS les frames précédentes —
// elle lit les ticks de la DERNIÈRE frame résolue (documenté).
// ---------------------------------------------------------------------------
uint64_t sang_gpu_timing_read(void) {
#if SANG_GPU_HAS_WGPU
    SangGpu *s = &g_sang;
    s->timing_last_valid = 0; // invalidate AVANT tout chemin d'échec (fail-closed)
    if (!s->timing_enabled || !s->timing_ready || !s->device || !s->queue ||
        !(s->timing_period_ns > 0.0f)) {
        s->last_error = SANG_GPU_ERR_TIMING;
        return 0uLL;
    }
    const uint64_t bytes = SANG_GPU_TIMING_QUERIES * sizeof(uint64_t);
    // Buffer de readback TEMPORAIRE (jamais réutilisé — pattern du fichier).
    WGPUBuffer rb = sang_gpu_make_buffer(s->device, WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead, bytes);
    if (!rb) { s->last_error = SANG_GPU_ERR_TIMING; return 0uLL; }
    // Copie resolve → readback dans un encoder soumis MAINTENANT.
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(s->device, &ed);
    if (!enc) { wgpuBufferRelease(rb); s->last_error = SANG_GPU_ERR_TIMING; return 0uLL; }
    wgpuCommandEncoderCopyBufferToBuffer(enc, s->timing_resolve_buf, 0u, rb, 0u, bytes);
    WGPUCommandBufferDescriptor cbd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, &cbd);
    wgpuCommandEncoderRelease(enc);
    if (!cmd) { wgpuBufferRelease(rb); s->last_error = SANG_GPU_ERR_TIMING; return 0uLL; }
    wgpuQueueSubmit(s->queue, 1u, &cmd);
    wgpuCommandBufferRelease(cmd);
    // Map via le pattern éprouvé : PREND ownership de rb dans TOUS les chemins.
    SangMapWait *wait = NULL;
    const uint8_t *data = sang_gpu_map_read(s->device, rb, bytes, &wait);
    if (!data || !wait) {
        // sang_gpu_map_read a déjà libéré rb (callback tardif inclus).
        s->last_error = SANG_GPU_ERR_TIMING;
        return 0uLL;
    }
    uint64_t ticks[SANG_GPU_TIMING_QUERIES];
    memcpy(ticks, data, bytes);
    sang_map_wait_release(wait); // unmappe + libère rb
    // Review R4B : valider l'ORDRE des ticks AVANT de poser last_valid — un
    // reset/valeur invalide ne doit jamais underflower en durée énorme.
    for (uint32_t k = 1u; k < SANG_GPU_TIMING_QUERIES; k++) {
        if (ticks[k] < ticks[k - 1u]) {
            s->last_error = SANG_GPU_ERR_TIMING;
            return 0uLL; // last_valid déjà à 0 — durées jamais calculées
        }
    }
    for (uint32_t k = 0u; k < SANG_GPU_TIMING_QUERIES; k++) s->timing_last_ns[k] = ticks[k];
    s->timing_last_valid = 1;
    return 1uLL;
#else
    g_sang.last_error = SANG_GPU_ERR_TIMING;
    return 0uLL;
#endif
}

// Readback debug : réapplique le skinning GPU (compute, MÊME fonction WGSL que
// le vertex shader) pour l'instance `instance_ix` de la DERNIÈRE frame passée et
// écrit les positions monde skinnées (out_pos, 3 flottants par vertex) et les
// normales monde normalisées (out_nrm, 3 flottants par vertex). Rend le nombre
// de vertices écrits, 0 si erreur (sans GPU, modèle inconnu, instance absente,
// capacité insuffisante). Preuve d'équivalence GPU vs glb_rigged_scene_skin.
uint64_t sang_gpu_debug_skinned(uint64_t model_id, uint64_t instance_ix,
                                float *out_pos, uint64_t out_pos_cap,
                                float *out_nrm, uint64_t out_nrm_cap) {
    SangGpu *s = &g_sang;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || !s->gpu_ready || !m->gpu_ready || !s->skin_ready) return 0uLL;
    if (instance_ix >= m->instance_count) return 0uLL;
    if (!out_pos || !out_nrm || out_pos_cap < m->vertex_count * 3uLL ||
        out_nrm_cap < m->vertex_count * 3uLL) return 0uLL;
    if (!s->compute_ready && !sang_gpu_init_compute(s)) return 0uLL;

    WGPUDevice dev = s->device;
    uint64_t n = m->vertex_count;
    uint64_t bytes = n * 16u; // vec4 par vertex
    WGPUBuffer out_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc, bytes);
    WGPUBuffer nrm_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc, bytes);
    WGPUBuffer rb_pos = sang_gpu_make_buffer(dev, WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead, bytes);
    WGPUBuffer rb_nrm = sang_gpu_make_buffer(dev, WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead, bytes);
    WGPUBuffer prm_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, 16u);
    if (!out_buf || !nrm_buf || !rb_pos || !rb_nrm || !prm_buf) {
        if (out_buf) wgpuBufferRelease(out_buf);
        if (nrm_buf) wgpuBufferRelease(nrm_buf);
        if (rb_pos) wgpuBufferRelease(rb_pos);
        if (rb_nrm) wgpuBufferRelease(rb_nrm);
        if (prm_buf) wgpuBufferRelease(prm_buf);
        return 0uLL;
    }
    uint32_t params[4] = { (uint32_t)instance_ix, (uint32_t)n, 0u, 0u };
    wgpuQueueWriteBuffer(s->queue, prm_buf, 0u, params, 16u);

    WGPUBindGroupEntry be[6];
    memset(be, 0, sizeof(be));
    be[0].binding = 0u; be[0].buffer = m->vert_buf; be[0].size = n * sizeof(SangGpuSkinVertex);
    be[1].binding = 1u; be[1].buffer = s->palette_buf; be[1].size = (uint64_t)SANG_GPU_MAX_PALETTE * 64u;
    be[2].binding = 2u; be[2].buffer = m->inst_buf; be[2].size = m->inst_buf_cap * sizeof(SangGpuInstance);
    be[3].binding = 3u; be[3].buffer = out_buf; be[3].size = bytes;
    be[4].binding = 4u; be[4].buffer = nrm_buf; be[4].size = bytes;
    be[5].binding = 5u; be[5].buffer = prm_buf; be[5].size = 16u;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = s->compute_bgl;
    bgd.entryCount = 6u;
    bgd.entries = be;
    WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dev, &bgd);
    if (!bg) {
        wgpuBufferRelease(out_buf); wgpuBufferRelease(nrm_buf);
        wgpuBufferRelease(rb_pos); wgpuBufferRelease(rb_nrm); wgpuBufferRelease(prm_buf);
        return 0uLL;
    }

    // FAIL-CLOSED : enc NULL ou compute pass NULL = échec explicite. On ne
    // encode NI copies NI submit depuis des buffers non initialisés, et on
    // libère tout sans mapper de données invalides.
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dev, NULL);
    if (!enc) {
        wgpuBindGroupRelease(bg);
        wgpuBufferRelease(out_buf); wgpuBufferRelease(nrm_buf);
        wgpuBufferRelease(rb_pos); wgpuBufferRelease(rb_nrm); wgpuBufferRelease(prm_buf);
        return 0uLL;
    }
    WGPUComputePassDescriptor cpd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(enc, &cpd);
    if (!cp) {
        wgpuCommandEncoderRelease(enc);
        wgpuBindGroupRelease(bg);
        wgpuBufferRelease(out_buf); wgpuBufferRelease(nrm_buf);
        wgpuBufferRelease(rb_pos); wgpuBufferRelease(rb_nrm); wgpuBufferRelease(prm_buf);
        return 0uLL;
    }
    wgpuComputePassEncoderSetPipeline(cp, s->compute_pipeline);
    wgpuComputePassEncoderSetBindGroup(cp, 0u, bg, 0u, NULL);
    wgpuComputePassEncoderDispatchWorkgroups(cp, (uint32_t)((n + 63u) / 64u), 1u, 1u);
    wgpuComputePassEncoderEnd(cp);
    wgpuComputePassEncoderRelease(cp);
    wgpuCommandEncoderCopyBufferToBuffer(enc, out_buf, 0u, rb_pos, 0u, bytes);
    wgpuCommandEncoderCopyBufferToBuffer(enc, nrm_buf, 0u, rb_nrm, 0u, bytes);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    if (!cb) {
        wgpuBindGroupRelease(bg);
        wgpuBufferRelease(out_buf); wgpuBufferRelease(nrm_buf);
        wgpuBufferRelease(rb_pos); wgpuBufferRelease(rb_nrm); wgpuBufferRelease(prm_buf);
        return 0uLL;
    }
    wgpuQueueSubmit(s->queue, 1u, &cb);
    wgpuCommandBufferRelease(cb);

    SangMapWait *wpos = NULL;
    SangMapWait *wnrm = NULL;
    // Les deux maps sont tentés dans tous les cas : sang_gpu_map_read prend
    // ownership du buffer dans tous les chemins (pas de fuite si l'un échoue).
    const uint8_t *mpos = sang_gpu_map_read(dev, rb_pos, bytes, &wpos);
    const uint8_t *mnrm = sang_gpu_map_read(dev, rb_nrm, bytes, &wnrm);
    uint64_t written = 0uLL;
    if (mpos && mnrm) {
        for (uint64_t i = 0u; i < n; i++) {
            float v[4];
            memcpy(v, mpos + i * 16u, 16u);
            out_pos[i * 3u + 0u] = v[0];
            out_pos[i * 3u + 1u] = v[1];
            out_pos[i * 3u + 2u] = v[2];
            memcpy(v, mnrm + i * 16u, 16u);
            out_nrm[i * 3u + 0u] = v[0];
            out_nrm[i * 3u + 1u] = v[1];
            out_nrm[i * 3u + 2u] = v[2];
        }
        written = n;
    }
    if (wpos) sang_map_wait_release(wpos); // unmappe + libère rb_pos
    if (wnrm) sang_map_wait_release(wnrm); // unmappe + libère rb_nrm
    // rb_pos/rb_nrm sont libérés par les wait states (ownership transféré à
    // sang_gpu_map_read) : ne PAS les releasing une seconde fois ici.
    wgpuBindGroupRelease(bg);
    wgpuBufferRelease(out_buf);
    wgpuBufferRelease(nrm_buf);
    wgpuBufferRelease(prm_buf);
    return written;
}


// ---------------------------------------------------------------------------
// R3A — HDR deferred : release, (re)création du G-buffer au resize, init des
// pipelines. Tout est créé dans des LOCALES puis assigné d'un bloc quand
// possible ; en cas d'échec, sang_gpu_release_hdr remet tout à NULL (retry
// propre à la frame suivante, aucun objet partiel ne fuit).
// ---------------------------------------------------------------------------

// R4A : libère les objets GPU de la shadow map (créés paresseusement par
// init_shadow). Appelez depuis release_hdr (device change/detach) et des
// chemins d'échec d'init_shadow. Ne touche PAS au compteur recreations.
static void sang_gpu_release_shadow(SangGpu *s) {
    if (s->shadow_bg_deferred) wgpuBindGroupRelease(s->shadow_bg_deferred);
    if (s->shadow_bg_skin0) wgpuBindGroupRelease(s->shadow_bg_skin0);
    if (s->shadow_bg_r1) wgpuBindGroupRelease(s->shadow_bg_r1);
    if (s->shadow_pipeline_r2) wgpuRenderPipelineRelease(s->shadow_pipeline_r2);
    if (s->shadow_pipeline_r1) wgpuRenderPipelineRelease(s->shadow_pipeline_r1);
    if (s->shadow_uni_buf) wgpuBufferRelease(s->shadow_uni_buf);
    if (s->shadow_view) wgpuTextureViewRelease(s->shadow_view);
    if (s->shadow_tex) wgpuTextureRelease(s->shadow_tex);
    s->shadow_bg_deferred = NULL;
    s->shadow_bg_skin0 = NULL;
    s->shadow_bg_r1 = NULL;
    s->shadow_pipeline_r2 = NULL;
    s->shadow_pipeline_r1 = NULL;
    s->shadow_uni_buf = NULL;
    s->shadow_view = NULL;
    s->shadow_tex = NULL;
    s->shadow_tex_size = 0u;
    s->shadow_ready = 0;
}

// R4A : crée paresseusement la shadow map Depth32Float + les pipelines
// depth-only R1/R2 (MÊMES vertex shaders que les passes couleur : vs_main R1
// et vs_main skin — skinning, palettes et instances RÉELS) + les bind groups
// shadow. La light_vp arrive déjà calculée du côté Blood dans l'uniforme
// frame shadow (slot view_proj) — jamais de VP caméra écrasé entre passes.
// Échec → release complet + shadow_ready = 0 + last_error : le pre-pass lie
// alors le bind group DUMMY (aucune ombre, fail-closed, jamais de panic).
static int sang_gpu_init_shadow(SangGpu *s) {
    WGPUDevice dev = s->device;
    sang_gpu_release_shadow(s);
    if (!s->hdr_ready || !s->shadow_bgl || !s->shadow_sampler || !s->shadow_params_buf
        || !s->gpu_ready || !s->skin_ready || !s->shader || !s->skin_shader
        || !s->bgl || !s->pipeline_layout || !s->skin_bgl0 || !s->skin_pl || !s->mat_buf) {
        s->last_error = SANG_GPU_ERR_GPU_INIT;
        return 0;
    }
    uint32_t size = (uint32_t)s->shadow_size;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.size = (WGPUExtent3D){ size, size, 1u };
    td.format = WGPUTextureFormat_Depth32Float;
    s->shadow_tex = wgpuDeviceCreateTexture(dev, &td);
    s->shadow_view = s->shadow_tex ? wgpuTextureCreateView(s->shadow_tex, NULL) : NULL;
    s->shadow_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuFrame));
    if (!s->shadow_view || !s->shadow_uni_buf) goto fail;

    // Bind group R1 shadow : même bgl que le forward R1 ; binding 0 =
    // shadow_uni_buf (view_proj = light_vp), binding 1 = mat_buf partagé.
    WGPUBindGroupEntry rbe[2];
    memset(rbe, 0, sizeof(rbe));
    rbe[0].binding = 0u;
    rbe[0].buffer = s->shadow_uni_buf;
    rbe[0].size = sizeof(SangGpuFrame);
    rbe[1].binding = 1u;
    rbe[1].buffer = s->mat_buf;
    rbe[1].size = s->mat_buf_cap * sizeof(SangGpuMaterial);
    WGPUBindGroupDescriptor rbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    rbgd.layout = s->bgl;
    rbgd.entryCount = 2u;
    rbgd.entries = rbe;
    s->shadow_bg_r1 = wgpuDeviceCreateBindGroup(dev, &rbgd);

    // Bind group skin group 0 shadow : skin_bgl0 + shadow_uni_buf.
    WGPUBindGroupEntry kbe[1];
    memset(kbe, 0, sizeof(kbe));
    kbe[0].binding = 0u;
    kbe[0].buffer = s->shadow_uni_buf;
    kbe[0].size = sizeof(SangGpuFrame);
    WGPUBindGroupDescriptor kbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    kbgd.layout = s->skin_bgl0;
    kbgd.entryCount = 1u;
    kbgd.entries = kbe;
    s->shadow_bg_skin0 = wgpuDeviceCreateBindGroup(dev, &kbgd);

    // Bind group deferred shadow : params réel + map réelle + sampler.
    WGPUBindGroupEntry dbe[3];
    memset(dbe, 0, sizeof(dbe));
    dbe[0].binding = 0u;
    dbe[0].buffer = s->shadow_params_buf;
    dbe[0].size = sizeof(SangGpuShadow);
    dbe[1].binding = 1u;
    dbe[1].textureView = s->shadow_view;
    dbe[2].binding = 2u;
    dbe[2].sampler = s->shadow_sampler;
    WGPUBindGroupDescriptor dbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    dbgd.layout = s->shadow_bgl;
    dbgd.entryCount = 3u;
    dbgd.entries = dbe;
    s->shadow_bg_deferred = wgpuDeviceCreateBindGroup(dev, &dbgd);
    if (!s->shadow_bg_r1 || !s->shadow_bg_skin0 || !s->shadow_bg_deferred) goto fail;

    // Depth state partagé des deux pipelines depth-only.
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;

    // Pipeline R1 depth-only : même module/entry/layout vertex que le forward
    // R1, fragment NULL (aucune couleur), cullMode None (winding préservé).
    WGPUVertexAttribute attrs[4];
    memset(attrs, 0, sizeof(attrs));
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0u;  attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12u; attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 24u; attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Uint32;    attrs[3].offset = 32u; attrs[3].shaderLocation = 3u;
    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof(vbl));
    vbl.arrayStride = sizeof(SangGpuVertex);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.attributeCount = 4u;
    vbl.attributes = attrs;
    WGPURenderPipelineDescriptor d1 = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    d1.layout = s->pipeline_layout;
    d1.vertex.module = s->shader;
    d1.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    d1.vertex.bufferCount = 1u;
    d1.vertex.buffers = &vbl;
    d1.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    d1.primitive.cullMode = WGPUCullMode_None;
    d1.depthStencil = &ds;
    d1.multisample.count = 1u;
    d1.multisample.mask = 0xFFFFFFFFu;
    // d1.fragment = NULL : depth-only.
    s->shadow_pipeline_r1 = sang_gpu_counted_pipeline(s, dev, &d1);

    // Pipeline R2 depth-only : module skin (VS skinning réel, vertex pulling),
    // layout skin_pl (group 0 = shadow_uni_buf, group 1 = m->bg réutilisé).
    WGPURenderPipelineDescriptor d2 = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    d2.layout = s->skin_pl;
    d2.vertex.module = s->skin_shader;
    d2.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    d2.vertex.bufferCount = 0u;
    d2.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    d2.primitive.cullMode = WGPUCullMode_None;
    d2.depthStencil = &ds;
    d2.multisample.count = 1u;
    d2.multisample.mask = 0xFFFFFFFFu;
    s->shadow_pipeline_r2 = sang_gpu_counted_pipeline(s, dev, &d2);
    if (!s->shadow_pipeline_r1 || !s->shadow_pipeline_r2) goto fail;

    s->shadow_tex_size = size;
    s->shadow_recreations += 1u; // création initiale OU changement de config
    s->shadow_ready = 1;
    return 1;
fail:
    sang_gpu_release_shadow(s);
    s->last_error = SANG_GPU_ERR_GPU_INIT;
    return 0;
}

// Libère tous les objets GPU R5 (bloom). Idempotent. Appelé depuis
// sang_gpu_release_hdr (device change / detach / ré-init HDR) : les cibles
// bloom dépendent du gbuf_fmt et de hdr_color_view, elles ne survivent à
// AUCUNE de ces transitions.
static void sang_gpu_release_bloom(SangGpu *s) {
    if (s->bloom_bg_composite) wgpuBindGroupRelease(s->bloom_bg_composite);
    if (s->bloom_bg_blur_v1) wgpuBindGroupRelease(s->bloom_bg_blur_v1);
    if (s->bloom_bg_blur_h1) wgpuBindGroupRelease(s->bloom_bg_blur_h1);
    if (s->bloom_bg_downsample) wgpuBindGroupRelease(s->bloom_bg_downsample);
    if (s->bloom_bg_blur_v0) wgpuBindGroupRelease(s->bloom_bg_blur_v0);
    if (s->bloom_bg_blur_h0) wgpuBindGroupRelease(s->bloom_bg_blur_h0);
    if (s->bloom_bg_bright) wgpuBindGroupRelease(s->bloom_bg_bright);
    if (s->bloom_bg0) wgpuBindGroupRelease(s->bloom_bg0);
    for (uint32_t i = 0u; i < 4u; i++) {
        if (s->bloom_view[i]) wgpuTextureViewRelease(s->bloom_view[i]);
        if (s->bloom_tex[i]) wgpuTextureRelease(s->bloom_tex[i]);
        s->bloom_view[i] = NULL;
        s->bloom_tex[i] = NULL;
    }
    if (s->bloom_frame_buf) wgpuBufferRelease(s->bloom_frame_buf);
    if (s->bloom_composite_pipeline) wgpuRenderPipelineRelease(s->bloom_composite_pipeline);
    if (s->bloom_blur_v_quarter_pipeline) wgpuRenderPipelineRelease(s->bloom_blur_v_quarter_pipeline);
    if (s->bloom_blur_h_quarter_pipeline) wgpuRenderPipelineRelease(s->bloom_blur_h_quarter_pipeline);
    if (s->bloom_downsample_pipeline) wgpuRenderPipelineRelease(s->bloom_downsample_pipeline);
    if (s->bloom_blur_v_half_pipeline) wgpuRenderPipelineRelease(s->bloom_blur_v_half_pipeline);
    if (s->bloom_blur_h_half_pipeline) wgpuRenderPipelineRelease(s->bloom_blur_h_half_pipeline);
    if (s->bloom_bright_pipeline) wgpuRenderPipelineRelease(s->bloom_bright_pipeline);
    if (s->bloom_composite_pl) wgpuPipelineLayoutRelease(s->bloom_composite_pl);
    if (s->bloom_pl) wgpuPipelineLayoutRelease(s->bloom_pl);
    if (s->bloom_composite_bgl) wgpuBindGroupLayoutRelease(s->bloom_composite_bgl);
    if (s->bloom_bgl1) wgpuBindGroupLayoutRelease(s->bloom_bgl1);
    if (s->bloom_bgl0) wgpuBindGroupLayoutRelease(s->bloom_bgl0);
    if (s->bloom_composite_shader) wgpuShaderModuleRelease(s->bloom_composite_shader);
    if (s->bloom_shader) wgpuShaderModuleRelease(s->bloom_shader);
    s->bloom_bg_composite = NULL;
    s->bloom_bg_blur_v1 = NULL;
    s->bloom_bg_blur_h1 = NULL;
    s->bloom_bg_downsample = NULL;
    s->bloom_bg_blur_v0 = NULL;
    s->bloom_bg_blur_h0 = NULL;
    s->bloom_bg_bright = NULL;
    s->bloom_bg0 = NULL;
    s->bloom_frame_buf = NULL;
    s->bloom_composite_pipeline = NULL;
    s->bloom_blur_v_quarter_pipeline = NULL;
    s->bloom_blur_h_quarter_pipeline = NULL;
    s->bloom_downsample_pipeline = NULL;
    s->bloom_blur_v_half_pipeline = NULL;
    s->bloom_blur_h_half_pipeline = NULL;
    s->bloom_bright_pipeline = NULL;
    s->bloom_composite_pl = NULL;
    s->bloom_pl = NULL;
    s->bloom_composite_bgl = NULL;
    s->bloom_bgl1 = NULL;
    s->bloom_bgl0 = NULL;
    s->bloom_composite_shader = NULL;
    s->bloom_shader = NULL;
    s->bloom_src_hdr_view = NULL;
    s->bloom_w = 0u;
    s->bloom_h = 0u;
    s->bloom_ready = 0;
}


// ---------------------------------------------------------------------------
// R7 GPU — environnement analytique / détail / brouillard.
// Créés paresseusement au premier frame où une option R7 est active. Tous les
// objets sont libérés par release_env (appelé par release_hdr : device change,
// detach, ré-init HDR). Échec de création → SANG_GPU_ERR_ENV + fail-closed.
// ---------------------------------------------------------------------------

static void sang_gpu_release_env(SangGpu *s) {
    if (s->env_bg) wgpuBindGroupRelease(s->env_bg);
    if (s->r1_gbuf_detail_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_detail_pipeline);
    if (s->r1_gbuf_detail_tex_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_detail_tex_pipeline);
    if (s->r1_detail_pl) wgpuPipelineLayoutRelease(s->r1_detail_pl);
    if (s->r1_detail_tex_pl) wgpuPipelineLayoutRelease(s->r1_detail_tex_pl);
    if (s->lighting_ext_pipeline) wgpuRenderPipelineRelease(s->lighting_ext_pipeline);
    if (s->lighting_ext_pl) wgpuPipelineLayoutRelease(s->lighting_ext_pl);
    if (s->r1_detail_shader) wgpuShaderModuleRelease(s->r1_detail_shader);
    if (s->r1_detail_tex_shader) wgpuShaderModuleRelease(s->r1_detail_tex_shader);
    if (s->lighting_ext_shader) wgpuShaderModuleRelease(s->lighting_ext_shader);
    if (s->env_uni_buf) wgpuBufferRelease(s->env_uni_buf);
    if (s->ao_dummy_view) wgpuTextureViewRelease(s->ao_dummy_view);
    if (s->ao_dummy_tex) wgpuTextureRelease(s->ao_dummy_tex);
    if (s->ao_sampler) wgpuSamplerRelease(s->ao_sampler);
    if (s->env_bgl) wgpuBindGroupLayoutRelease(s->env_bgl);
    s->env_bg = NULL;
    s->r1_gbuf_detail_pipeline = NULL;
    s->r1_gbuf_detail_tex_pipeline = NULL;
    s->r1_detail_pl = NULL;
    s->r1_detail_tex_pl = NULL;
    s->lighting_ext_pipeline = NULL;
    s->lighting_ext_pl = NULL;
    s->r1_detail_shader = NULL;
    s->r1_detail_tex_shader = NULL;
    s->lighting_ext_shader = NULL;
    s->env_uni_buf = NULL;
    s->ao_dummy_view = NULL;
    s->ao_dummy_tex = NULL;
    s->ao_sampler = NULL;
    s->env_bgl = NULL;
    s->env_bg_ao_view = NULL;
    s->env_bg_gbuf_w = 0u;
    s->env_bg_gbuf_h = 0u;
    s->env_gpu_ready = 0;
}

// Crée (si tex_bgl est disponible) le module + pipeline geometry R1 détail
// TEXTURÉ (évite de le créer dans init_env quand les textures s'activent plus
// tard — pre-pass D1 textuels). Idempotent.
static int sang_gpu_ensure_detail_tex_pipeline(SangGpu *s) {
    if (s->r1_gbuf_detail_tex_pipeline) return 1;
    if (!s->env_gpu_ready || !s->env_bgl || !s->tex_bgl || !s->bgl) {
        s->last_error = SANG_GPU_ERR_ENV;
        return 0;
    }
    WGPUDevice dev = s->device;
    const char *parts[8] = {
        SANG_GPU_R1_HEAD_WGSL,
        SANG_TEX_GROUP_WGSL(1),
        SANG_GPU_ENV_TYPES_WGSL,
        SANG_GPU_R1_DETAIL_BIND2_WGSL,
        SANG_GPU_TEX_SAMPLE_WGSL,
        SANG_GPU_ENV_FN_WGSL,
        SANG_GPU_ENV_DETAIL_FN_WGSL,
        SANG_GPU_R1_DETAIL_TEX_FS_WGSL,
    };
    char *wgsl = sang_gpu_concat_n(parts, 8u);
    if (!wgsl) { s->last_error = SANG_GPU_ERR_ENV; return 0; }
    WGPUShaderModule mod = sang_gpu_make_module(dev, wgsl);
    free(wgsl);
    if (!mod) { s->last_error = SANG_GPU_ERR_ENV; return 0; }
    WGPUBindGroupLayout layouts[3] = { s->bgl, s->tex_bgl, s->env_bgl };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 3u;
    pld.bindGroupLayouts = layouts;
    WGPUPipelineLayout pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    if (!pl) { wgpuShaderModuleRelease(mod); s->last_error = SANG_GPU_ERR_ENV; return 0; }
    WGPUColorTargetState gtargets[SANG_GPU_GBUF_COUNT];
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        gtargets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
        gtargets[i].format = s->gbuf_fmt;
        gtargets[i].writeMask = WGPUColorWriteMask_All;
    }
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;
    WGPUVertexAttribute attrs[4];
    memset(attrs, 0, sizeof(attrs));
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0u;  attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12u; attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 24u; attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Uint32;    attrs[3].offset = 32u; attrs[3].shaderLocation = 3u;
    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof(vbl));
    vbl.arrayStride = sizeof(SangGpuVertex);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.attributeCount = 4u;
    vbl.attributes = attrs;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = mod;
    frag.entryPoint = (WGPUStringView){ .data = "fs_gbuffer_detail_tex", .length = 21u };
    frag.targetCount = SANG_GPU_GBUF_COUNT;
    frag.targets = gtargets;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = pl;
    pd.vertex.module = mod;
    pd.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    pd.vertex.bufferCount = 1u;
    pd.vertex.buffers = &vbl;
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.primitive.cullMode = WGPUCullMode_None;
    pd.depthStencil = &ds;
    pd.multisample.count = 1u;
    pd.multisample.mask = 0xFFFFFFFFu;
    pd.fragment = &frag;
    WGPURenderPipeline pipe = sang_gpu_counted_pipeline(s, dev, &pd);
    if (!pipe) {
        wgpuPipelineLayoutRelease(pl);
        wgpuShaderModuleRelease(mod);
        s->last_error = SANG_GPU_ERR_ENV;
        return 0;
    }
    s->r1_detail_tex_shader = mod;
    s->r1_detail_tex_pl = pl;
    s->r1_gbuf_detail_tex_pipeline = pipe;
    return 1;
}

static int sang_gpu_init_env(SangGpu *s) {
    sang_gpu_release_env(s);
    if (!s->hdr_ready || !s->device || !s->deferred_bgl0 || !s->deferred_bgl1 ||
        !s->shadow_bgl || !s->bgl || !s->target_fmt) {
        s->last_error = SANG_GPU_ERR_ENV;
        return 0;
    }
    WGPUDevice dev = s->device;
    int ok = 0;
    WGPUTextureSampleType stex = (s->gbuf_fmt == WGPUTextureFormat_RGBA32Float)
        ? WGPUTextureSampleType_UnfilterableFloat : WGPUTextureSampleType_Float;
    // Layout env : binding 0 uniforme SangGpuEnv (fragment), binding 1 AO
    // texture (fragment). Utilisé au group 3 du lighting étendu et au group
    // 1/2 de la geometry R1 détail (binding 1 non déclaré dans le shader R1).
    int filterable_ao = (s->gbuf_fmt != WGPUTextureFormat_RGBA32Float);
    WGPUBindGroupLayoutEntry ee[3];
    memset(ee, 0, sizeof(ee));
    ee[0].binding = 0u;
    ee[0].visibility = WGPUShaderStage_Fragment;
    ee[0].buffer.type = WGPUBufferBindingType_Uniform;
    ee[1].binding = 1u;
    ee[1].visibility = WGPUShaderStage_Fragment;
    ee[1].texture.sampleType = stex;
    ee[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    ee[2].binding = 2u;
    ee[2].visibility = WGPUShaderStage_Fragment;
    ee[2].sampler.type = filterable_ao ? WGPUSamplerBindingType_Filtering : WGPUSamplerBindingType_NonFiltering;
    WGPUBindGroupLayoutDescriptor ebd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ebd.entryCount = 3u;
    ebd.entries = ee;
    s->env_bgl = wgpuDeviceCreateBindGroupLayout(dev, &ebd);
    if (!s->env_bgl) goto fail;

    s->env_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuEnv));
    if (!s->env_uni_buf) goto fail;
    {
        WGPUSamplerDescriptor asd = WGPU_SAMPLER_DESCRIPTOR_INIT;
        asd.addressModeU = WGPUAddressMode_ClampToEdge;
        asd.addressModeV = WGPUAddressMode_ClampToEdge;
        asd.addressModeW = WGPUAddressMode_ClampToEdge;
        asd.magFilter = filterable_ao ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
        asd.minFilter = filterable_ao ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
        asd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
        s->ao_sampler = wgpuDeviceCreateSampler(dev, &asd);
        if (!s->ao_sampler) goto fail;
    }
    // Texture factice 1×1 pour le binding AO quand SSAO est OFF : ne jamais
    // lier gbuf0 (cible couleur de la passe geometry) comme ressource dans la
    // même passe (conflit d'usage WebGPU), même si le shader ne la lit pas.
    {
        WGPUTextureDescriptor adt = WGPU_TEXTURE_DESCRIPTOR_INIT;
        adt.usage = WGPUTextureUsage_TextureBinding;
        adt.size = (WGPUExtent3D){ 1u, 1u, 1u };
        adt.format = s->gbuf_fmt;
        s->ao_dummy_tex = wgpuDeviceCreateTexture(dev, &adt);
        s->ao_dummy_view = s->ao_dummy_tex ? wgpuTextureCreateView(s->ao_dummy_tex, NULL) : NULL;
        if (!s->ao_dummy_view) goto fail;
    }

    // Lighting étendu : SHADOW (group 2) + Env + DefParams/lights/gb (groups
    // 0/1) + Env (group 3) + fonctions + fs_lighting_ext.
    const char *lparts[6] = {
        SANG_GPU_SHADOW_WGSL,
        SANG_GPU_ENV_TYPES_WGSL,
        SANG_GPU_LIGHTING_EXT_HEAD_WGSL,
        SANG_GPU_ENV_FN_WGSL,
        SANG_GPU_ENV_DETAIL_FN_WGSL,
        SANG_GPU_LIGHTING_EXT_FS_WGSL,
    };
    char *lwgsl = sang_gpu_concat_n(lparts, 6u);
    if (!lwgsl) goto fail;
    s->lighting_ext_shader = sang_gpu_make_module(dev, lwgsl);
    free(lwgsl);
    if (!s->lighting_ext_shader) goto fail;
    WGPUBindGroupLayout llayouts[4] = { s->deferred_bgl0, s->deferred_bgl1, s->shadow_bgl, s->env_bgl };
    WGPUPipelineLayoutDescriptor lpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    lpld.bindGroupLayoutCount = 4u;
    lpld.bindGroupLayouts = llayouts;
    s->lighting_ext_pl = wgpuDeviceCreatePipelineLayout(dev, &lpld);
    if (!s->lighting_ext_pl) goto fail;
    WGPUColorTargetState ltarget = WGPU_COLOR_TARGET_STATE_INIT;
    ltarget.format = s->gbuf_fmt;
    ltarget.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState lfrag = WGPU_FRAGMENT_STATE_INIT;
    lfrag.module = s->lighting_ext_shader;
    lfrag.entryPoint = (WGPUStringView){ .data = "fs_lighting_ext", .length = 15u };
    lfrag.targetCount = 1u;
    lfrag.targets = &ltarget;
    WGPURenderPipelineDescriptor lpd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    lpd.layout = s->lighting_ext_pl;
    lpd.vertex.module = s->lighting_ext_shader;
    lpd.vertex.entryPoint = (WGPUStringView){ .data = "vs_fullscreen", .length = 13u };
    lpd.vertex.bufferCount = 0u;
    lpd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    lpd.primitive.cullMode = WGPUCullMode_None;
    lpd.multisample.count = 1u;
    lpd.multisample.mask = 0xFFFFFFFFu;
    lpd.fragment = &lfrag;
    s->lighting_ext_pipeline = sang_gpu_counted_pipeline(s, dev, &lpd);
    if (!s->lighting_ext_pipeline) goto fail;

    // Geometry R1 détail (sans textures) : R1_HEAD + Env (group 1) + FS.
    const char *dparts[6] = {
        SANG_GPU_R1_HEAD_WGSL,
        SANG_GPU_ENV_TYPES_WGSL,
        SANG_GPU_R1_DETAIL_BIND1_WGSL,
        SANG_GPU_ENV_FN_WGSL,
        SANG_GPU_ENV_DETAIL_FN_WGSL,
        SANG_GPU_R1_DETAIL_FS_WGSL,
    };
    char *dwgsl = sang_gpu_concat_n(dparts, 6u);
    if (!dwgsl) goto fail;
    s->r1_detail_shader = sang_gpu_make_module(dev, dwgsl);
    free(dwgsl);
    if (!s->r1_detail_shader) goto fail;
    WGPUBindGroupLayout dlayouts[2] = { s->bgl, s->env_bgl };
    WGPUPipelineLayoutDescriptor dpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    dpld.bindGroupLayoutCount = 2u;
    dpld.bindGroupLayouts = dlayouts;
    s->r1_detail_pl = wgpuDeviceCreatePipelineLayout(dev, &dpld);
    if (!s->r1_detail_pl) goto fail;
    WGPUColorTargetState gtargets[SANG_GPU_GBUF_COUNT];
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        gtargets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
        gtargets[i].format = s->gbuf_fmt;
        gtargets[i].writeMask = WGPUColorWriteMask_All;
    }
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;
    WGPUVertexAttribute attrs[4];
    memset(attrs, 0, sizeof(attrs));
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0u;  attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12u; attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 24u; attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Uint32;    attrs[3].offset = 32u; attrs[3].shaderLocation = 3u;
    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof(vbl));
    vbl.arrayStride = sizeof(SangGpuVertex);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.attributeCount = 4u;
    vbl.attributes = attrs;
    WGPUFragmentState dfrag = WGPU_FRAGMENT_STATE_INIT;
    dfrag.module = s->r1_detail_shader;
    dfrag.entryPoint = (WGPUStringView){ .data = "fs_gbuffer_detail", .length = 17u };
    dfrag.targetCount = SANG_GPU_GBUF_COUNT;
    dfrag.targets = gtargets;
    WGPURenderPipelineDescriptor dpd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    dpd.layout = s->r1_detail_pl;
    dpd.vertex.module = s->r1_detail_shader;
    dpd.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    dpd.vertex.bufferCount = 1u;
    dpd.vertex.buffers = &vbl;
    dpd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    dpd.primitive.cullMode = WGPUCullMode_None;
    dpd.depthStencil = &ds;
    dpd.multisample.count = 1u;
    dpd.multisample.mask = 0xFFFFFFFFu;
    dpd.fragment = &dfrag;
    s->r1_gbuf_detail_pipeline = sang_gpu_counted_pipeline(s, dev, &dpd);
    if (!s->r1_gbuf_detail_pipeline) goto fail;

    s->env_gpu_ready = 1;
    // Pipeline texturé si les textures sont déjà prêtes (sinon lazy au pre-pass).
    if (s->tex_enabled && s->tex_bgl && !sang_gpu_ensure_detail_tex_pipeline(s)) goto fail;
    ok = 1;
fail:
    if (!ok) {
        sang_gpu_release_env(s);
        s->last_error = SANG_GPU_ERR_ENV;
    }
    return ok;
}

static int sang_gpu_ensure_env_bg(SangGpu *s, WGPUTextureView ao_view) {
    if (s->env_bg && s->env_bg_ao_view == ao_view &&
        s->env_bg_gbuf_w == (uint64_t)s->gbuf_w && s->env_bg_gbuf_h == (uint64_t)s->gbuf_h) return 1;
    if (s->env_bg) { wgpuBindGroupRelease(s->env_bg); s->env_bg = NULL; }
    s->env_bg_ao_view = NULL;
    if (!s->env_bgl || !s->env_uni_buf || !ao_view) {
        s->last_error = SANG_GPU_ERR_ENV;
        return 0;
    }
    WGPUBindGroupEntry e[3];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].buffer = s->env_uni_buf;
    e[0].size = sizeof(SangGpuEnv);
    e[1].binding = 1u;
    e[1].textureView = ao_view;
    e[2].binding = 2u;
    e[2].sampler = s->ao_sampler;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = s->env_bgl;
    bd.entryCount = 3u;
    bd.entries = e;
    s->env_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    if (!s->env_bg) { s->last_error = SANG_GPU_ERR_ENV; return 0; }
    s->env_bg_ao_view = ao_view;
    s->env_bg_gbuf_w = (uint64_t)s->gbuf_w;
    s->env_bg_gbuf_h = (uint64_t)s->gbuf_h;
    return 1;
}


// ---------------------------------------------------------------------------
// R8 GPU — post-process (SSAO, bloom pyramide, FXAA, composite étendu).
// Tous les objets sont créés paresseusement quand une option R8 est active et
// libérés par release_post (appelé par release_hdr : device change, detach,
// ré-init HDR ; les cibles dépendent de gbuf_fmt / target_fmt / dimensions).
// ---------------------------------------------------------------------------

static WGPURenderPipeline sang_gpu_make_post_pipeline(SangGpu *s, WGPUShaderModule module,
                                                      WGPUPipelineLayout layout, const char *entry,
                                                      WGPUTextureFormat fmt) {
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = fmt;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = module;
    frag.entryPoint = (WGPUStringView){ .data = entry, .length = strlen(entry) };
    frag.targetCount = 1u;
    frag.targets = &target;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = layout;
    desc.vertex.module = module;
    desc.vertex.entryPoint = (WGPUStringView){ .data = "vs_fullscreen", .length = 13u };
    desc.vertex.bufferCount = 0u;
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1u;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    return sang_gpu_counted_pipeline(s, s->device, &desc);
}

static WGPUSampler sang_gpu_make_sampler(SangGpu *s, int linear) {
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.addressModeU = WGPUAddressMode_ClampToEdge;
    sd.addressModeV = WGPUAddressMode_ClampToEdge;
    sd.addressModeW = WGPUAddressMode_ClampToEdge;
    sd.magFilter = linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    sd.minFilter = linear ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    return wgpuDeviceCreateSampler(s->device, &sd);
}

static void sang_gpu_release_bloom_pyr(SangGpu *s) {
    for (uint32_t i = 0u; i < SANG_GPU_BLOOM_PYR_UPS; i++) {
        if (s->bloom_pyr_bg_up[i]) wgpuBindGroupRelease(s->bloom_pyr_bg_up[i]);
        if (s->bloom_pyr_bg_down[i]) wgpuBindGroupRelease(s->bloom_pyr_bg_down[i]);
        if (s->bloom_up_view[i]) wgpuTextureViewRelease(s->bloom_up_view[i]);
        if (s->bloom_up_tex[i]) wgpuTextureRelease(s->bloom_up_tex[i]);
        s->bloom_pyr_bg_up[i] = NULL;
        s->bloom_pyr_bg_down[i] = NULL;
        s->bloom_up_view[i] = NULL;
        s->bloom_up_tex[i] = NULL;
    }
    if (s->bloom_pyr_bg_prefilter) wgpuBindGroupRelease(s->bloom_pyr_bg_prefilter);
    for (uint32_t i = 0u; i < SANG_GPU_BLOOM_PYR_LEVELS; i++) {
        if (s->bloom_pyr_view[i]) wgpuTextureViewRelease(s->bloom_pyr_view[i]);
        if (s->bloom_pyr_tex[i]) wgpuTextureRelease(s->bloom_pyr_tex[i]);
        s->bloom_pyr_view[i] = NULL;
        s->bloom_pyr_tex[i] = NULL;
    }
    if (s->bloom_pyr_bg0) wgpuBindGroupRelease(s->bloom_pyr_bg0);
    if (s->bloom_pyr_uni_buf) wgpuBufferRelease(s->bloom_pyr_uni_buf);
    if (s->bloom_pyr_up_pipeline) wgpuRenderPipelineRelease(s->bloom_pyr_up_pipeline);
    if (s->bloom_pyr_down_pipeline) wgpuRenderPipelineRelease(s->bloom_pyr_down_pipeline);
    if (s->bloom_pyr_prefilter_pipeline) wgpuRenderPipelineRelease(s->bloom_pyr_prefilter_pipeline);
    if (s->bloom_pyr_pl) wgpuPipelineLayoutRelease(s->bloom_pyr_pl);
    if (s->bloom_pyr_bgl1) wgpuBindGroupLayoutRelease(s->bloom_pyr_bgl1);
    if (s->bloom_pyr_bgl0) wgpuBindGroupLayoutRelease(s->bloom_pyr_bgl0);
    if (s->bloom_pyr_shader) wgpuShaderModuleRelease(s->bloom_pyr_shader);
    if (s->bloom_pyr_sampler) wgpuSamplerRelease(s->bloom_pyr_sampler);
    s->bloom_pyr_bg_prefilter = NULL;
    s->bloom_pyr_bg0 = NULL;
    s->bloom_pyr_uni_buf = NULL;
    s->bloom_pyr_up_pipeline = NULL;
    s->bloom_pyr_down_pipeline = NULL;
    s->bloom_pyr_prefilter_pipeline = NULL;
    s->bloom_pyr_pl = NULL;
    s->bloom_pyr_bgl1 = NULL;
    s->bloom_pyr_bgl0 = NULL;
    s->bloom_pyr_shader = NULL;
    s->bloom_pyr_sampler = NULL;
    s->bloom_pyr_src_hdr_view = NULL;
    s->bloom_pyr_w = 0u;
    s->bloom_pyr_h = 0u;
    s->bloom_pyr_ready = 0;
}

static int sang_gpu_init_bloom_pyr(SangGpu *s) {
    sang_gpu_release_bloom_pyr(s);
    if (!s->hdr_ready || !s->device || !s->target_fmt) {
        s->last_error = SANG_GPU_ERR_BLOOM;
        return 0;
    }
    WGPUDevice dev = s->device;
    int ok = 0;
    int filterable = (s->gbuf_fmt != WGPUTextureFormat_RGBA32Float);
    WGPUTextureSampleType stex = filterable ? WGPUTextureSampleType_Float
                                            : WGPUTextureSampleType_UnfilterableFloat;
    s->bloom_pyr_shader = sang_gpu_make_module(dev, SANG_GPU_BLOOM_PYR_WGSL);
    if (!s->bloom_pyr_shader) goto fail;
    WGPUBindGroupLayoutEntry e0[1];
    memset(e0, 0, sizeof(e0));
    e0[0].binding = 0u;
    e0[0].visibility = WGPUShaderStage_Fragment;
    e0[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor bld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld0.entryCount = 1u;
    bld0.entries = e0;
    s->bloom_pyr_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &bld0);
    WGPUBindGroupLayoutEntry e1[3];
    memset(e1, 0, sizeof(e1));
    for (uint32_t i = 0u; i < 2u; i++) {
        e1[i].binding = i;
        e1[i].visibility = WGPUShaderStage_Fragment;
        e1[i].texture.sampleType = stex;
        e1[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    e1[2].binding = 2u;
    e1[2].visibility = WGPUShaderStage_Fragment;
    e1[2].sampler.type = filterable ? WGPUSamplerBindingType_Filtering : WGPUSamplerBindingType_NonFiltering;
    WGPUBindGroupLayoutDescriptor bld1 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld1.entryCount = 3u;
    bld1.entries = e1;
    s->bloom_pyr_bgl1 = wgpuDeviceCreateBindGroupLayout(dev, &bld1);
    if (!s->bloom_pyr_bgl0 || !s->bloom_pyr_bgl1) goto fail;
    WGPUBindGroupLayout layouts[2] = { s->bloom_pyr_bgl0, s->bloom_pyr_bgl1 };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 2u;
    pld.bindGroupLayouts = layouts;
    s->bloom_pyr_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    if (!s->bloom_pyr_pl) goto fail;
    s->bloom_pyr_sampler = sang_gpu_make_sampler(s, filterable);
    if (!s->bloom_pyr_sampler) goto fail;
    s->bloom_pyr_prefilter_pipeline = sang_gpu_make_post_pipeline(s, s->bloom_pyr_shader, s->bloom_pyr_pl, "fs_prefilter", s->gbuf_fmt);
    s->bloom_pyr_down_pipeline = sang_gpu_make_post_pipeline(s, s->bloom_pyr_shader, s->bloom_pyr_pl, "fs_down", s->gbuf_fmt);
    s->bloom_pyr_up_pipeline = sang_gpu_make_post_pipeline(s, s->bloom_pyr_shader, s->bloom_pyr_pl, "fs_up", s->gbuf_fmt);
    if (!s->bloom_pyr_prefilter_pipeline || !s->bloom_pyr_down_pipeline || !s->bloom_pyr_up_pipeline) goto fail;
    s->bloom_pyr_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuBloomPyrFrame));
    if (!s->bloom_pyr_uni_buf) goto fail;
    WGPUBindGroupEntry be0[1];
    memset(be0, 0, sizeof(be0));
    be0[0].binding = 0u;
    be0[0].buffer = s->bloom_pyr_uni_buf;
    be0[0].size = sizeof(SangGpuBloomPyrFrame);
    WGPUBindGroupDescriptor bgd0 = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd0.layout = s->bloom_pyr_bgl0;
    bgd0.entryCount = 1u;
    bgd0.entries = be0;
    s->bloom_pyr_bg0 = wgpuDeviceCreateBindGroup(dev, &bgd0);
    if (!s->bloom_pyr_bg0) goto fail;
    s->bloom_pyr_ready = 1;
    ok = 1;
fail:
    if (!ok) {
        sang_gpu_release_bloom_pyr(s);
        s->last_error = SANG_GPU_ERR_BLOOM;
    }
    return ok;
}

// Bind group « 2 textures + sampler » du layout bloom_pyr_bgl1.
static WGPUBindGroup sang_gpu_make_pyr_bg2(SangGpu *s, WGPUTextureView a, WGPUTextureView b) {
    WGPUBindGroupEntry e[3];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].textureView = a;
    e[1].binding = 1u;
    e[1].textureView = b;
    e[2].binding = 2u;
    e[2].sampler = s->bloom_pyr_sampler;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = s->bloom_pyr_bgl1;
    bgd.entryCount = 3u;
    bgd.entries = e;
    return wgpuDeviceCreateBindGroup(s->device, &bgd);
}

static int sang_gpu_ensure_bloom_pyr(SangGpu *s, uint32_t w, uint32_t h) {
    if (!s->bloom_pyr_ready) return 0;
    if (s->bloom_pyr_tex[0] && s->bloom_pyr_w == w && s->bloom_pyr_h == h &&
        s->bloom_pyr_src_hdr_view == s->hdr_color_view && s->bloom_pyr_bg_prefilter) return 1;
    // Libère cibles + bind groups uniquement (conserve pipelines/module).
    for (uint32_t i = 0u; i < SANG_GPU_BLOOM_PYR_UPS; i++) {
        if (s->bloom_pyr_bg_up[i]) { wgpuBindGroupRelease(s->bloom_pyr_bg_up[i]); s->bloom_pyr_bg_up[i] = NULL; }
        if (s->bloom_pyr_bg_down[i]) { wgpuBindGroupRelease(s->bloom_pyr_bg_down[i]); s->bloom_pyr_bg_down[i] = NULL; }
        if (s->bloom_up_view[i]) { wgpuTextureViewRelease(s->bloom_up_view[i]); s->bloom_up_view[i] = NULL; }
        if (s->bloom_up_tex[i]) { wgpuTextureRelease(s->bloom_up_tex[i]); s->bloom_up_tex[i] = NULL; }
    }
    if (s->bloom_pyr_bg_prefilter) { wgpuBindGroupRelease(s->bloom_pyr_bg_prefilter); s->bloom_pyr_bg_prefilter = NULL; }
    for (uint32_t i = 0u; i < SANG_GPU_BLOOM_PYR_LEVELS; i++) {
        if (s->bloom_pyr_view[i]) { wgpuTextureViewRelease(s->bloom_pyr_view[i]); s->bloom_pyr_view[i] = NULL; }
        if (s->bloom_pyr_tex[i]) { wgpuTextureRelease(s->bloom_pyr_tex[i]); s->bloom_pyr_tex[i] = NULL; }
    }
    s->bloom_pyr_src_hdr_view = NULL;
    uint32_t lw[SANG_GPU_BLOOM_PYR_LEVELS], lh[SANG_GPU_BLOOM_PYR_LEVELS];
    uint32_t cw = w, ch = h;
    for (uint32_t i = 0u; i < SANG_GPU_BLOOM_PYR_LEVELS; i++) {
        cw = cw / 2u; if (cw == 0u) cw = 1u;
        ch = ch / 2u; if (ch == 0u) ch = 1u;
        lw[i] = cw; lh[i] = ch;
    }
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.format = s->gbuf_fmt;
    for (uint32_t i = 0u; i < SANG_GPU_BLOOM_PYR_LEVELS; i++) {
        td.size = (WGPUExtent3D){ lw[i], lh[i], 1u };
        s->bloom_pyr_tex[i] = wgpuDeviceCreateTexture(s->device, &td);
        s->bloom_pyr_view[i] = s->bloom_pyr_tex[i] ? wgpuTextureCreateView(s->bloom_pyr_tex[i], NULL) : NULL;
        if (!s->bloom_pyr_view[i]) { s->last_error = SANG_GPU_ERR_BLOOM; return 0; }
    }
    for (uint32_t k = 0u; k < SANG_GPU_BLOOM_PYR_UPS; k++) {
        td.size = (WGPUExtent3D){ lw[k], lh[k], 1u };
        s->bloom_up_tex[k] = wgpuDeviceCreateTexture(s->device, &td);
        s->bloom_up_view[k] = s->bloom_up_tex[k] ? wgpuTextureCreateView(s->bloom_up_tex[k], NULL) : NULL;
        if (!s->bloom_up_view[k]) { s->last_error = SANG_GPU_ERR_BLOOM; return 0; }
    }
    s->bloom_pyr_bg_prefilter = sang_gpu_make_pyr_bg2(s, s->hdr_color_view, s->hdr_color_view);
    for (uint32_t k = 0u; k < SANG_GPU_BLOOM_PYR_UPS; k++) {
        s->bloom_pyr_bg_down[k] = sang_gpu_make_pyr_bg2(s, s->bloom_pyr_view[k], s->bloom_pyr_view[k]);
    }
    for (int k = (int)SANG_GPU_BLOOM_PYR_UPS - 1; k >= 0; k--) {
        WGPUTextureView src = (k == 3) ? s->bloom_pyr_view[4] : s->bloom_up_view[(uint32_t)k + 1u];
        s->bloom_pyr_bg_up[(uint32_t)k] = sang_gpu_make_pyr_bg2(s, src, s->bloom_pyr_view[(uint32_t)k]);
    }
    if (!s->bloom_pyr_bg_prefilter || !s->bloom_pyr_bg_up[0] || !s->bloom_pyr_bg_up[1] ||
        !s->bloom_pyr_bg_up[2] || !s->bloom_pyr_bg_up[3] ||
        !s->bloom_pyr_bg_down[0] || !s->bloom_pyr_bg_down[1] ||
        !s->bloom_pyr_bg_down[2] || !s->bloom_pyr_bg_down[3]) {
        s->last_error = SANG_GPU_ERR_BLOOM;
        return 0;
    }
    s->bloom_pyr_src_hdr_view = s->hdr_color_view;
    s->bloom_pyr_w = w;
    s->bloom_pyr_h = h;
    s->bloom_pyr_recreations += 1u;
    return 1;
}

static void sang_gpu_release_post(SangGpu *s) {
    sang_gpu_release_bloom_pyr(s);
    if (s->fxaa_bg1) wgpuBindGroupRelease(s->fxaa_bg1);
    if (s->fxaa_bg0) wgpuBindGroupRelease(s->fxaa_bg0);
    if (s->fxaa_pipeline) wgpuRenderPipelineRelease(s->fxaa_pipeline);
    if (s->fxaa_pl) wgpuPipelineLayoutRelease(s->fxaa_pl);
    if (s->fxaa_bgl1) wgpuBindGroupLayoutRelease(s->fxaa_bgl1);
    if (s->fxaa_bgl0) wgpuBindGroupLayoutRelease(s->fxaa_bgl0);
    if (s->fxaa_shader) wgpuShaderModuleRelease(s->fxaa_shader);
    if (s->fxaa_sampler) wgpuSamplerRelease(s->fxaa_sampler);
    if (s->post_ext_bg) wgpuBindGroupRelease(s->post_ext_bg);
    if (s->post_frame_buf) wgpuBufferRelease(s->post_frame_buf);
    if (s->composite_ext_pipeline) wgpuRenderPipelineRelease(s->composite_ext_pipeline);
    if (s->composite_ext_pl) wgpuPipelineLayoutRelease(s->composite_ext_pl);
    if (s->post_comp_bgl3) wgpuBindGroupLayoutRelease(s->post_comp_bgl3);
    if (s->composite_ext_shader) wgpuShaderModuleRelease(s->composite_ext_shader);
    if (s->post_linear_sampler) wgpuSamplerRelease(s->post_linear_sampler);
    if (s->ldr_view) wgpuTextureViewRelease(s->ldr_view);
    if (s->ldr_tex) wgpuTextureRelease(s->ldr_tex);
    if (s->ssao_src_bg) wgpuBindGroupRelease(s->ssao_src_bg);
    if (s->ssao_blur_bg) wgpuBindGroupRelease(s->ssao_blur_bg);
    if (s->ssao_bg0) wgpuBindGroupRelease(s->ssao_bg0);
    if (s->ssao_uni_buf) wgpuBufferRelease(s->ssao_uni_buf);
    if (s->ssao_pipeline) wgpuRenderPipelineRelease(s->ssao_pipeline);
    if (s->ssao_blur_pipeline) wgpuRenderPipelineRelease(s->ssao_blur_pipeline);
    if (s->ssao_pl) wgpuPipelineLayoutRelease(s->ssao_pl);
    if (s->ssao_bgl1) wgpuBindGroupLayoutRelease(s->ssao_bgl1);
    if (s->ssao_bgl0) wgpuBindGroupLayoutRelease(s->ssao_bgl0);
    if (s->ssao_shader) wgpuShaderModuleRelease(s->ssao_shader);
    if (s->ssao_raw_view) wgpuTextureViewRelease(s->ssao_raw_view);
    if (s->ssao_raw_tex) wgpuTextureRelease(s->ssao_raw_tex);
    if (s->ssao_blur_view) wgpuTextureViewRelease(s->ssao_blur_view);
    if (s->ssao_blur_tex) wgpuTextureRelease(s->ssao_blur_tex);
    s->fxaa_bg1 = NULL; s->fxaa_bg0 = NULL; s->fxaa_pipeline = NULL; s->fxaa_pl = NULL;
    s->fxaa_bgl1 = NULL; s->fxaa_bgl0 = NULL; s->fxaa_shader = NULL; s->fxaa_sampler = NULL;
    s->post_ext_bg = NULL; s->post_frame_buf = NULL; s->composite_ext_pipeline = NULL;
    s->composite_ext_pl = NULL; s->post_comp_bgl3 = NULL; s->composite_ext_shader = NULL;
    s->post_linear_sampler = NULL; s->ldr_view = NULL; s->ldr_tex = NULL;
    s->ssao_src_bg = NULL; s->ssao_blur_bg = NULL; s->ssao_bg0 = NULL; s->ssao_uni_buf = NULL;
    s->ssao_pipeline = NULL; s->ssao_blur_pipeline = NULL; s->ssao_pl = NULL;
    s->ssao_bgl1 = NULL; s->ssao_bgl0 = NULL; s->ssao_shader = NULL;
    s->ssao_raw_view = NULL; s->ssao_raw_tex = NULL;
    s->ssao_blur_view = NULL; s->ssao_blur_tex = NULL;
    s->ssao_src_gb0_view = NULL; s->ssao_src_depth_view = NULL;
    s->post_ext_view_a = NULL; s->post_ext_view_b = NULL; s->fxaa_ldr_view = NULL;
    s->post_tex_w = 0u; s->post_tex_h = 0u;
    s->post_ready = 0;
}

static int sang_gpu_init_post(SangGpu *s) {
    if (s->post_ready) return 1;
    sang_gpu_release_post(s);
    if (!s->hdr_ready || !s->device || !s->composite_bgl0 || !s->composite_bgl1 ||
        !s->shadow_bgl || !s->target_fmt) {
        s->last_error = SANG_GPU_ERR_POST;
        return 0;
    }
    WGPUDevice dev = s->device;
    int ok = 0;
    int filterable = (s->gbuf_fmt != WGPUTextureFormat_RGBA32Float);
    WGPUTextureSampleType stex = filterable ? WGPUTextureSampleType_Float
                                            : WGPUTextureSampleType_UnfilterableFloat;

    // ---- SSAO ----
    s->ssao_shader = sang_gpu_make_module(dev, SANG_GPU_SSAO_WGSL);
    if (!s->ssao_shader) goto fail;
    WGPUBindGroupLayoutEntry se0[1];
    memset(se0, 0, sizeof(se0));
    se0[0].binding = 0u;
    se0[0].visibility = WGPUShaderStage_Fragment;
    se0[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor sbld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    sbld0.entryCount = 1u;
    sbld0.entries = se0;
    s->ssao_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &sbld0);
    WGPUBindGroupLayoutEntry se1[2];
    memset(se1, 0, sizeof(se1));
    se1[0].binding = 0u;
    se1[0].visibility = WGPUShaderStage_Fragment;
    se1[0].texture.sampleType = stex;
    se1[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    se1[1].binding = 1u;
    se1[1].visibility = WGPUShaderStage_Fragment;
    se1[1].texture.sampleType = WGPUTextureSampleType_Depth;
    se1[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor sbld1 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    sbld1.entryCount = 2u;
    sbld1.entries = se1;
    s->ssao_bgl1 = wgpuDeviceCreateBindGroupLayout(dev, &sbld1);
    if (!s->ssao_bgl0 || !s->ssao_bgl1) goto fail;
    WGPUBindGroupLayout slayouts[2] = { s->ssao_bgl0, s->ssao_bgl1 };
    WGPUPipelineLayoutDescriptor spld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    spld.bindGroupLayoutCount = 2u;
    spld.bindGroupLayouts = slayouts;
    s->ssao_pl = wgpuDeviceCreatePipelineLayout(dev, &spld);
    if (!s->ssao_pl) goto fail;
    s->ssao_pipeline = sang_gpu_make_post_pipeline(s, s->ssao_shader, s->ssao_pl, "fs_ssao", s->gbuf_fmt);
    s->ssao_blur_pipeline = sang_gpu_make_post_pipeline(s, s->ssao_shader, s->ssao_pl, "fs_ssao_blur", s->gbuf_fmt);
    if (!s->ssao_pipeline || !s->ssao_blur_pipeline) goto fail;
    s->ssao_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuSsaoFrame));
    if (!s->ssao_uni_buf) goto fail;
    WGPUBindGroupEntry sbe0[1];
    memset(sbe0, 0, sizeof(sbe0));
    sbe0[0].binding = 0u;
    sbe0[0].buffer = s->ssao_uni_buf;
    sbe0[0].size = sizeof(SangGpuSsaoFrame);
    WGPUBindGroupDescriptor sbgd0 = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    sbgd0.layout = s->ssao_bgl0;
    sbgd0.entryCount = 1u;
    sbgd0.entries = sbe0;
    s->ssao_bg0 = wgpuDeviceCreateBindGroup(dev, &sbgd0);
    if (!s->ssao_bg0) goto fail;

    // ---- Composite étendu ----
    char *cwgsl = sang_gpu_concat_n((const char *const[]){ SANG_GPU_SHADOW_WGSL, SANG_GPU_COMPOSITE_EXT_WGSL }, 2u);
    if (!cwgsl) goto fail;
    s->composite_ext_shader = sang_gpu_make_module(dev, cwgsl);
    free(cwgsl);
    if (!s->composite_ext_shader) goto fail;
    WGPUBindGroupLayoutEntry ce3[4];
    memset(ce3, 0, sizeof(ce3));
    ce3[0].binding = 0u;
    ce3[0].visibility = WGPUShaderStage_Fragment;
    ce3[0].buffer.type = WGPUBufferBindingType_Uniform;
    for (uint32_t i = 1u; i <= 2u; i++) {
        ce3[i].binding = i;
        ce3[i].visibility = WGPUShaderStage_Fragment;
        ce3[i].texture.sampleType = stex;
        ce3[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    ce3[3].binding = 3u;
    ce3[3].visibility = WGPUShaderStage_Fragment;
    ce3[3].sampler.type = filterable ? WGPUSamplerBindingType_Filtering : WGPUSamplerBindingType_NonFiltering;
    WGPUBindGroupLayoutDescriptor cbld3 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    cbld3.entryCount = 4u;
    cbld3.entries = ce3;
    s->post_comp_bgl3 = wgpuDeviceCreateBindGroupLayout(dev, &cbld3);
    if (!s->post_comp_bgl3) goto fail;
    WGPUBindGroupLayout clayouts[4] = { s->composite_bgl0, s->composite_bgl1, s->shadow_bgl, s->post_comp_bgl3 };
    WGPUPipelineLayoutDescriptor cpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    cpld.bindGroupLayoutCount = 4u;
    cpld.bindGroupLayouts = clayouts;
    s->composite_ext_pl = wgpuDeviceCreatePipelineLayout(dev, &cpld);
    if (!s->composite_ext_pl) goto fail;
    s->composite_ext_pipeline = sang_gpu_make_post_pipeline(s, s->composite_ext_shader, s->composite_ext_pl, "fs_composite_ext", s->target_fmt);
    if (!s->composite_ext_pipeline) goto fail;
    s->post_linear_sampler = sang_gpu_make_sampler(s, filterable);
    if (!s->post_linear_sampler) goto fail;
    s->post_frame_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuPostFrame));
    if (!s->post_frame_buf) goto fail;

    // ---- FXAA ----
    s->fxaa_shader = sang_gpu_make_module(dev, SANG_GPU_FXAA_WGSL);
    if (!s->fxaa_shader) goto fail;
    s->fxaa_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &sbld0); // même layout uniforme que SSAO
    if (!s->fxaa_bgl0) goto fail;
    WGPUBindGroupLayoutEntry fe1[2];
    memset(fe1, 0, sizeof(fe1));
    fe1[0].binding = 0u;
    fe1[0].visibility = WGPUShaderStage_Fragment;
    fe1[0].texture.sampleType = WGPUTextureSampleType_Float;
    fe1[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    fe1[1].binding = 1u;
    fe1[1].visibility = WGPUShaderStage_Fragment;
    fe1[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor fbld1 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    fbld1.entryCount = 2u;
    fbld1.entries = fe1;
    s->fxaa_bgl1 = wgpuDeviceCreateBindGroupLayout(dev, &fbld1);
    if (!s->fxaa_bgl1) goto fail;
    WGPUBindGroupLayout flayouts[2] = { s->fxaa_bgl0, s->fxaa_bgl1 };
    WGPUPipelineLayoutDescriptor fpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    fpld.bindGroupLayoutCount = 2u;
    fpld.bindGroupLayouts = flayouts;
    s->fxaa_pl = wgpuDeviceCreatePipelineLayout(dev, &fpld);
    if (!s->fxaa_pl) goto fail;
    s->fxaa_pipeline = sang_gpu_make_post_pipeline(s, s->fxaa_shader, s->fxaa_pl, "fs_fxaa", s->target_fmt);
    if (!s->fxaa_pipeline) goto fail;
    s->fxaa_sampler = sang_gpu_make_sampler(s, 1);
    if (!s->fxaa_sampler) goto fail;
    WGPUBindGroupEntry fbe0[1];
    memset(fbe0, 0, sizeof(fbe0));
    fbe0[0].binding = 0u;
    fbe0[0].buffer = s->post_frame_buf;
    fbe0[0].size = sizeof(SangGpuPostFrame);
    WGPUBindGroupDescriptor fbgd0 = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    fbgd0.layout = s->fxaa_bgl0;
    fbgd0.entryCount = 1u;
    fbgd0.entries = fbe0;
    s->fxaa_bg0 = wgpuDeviceCreateBindGroup(dev, &fbgd0);
    if (!s->fxaa_bg0) goto fail;

    s->post_ready = 1;
    ok = 1;
fail:
    if (!ok) {
        sang_gpu_release_post(s);
        s->last_error = SANG_GPU_ERR_POST;
    }
    return ok;
}

static int sang_gpu_ensure_post_tex(SangGpu *s, uint32_t w, uint32_t h) {
    if (!s->post_ready) { s->last_error = SANG_GPU_ERR_POST; return 0; }
    int same_views = s->ssao_src_bg && s->ssao_blur_bg &&
                     s->ssao_src_gb0_view == s->gbuf_view[0] &&
                     s->ssao_src_depth_view == s->depth_view;
    if (s->ssao_raw_view && s->ldr_view && s->post_tex_w == w && s->post_tex_h == h && same_views) return 1;
    int dims_changed = !(s->ssao_raw_view && s->ldr_view && s->post_tex_w == w && s->post_tex_h == h);
    if (dims_changed) {
        if (s->fxaa_bg1) { wgpuBindGroupRelease(s->fxaa_bg1); s->fxaa_bg1 = NULL; s->fxaa_ldr_view = NULL; }
        if (s->ldr_view) { wgpuTextureViewRelease(s->ldr_view); s->ldr_view = NULL; }
        if (s->ldr_tex) { wgpuTextureRelease(s->ldr_tex); s->ldr_tex = NULL; }
        if (s->ssao_raw_view) { wgpuTextureViewRelease(s->ssao_raw_view); s->ssao_raw_view = NULL; }
        if (s->ssao_raw_tex) { wgpuTextureRelease(s->ssao_raw_tex); s->ssao_raw_tex = NULL; }
        if (s->ssao_blur_view) { wgpuTextureViewRelease(s->ssao_blur_view); s->ssao_blur_view = NULL; }
        if (s->ssao_blur_tex) { wgpuTextureRelease(s->ssao_blur_tex); s->ssao_blur_tex = NULL; }
        uint32_t hw = w / 2u; if (hw == 0u) hw = 1u;
        uint32_t hh = h / 2u; if (hh == 0u) hh = 1u;
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
        td.format = s->gbuf_fmt;
        td.size = (WGPUExtent3D){ hw, hh, 1u };
        s->ssao_raw_tex = wgpuDeviceCreateTexture(s->device, &td);
        s->ssao_raw_view = s->ssao_raw_tex ? wgpuTextureCreateView(s->ssao_raw_tex, NULL) : NULL;
        s->ssao_blur_tex = wgpuDeviceCreateTexture(s->device, &td);
        s->ssao_blur_view = s->ssao_blur_tex ? wgpuTextureCreateView(s->ssao_blur_tex, NULL) : NULL;
        WGPUTextureDescriptor ld = WGPU_TEXTURE_DESCRIPTOR_INIT;
        ld.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
        ld.format = s->target_fmt;
        ld.size = (WGPUExtent3D){ w, h, 1u };
        s->ldr_tex = wgpuDeviceCreateTexture(s->device, &ld);
        s->ldr_view = s->ldr_tex ? wgpuTextureCreateView(s->ldr_tex, NULL) : NULL;
        if (!s->ssao_raw_view || !s->ssao_blur_view || !s->ldr_view) {
            s->last_error = SANG_GPU_ERR_POST;
            return 0;
        }
        s->post_tex_w = w;
        s->post_tex_h = h;
        s->post_epoch += 1u;
        s->ssao_recreations += 1u;
    }
    // Bind groups SSAO (source G-buffer + depth, et brut + depth pour le flou).
    if (s->ssao_src_bg) { wgpuBindGroupRelease(s->ssao_src_bg); s->ssao_src_bg = NULL; }
    if (s->ssao_blur_bg) { wgpuBindGroupRelease(s->ssao_blur_bg); s->ssao_blur_bg = NULL; }
    WGPUBindGroupEntry e[2];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].textureView = s->gbuf_view[0];
    e[1].binding = 1u;
    e[1].textureView = s->depth_view;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = s->ssao_bgl1;
    bd.entryCount = 2u;
    bd.entries = e;
    s->ssao_src_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    e[0].textureView = s->ssao_raw_view;
    s->ssao_blur_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    if (!s->ssao_src_bg || !s->ssao_blur_bg) { s->last_error = SANG_GPU_ERR_POST; return 0; }
    s->ssao_src_gb0_view = s->gbuf_view[0];
    s->ssao_src_depth_view = s->depth_view;
    return 1;
}

static int sang_gpu_ensure_post_ext_bg(SangGpu *s, WGPUTextureView a, WGPUTextureView b) {
    if (s->post_ext_bg && s->post_ext_view_a == a && s->post_ext_view_b == b) return 1;
    if (s->post_ext_bg) { wgpuBindGroupRelease(s->post_ext_bg); s->post_ext_bg = NULL; }
    if (!s->post_comp_bgl3 || !s->post_frame_buf || !s->post_linear_sampler || !a || !b) {
        s->last_error = SANG_GPU_ERR_POST;
        return 0;
    }
    WGPUBindGroupEntry e[4];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].buffer = s->post_frame_buf;
    e[0].size = sizeof(SangGpuPostFrame);
    e[1].binding = 1u;
    e[1].textureView = a;
    e[2].binding = 2u;
    e[2].textureView = b;
    e[3].binding = 3u;
    e[3].sampler = s->post_linear_sampler;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = s->post_comp_bgl3;
    bd.entryCount = 4u;
    bd.entries = e;
    s->post_ext_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    if (!s->post_ext_bg) { s->last_error = SANG_GPU_ERR_POST; return 0; }
    s->post_ext_view_a = a;
    s->post_ext_view_b = b;
    return 1;
}

static int sang_gpu_ensure_fxaa_bg(SangGpu *s) {
    if (s->fxaa_bg1 && s->fxaa_ldr_view == s->ldr_view) return 1;
    if (s->fxaa_bg1) { wgpuBindGroupRelease(s->fxaa_bg1); s->fxaa_bg1 = NULL; }
    if (!s->fxaa_bgl1 || !s->fxaa_sampler || !s->ldr_view) {
        s->last_error = SANG_GPU_ERR_POST;
        return 0;
    }
    WGPUBindGroupEntry e[2];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].textureView = s->ldr_view;
    e[1].binding = 1u;
    e[1].sampler = s->fxaa_sampler;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = s->fxaa_bgl1;
    bd.entryCount = 2u;
    bd.entries = e;
    s->fxaa_bg1 = wgpuDeviceCreateBindGroup(s->device, &bd);
    if (!s->fxaa_bg1) { s->last_error = SANG_GPU_ERR_POST; return 0; }
    s->fxaa_ldr_view = s->ldr_view;
    return 1;
}


// ---------------------------------------------------------------------------
// R9 GPU — passe FX (sprites/rubans/décalques/silhouette) + découpe R1.
// ---------------------------------------------------------------------------

static void sang_gpu_release_fx(SangGpu *s) {
    if (s->fx_bg) wgpuBindGroupRelease(s->fx_bg);
    if (s->fx_sprites_add_buf) wgpuBufferRelease(s->fx_sprites_add_buf);
    if (s->fx_sprites_pre_buf) wgpuBufferRelease(s->fx_sprites_pre_buf);
    if (s->fx_ribbons_add_buf) wgpuBufferRelease(s->fx_ribbons_add_buf);
    if (s->fx_ribbons_pre_buf) wgpuBufferRelease(s->fx_ribbons_pre_buf);
    if (s->fx_decals_add_buf) wgpuBufferRelease(s->fx_decals_add_buf);
    if (s->fx_decals_pre_buf) wgpuBufferRelease(s->fx_decals_pre_buf);
    if (s->fx_frame_buf) wgpuBufferRelease(s->fx_frame_buf);
    if (s->fx_silhouette_pipeline) wgpuRenderPipelineRelease(s->fx_silhouette_pipeline);
    if (s->fx_decal_pre_pipeline) wgpuRenderPipelineRelease(s->fx_decal_pre_pipeline);
    if (s->fx_decal_add_pipeline) wgpuRenderPipelineRelease(s->fx_decal_add_pipeline);
    if (s->fx_ribbon_pre_pipeline) wgpuRenderPipelineRelease(s->fx_ribbon_pre_pipeline);
    if (s->fx_ribbon_add_pipeline) wgpuRenderPipelineRelease(s->fx_ribbon_add_pipeline);
    if (s->fx_sprite_pre_pipeline) wgpuRenderPipelineRelease(s->fx_sprite_pre_pipeline);
    if (s->fx_sprite_add_pipeline) wgpuRenderPipelineRelease(s->fx_sprite_add_pipeline);
    if (s->fx_pl) wgpuPipelineLayoutRelease(s->fx_pl);
    if (s->fx_bgl) wgpuBindGroupLayoutRelease(s->fx_bgl);
    if (s->fx_shader) wgpuShaderModuleRelease(s->fx_shader);
    s->fx_bg = NULL;
    s->fx_sprites_add_buf = NULL; s->fx_sprites_pre_buf = NULL;
    s->fx_ribbons_add_buf = NULL; s->fx_ribbons_pre_buf = NULL;
    s->fx_decals_add_buf = NULL; s->fx_decals_pre_buf = NULL;
    s->fx_frame_buf = NULL;
    s->fx_silhouette_pipeline = NULL;
    s->fx_decal_pre_pipeline = NULL; s->fx_decal_add_pipeline = NULL;
    s->fx_ribbon_pre_pipeline = NULL; s->fx_ribbon_add_pipeline = NULL;
    s->fx_sprite_pre_pipeline = NULL; s->fx_sprite_add_pipeline = NULL;
    s->fx_pl = NULL; s->fx_bgl = NULL; s->fx_shader = NULL;
    s->fx_bg_depth_view = NULL;
    s->fx_gpu_ready = 0;
}

static void sang_gpu_release_cutout(SangGpu *s) {
    if (s->r1_gbuf_cutout_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_cutout_pipeline);
    if (s->r1_gbuf_cutout_tex_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_cutout_tex_pipeline);
    if (s->r2_gbuf_cutout_pipeline) wgpuRenderPipelineRelease(s->r2_gbuf_cutout_pipeline);
    if (s->r1_cutout_pl) wgpuPipelineLayoutRelease(s->r1_cutout_pl);
    if (s->r1_cutout_tex_pl) wgpuPipelineLayoutRelease(s->r1_cutout_tex_pl);
    if (s->r2_cutout_pl) wgpuPipelineLayoutRelease(s->r2_cutout_pl);
    if (s->r1_cutout_shader) wgpuShaderModuleRelease(s->r1_cutout_shader);
    if (s->r1_cutout_tex_shader) wgpuShaderModuleRelease(s->r1_cutout_tex_shader);
    if (s->r2_cutout_shader) wgpuShaderModuleRelease(s->r2_cutout_shader);
    if (s->cutout_bg) wgpuBindGroupRelease(s->cutout_bg);
    if (s->cutout_uni_buf) wgpuBufferRelease(s->cutout_uni_buf);
    if (s->cutout_bgl) wgpuBindGroupLayoutRelease(s->cutout_bgl);
    s->r1_gbuf_cutout_pipeline = NULL;
    s->r1_gbuf_cutout_tex_pipeline = NULL;
    s->r2_gbuf_cutout_pipeline = NULL;
    s->r1_cutout_pl = NULL; s->r1_cutout_tex_pl = NULL; s->r2_cutout_pl = NULL;
    s->r1_cutout_shader = NULL; s->r1_cutout_tex_shader = NULL; s->r2_cutout_shader = NULL;
    s->cutout_bg = NULL; s->cutout_uni_buf = NULL; s->cutout_bgl = NULL;
    s->cutout_gpu_ready = 0;
}

static WGPURenderPipeline sang_gpu_make_fx_pipeline(SangGpu *s, WGPUShaderModule mod,
                                                    WGPUPipelineLayout layout,
                                                    const char *vs_entry, const char *fs_entry,
                                                    int additive) {
    WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
    blend.color.operation = WGPUBlendOperation_Add;
    blend.color.srcFactor = WGPUBlendFactor_One;
    blend.color.dstFactor = additive ? WGPUBlendFactor_One : WGPUBlendFactor_OneMinusSrcAlpha;
    blend.alpha.operation = WGPUBlendOperation_Add;
    blend.alpha.srcFactor = WGPUBlendFactor_One;
    blend.alpha.dstFactor = additive ? WGPUBlendFactor_One : WGPUBlendFactor_OneMinusSrcAlpha;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = s->gbuf_fmt;
    target.blend = &blend;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = mod;
    frag.entryPoint = (WGPUStringView){ .data = fs_entry, .length = strlen(fs_entry) };
    frag.targetCount = 1u;
    frag.targets = &target;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = layout;
    desc.vertex.module = mod;
    desc.vertex.entryPoint = (WGPUStringView){ .data = vs_entry, .length = strlen(vs_entry) };
    desc.vertex.bufferCount = 0u;
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1u;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    return sang_gpu_counted_pipeline(s, s->device, &desc);
}

static int sang_gpu_init_fx(SangGpu *s) {
    if (s->fx_gpu_ready) return 1;
    sang_gpu_release_fx(s);
    if (!s->hdr_ready || !s->device || !s->gbuf_fmt) {
        s->last_error = SANG_GPU_ERR_FX;
        return 0;
    }
    WGPUDevice dev = s->device;
    int ok = 0;
    s->fx_shader = sang_gpu_make_module(dev, SANG_GPU_FX_WGSL);
    if (!s->fx_shader) goto fail;
    WGPUBindGroupLayoutEntry e[8];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    e[0].buffer.type = WGPUBufferBindingType_Uniform;
    e[1].binding = 1u;
    e[1].visibility = WGPUShaderStage_Fragment;
    e[1].texture.sampleType = WGPUTextureSampleType_Depth;
    e[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    for (uint32_t i = 2u; i < 8u; i++) {
        e[i].binding = i;
        e[i].visibility = WGPUShaderStage_Vertex;
        e[i].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    }
    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.entryCount = 8u;
    bld.entries = e;
    s->fx_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);
    if (!s->fx_bgl) goto fail;
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1u;
    pld.bindGroupLayouts = &s->fx_bgl;
    s->fx_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    if (!s->fx_pl) goto fail;
    s->fx_sprite_add_pipeline = sang_gpu_make_fx_pipeline(s, s->fx_shader, s->fx_pl, "vs_sprite_add", "fs_sprite", 1);
    s->fx_sprite_pre_pipeline = sang_gpu_make_fx_pipeline(s, s->fx_shader, s->fx_pl, "vs_sprite_pre", "fs_sprite", 0);
    s->fx_ribbon_add_pipeline = sang_gpu_make_fx_pipeline(s, s->fx_shader, s->fx_pl, "vs_ribbon_add", "fs_ribbon", 1);
    s->fx_ribbon_pre_pipeline = sang_gpu_make_fx_pipeline(s, s->fx_shader, s->fx_pl, "vs_ribbon_pre", "fs_ribbon", 0);
    s->fx_decal_add_pipeline = sang_gpu_make_fx_pipeline(s, s->fx_shader, s->fx_pl, "vs_decal_add", "fs_decal", 1);
    s->fx_decal_pre_pipeline = sang_gpu_make_fx_pipeline(s, s->fx_shader, s->fx_pl, "vs_decal_pre", "fs_decal", 0);
    s->fx_silhouette_pipeline = sang_gpu_make_fx_pipeline(s, s->fx_shader, s->fx_pl, "vs_silhouette", "fs_silhouette", 1);
    if (!s->fx_sprite_add_pipeline || !s->fx_sprite_pre_pipeline ||
        !s->fx_ribbon_add_pipeline || !s->fx_ribbon_pre_pipeline ||
        !s->fx_decal_add_pipeline || !s->fx_decal_pre_pipeline ||
        !s->fx_silhouette_pipeline) goto fail;
    s->fx_frame_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuFxFrame));
    s->fx_sprites_add_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage, (uint64_t)SANG_GPU_FX_MAX_SPRITES * sizeof(SangGpuFxSprite));
    s->fx_sprites_pre_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage, (uint64_t)SANG_GPU_FX_MAX_SPRITES * sizeof(SangGpuFxSprite));
    s->fx_ribbons_add_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage, (uint64_t)SANG_GPU_FX_MAX_RIBBON_SEGMENTS * sizeof(SangGpuFxRibbonSeg));
    s->fx_ribbons_pre_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage, (uint64_t)SANG_GPU_FX_MAX_RIBBON_SEGMENTS * sizeof(SangGpuFxRibbonSeg));
    s->fx_decals_add_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage, (uint64_t)SANG_GPU_FX_MAX_DECALS * sizeof(SangGpuFxDecal));
    s->fx_decals_pre_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage, (uint64_t)SANG_GPU_FX_MAX_DECALS * sizeof(SangGpuFxDecal));
    if (!s->fx_frame_buf || !s->fx_sprites_add_buf || !s->fx_sprites_pre_buf ||
        !s->fx_ribbons_add_buf || !s->fx_ribbons_pre_buf ||
        !s->fx_decals_add_buf || !s->fx_decals_pre_buf) goto fail;
    s->fx_gpu_ready = 1;
    ok = 1;
fail:
    if (!ok) {
        sang_gpu_release_fx(s);
        s->last_error = SANG_GPU_ERR_FX;
    }
    return ok;
}

static int sang_gpu_ensure_fx_bg(SangGpu *s) {
    if (s->fx_bg && s->fx_bg_depth_view == s->depth_view) return 1;
    if (s->fx_bg) { wgpuBindGroupRelease(s->fx_bg); s->fx_bg = NULL; }
    if (!s->fx_gpu_ready || !s->fx_bgl || !s->fx_frame_buf || !s->depth_view) {
        s->last_error = SANG_GPU_ERR_FX;
        return 0;
    }
    WGPUBindGroupEntry e[8];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u; e[0].buffer = s->fx_frame_buf; e[0].size = sizeof(SangGpuFxFrame);
    e[1].binding = 1u; e[1].textureView = s->depth_view;
    e[2].binding = 2u; e[2].buffer = s->fx_sprites_add_buf; e[2].size = (uint64_t)SANG_GPU_FX_MAX_SPRITES * sizeof(SangGpuFxSprite);
    e[3].binding = 3u; e[3].buffer = s->fx_sprites_pre_buf; e[3].size = (uint64_t)SANG_GPU_FX_MAX_SPRITES * sizeof(SangGpuFxSprite);
    e[4].binding = 4u; e[4].buffer = s->fx_ribbons_add_buf; e[4].size = (uint64_t)SANG_GPU_FX_MAX_RIBBON_SEGMENTS * sizeof(SangGpuFxRibbonSeg);
    e[5].binding = 5u; e[5].buffer = s->fx_ribbons_pre_buf; e[5].size = (uint64_t)SANG_GPU_FX_MAX_RIBBON_SEGMENTS * sizeof(SangGpuFxRibbonSeg);
    e[6].binding = 6u; e[6].buffer = s->fx_decals_add_buf; e[6].size = (uint64_t)SANG_GPU_FX_MAX_DECALS * sizeof(SangGpuFxDecal);
    e[7].binding = 7u; e[7].buffer = s->fx_decals_pre_buf; e[7].size = (uint64_t)SANG_GPU_FX_MAX_DECALS * sizeof(SangGpuFxDecal);
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = s->fx_bgl;
    bd.entryCount = 8u;
    bd.entries = e;
    s->fx_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    if (!s->fx_bg) { s->last_error = SANG_GPU_ERR_FX; return 0; }
    s->fx_bg_depth_view = s->depth_view;
    return 1;
}

static int sang_gpu_init_cutout(SangGpu *s) {
    if (s->cutout_gpu_ready) return 1;
    sang_gpu_release_cutout(s);
    if (!s->hdr_ready || !s->env_gpu_ready || !s->env_bgl || !s->device ||
        !s->bgl || !s->gbuf_fmt) {
        s->last_error = SANG_GPU_ERR_FX;
        return 0;
    }
    WGPUDevice dev = s->device;
    int ok = 0;
    WGPUBindGroupLayoutEntry ce[1];
    memset(ce, 0, sizeof(ce));
    ce[0].binding = 0u;
    ce[0].visibility = WGPUShaderStage_Fragment;
    ce[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor cbld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    cbld.entryCount = 1u;
    cbld.entries = ce;
    s->cutout_bgl = wgpuDeviceCreateBindGroupLayout(dev, &cbld);
    if (!s->cutout_bgl) goto fail;
    s->cutout_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuCutoutParams));
    if (!s->cutout_uni_buf) goto fail;
    WGPUBindGroupEntry cbe[1];
    memset(cbe, 0, sizeof(cbe));
    cbe[0].binding = 0u;
    cbe[0].buffer = s->cutout_uni_buf;
    cbe[0].size = sizeof(SangGpuCutoutParams);
    WGPUBindGroupDescriptor cbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    cbgd.layout = s->cutout_bgl;
    cbgd.entryCount = 1u;
    cbgd.entries = cbe;
    s->cutout_bg = wgpuDeviceCreateBindGroup(dev, &cbgd);
    if (!s->cutout_bg) goto fail;

    // Module R1 cutout sans textures : R1_HEAD + env (groupe 1) + cutout (groupe 2).
    const char *p_nont[9] = {
        SANG_GPU_R1_HEAD_WGSL,
        SANG_GPU_ENV_TYPES_WGSL,
        SANG_GPU_CUTOUT_TYPES_WGSL,
        SANG_GPU_R1_DETAIL_BIND1_WGSL,
        SANG_GPU_CUTOUT_BIND_G2_WGSL,
        SANG_GPU_ENV_FN_WGSL,
        SANG_GPU_ENV_DETAIL_FN_WGSL,
        SANG_GPU_CUTOUT_FN_WGSL,
        SANG_GPU_R1_CUTOUT_FS_WGSL,
    };
    char *wgsl = sang_gpu_concat_n(p_nont, 9u);
    if (!wgsl) goto fail;
    s->r1_cutout_shader = sang_gpu_make_module(dev, wgsl);
    free(wgsl);
    if (!s->r1_cutout_shader) goto fail;
    WGPUBindGroupLayout layouts[3] = { s->bgl, s->env_bgl, s->cutout_bgl };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 3u;
    pld.bindGroupLayouts = layouts;
    s->r1_cutout_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    if (!s->r1_cutout_pl) goto fail;
    WGPUColorTargetState gtargets[SANG_GPU_GBUF_COUNT];
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        gtargets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
        gtargets[i].format = s->gbuf_fmt;
        gtargets[i].writeMask = WGPUColorWriteMask_All;
    }
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;
    WGPUVertexAttribute attrs[4];
    memset(attrs, 0, sizeof(attrs));
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0u;  attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12u; attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 24u; attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Uint32;    attrs[3].offset = 32u; attrs[3].shaderLocation = 3u;
    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof(vbl));
    vbl.arrayStride = sizeof(SangGpuVertex);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.attributeCount = 4u;
    vbl.attributes = attrs;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = s->r1_cutout_shader;
    frag.entryPoint = (WGPUStringView){ .data = "fs_gbuffer_cutout", .length = 17u };
    frag.targetCount = SANG_GPU_GBUF_COUNT;
    frag.targets = gtargets;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = s->r1_cutout_pl;
    pd.vertex.module = s->r1_cutout_shader;
    pd.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    pd.vertex.bufferCount = 1u;
    pd.vertex.buffers = &vbl;
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.primitive.cullMode = WGPUCullMode_None;
    pd.depthStencil = &ds;
    pd.multisample.count = 1u;
    pd.multisample.mask = 0xFFFFFFFFu;
    pd.fragment = &frag;
    s->r1_gbuf_cutout_pipeline = sang_gpu_counted_pipeline(s, dev, &pd);
    if (!s->r1_gbuf_cutout_pipeline) goto fail;

    // Variante texturée si tex_bgl est déjà disponible.
    if (s->tex_bgl) {
        const char *p_tex[11] = {
            SANG_GPU_R1_HEAD_WGSL,
            SANG_TEX_GROUP_WGSL(1),
            SANG_GPU_ENV_TYPES_WGSL,
            SANG_GPU_CUTOUT_TYPES_WGSL,
            SANG_GPU_R1_DETAIL_BIND2_WGSL,
            SANG_GPU_CUTOUT_BIND_G3_WGSL,
            SANG_GPU_TEX_SAMPLE_WGSL,
            SANG_GPU_ENV_FN_WGSL,
            SANG_GPU_ENV_DETAIL_FN_WGSL,
            SANG_GPU_CUTOUT_FN_WGSL,
            SANG_GPU_R1_CUTOUT_TEX_FS_WGSL,
        };
        char *twgsl = sang_gpu_concat_n(p_tex, 11u);
        if (!twgsl) goto fail;
        s->r1_cutout_tex_shader = sang_gpu_make_module(dev, twgsl);
        free(twgsl);
        if (!s->r1_cutout_tex_shader) goto fail;
        WGPUBindGroupLayout tlayouts[4] = { s->bgl, s->tex_bgl, s->env_bgl, s->cutout_bgl };
        WGPUPipelineLayoutDescriptor tpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        tpld.bindGroupLayoutCount = 4u;
        tpld.bindGroupLayouts = tlayouts;
        s->r1_cutout_tex_pl = wgpuDeviceCreatePipelineLayout(dev, &tpld);
        if (!s->r1_cutout_tex_pl) goto fail;
        WGPUFragmentState tfrag = WGPU_FRAGMENT_STATE_INIT;
        tfrag.module = s->r1_cutout_tex_shader;
        tfrag.entryPoint = (WGPUStringView){ .data = "fs_gbuffer_cutout_tex", .length = 21u };
        tfrag.targetCount = SANG_GPU_GBUF_COUNT;
        tfrag.targets = gtargets;
        WGPURenderPipelineDescriptor tpd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        tpd.layout = s->r1_cutout_tex_pl;
        tpd.vertex.module = s->r1_cutout_tex_shader;
        tpd.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
        tpd.vertex.bufferCount = 1u;
        tpd.vertex.buffers = &vbl;
        tpd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        tpd.primitive.cullMode = WGPUCullMode_None;
        tpd.depthStencil = &ds;
        tpd.multisample.count = 1u;
        tpd.multisample.mask = 0xFFFFFFFFu;
        tpd.fragment = &tfrag;
        s->r1_gbuf_cutout_tex_pipeline = sang_gpu_counted_pipeline(s, dev, &tpd);
        if (!s->r1_gbuf_cutout_tex_pipeline) goto fail;
    }

    // R9 : variante R2/statique découpée (même VS skinning, groupe 2 cutout).
    if (s->skin_bgl0 && s->skin_bgl1) {
        const char *p_r2[8] = {
            SANG_GPU_SKIN_COMMON_WGSL,
            SANG_GPU_SKIN_FN_WGSL,
            SANG_GPU_SKIN_RENDER_HEAD_WGSL,
            SANG_GPU_SKIN_RENDER_FS_WGSL,
            SANG_GPU_CUTOUT_TYPES_WGSL,
            SANG_GPU_CUTOUT_BIND_G2_WGSL,
            SANG_GPU_CUTOUT_FN_WGSL,
            SANG_GPU_R2_CUTOUT_FS_WGSL,
        };
        char *r2wgsl = sang_gpu_concat_n(p_r2, 8u);
        if (!r2wgsl) goto fail;
        s->r2_cutout_shader = sang_gpu_make_module(dev, r2wgsl);
        free(r2wgsl);
        if (!s->r2_cutout_shader) goto fail;
        WGPUBindGroupLayout r2layouts[3] = { s->skin_bgl0, s->skin_bgl1, s->cutout_bgl };
        WGPUPipelineLayoutDescriptor r2pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        r2pld.bindGroupLayoutCount = 3u;
        r2pld.bindGroupLayouts = r2layouts;
        s->r2_cutout_pl = wgpuDeviceCreatePipelineLayout(dev, &r2pld);
        if (!s->r2_cutout_pl) goto fail;
        WGPUFragmentState r2frag = WGPU_FRAGMENT_STATE_INIT;
        r2frag.module = s->r2_cutout_shader;
        r2frag.entryPoint = (WGPUStringView){ .data = "fs_gbuffer_cutout_skin", .length = 22u };
        r2frag.targetCount = SANG_GPU_GBUF_COUNT;
        r2frag.targets = gtargets;
        WGPURenderPipelineDescriptor r2pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        r2pd.layout = s->r2_cutout_pl;
        r2pd.vertex.module = s->r2_cutout_shader;
        r2pd.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
        r2pd.vertex.bufferCount = 0u;
        r2pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        r2pd.primitive.cullMode = WGPUCullMode_None;
        r2pd.depthStencil = &ds;
        r2pd.multisample.count = 1u;
        r2pd.multisample.mask = 0xFFFFFFFFu;
        r2pd.fragment = &r2frag;
        s->r2_gbuf_cutout_pipeline = sang_gpu_counted_pipeline(s, dev, &r2pd);
        if (!s->r2_gbuf_cutout_pipeline) goto fail;
    }
    s->cutout_gpu_ready = 1;
    ok = 1;
fail:
    if (!ok) {
        sang_gpu_release_cutout(s);
        s->last_error = SANG_GPU_ERR_FX;
    }
    return ok;
}

static void sang_gpu_release_hdr(SangGpu *s) {
    sang_gpu_release_fx(s); // R9 : pipelines FX (dépendent de gbuf_fmt/depth)
    sang_gpu_release_cutout(s); // R9 : pipelines R1 cutout
    sang_gpu_release_post(s); // R8 : pipelines/cibles post + bloom pyramide
    sang_gpu_release_env(s); // R7 : dépend des layouts HDR (deferred/composite/shadow)
    sang_gpu_release_shadow(s);
    sang_gpu_release_bloom(s); // R5 : les cibles bloom dépendent du G-buffer
    if (s->shadow_bg_dummy) wgpuBindGroupRelease(s->shadow_bg_dummy);
    if (s->shadow_dummy_view) wgpuTextureViewRelease(s->shadow_dummy_view);
    if (s->shadow_dummy_tex) wgpuTextureRelease(s->shadow_dummy_tex);
    if (s->shadow_dummy_params_buf) wgpuBufferRelease(s->shadow_dummy_params_buf);
    if (s->shadow_params_buf) wgpuBufferRelease(s->shadow_params_buf);
    if (s->shadow_sampler) wgpuSamplerRelease(s->shadow_sampler);
    if (s->shadow_bgl) wgpuBindGroupLayoutRelease(s->shadow_bgl);
    s->shadow_bg_dummy = NULL;
    s->shadow_dummy_view = NULL;
    s->shadow_dummy_tex = NULL;
    s->shadow_dummy_params_buf = NULL;
    s->shadow_params_buf = NULL;
    s->shadow_sampler = NULL;
    s->shadow_bgl = NULL;
    if (s->deferred_bg1) wgpuBindGroupRelease(s->deferred_bg1);
    if (s->vol_bg) { wgpuBindGroupRelease(s->vol_bg); s->vol_bg = NULL; }
    if (s->vol_pipeline) { wgpuRenderPipelineRelease(s->vol_pipeline); s->vol_pipeline = NULL; }
    if (s->vol_pl) { wgpuPipelineLayoutRelease(s->vol_pl); s->vol_pl = NULL; }
    if (s->vol_bgl) { wgpuBindGroupLayoutRelease(s->vol_bgl); s->vol_bgl = NULL; }
    if (s->vol_shader) { wgpuShaderModuleRelease(s->vol_shader); s->vol_shader = NULL; }
    if (s->vol_uni_buf) { wgpuBufferRelease(s->vol_uni_buf); s->vol_uni_buf = NULL; }
    if (s->vol_lights_buf) { wgpuBufferRelease(s->vol_lights_buf); s->vol_lights_buf = NULL; }
    if (s->vol_boxes_buf) { wgpuBufferRelease(s->vol_boxes_buf); s->vol_boxes_buf = NULL; }
    for (uint32_t z = 0u; z < SANG_GPU_VOL_LAYERS; z++) {
        if (s->vol_layer_w[z]) { wgpuTextureViewRelease(s->vol_layer_w[z]); s->vol_layer_w[z] = NULL; }
        if (s->vol_layer_d[z]) { wgpuTextureViewRelease(s->vol_layer_d[z]); s->vol_layer_d[z] = NULL; }
    }
    if (s->vol_w_view) { wgpuTextureViewRelease(s->vol_w_view); s->vol_w_view = NULL; }
    if (s->vol_d_view) { wgpuTextureViewRelease(s->vol_d_view); s->vol_d_view = NULL; }
    if (s->vol_w_tex) { wgpuTextureRelease(s->vol_w_tex); s->vol_w_tex = NULL; }
    if (s->vol_d_tex) { wgpuTextureRelease(s->vol_d_tex); s->vol_d_tex = NULL; }
    if (s->vol_sampler) { wgpuSamplerRelease(s->vol_sampler); s->vol_sampler = NULL; }
    s->vol_enabled = 0u;
    s->vol_last_ms = 0.0f;
    if (s->deferred_bg0) wgpuBindGroupRelease(s->deferred_bg0);
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        if (s->gbuf_view[i]) wgpuTextureViewRelease(s->gbuf_view[i]);
        if (s->gbuf_tex[i]) wgpuTextureRelease(s->gbuf_tex[i]);
        s->gbuf_view[i] = NULL;
        s->gbuf_tex[i] = NULL;
    }
    if (s->r1_gbuf_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_pipeline);
    if (s->r2_gbuf_pipeline) wgpuRenderPipelineRelease(s->r2_gbuf_pipeline);
    if (s->r2_gbuf_xray_pipeline) wgpuRenderPipelineRelease(s->r2_gbuf_xray_pipeline);
    if (s->xray_shader) wgpuShaderModuleRelease(s->xray_shader);
    if (s->xray_pl) wgpuPipelineLayoutRelease(s->xray_pl);
    if (s->xray_bg) wgpuBindGroupRelease(s->xray_bg);
    if (s->xray_bgl) wgpuBindGroupLayoutRelease(s->xray_bgl);
    if (s->xray_uni_buf) wgpuBufferRelease(s->xray_uni_buf);
    // R6 : les pipelines G-buffer texturés dépendent de gbuf_fmt — ils ne
    // survivent pas à une ré-init HDR (renégociation de format, resize).
    if (s->r1_gbuf_tex_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_tex_pipeline);
    if (s->r2_gbuf_tex_pipeline) wgpuRenderPipelineRelease(s->r2_gbuf_tex_pipeline);
    if (s->deferred_pipeline) wgpuRenderPipelineRelease(s->deferred_pipeline);
    if (s->deferred_pl) wgpuPipelineLayoutRelease(s->deferred_pl);
    if (s->deferred_bgl1) wgpuBindGroupLayoutRelease(s->deferred_bgl1);
    if (s->deferred_bgl0) wgpuBindGroupLayoutRelease(s->deferred_bgl0);
    if (s->deferred_shader) wgpuShaderModuleRelease(s->deferred_shader);
    if (s->lights_buf) wgpuBufferRelease(s->lights_buf);
    if (s->deferred_uni_buf) wgpuBufferRelease(s->deferred_uni_buf);
    // R3A révisé : hdr_color + passe composite.
    if (s->composite_bg1) wgpuBindGroupRelease(s->composite_bg1);
    if (s->composite_bg0) wgpuBindGroupRelease(s->composite_bg0);
    if (s->hdr_color_view) wgpuTextureViewRelease(s->hdr_color_view);
    if (s->hdr_color_tex) wgpuTextureRelease(s->hdr_color_tex);
    if (s->composite_pipeline) wgpuRenderPipelineRelease(s->composite_pipeline);
    if (s->composite_pl) wgpuPipelineLayoutRelease(s->composite_pl);
    if (s->composite_bgl1) wgpuBindGroupLayoutRelease(s->composite_bgl1);
    if (s->composite_bgl0) wgpuBindGroupLayoutRelease(s->composite_bgl0);
    if (s->composite_shader) wgpuShaderModuleRelease(s->composite_shader);
    s->composite_bg1 = NULL;
    s->composite_bg0 = NULL;
    s->hdr_color_view = NULL;
    s->hdr_color_tex = NULL;
    s->composite_pipeline = NULL;
    s->composite_pl = NULL;
    s->composite_bgl1 = NULL;
    s->composite_bgl0 = NULL;
    s->composite_shader = NULL;
    s->deferred_bg1 = NULL;
    s->deferred_bg0 = NULL;
    s->r1_gbuf_pipeline = NULL;
    s->r2_gbuf_pipeline = NULL;
    s->r2_gbuf_xray_pipeline = NULL;
    s->xray_shader = NULL;
    s->xray_pl = NULL;
    s->xray_bg = NULL;
    s->xray_bgl = NULL;
    s->xray_uni_buf = NULL;
    s->r1_gbuf_tex_pipeline = NULL;
    s->r2_gbuf_tex_pipeline = NULL;
    s->gbuf_tex_ready = 0;
    s->deferred_pipeline = NULL;
    s->deferred_pl = NULL;
    s->deferred_bgl1 = NULL;
    s->deferred_bgl0 = NULL;
    s->deferred_shader = NULL;
    s->lights_buf = NULL;
    s->deferred_uni_buf = NULL;
    s->gbuf_bg1_depth = NULL;
    s->gbuf_w = 0u;
    s->gbuf_h = 0u;
    s->hdr_ready = 0;
}

// (Re)crée les 3 textures G-buffer + vues + le bind group deferred 1 aux
// dimensions de la target. Recréé au resize (compteur gbuf_recreations) et
// quand la depth view change (même cycle de vie). Échoue proprement.
static int sang_gpu_ensure_gbuf(SangGpu *s, uint32_t w, uint32_t h) {
    if (s->gbuf_view[0] && s->hdr_color_view && s->gbuf_w == w && s->gbuf_h == h &&
        s->gbuf_bg1_depth == s->depth_view && s->deferred_bg1 && s->composite_bg1) return 1;
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        if (s->gbuf_view[i]) wgpuTextureViewRelease(s->gbuf_view[i]);
        if (s->gbuf_tex[i]) wgpuTextureRelease(s->gbuf_tex[i]);
        s->gbuf_view[i] = NULL;
        s->gbuf_tex[i] = NULL;
    }
    if (s->hdr_color_view) wgpuTextureViewRelease(s->hdr_color_view);
    if (s->hdr_color_tex) wgpuTextureRelease(s->hdr_color_tex);
    s->hdr_color_view = NULL;
    s->hdr_color_tex = NULL;
    if (s->deferred_bg1) { wgpuBindGroupRelease(s->deferred_bg1); s->deferred_bg1 = NULL; }
    if (s->composite_bg1) { wgpuBindGroupRelease(s->composite_bg1); s->composite_bg1 = NULL; }
    // R7 : le bind group env référence une vue G-buffer (AO ou placeholder) —
    // il ne survit pas à la recréation des vues.
    if (s->env_bg) { wgpuBindGroupRelease(s->env_bg); s->env_bg = NULL; s->env_bg_ao_view = NULL; }
    s->gbuf_bg1_depth = NULL;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.size = (WGPUExtent3D){ w, h, 1u };
    td.format = s->gbuf_fmt;
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        s->gbuf_tex[i] = wgpuDeviceCreateTexture(s->device, &td);
        s->gbuf_view[i] = s->gbuf_tex[i] ? wgpuTextureCreateView(s->gbuf_tex[i], NULL) : NULL;
        if (!s->gbuf_view[i]) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    }
    // hdr_color : même format que le G-buffer (cohérence du fallback), usage
    // RenderAttachment (écrite par la passe lighting) | TextureBinding (lue par
    // la passe composite) | CopySrc (readback debug à la demande). Jamais
    // texture ET attachment dans la même passe.
    WGPUTextureDescriptor htd = WGPU_TEXTURE_DESCRIPTOR_INIT;
    htd.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc;
    htd.size = (WGPUExtent3D){ w, h, 1u };
    htd.format = s->gbuf_fmt;
    s->hdr_color_tex = wgpuDeviceCreateTexture(s->device, &htd);
    s->hdr_color_view = s->hdr_color_tex ? wgpuTextureCreateView(s->hdr_color_tex, NULL) : NULL;
    if (!s->hdr_color_view) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    // Bind group lighting : 3 vues G-buffer + depth.
    // R21 : le volume bake doit exister avant deferred_bg1 (bindings 4/5/6).
    if (!sang_gpu_ensure_vol(s)) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
    WGPUBindGroupEntry be[7];
    memset(be, 0, sizeof(be));
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        be[i].binding = i;
        be[i].textureView = s->gbuf_view[i];
    }
    be[3].binding = 3u;
    be[3].textureView = s->depth_view;
    be[4].binding = 4u;
    be[4].textureView = s->vol_w_view;
    be[5].binding = 5u;
    be[5].sampler = s->vol_sampler;
    be[6].binding = 6u;
    be[6].textureView = s->vol_d_view;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = s->deferred_bgl1;
    bgd.entryCount = 7u;
    bgd.entries = be;
    s->deferred_bg1 = wgpuDeviceCreateBindGroup(s->device, &bgd);
    if (!s->deferred_bg1) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    // Bind group composite : hdr_color + 3 vues G-buffer + depth.
    WGPUBindGroupEntry ce[5];
    memset(ce, 0, sizeof(ce));
    ce[0].binding = 0u;
    ce[0].textureView = s->hdr_color_view;
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        ce[i + 1u].binding = i + 1u;
        ce[i + 1u].textureView = s->gbuf_view[i];
    }
    ce[4].binding = 4u;
    ce[4].textureView = s->depth_view;
    WGPUBindGroupDescriptor cbd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    cbd.layout = s->composite_bgl1;
    cbd.entryCount = 5u;
    cbd.entries = ce;
    s->composite_bg1 = wgpuDeviceCreateBindGroup(s->device, &cbd);
    if (!s->composite_bg1) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    s->gbuf_bg1_depth = s->depth_view;
    s->gbuf_w = w;
    s->gbuf_h = h;
    s->gbuf_recreations += 1u;
    return 1;
}

// Essaie de créer TOUT l'état HDR pour un format G-buffer donné (module
// deferred, BGLs, pipeline deferred, buffers, bind group 0, pipelines geometry
// R1/R2 → G-buffer). En cas d'échec : release complet et retour 0 (l'appelant
// tente le format de fallback puis échoue explicitement).
static int sang_gpu_try_init_hdr_format(SangGpu *s, WGPUTextureFormat fmt) {
    WGPUDevice dev = s->device;
    s->gbuf_fmt = fmt;
    int ok = 0;

    s->deferred_shader = sang_gpu_make_module2(dev, SANG_GPU_SHADOW_WGSL, SANG_GPU_LIGHTING_WGSL);
    if (!s->deferred_shader) goto fail;
    s->composite_shader = sang_gpu_make_module2(dev, SANG_GPU_SHADOW_WGSL, SANG_GPU_COMPOSITE_WGSL);
    if (!s->composite_shader) goto fail;

    // Group 0 : uniform deferred + lights (storage en lecture, stage fragment).
    WGPUBindGroupLayoutEntry e0[2];
    memset(e0, 0, sizeof(e0));
    e0[0].binding = 0u;
    e0[0].visibility = WGPUShaderStage_Fragment;
    e0[0].buffer.type = WGPUBufferBindingType_Uniform;
    e0[1].binding = 1u;
    e0[1].visibility = WGPUShaderStage_Fragment;
    e0[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    WGPUBindGroupLayoutDescriptor bld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld0.entryCount = 2u;
    bld0.entries = e0;
    s->deferred_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &bld0);

    // Group 1 : 3 textures G-buffer + depth. Le sample type suit le format :
    // RGBA16Float est filterable (Float), RGBA32Float exige UnfilterableFloat.
    // textureLoad ne filtre de toute façon jamais — aucun sampler créé.
    WGPUBindGroupLayoutEntry e1[7];
    memset(e1, 0, sizeof(e1));
    WGPUTextureSampleType stex = (fmt == WGPUTextureFormat_RGBA32Float)
        ? WGPUTextureSampleType_UnfilterableFloat : WGPUTextureSampleType_Float;
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        e1[i].binding = i;
        e1[i].visibility = WGPUShaderStage_Fragment;
        e1[i].texture.sampleType = stex;
        e1[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    e1[3].binding = 3u;
    e1[3].visibility = WGPUShaderStage_Fragment;
    e1[3].texture.sampleType = WGPUTextureSampleType_Depth;
    e1[3].texture.viewDimension = WGPUTextureViewDimension_2D;
    // R21 : volume bake — poids des 4 groupes (tableau 2D) + sampler + direction.
    e1[4].binding = 4u;
    e1[4].visibility = WGPUShaderStage_Fragment;
    e1[4].texture.sampleType = WGPUTextureSampleType_Float;
    e1[4].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    e1[5].binding = 5u;
    e1[5].visibility = WGPUShaderStage_Fragment;
    e1[5].sampler.type = WGPUSamplerBindingType_Filtering;
    e1[6].binding = 6u;
    e1[6].visibility = WGPUShaderStage_Fragment;
    e1[6].texture.sampleType = WGPUTextureSampleType_Float;
    e1[6].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    WGPUBindGroupLayoutDescriptor bld1 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld1.entryCount = 7u;
    bld1.entries = e1;
    s->deferred_bgl1 = wgpuDeviceCreateBindGroupLayout(dev, &bld1);

    // R4A group 2 (PARTAGÉ lighting/composite) : params shadow (uniform) +
    // shadow map (texture_depth_2d) + sampler_comparison. Toujours créé :
    // quand les shadows sont off, le pre-pass lie le bind group DUMMY
    // (params enabled = 0 → visibility 1.0, aucun échantillonnage).
    WGPUBindGroupLayoutEntry se[3];
    memset(se, 0, sizeof(se));
    se[0].binding = 0u;
    se[0].visibility = WGPUShaderStage_Fragment;
    se[0].buffer.type = WGPUBufferBindingType_Uniform;
    se[1].binding = 1u;
    se[1].visibility = WGPUShaderStage_Fragment;
    se[1].texture.sampleType = WGPUTextureSampleType_Depth;
    se[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    se[2].binding = 2u;
    se[2].visibility = WGPUShaderStage_Fragment;
    se[2].sampler.type = WGPUSamplerBindingType_Comparison;
    WGPUBindGroupLayoutDescriptor sbld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    sbld.entryCount = 3u;
    sbld.entries = se;
    s->shadow_bgl = wgpuDeviceCreateBindGroupLayout(dev, &sbld);
    if (!s->deferred_bgl0 || !s->deferred_bgl1 || !s->shadow_bgl) goto fail;

    WGPUBindGroupLayout layouts[3] = { s->deferred_bgl0, s->deferred_bgl1, s->shadow_bgl };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 3u;
    pld.bindGroupLayouts = layouts;
    s->deferred_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    if (!s->deferred_pl) goto fail;

    // Pipeline LIGHTING : fullscreen triangle vers hdr_color (format G-buffer,
    // R3A révisé), SANS depth (la depth est lue comme texture), pas de vertex
    // buffer. La cible host (view_fmt) est celle du pipeline COMPOSITE.
    WGPUColorTargetState ltarget = WGPU_COLOR_TARGET_STATE_INIT;
    ltarget.format = fmt;
    ltarget.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState dfrag = WGPU_FRAGMENT_STATE_INIT;
    dfrag.module = s->deferred_shader;
    dfrag.entryPoint = (WGPUStringView){ .data = "fs_lighting", .length = 11u };
    dfrag.targetCount = 1u;
    dfrag.targets = &ltarget;
    WGPURenderPipelineDescriptor ddesc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    ddesc.layout = s->deferred_pl;
    ddesc.vertex.module = s->deferred_shader;
    ddesc.vertex.entryPoint = (WGPUStringView){ .data = "vs_fullscreen", .length = 13u };
    ddesc.vertex.bufferCount = 0u;
    ddesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    ddesc.primitive.cullMode = WGPUCullMode_None;
    ddesc.multisample.count = 1u;
    ddesc.multisample.mask = 0xFFFFFFFFu;
    ddesc.fragment = &dfrag;
    s->deferred_pipeline = sang_gpu_counted_pipeline(s, dev, &ddesc);
    if (!s->deferred_pipeline) goto fail;

    s->deferred_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuDeferred));
    s->lights_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage,
                                         (uint64_t)SANG_GPU_MAX_LIGHTS * sizeof(SangGpuLight));
    if (!s->deferred_uni_buf || !s->lights_buf) goto fail;

    WGPUBindGroupEntry be0[2];
    memset(be0, 0, sizeof(be0));
    be0[0].binding = 0u;
    be0[0].buffer = s->deferred_uni_buf;
    be0[0].size = sizeof(SangGpuDeferred);
    be0[1].binding = 1u;
    be0[1].buffer = s->lights_buf;
    be0[1].size = (uint64_t)SANG_GPU_MAX_LIGHTS * sizeof(SangGpuLight);
    WGPUBindGroupDescriptor bgd0 = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd0.layout = s->deferred_bgl0;
    bgd0.entryCount = 2u;
    bgd0.entries = be0;
    s->deferred_bg0 = wgpuDeviceCreateBindGroup(dev, &bgd0);
    if (!s->deferred_bg0) goto fail;

    // ---- Passe composite (R3A révisé) : hdr_color -> target host ----
    // Group 0 : uniform deferred seul (exposition/debug vivent dans def).
    WGPUBindGroupLayoutEntry ce0[1];
    memset(ce0, 0, sizeof(ce0));
    ce0[0].binding = 0u;
    ce0[0].visibility = WGPUShaderStage_Fragment;
    ce0[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor cbld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    cbld0.entryCount = 1u;
    cbld0.entries = ce0;
    s->composite_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &cbld0);
    // Group 1 : hdr_color + 3 G-buffer + depth (vues debug lues ici).
    WGPUBindGroupLayoutEntry ce1[5];
    memset(ce1, 0, sizeof(ce1));
    for (uint32_t i = 0u; i < 4u; i++) {
        ce1[i].binding = i;
        ce1[i].visibility = WGPUShaderStage_Fragment;
        ce1[i].texture.sampleType = stex;
        ce1[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    ce1[4].binding = 4u;
    ce1[4].visibility = WGPUShaderStage_Fragment;
    ce1[4].texture.sampleType = WGPUTextureSampleType_Depth;
    ce1[4].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor cbld1 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    cbld1.entryCount = 5u;
    cbld1.entries = ce1;
    s->composite_bgl1 = wgpuDeviceCreateBindGroupLayout(dev, &cbld1);
    if (!s->composite_bgl0 || !s->composite_bgl1) goto fail;

    WGPUBindGroupLayout clayouts[3] = { s->composite_bgl0, s->composite_bgl1, s->shadow_bgl };
    WGPUPipelineLayoutDescriptor cpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    cpld.bindGroupLayoutCount = 3u;
    cpld.bindGroupLayouts = clayouts;
    s->composite_pl = wgpuDeviceCreatePipelineLayout(dev, &cpld);
    if (!s->composite_pl) goto fail;

    WGPUColorTargetState dtarget = WGPU_COLOR_TARGET_STATE_INIT;
    dtarget.format = s->target_fmt;
    dtarget.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState cfrag = WGPU_FRAGMENT_STATE_INIT;
    cfrag.module = s->composite_shader;
    cfrag.entryPoint = (WGPUStringView){ .data = "fs_composite", .length = 12u };
    cfrag.targetCount = 1u;
    cfrag.targets = &dtarget;
    WGPURenderPipelineDescriptor cdesc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    cdesc.layout = s->composite_pl;
    cdesc.vertex.module = s->composite_shader;
    cdesc.vertex.entryPoint = (WGPUStringView){ .data = "vs_fullscreen", .length = 13u };
    cdesc.vertex.bufferCount = 0u;
    cdesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    cdesc.primitive.cullMode = WGPUCullMode_None;
    cdesc.multisample.count = 1u;
    cdesc.multisample.mask = 0xFFFFFFFFu;
    cdesc.fragment = &cfrag;
    s->composite_pipeline = sang_gpu_counted_pipeline(s, dev, &cdesc);
    if (!s->composite_pipeline) goto fail;

    WGPUBindGroupEntry cbe0[1];
    memset(cbe0, 0, sizeof(cbe0));
    cbe0[0].binding = 0u;
    cbe0[0].buffer = s->deferred_uni_buf;
    cbe0[0].size = sizeof(SangGpuDeferred);
    WGPUBindGroupDescriptor cbgd0 = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    cbgd0.layout = s->composite_bgl0;
    cbgd0.entryCount = 1u;
    cbgd0.entries = cbe0;
    s->composite_bg0 = wgpuDeviceCreateBindGroup(dev, &cbgd0);
    if (!s->composite_bg0) goto fail;

    // ---- R4A : sampler_comparison + buffers params + dummy (shadows off) ----
    // Comparison LessEqual : ref <= stocké → 1.0 (éclairé). Filtres Nearest :
    // le PCF 3×3 est MANUEL (9 taps textureSampleCompareLevel), pas de PCF
    // matériel caché. ClampToEdge : les taps hors map retombent sur le bord.
    WGPUSamplerDescriptor ssd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    ssd.addressModeU = WGPUAddressMode_ClampToEdge;
    ssd.addressModeV = WGPUAddressMode_ClampToEdge;
    ssd.addressModeW = WGPUAddressMode_ClampToEdge;
    ssd.magFilter = WGPUFilterMode_Nearest;
    ssd.minFilter = WGPUFilterMode_Nearest;
    ssd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    ssd.compare = WGPUCompareFunction_LessEqual;
    s->shadow_sampler = wgpuDeviceCreateSampler(dev, &ssd);
    s->shadow_params_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuShadow));
    s->shadow_dummy_params_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuShadow));
    // Dummy 1×1 Depth32Float : contenu jamais lu (params dummy enabled = 0 →
    // le shader retourne 1.0 AVANT tout échantillonnage) — il ne sert qu'à
    // satisfaite le binding group 2 quand les shadows sont off.
    WGPUTextureDescriptor dtd = WGPU_TEXTURE_DESCRIPTOR_INIT;
    dtd.usage = WGPUTextureUsage_TextureBinding;
    dtd.size = (WGPUExtent3D){ 1u, 1u, 1u };
    dtd.format = WGPUTextureFormat_Depth32Float;
    s->shadow_dummy_tex = wgpuDeviceCreateTexture(dev, &dtd);
    s->shadow_dummy_view = s->shadow_dummy_tex ? wgpuTextureCreateView(s->shadow_dummy_tex, NULL) : NULL;
    if (!s->shadow_sampler || !s->shadow_params_buf || !s->shadow_dummy_params_buf || !s->shadow_dummy_view) goto fail;
    WGPUBindGroupEntry sbe[3];
    memset(sbe, 0, sizeof(sbe));
    sbe[0].binding = 0u;
    sbe[0].buffer = s->shadow_dummy_params_buf;
    sbe[0].size = sizeof(SangGpuShadow);
    sbe[1].binding = 1u;
    sbe[1].textureView = s->shadow_dummy_view;
    sbe[2].binding = 2u;
    sbe[2].sampler = s->shadow_sampler;
    WGPUBindGroupDescriptor sbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    sbgd.layout = s->shadow_bgl;
    sbgd.entryCount = 3u;
    sbgd.entries = sbe;
    s->shadow_bg_dummy = wgpuDeviceCreateBindGroup(dev, &sbgd);
    if (!s->shadow_bg_dummy) goto fail;

    // Cibles G-buffer partagées par les deux pipelines geometry.
    WGPUColorTargetState gtargets[SANG_GPU_GBUF_COUNT];
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        gtargets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
        gtargets[i].format = fmt;
        gtargets[i].writeMask = WGPUColorWriteMask_All;
    }
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;

    // Pipeline geometry R1 → G-buffer : même module/ VS/ layout vertex que le
    // forward R1, entrée fragment fs_gbuffer, 3 cibles.
    WGPUVertexAttribute attrs[4];
    memset(attrs, 0, sizeof(attrs));
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0u;  attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12u; attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 24u; attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Uint32;    attrs[3].offset = 32u; attrs[3].shaderLocation = 3u;
    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof(vbl));
    vbl.arrayStride = sizeof(SangGpuVertex);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.attributeCount = 4u;
    vbl.attributes = attrs;
    WGPUFragmentState gfrag1 = WGPU_FRAGMENT_STATE_INIT;
    gfrag1.module = s->shader;
    gfrag1.entryPoint = (WGPUStringView){ .data = "fs_gbuffer", .length = 10u };
    gfrag1.targetCount = SANG_GPU_GBUF_COUNT;
    gfrag1.targets = gtargets;
    WGPURenderPipelineDescriptor gdesc1 = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    gdesc1.layout = s->pipeline_layout;
    gdesc1.vertex.module = s->shader;
    gdesc1.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    gdesc1.vertex.bufferCount = 1u;
    gdesc1.vertex.buffers = &vbl;
    gdesc1.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    gdesc1.primitive.cullMode = WGPUCullMode_None;
    gdesc1.depthStencil = &ds;
    gdesc1.multisample.count = 1u;
    gdesc1.multisample.mask = 0xFFFFFFFFu;
    gdesc1.fragment = &gfrag1;
    s->r1_gbuf_pipeline = sang_gpu_counted_pipeline(s, dev, &gdesc1);
    if (!s->r1_gbuf_pipeline) goto fail;

    // Pipeline geometry R2 → G-buffer : module skin (VS skinning partagé),
    // vertex pulling (aucun vertex buffer), cullMode None (doubleSided géré
    // dans le shader, comme le forward R2).
    WGPUFragmentState gfrag2 = WGPU_FRAGMENT_STATE_INIT;
    gfrag2.module = s->skin_shader;
    gfrag2.entryPoint = (WGPUStringView){ .data = "fs_gbuffer", .length = 10u };
    gfrag2.targetCount = SANG_GPU_GBUF_COUNT;
    gfrag2.targets = gtargets;
    WGPURenderPipelineDescriptor gdesc2 = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    gdesc2.layout = s->skin_pl;
    gdesc2.vertex.module = s->skin_shader;
    gdesc2.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    gdesc2.vertex.bufferCount = 0u;
    gdesc2.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    gdesc2.primitive.cullMode = WGPUCullMode_None;
    gdesc2.depthStencil = &ds;
    gdesc2.multisample.count = 1u;
    gdesc2.multisample.mask = 0xFFFFFFFFu;
    gdesc2.fragment = &gfrag2;
    s->r2_gbuf_pipeline = sang_gpu_counted_pipeline(s, dev, &gdesc2);
    if (!s->r2_gbuf_pipeline) goto fail;

    // XRAY : pipeline de silhouette masquée (mode fx 7). Même VS skin que le
    // G-buffer R2, FS dédié, profondeur INVERSÉE (Greater, sans écriture) et
    // fusion additive sur la seule cible émissive g2 (g0/g1 writeMask None) :
    // seuls les fragments cachés par un décor passent le test.
    {
        s->xray_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, 48u);
        WGPUBindGroupLayoutEntry xe[1];
        memset(xe, 0, sizeof(xe));
        xe[0].binding = 0u;
        xe[0].visibility = WGPUShaderStage_Fragment;
        xe[0].buffer.type = WGPUBufferBindingType_Uniform;
        WGPUBindGroupLayoutDescriptor xbld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        xbld.entryCount = 1u;
        xbld.entries = xe;
        s->xray_bgl = wgpuDeviceCreateBindGroupLayout(dev, &xbld);
        WGPUBindGroupEntry xbe[1];
        memset(xbe, 0, sizeof(xbe));
        xbe[0].binding = 0u;
        xbe[0].buffer = s->xray_uni_buf;
        xbe[0].size = 48u;
        WGPUBindGroupDescriptor xbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        xbgd.layout = s->xray_bgl;
        xbgd.entryCount = 1u;
        xbgd.entries = xbe;
        s->xray_bg = wgpuDeviceCreateBindGroup(dev, &xbgd);
        WGPUBindGroupLayout xlayouts[3] = { s->skin_bgl0, s->skin_bgl1, s->xray_bgl };
        WGPUPipelineLayoutDescriptor xpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        xpld.bindGroupLayoutCount = 3u;
        xpld.bindGroupLayouts = xlayouts;
        s->xray_pl = wgpuDeviceCreatePipelineLayout(dev, &xpld);
        char *xsrc = sang_gpu_concat5(SANG_GPU_SKIN_COMMON_WGSL, SANG_GPU_SKIN_FN_WGSL,
                                      SANG_GPU_SKIN_RENDER_HEAD_WGSL, SANG_GPU_SKIN_RENDER_FS_WGSL,
                                      SANG_GPU_XRAY_FS_WGSL);
        s->xray_shader = xsrc ? sang_gpu_make_module(dev, xsrc) : NULL;
        free(xsrc);
        WGPUColorTargetState xtargets[SANG_GPU_GBUF_COUNT];
        for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
            xtargets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
            xtargets[i].format = fmt;
            xtargets[i].writeMask = WGPUColorWriteMask_None;
        }
        WGPUBlendState xblend;
        memset(&xblend, 0, sizeof(xblend));
        xblend.color.operation = WGPUBlendOperation_Add;
        xblend.color.srcFactor = WGPUBlendFactor_One;
        xblend.color.dstFactor = WGPUBlendFactor_One;
        xblend.alpha.operation = WGPUBlendOperation_Add;
        xblend.alpha.srcFactor = WGPUBlendFactor_One;
        xblend.alpha.dstFactor = WGPUBlendFactor_One;
        xtargets[1].writeMask = WGPUColorWriteMask_All;
        WGPUBlendState xblend1;
        memset(&xblend1, 0, sizeof(xblend1));
        xblend1.color.operation = WGPUBlendOperation_Add;
        xblend1.color.srcFactor = WGPUBlendFactor_SrcAlpha;
        xblend1.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
        xblend1.alpha.operation = WGPUBlendOperation_Add;
        xblend1.alpha.srcFactor = WGPUBlendFactor_Zero;
        xblend1.alpha.dstFactor = WGPUBlendFactor_One;
        xtargets[1].blend = &xblend1;
        xtargets[2].writeMask = WGPUColorWriteMask_All;
        xtargets[2].blend = &xblend;
        WGPUDepthStencilState xds = WGPU_DEPTH_STENCIL_STATE_INIT;
        xds.format = WGPUTextureFormat_Depth32Float;
        xds.depthWriteEnabled = WGPUOptionalBool_False;
        xds.depthCompare = WGPUCompareFunction_Greater;
        WGPUFragmentState xfrag = WGPU_FRAGMENT_STATE_INIT;
        xfrag.module = s->xray_shader;
        xfrag.entryPoint = (WGPUStringView){ .data = "fs_gbuffer_xray", .length = 15u };
        xfrag.targetCount = SANG_GPU_GBUF_COUNT;
        xfrag.targets = xtargets;
        WGPURenderPipelineDescriptor xdesc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        xdesc.layout = s->xray_pl;
        xdesc.vertex.module = s->xray_shader;
        xdesc.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
        xdesc.vertex.bufferCount = 0u;
        xdesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        xdesc.primitive.cullMode = WGPUCullMode_None;
        xdesc.depthStencil = &xds;
        xdesc.multisample.count = 1u;
        xdesc.multisample.mask = 0xFFFFFFFFu;
        xdesc.fragment = &xfrag;
        s->r2_gbuf_xray_pipeline = wgpuDeviceCreateRenderPipeline(dev, &xdesc);
        if (!s->xray_uni_buf || !s->xray_bgl || !s->xray_bg || !s->xray_pl || !s->xray_shader || !s->r2_gbuf_xray_pipeline) goto fail;
    }

    // R6 : pipelines G-buffer TEXTURÉS (mêmes cibles gbuf_fmt, modules et
    // layouts texte créés par init_tex plus tôt dans le pre-pass). Créés ICI
    // car gbuf_fmt n'est connu qu'après négociation du format HDR — les
    // créer dans le bloc tex (avant init_hdr) produisait des targets
    // Undefined ([None,None,None]) refusés par la validation wgpu.
    if (s->tex_enabled && !sang_gpu_ensure_gbuf_tex_pipelines(s)) goto fail;

    ok = 1;
fail:
    if (!ok) {
        sang_gpu_release_hdr(s);
        s->last_error = SANG_GPU_ERR_GPU_INIT;
    }
    return ok;
}

// Init HDR complète : RGBA16Float d'abord (format HDR explicite validé par la
// création effective des textures + pipelines), fallback RGBA32Float, sinon
// échec explicite (hdr_ready = 0 → pre-pass fail-closed, JAMAIS de forward
// silencieux déguisé en deferred).
static int sang_gpu_init_hdr(SangGpu *s) {
    sang_gpu_release_hdr(s);
    if (!s->gpu_ready || !s->skin_ready || !s->shader || !s->skin_shader) {
        s->last_error = SANG_GPU_ERR_GPU_INIT;
        return 0;
    }
    if (sang_gpu_try_init_hdr_format(s, WGPUTextureFormat_RGBA16Float)) { s->hdr_ready = 1; return 1; }
    if (sang_gpu_try_init_hdr_format(s, WGPUTextureFormat_RGBA32Float)) { s->hdr_ready = 1; return 1; }
    s->last_error = SANG_GPU_ERR_GPU_INIT;
    return 0;
}

// ---------------------------------------------------------------------------
// R5 — bloom HDR (DÉSACTIVÉ par défaut). Créé paresseusement au premier frame
// bloom actif, APRÈS l'init HDR (il réutilise gbuf_fmt, target_fmt et les BGL
// composite 0/1). Échec → erreur EXPLICITE SANG_GPU_ERR_BLOOM + fail-closed
// (clear) dans le pre-pass, jamais de pseudo-glow silencieux.
// ---------------------------------------------------------------------------

// Pipeline fullscreen triangle (pas de vertex buffer, pas de depth) vers une
// cible au format donné — facteur commun des 7 pipelines bloom.
static WGPURenderPipeline sang_gpu_make_bloom_pipeline(SangGpu *s, WGPUShaderModule module,
                                                       WGPUPipelineLayout layout, const char *entry,
                                                       WGPUTextureFormat fmt) {
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = fmt;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = module;
    frag.entryPoint = (WGPUStringView){ .data = entry, .length = strlen(entry) };
    frag.targetCount = 1u;
    frag.targets = &target;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = layout;
    desc.vertex.module = module;
    desc.vertex.entryPoint = (WGPUStringView){ .data = "vs_fullscreen", .length = 13u };
    desc.vertex.bufferCount = 0u;
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1u;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    return sang_gpu_counted_pipeline(s, s->device, &desc);
}

// Bind group « source unique » (group 1 des passes offscreen bloom).
static WGPUBindGroup sang_gpu_make_bloom_src_bg(SangGpu *s, WGPUTextureView src_view) {
    WGPUBindGroupEntry e[1];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].textureView = src_view;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = s->bloom_bgl1;
    bgd.entryCount = 1u;
    bgd.entries = e;
    return wgpuDeviceCreateBindGroup(s->device, &bgd);
}

// Encode UNE passe fullscreen bloom : cible offscreen clearée à 0, group 0 =
// uniforme de frame partagé, group 1 = texture source. Rend 0 si le begin
// echoue (l'appelant fail-closed comme les autres passes).
static int sang_gpu_encode_bloom_pass(SangGpu *s, WGPUCommandEncoder enc, WGPURenderPipeline pipeline,
                                      WGPUBindGroup bg_src, WGPUTextureView target_view) {
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = target_view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = (WGPUColor){ 0.0, 0.0, 0.0, 1.0 };
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1u;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) return 0;
    wgpuRenderPassEncoderSetPipeline(rp, pipeline);
    wgpuRenderPassEncoderSetBindGroup(rp, 0u, s->bloom_bg0, 0u, NULL);
    wgpuRenderPassEncoderSetBindGroup(rp, 1u, bg_src, 0u, NULL);
    wgpuRenderPassEncoderDraw(rp, 3u, 1u, 0u, 0u);
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    return 1;
}

// Crée modules, BGL, layouts, les 7 pipelines, le buffer uniforme de frame et
// le bind group 0 partagé. Les CIBLES (textures + bind groups source) sont
// créées par ensure_bloom (elles dépendent des dimensions de la frame).
static int sang_gpu_init_bloom(SangGpu *s) {
    sang_gpu_release_bloom(s);
    if (!s->hdr_ready || !s->device || !s->composite_bgl0 || !s->composite_bgl1) {
        s->last_error = SANG_GPU_ERR_BLOOM;
        return 0;
    }
    WGPUDevice dev = s->device;
    int ok = 0;
    // Le sample type suit le format comme le G-buffer : RGBA16Float filtrable,
    // RGBA32Float non filtrable (textureLoad ne filtre de toute façon jamais).
    WGPUTextureSampleType stex = (s->gbuf_fmt == WGPUTextureFormat_RGBA32Float)
        ? WGPUTextureSampleType_UnfilterableFloat : WGPUTextureSampleType_Float;

    s->bloom_shader = sang_gpu_make_module(dev, SANG_GPU_BLOOM_WGSL);
    if (!s->bloom_shader) goto fail;
    s->bloom_composite_shader = sang_gpu_make_module(dev, SANG_GPU_COMPOSITE_BLOOM_WGSL);
    if (!s->bloom_composite_shader) goto fail;

    // Group 0 (passes offscreen) : uniforme BloomFrame seul.
    WGPUBindGroupLayoutEntry e0[1];
    memset(e0, 0, sizeof(e0));
    e0[0].binding = 0u;
    e0[0].visibility = WGPUShaderStage_Fragment;
    e0[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor bld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld0.entryCount = 1u;
    bld0.entries = e0;
    s->bloom_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &bld0);

    // Group 1 (passes offscreen) : UNE texture source.
    WGPUBindGroupLayoutEntry e1[1];
    memset(e1, 0, sizeof(e1));
    e1[0].binding = 0u;
    e1[0].visibility = WGPUShaderStage_Fragment;
    e1[0].texture.sampleType = stex;
    e1[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor bld1 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld1.entryCount = 1u;
    bld1.entries = e1;
    s->bloom_bgl1 = wgpuDeviceCreateBindGroupLayout(dev, &bld1);

    // Group 2 du composite+glow : uniforme BloomFrame + les DEUX échelles.
    WGPUBindGroupLayoutEntry e2[3];
    memset(e2, 0, sizeof(e2));
    e2[0].binding = 0u;
    e2[0].visibility = WGPUShaderStage_Fragment;
    e2[0].buffer.type = WGPUBufferBindingType_Uniform;
    for (uint32_t i = 1u; i < 3u; i++) {
        e2[i].binding = i;
        e2[i].visibility = WGPUShaderStage_Fragment;
        e2[i].texture.sampleType = stex;
        e2[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    WGPUBindGroupLayoutDescriptor bld2 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld2.entryCount = 3u;
    bld2.entries = e2;
    s->bloom_composite_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld2);
    if (!s->bloom_bgl0 || !s->bloom_bgl1 || !s->bloom_composite_bgl) goto fail;

    // Layout des passes offscreen : groupes 0 + 1.
    WGPUBindGroupLayout bl_layouts[2] = { s->bloom_bgl0, s->bloom_bgl1 };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 2u;
    pld.bindGroupLayouts = bl_layouts;
    s->bloom_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    // Layout du composite+glow : groupe 0 (uniforme deferred, RÉUTILISÉ),
    // groupe 1 (hdr_color + G-buffer, RÉUTILISÉ), groupe 2 (bloom).
    WGPUBindGroupLayout cbl_layouts[3] = { s->composite_bgl0, s->composite_bgl1, s->bloom_composite_bgl };
    WGPUPipelineLayoutDescriptor cpld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    cpld.bindGroupLayoutCount = 3u;
    cpld.bindGroupLayouts = cbl_layouts;
    s->bloom_composite_pl = wgpuDeviceCreatePipelineLayout(dev, &cpld);
    if (!s->bloom_pl || !s->bloom_composite_pl) goto fail;

    // 6 pipelines offscreen (cible gbuf_fmt) + 1 composite+glow (cible host).
    s->bloom_bright_pipeline = sang_gpu_make_bloom_pipeline(s, s->bloom_shader, s->bloom_pl, "fs_bright", s->gbuf_fmt);
    s->bloom_blur_h_half_pipeline = sang_gpu_make_bloom_pipeline(s, s->bloom_shader, s->bloom_pl, "fs_blur_h_half", s->gbuf_fmt);
    s->bloom_blur_v_half_pipeline = sang_gpu_make_bloom_pipeline(s, s->bloom_shader, s->bloom_pl, "fs_blur_v_half", s->gbuf_fmt);
    s->bloom_downsample_pipeline = sang_gpu_make_bloom_pipeline(s, s->bloom_shader, s->bloom_pl, "fs_downsample", s->gbuf_fmt);
    s->bloom_blur_h_quarter_pipeline = sang_gpu_make_bloom_pipeline(s, s->bloom_shader, s->bloom_pl, "fs_blur_h_quarter", s->gbuf_fmt);
    s->bloom_blur_v_quarter_pipeline = sang_gpu_make_bloom_pipeline(s, s->bloom_shader, s->bloom_pl, "fs_blur_v_quarter", s->gbuf_fmt);
    s->bloom_composite_pipeline = sang_gpu_make_bloom_pipeline(s, s->bloom_composite_shader, s->bloom_composite_pl, "fs_composite_bloom", s->target_fmt);
    if (!s->bloom_bright_pipeline || !s->bloom_blur_h_half_pipeline || !s->bloom_blur_v_half_pipeline ||
        !s->bloom_downsample_pipeline || !s->bloom_blur_h_quarter_pipeline || !s->bloom_blur_v_quarter_pipeline ||
        !s->bloom_composite_pipeline) goto fail;

    s->bloom_frame_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuBloomFrame));
    if (!s->bloom_frame_buf) goto fail;

    WGPUBindGroupEntry be0[1];
    memset(be0, 0, sizeof(be0));
    be0[0].binding = 0u;
    be0[0].buffer = s->bloom_frame_buf;
    be0[0].size = sizeof(SangGpuBloomFrame);
    WGPUBindGroupDescriptor bgd0 = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd0.layout = s->bloom_bgl0;
    bgd0.entryCount = 1u;
    bgd0.entries = be0;
    s->bloom_bg0 = wgpuDeviceCreateBindGroup(dev, &bgd0);
    if (!s->bloom_bg0) goto fail;

    s->bloom_ready = 1;
    ok = 1;
fail:
    if (!ok) {
        sang_gpu_release_bloom(s);
        s->last_error = SANG_GPU_ERR_BLOOM;
    }
    return ok;
}

// (Re)crée les 4 cibles ping-pong (demi ×2, quart ×2) + les bind groups qui
// les référencent. Recréé au resize ET quand hdr_color_view change (ensure_gbuf
// la recrée au resize — le bind group bright la référence). Dimensions bornées
// à >= 1 (fenêtre minuscule : 1×1 → demi 1×1, quart 1×1).
static int sang_gpu_ensure_bloom(SangGpu *s, uint32_t w, uint32_t h) {
    if (!s->bloom_ready) return 0;
    if (s->bloom_view[0] && s->bloom_w == w && s->bloom_h == h &&
        s->bloom_src_hdr_view == s->hdr_color_view && s->bloom_bg_composite) return 1;
    if (s->bloom_bg_composite) { wgpuBindGroupRelease(s->bloom_bg_composite); s->bloom_bg_composite = NULL; }
    if (s->bloom_bg_blur_v1) { wgpuBindGroupRelease(s->bloom_bg_blur_v1); s->bloom_bg_blur_v1 = NULL; }
    if (s->bloom_bg_blur_h1) { wgpuBindGroupRelease(s->bloom_bg_blur_h1); s->bloom_bg_blur_h1 = NULL; }
    if (s->bloom_bg_downsample) { wgpuBindGroupRelease(s->bloom_bg_downsample); s->bloom_bg_downsample = NULL; }
    if (s->bloom_bg_blur_v0) { wgpuBindGroupRelease(s->bloom_bg_blur_v0); s->bloom_bg_blur_v0 = NULL; }
    if (s->bloom_bg_blur_h0) { wgpuBindGroupRelease(s->bloom_bg_blur_h0); s->bloom_bg_blur_h0 = NULL; }
    if (s->bloom_bg_bright) { wgpuBindGroupRelease(s->bloom_bg_bright); s->bloom_bg_bright = NULL; }
    for (uint32_t i = 0u; i < 4u; i++) {
        if (s->bloom_view[i]) wgpuTextureViewRelease(s->bloom_view[i]);
        if (s->bloom_tex[i]) wgpuTextureRelease(s->bloom_tex[i]);
        s->bloom_view[i] = NULL;
        s->bloom_tex[i] = NULL;
    }
    s->bloom_src_hdr_view = NULL;
    uint32_t hw = w / 2u; if (hw == 0u) hw = 1u;
    uint32_t hh = h / 2u; if (hh == 0u) hh = 1u;
    uint32_t qw = w / 4u; if (qw == 0u) qw = 1u;
    uint32_t qh = h / 4u; if (qh == 0u) qh = 1u;
    const uint32_t dims[4][2] = { { hw, hh }, { hw, hh }, { qw, qh }, { qw, qh } };
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.format = s->gbuf_fmt;
    for (uint32_t i = 0u; i < 4u; i++) {
        td.size = (WGPUExtent3D){ dims[i][0], dims[i][1], 1u };
        s->bloom_tex[i] = wgpuDeviceCreateTexture(s->device, &td);
        s->bloom_view[i] = s->bloom_tex[i] ? wgpuTextureCreateView(s->bloom_tex[i], NULL) : NULL;
        if (!s->bloom_view[i]) { s->last_error = SANG_GPU_ERR_BLOOM; return 0; }
    }
    // Bind groups source (group 1) : bright lit hdr_color, les flous/down
    // lisent les cibles ping-pong.
    s->bloom_bg_bright = sang_gpu_make_bloom_src_bg(s, s->hdr_color_view);
    s->bloom_bg_blur_h0 = sang_gpu_make_bloom_src_bg(s, s->bloom_view[0]);
    s->bloom_bg_blur_v0 = sang_gpu_make_bloom_src_bg(s, s->bloom_view[1]);
    s->bloom_bg_downsample = sang_gpu_make_bloom_src_bg(s, s->bloom_view[0]);
    s->bloom_bg_blur_h1 = sang_gpu_make_bloom_src_bg(s, s->bloom_view[2]);
    s->bloom_bg_blur_v1 = sang_gpu_make_bloom_src_bg(s, s->bloom_view[3]);
    // Bind group composite+glow (group 2) : uniforme + view[0] (demi flouté)
    // + view[2] (quart flouté).
    WGPUBindGroupEntry ce[3];
    memset(ce, 0, sizeof(ce));
    ce[0].binding = 0u;
    ce[0].buffer = s->bloom_frame_buf;
    ce[0].size = sizeof(SangGpuBloomFrame);
    ce[1].binding = 1u;
    ce[1].textureView = s->bloom_view[0];
    ce[2].binding = 2u;
    ce[2].textureView = s->bloom_view[2];
    WGPUBindGroupDescriptor cbd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    cbd.layout = s->bloom_composite_bgl;
    cbd.entryCount = 3u;
    cbd.entries = ce;
    s->bloom_bg_composite = wgpuDeviceCreateBindGroup(s->device, &cbd);
    if (!s->bloom_bg_bright || !s->bloom_bg_blur_h0 || !s->bloom_bg_blur_v0 ||
        !s->bloom_bg_downsample || !s->bloom_bg_blur_h1 || !s->bloom_bg_blur_v1 ||
        !s->bloom_bg_composite) {
        s->last_error = SANG_GPU_ERR_BLOOM;
        return 0;
    }
    s->bloom_src_hdr_view = s->hdr_color_view;
    s->bloom_w = w;
    s->bloom_h = h;
    s->bloom_recreations += 1u;
    return 1;
}


// ---------------------------------------------------------------------------
// R3A révisé : readback À LA DEMANDE d'un texel de hdr_color (couleur LINÉAIRE
// HDR AVANT exposition/tonemap) — preuve que l'émissif > 1 survit dans le HDR.
// CopyTextureToBuffer d'une bande de 32 texels alignée 256 octets (une seule
// row : bytesPerRow paddé à 256/512 selon le format), submit sur la queue du
// host (ordonné APRÈS la frame déjà soumise), map read. Décodage half_float
// si RGBA16Float, float direct si RGBA32Float. Rend 4 mots u32 (rgba) ou 0.
// ---------------------------------------------------------------------------

static float sang_half_to_float(uint16_t h) {
    uint32_t sign = ((uint32_t)h & 0x8000u) << 16;
    uint32_t exp = ((uint32_t)h >> 10) & 0x1Fu;
    uint32_t mant = (uint32_t)h & 0x3FFu;
    uint32_t bits;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            // Subnormal half : normaliser (valeur = mant × 2^-24).
            int e = -14;
            uint32_t m = mant;
            while ((m & 0x400u) == 0u) { m <<= 1u; e -= 1; }
            m &= 0x3FFu;
            bits = sign | ((uint32_t)(e + 127) << 23) | (m << 13);
        }
    } else if (exp == 0x1Fu) {
        bits = sign | 0x7F800000u | (mant << 13); // inf / NaN
    } else {
        bits = sign | ((uint32_t)(exp - 15u + 127u) << 23) | (mant << 13);
    }
    float f;
    memcpy(&f, &bits, 4u);
    return f;
}

uint64_t sang_gpu_debug_read_hdr_color(uint64_t x, uint64_t y, uint64_t *out, uint64_t out_cap) {
    SangGpu *s = &g_sang;
    if (!out || out_cap < 4uLL) return 0uLL;
    if (!s->hdr_ready || !s->hdr_color_tex || !s->queue) return 0uLL;
    if (x >= (uint64_t)s->gbuf_w || y >= (uint64_t)s->gbuf_h) return 0uLL;
    int is_half = (s->gbuf_fmt == WGPUTextureFormat_RGBA16Float);
    uint64_t texel_bytes = is_half ? 8uLL : 16uLL;
    uint64_t strip_texels = 32uLL;
    uint64_t row_bytes = strip_texels * texel_bytes; // 256 ou 512, aligné 256
    uint64_t x0 = x;
    if (x0 + strip_texels > (uint64_t)s->gbuf_w) {
        x0 = ((uint64_t)s->gbuf_w > strip_texels) ? (uint64_t)s->gbuf_w - strip_texels : 0uLL;
    }
    uint64_t copy_texels = (uint64_t)s->gbuf_w - x0;
    if (copy_texels > strip_texels) copy_texels = strip_texels;
    WGPUDevice dev = s->device;
    WGPUBuffer rb = sang_gpu_make_buffer(dev, WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead, row_bytes);
    if (!rb) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0uLL; }
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dev, NULL);
    if (!enc) { wgpuBufferRelease(rb); return 0uLL; }
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = s->hdr_color_tex;
    src.origin = (WGPUOrigin3D){ (uint32_t)x0, (uint32_t)y, 0u };
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.layout.bytesPerRow = (uint32_t)row_bytes;
    dst.layout.rowsPerImage = 1u;
    dst.buffer = rb;
    WGPUExtent3D ext = { (uint32_t)copy_texels, 1u, 1u };
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &ext);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    if (!cb) { wgpuBufferRelease(rb); return 0uLL; }
    wgpuQueueSubmit(s->queue, 1u, &cb);
    wgpuCommandBufferRelease(cb);
    SangMapWait *wait = NULL;
    const uint8_t *data = sang_gpu_map_read(dev, rb, row_bytes, &wait);
    uint64_t written = 0uLL;
    if (data) {
        uint64_t off = (x - x0) * texel_bytes;
        if (is_half) {
            for (int c = 0; c < 4; c++) {
                uint16_t h;
                memcpy(&h, data + off + (uint64_t)c * 2u, 2u);
                float f = sang_half_to_float(h);
                out[c] = sang_f32_word(f);
            }
        } else {
            for (int c = 0; c < 4; c++) {
                float f;
                memcpy(&f, data + off + (uint64_t)c * 4u, 4u);
                out[c] = sang_f32_word(f);
            }
        }
        written = 4uLL;
    }
    if (wait) sang_map_wait_release(wait); // unmappe + libère rb (ownership transféré)
    return written;
}

// Le pre-pass appelé par le host ui à chaque frame présentée, AVANT la passe UI,
// sur le même device/encoder/target. Encode la passe 3D complète : clear couleur +
// depth, puis draw indexé des meshes R1 soumis, puis UN draw indexé instancié par
// modèle R2 ayant des instances (vertex pulling + skinning GPU). Consomme la
// soumission R1 de la frame ; les instances R2 persistent jusqu'au prochain
// begin_frame (discipline documentée, requise pour le readback debug).
// ---------------------------------------------------------------------------
// R6 GPU — textures baseColor (DÉSACTIVÉ par défaut ; tex_enabled = 0 → ces
// objets ne sont jamais créés ni liés, les chemins R1..R5 restent strictement
// inchangés). Tout est créé paresseusement au pre-pass (le device n'est connu
// qu'à cet instant), sur le MÊME device/queue que le host ui.
// ---------------------------------------------------------------------------

// Mappe les params de sampler glTF vers un descripteur WGPU. Correspondance
// EXACTE des enums glTF : magFilter 9728/9729 → Nearest/Linear ; minFilter
// 9728/9729 (SANS mipmaps → lodMaxClamp = 0), 9984..9987 (modes mipmap →
// minFilter + mipmapFilter) ; wrap 33071/33648/10497 → Clamp/Mirror/Repeat.
static void sang_gpu_tex_map_sampler(const SangGpuTexSamplerParams *p, WGPUSamplerDescriptor *d) {
    *d = (WGPUSamplerDescriptor)WGPU_SAMPLER_DESCRIPTOR_INIT;
    d->magFilter = (p->mag_filter == 9728u) ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
    d->lodMinClamp = 0.0f;
    d->lodMaxClamp = 1000.0f;
    switch (p->min_filter) {
        case 9728u:
            d->minFilter = WGPUFilterMode_Nearest; d->mipmapFilter = WGPUMipmapFilterMode_Nearest;
            d->lodMaxClamp = 0.0f; break; // NEAREST sans mipmaps
        case 9729u:
            d->minFilter = WGPUFilterMode_Linear; d->mipmapFilter = WGPUMipmapFilterMode_Linear;
            d->lodMaxClamp = 0.0f; break; // LINEAR sans mipmaps
        case 9984u:
            d->minFilter = WGPUFilterMode_Nearest; d->mipmapFilter = WGPUMipmapFilterMode_Nearest; break;
        case 9985u:
            d->minFilter = WGPUFilterMode_Linear; d->mipmapFilter = WGPUMipmapFilterMode_Nearest; break;
        case 9986u:
            d->minFilter = WGPUFilterMode_Nearest; d->mipmapFilter = WGPUMipmapFilterMode_Linear; break;
        default:
            d->minFilter = WGPUFilterMode_Linear; d->mipmapFilter = WGPUMipmapFilterMode_Linear; break; // 9987
    }
    d->addressModeU = (p->wrap_s == 33071u) ? WGPUAddressMode_ClampToEdge
                    : (p->wrap_s == 33648u) ? WGPUAddressMode_MirrorRepeat : WGPUAddressMode_Repeat;
    d->addressModeV = (p->wrap_t == 33071u) ? WGPUAddressMode_ClampToEdge
                    : (p->wrap_t == 33648u) ? WGPUAddressMode_MirrorRepeat : WGPUAddressMode_Repeat;
    d->addressModeW = WGPUAddressMode_Repeat;
    d->maxAnisotropy = 1u;
    d->compare = WGPUCompareFunction_Undefined;
}

// Écrit UN niveau de mip dans une texture via wgpuQueueWriteTexture avec un
// staging paddé à 256 octets par ligne (alignement exigé par certaines
// validations wgpu pour bytesPerRow — robuste quel que soit le backend).
// Compte les octets réels dans stat_bytes_static.
static int sang_gpu_tex_write_level(SangGpu *s, WGPUTexture tex, uint64_t level,
                                    const uint8_t *rgba, uint64_t w, uint64_t h) {
    uint64_t row_bytes = w * 4u;
    uint64_t stride = (row_bytes + 255u) & ~255uLL; // multiple de 256
    uint8_t *staging = (uint8_t *)calloc((size_t)(stride * h), 1u);
    if (!staging) { s->last_error = SANG_GPU_ERR_CAPACITY; return 0; }
    for (uint64_t y = 0u; y < h; y++) {
        memcpy(staging + y * stride, rgba + y * row_bytes, (size_t)row_bytes);
    }
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = tex;
    dst.mipLevel = (uint32_t)level;
    dst.origin = (WGPUOrigin3D){ 0u, 0u, 0u };
    dst.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.offset = 0u;
    layout.bytesPerRow = (uint32_t)stride;
    layout.rowsPerImage = (uint32_t)h;
    WGPUExtent3D size = { (uint32_t)w, (uint32_t)h, 1u };
    wgpuQueueWriteTexture(s->queue, &dst, staging, (size_t)(stride * h), &layout, &size);
    free(staging);
    s->stat_bytes_static += row_bytes * h; // octets RÉELS de l'image
    return 1;
}

// Crée les objets GPU d'une texture (texture RGBA8UnormSrgb + vue chaîne
// complète + sampler mappé glTF) et uploade TOUS les niveaux de mip.
// Échec → last_error = TEX_STATE, rien ne fuit (locaux libérés).
static int sang_gpu_ensure_texture_gpu(SangGpu *s, SangGpuTexture *t) {
    if (t->gpu_ready) return 1;
    WGPUDevice dev = s->device;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = (WGPUExtent3D){ (uint32_t)t->width, (uint32_t)t->height, 1u };
    td.format = WGPUTextureFormat_RGBA8UnormSrgb; // décodage sRGB MATÉRIEL au sampling
    td.mipLevelCount = (uint32_t)t->levels;
    td.sampleCount = 1u;
    WGPUTexture tex = wgpuDeviceCreateTexture(dev, &td);
    if (!tex) { s->last_error = SANG_GPU_ERR_TEX_STATE; return 0; }
    for (uint64_t lv = 0u; lv < t->levels; lv++) {
        if (!sang_gpu_tex_write_level(s, tex, lv, t->cpu_levels[lv], t->level_w[lv], t->level_h[lv])) {
            wgpuTextureRelease(tex);
            return 0;
        }
    }
    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    vd.format = WGPUTextureFormat_RGBA8UnormSrgb;
    vd.dimension = WGPUTextureViewDimension_2D;
    vd.baseMipLevel = 0u;
    vd.mipLevelCount = (uint32_t)t->levels;
    vd.baseArrayLayer = 0u;
    vd.arrayLayerCount = 1u;
    vd.aspect = WGPUTextureAspect_All;
    WGPUTextureView view = wgpuTextureCreateView(tex, &vd);
    WGPUSamplerDescriptor sd;
    sang_gpu_tex_map_sampler(&t->sampler, &sd);
    WGPUSampler samp = wgpuDeviceCreateSampler(dev, &sd);
    if (!view || !samp) {
        if (view) wgpuTextureViewRelease(view);
        if (samp) wgpuSamplerRelease(samp);
        wgpuTextureRelease(tex);
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }
    t->tex = tex;
    t->view = view;
    t->samp = samp;
    t->gpu_ready = 1;
    return 1;
}

// Fallback blanc 1×1 INTERNE : occupe les slots inutilisés des bind groups
// (WebGPU exige des vues valides partout). Il n'est JAMAIS échantillonné pour
// un slot NONE (early-return du shader) — c'est un remplissage de binding,
// pas une « fausse texture » : les modèles sans texture gardent leur facteur
// seul, bit-identique (prouvé par A/B).
static int sang_gpu_ensure_white(SangGpu *s) {
    if (s->white_ready) return 1;
    WGPUDevice dev = s->device;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = (WGPUExtent3D){ 1u, 1u, 1u };
    td.format = WGPUTextureFormat_RGBA8UnormSrgb;
    td.mipLevelCount = 1u;
    td.sampleCount = 1u;
    WGPUTexture tex = wgpuDeviceCreateTexture(dev, &td);
    if (!tex) { s->last_error = SANG_GPU_ERR_TEX_STATE; return 0; }
    static const uint8_t white[4] = { 255u, 255u, 255u, 255u };
    if (!sang_gpu_tex_write_level(s, tex, 0u, white, 1u, 1u)) {
        wgpuTextureRelease(tex);
        return 0;
    }
    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    vd.format = WGPUTextureFormat_RGBA8UnormSrgb;
    vd.dimension = WGPUTextureViewDimension_2D;
    vd.mipLevelCount = 1u;
    vd.arrayLayerCount = 1u;
    vd.aspect = WGPUTextureAspect_All;
    WGPUTextureView view = wgpuTextureCreateView(tex, &vd);
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.magFilter = WGPUFilterMode_Linear;
    sd.minFilter = WGPUFilterMode_Linear;
    sd.mipmapFilter = WGPUMipmapFilterMode_Linear;
    sd.addressModeU = WGPUAddressMode_Repeat;
    sd.addressModeV = WGPUAddressMode_Repeat;
    sd.addressModeW = WGPUAddressMode_Repeat;
    sd.lodMinClamp = 0.0f;
    sd.lodMaxClamp = 0.0f; // 1 seul niveau
    sd.maxAnisotropy = 1u;
    sd.compare = WGPUCompareFunction_Undefined;
    WGPUSampler samp = wgpuDeviceCreateSampler(dev, &sd);
    if (!view || !samp) {
        if (view) wgpuTextureViewRelease(view);
        if (samp) wgpuSamplerRelease(samp);
        wgpuTextureRelease(tex);
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }
    s->white_tex = tex;
    s->white_view = view;
    s->white_samp = samp;
    s->white_ready = 1;
    return 1;
}

// Layout du groupe de textures R6 (18 bindings) — partagé par le group 1 du
// chemin R1 et le group 2 du chemin R2 (un BindGroupLayout n'encode pas son
// index de groupe). Visibilité Fragment uniquement (le VS n'échantillonne rien).
static int sang_gpu_init_tex_bgl(SangGpu *s) {
    WGPUDevice dev = s->device;
    WGPUBindGroupLayoutEntry e[18];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].visibility = WGPUShaderStage_Fragment;
    e[0].buffer.type = WGPUBufferBindingType_Uniform; // tex_info (8 × vec4)
    e[1].binding = 1u;
    e[1].visibility = WGPUShaderStage_Fragment;
    e[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage; // mat_slots
    for (uint32_t i = 0u; i < 8u; i++) {
        e[2u + i].binding = 2u + i;
        e[2u + i].visibility = WGPUShaderStage_Fragment;
        e[2u + i].sampler.type = WGPUSamplerBindingType_Filtering;
        e[10u + i].binding = 10u + i;
        e[10u + i].visibility = WGPUShaderStage_Fragment;
        e[10u + i].texture.sampleType = WGPUTextureSampleType_Float; // filtrable
        e[10u + i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.entryCount = 18u;
    bld.entries = e;
    s->tex_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);
    return s->tex_bgl ? 1 : 0;
}

// Construit un bind group de textures depuis une table de slots :
//   mat_slots_buf : count × u32 (slots par matériau)
//   tex_info_buf  : 8 × vec4 (w, h, max_lod, pad) par slot
//   slots 0..7    : sampler + vue de la texture du slot, ou fallback blanc.
// `resolve` est appelée pour chaque id de slot ; si elle rend NULL (texture
// libérée entre-temps) → échec EXPLICITE (TEX_STATE), jamais de fallback
// silencieux. Rend le bind group ou NULL.
static WGPUBindGroup sang_gpu_make_tex_bind_group(SangGpu *s, const uint32_t *mat_slots, uint64_t slots_count,
                                                  const uint64_t *slot_ids, uint64_t ids_count,
                                                  WGPUBuffer *out_slots_buf, WGPUBuffer *out_info_buf) {
    WGPUDevice dev = s->device;
    uint64_t n = slots_count > 0uLL ? slots_count : 1uLL;
    WGPUBuffer sbuf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst,
                                           n * sizeof(uint32_t));
    WGPUBuffer ibuf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst,
                                           8u * 4u * sizeof(float));
    if (!sbuf || !ibuf) {
        if (sbuf) wgpuBufferRelease(sbuf);
        if (ibuf) wgpuBufferRelease(ibuf);
        s->last_error = SANG_GPU_ERR_CAPACITY;
        return NULL;
    }
    if (slots_count > 0uLL) {
        wgpuQueueWriteBuffer(s->queue, sbuf, 0u, mat_slots, (size_t)(slots_count * sizeof(uint32_t)));
    } else {
        uint32_t none = SANG_GPU_TEX_SLOT_NONE;
        wgpuQueueWriteBuffer(s->queue, sbuf, 0u, &none, sizeof(uint32_t));
    }
    s->stat_bytes_static += n * sizeof(uint32_t) + 8u * 4u * sizeof(float);
    // tex_info : dims + max_lod par slot (0 pour les slots inutilisés).
    float info[32];
    memset(info, 0, sizeof(info));
    WGPUSampler samplers[8];
    WGPUTextureView views[8];
    for (uint32_t i = 0u; i < 8u; i++) {
        samplers[i] = s->white_samp;
        views[i] = s->white_view;
        if (i < ids_count) {
            SangGpuTexture *t = sang_gpu_tex_of(slot_ids[i]);
            if (!t) { // texture libérée entre-temps → erreur EXPLICITE
                wgpuBufferRelease(sbuf);
                wgpuBufferRelease(ibuf);
                s->last_error = SANG_GPU_ERR_TEX_STATE;
                return NULL;
            }
            if (!sang_gpu_ensure_texture_gpu(s, t)) {
                wgpuBufferRelease(sbuf);
                wgpuBufferRelease(ibuf);
                return NULL;
            }
            info[i * 4u + 0u] = (float)t->width;
            info[i * 4u + 1u] = (float)t->height;
            info[i * 4u + 2u] = (float)(t->levels - 1u); // max_lod
            info[i * 4u + 3u] = 0.0f;
            samplers[i] = t->samp;
            views[i] = t->view;
        }
    }
    wgpuQueueWriteBuffer(s->queue, ibuf, 0u, info, sizeof(info));
    WGPUBindGroupEntry be[18];
    memset(be, 0, sizeof(be));
    be[0].binding = 0u;
    be[0].buffer = ibuf;
    be[0].size = 8u * 4u * sizeof(float);
    be[1].binding = 1u;
    be[1].buffer = sbuf;
    be[1].size = n * sizeof(uint32_t);
    for (uint32_t i = 0u; i < 8u; i++) {
        be[2u + i].binding = 2u + i;
        be[2u + i].sampler = samplers[i];
        be[10u + i].binding = 10u + i;
        be[10u + i].textureView = views[i];
    }
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = s->tex_bgl;
    bgd.entryCount = 18u;
    bgd.entries = be;
    WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dev, &bgd);
    if (!bg) {
        wgpuBufferRelease(sbuf);
        wgpuBufferRelease(ibuf);
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return NULL;
    }
    *out_slots_buf = sbuf;
    *out_info_buf = ibuf;
    return bg;
}

// Bind group texturé d'un modèle R2 (group 2). Reconstruit si la génération
// tex globale a changé (upload/free d'une texture référencée). Modèles SANS
// config → l'appelant utilise le dummy partagé. Échec → NULL + last_error.
static WGPUBindGroup sang_gpu_model_tex_bind_group(SangGpu *s, SangGpuModel *m) {
    if (m->tex_bg && m->tex_bg_generation == s->tex_generation) return m->tex_bg;
    if (m->tex_bg) wgpuBindGroupRelease(m->tex_bg);
    if (m->mat_slots_buf) wgpuBufferRelease(m->mat_slots_buf);
    if (m->tex_info_buf) wgpuBufferRelease(m->tex_info_buf);
    m->tex_bg = NULL;
    m->mat_slots_buf = NULL;
    m->tex_info_buf = NULL;
    WGPUBuffer sbuf = NULL, ibuf = NULL;
    WGPUBindGroup bg = sang_gpu_make_tex_bind_group(s, m->cpu_mat_slots, m->material_count,
                                                    m->cpu_slot_textures, m->slot_textures_count,
                                                    &sbuf, &ibuf);
    if (!bg) return NULL;
    m->mat_slots_buf = sbuf;
    m->tex_info_buf = ibuf;
    m->tex_bg = bg;
    m->tex_bg_generation = s->tex_generation;
    return bg;
}

// Bind group texturé global du chemin R1 (group 1). Reconstruit quand la
// config, la génération tex ou le compte de matériaux change. Sans config R1
// → l'appelant utilise le dummy partagé.
static WGPUBindGroup sang_gpu_ensure_r1_tex_bg(SangGpu *s) {
    // R6 R1 : réutilisation UNIQUEMENT si les trois valeurs sont
    // identiques (comparaison champ à champ, aucune collision possible).
    if (s->r1_tex_bg && s->r1_tex_bg_cfg_version == s->r1_tex_config_version
        && s->r1_tex_bg_tex_generation == s->tex_generation
        && s->r1_tex_bg_material_count == s->material_count) return s->r1_tex_bg;
    if (s->r1_tex_bg) wgpuBindGroupRelease(s->r1_tex_bg);
    if (s->r1_mat_slots_buf) wgpuBufferRelease(s->r1_mat_slots_buf);
    if (s->r1_tex_info_buf) wgpuBufferRelease(s->r1_tex_info_buf);
    s->r1_tex_bg = NULL;
    s->r1_mat_slots_buf = NULL;
    s->r1_tex_info_buf = NULL;
    // Table de slots bornée à max(material_count, r1_mat_slots_count), les
    // entrées au-delà de la config remplies à NONE (jamais de slot factice).
    uint64_t n = s->material_count > s->r1_mat_slots_count ? s->material_count : s->r1_mat_slots_count;
    if (n == 0uLL) n = 1uLL;
    uint32_t *slots = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    if (!slots) { s->last_error = SANG_GPU_ERR_CAPACITY; return NULL; }
    for (uint64_t i = 0u; i < n; i++) {
        slots[i] = (i < s->r1_mat_slots_count) ? s->r1_mat_slots[i] : SANG_GPU_TEX_SLOT_NONE;
    }
    WGPUBuffer sbuf = NULL, ibuf = NULL;
    WGPUBindGroup bg = sang_gpu_make_tex_bind_group(s, slots, n,
                                                    s->r1_slot_textures, s->r1_slot_textures_count,
                                                    &sbuf, &ibuf);
    free(slots);
    if (!bg) return NULL;
    s->r1_mat_slots_buf = sbuf;
    s->r1_tex_info_buf = ibuf;
    s->r1_tex_bg = bg;
    s->r1_tex_bg_cfg_version = s->r1_tex_config_version;
    s->r1_tex_bg_tex_generation = s->tex_generation;
    s->r1_tex_bg_material_count = s->material_count;
    return bg;
}

// Init complète du chemin texturé : layout, modules WGSL texturés (VS PARTAGÉ
// avec les modules d'origine — même texte vs_main), layouts de pipelines,
// pipelines forward R1/R2, fallback blanc 1×1, bind group dummy « tout NONE ».
static int sang_gpu_init_tex(SangGpu *s) {
    WGPUDevice dev = s->device;
    sang_gpu_release_tex(s);
    if (!sang_gpu_init_tex_bgl(s)) { s->last_error = SANG_GPU_ERR_TEX_STATE; return 0; }
    if (!sang_gpu_ensure_white(s)) { sang_gpu_release_tex(s); return 0; }

    // Module R1 texturé = HEAD partagé + groupe(1) + sample + FS texturé.
    char *r1_src = sang_gpu_concat4(SANG_GPU_R1_HEAD_WGSL, SANG_TEX_GROUP_WGSL(1),
                                    SANG_GPU_TEX_SAMPLE_WGSL, SANG_GPU_R1_TEX_FS_WGSL);
    // Module R2 texturé = COMMON + FN + HEAD partagé + groupe(2) + sample + FS.
    char *r2_head = sang_gpu_concat4(SANG_GPU_SKIN_COMMON_WGSL, SANG_GPU_SKIN_FN_WGSL,
                                     SANG_GPU_SKIN_RENDER_HEAD_WGSL, SANG_TEX_GROUP_WGSL(2));
    char *r2_src = r2_head ? sang_gpu_concat3(r2_head, SANG_GPU_TEX_SAMPLE_WGSL,
                                              SANG_GPU_SKIN_RENDER_TEX_FS_WGSL) : NULL;
    free(r2_head);
    if (!r1_src || !r2_src) {
        free(r1_src); free(r2_src);
        sang_gpu_release_tex(s);
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }
    s->r1_tex_shader = sang_gpu_make_module(dev, r1_src);
    s->r2_tex_shader = sang_gpu_make_module(dev, r2_src);
    free(r1_src);
    free(r2_src);
    if (!s->r1_tex_shader || !s->r2_tex_shader) {
        sang_gpu_release_tex(s);
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }

    // Layouts de pipelines : layouts d'origine + tex_bgl en groupe supplémentaire.
    WGPUBindGroupLayout l1[2] = { s->bgl, s->tex_bgl };
    WGPUPipelineLayoutDescriptor pld1 = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld1.bindGroupLayoutCount = 2u;
    pld1.bindGroupLayouts = l1;
    s->r1_tex_pl = wgpuDeviceCreatePipelineLayout(dev, &pld1);
    WGPUBindGroupLayout l2[3] = { s->skin_bgl0, s->skin_bgl1, s->tex_bgl };
    WGPUPipelineLayoutDescriptor pld2 = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld2.bindGroupLayoutCount = 3u;
    pld2.bindGroupLayouts = l2;
    s->r2_tex_pl = wgpuDeviceCreatePipelineLayout(dev, &pld2);
    if (!s->r1_tex_pl || !s->r2_tex_pl) {
        sang_gpu_release_tex(s);
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }

    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;

    // Pipeline forward R1 texturé (même layout vertex 36 o que le forward R1).
    WGPUVertexAttribute attrs[4];
    memset(attrs, 0, sizeof(attrs));
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0u;  attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12u; attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 24u; attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Uint32;    attrs[3].offset = 32u; attrs[3].shaderLocation = 3u;
    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof(vbl));
    vbl.arrayStride = sizeof(SangGpuVertex);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.attributeCount = 4u;
    vbl.attributes = attrs;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = s->target_fmt;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag1 = WGPU_FRAGMENT_STATE_INIT;
    frag1.module = s->r1_tex_shader;
    frag1.entryPoint = (WGPUStringView){ .data = "fs_main_tex", .length = 11u };
    frag1.targetCount = 1u;
    frag1.targets = &target;
    WGPURenderPipelineDescriptor d1 = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    d1.layout = s->r1_tex_pl;
    d1.vertex.module = s->r1_tex_shader;
    d1.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    d1.vertex.bufferCount = 1u;
    d1.vertex.buffers = &vbl;
    d1.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    d1.primitive.cullMode = WGPUCullMode_None;
    d1.depthStencil = &ds;
    d1.multisample.count = 1u;
    d1.multisample.mask = 0xFFFFFFFFu;
    d1.fragment = &frag1;
    s->r1_tex_pipeline = sang_gpu_counted_pipeline(s, dev, &d1);

    // Pipeline forward R2 texturé (vertex pulling, cullMode None).
    WGPUFragmentState frag2 = WGPU_FRAGMENT_STATE_INIT;
    frag2.module = s->r2_tex_shader;
    frag2.entryPoint = (WGPUStringView){ .data = "fs_main_tex", .length = 11u };
    frag2.targetCount = 1u;
    frag2.targets = &target;
    WGPURenderPipelineDescriptor d2 = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    d2.layout = s->r2_tex_pl;
    d2.vertex.module = s->r2_tex_shader;
    d2.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    d2.vertex.bufferCount = 0u;
    d2.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    d2.primitive.cullMode = WGPUCullMode_None;
    d2.depthStencil = &ds;
    d2.multisample.count = 1u;
    d2.multisample.mask = 0xFFFFFFFFu;
    d2.fragment = &frag2;
    s->r2_tex_pipeline = sang_gpu_counted_pipeline(s, dev, &d2);
    if (!s->r1_tex_pipeline || !s->r2_tex_pipeline) {
        sang_gpu_release_tex(s);
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }

    // Bind group dummy « tout NONE » partagé (modèles/R1 sans config) :
    // mat_slots = [NONE], 8 × fallback blanc, tex_info zéroté.
    {
        WGPUBuffer sbuf = NULL, ibuf = NULL;
        s->tex_bg_dummy = sang_gpu_make_tex_bind_group(s, NULL, 0u, NULL, 0u, &sbuf, &ibuf);
        if (!s->tex_bg_dummy) { sang_gpu_release_tex(s); return 0; }
        s->dummy_mat_slots_buf = sbuf;
        s->dummy_tex_info_buf = ibuf;
    }
    s->tex_ready = 1;
    return 1;
}

// Pipelines geometry → G-buffer TEXTURÉS (créés paresseusement quand le mode
// HDR est actif ET tex_enabled, le format G-buffer n'étant connu qu'alors).
static int sang_gpu_ensure_gbuf_tex_pipelines(SangGpu *s) {
    if (s->gbuf_tex_ready) return 1;
    // N1 : sécurise tout pointeur résiduel AVANT création (l'ancien code
    // assignait directement les champs et pouvait laisser r1_gbuf_tex_pipeline
    // non NULL après un échec partiel R1 ok / R2 ko).
    if (s->r1_gbuf_tex_pipeline) { wgpuRenderPipelineRelease(s->r1_gbuf_tex_pipeline); s->r1_gbuf_tex_pipeline = NULL; }
    if (s->r2_gbuf_tex_pipeline) { wgpuRenderPipelineRelease(s->r2_gbuf_tex_pipeline); s->r2_gbuf_tex_pipeline = NULL; }
    WGPUDevice dev = s->device;
    WGPUColorTargetState gtargets[SANG_GPU_GBUF_COUNT];
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        gtargets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
        gtargets[i].format = s->gbuf_fmt;
        gtargets[i].writeMask = WGPUColorWriteMask_All;
    }
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;
    WGPUVertexAttribute attrs[4];
    memset(attrs, 0, sizeof(attrs));
    attrs[0].format = WGPUVertexFormat_Float32x3; attrs[0].offset = 0u;  attrs[0].shaderLocation = 0u;
    attrs[1].format = WGPUVertexFormat_Float32x3; attrs[1].offset = 12u; attrs[1].shaderLocation = 1u;
    attrs[2].format = WGPUVertexFormat_Float32x2; attrs[2].offset = 24u; attrs[2].shaderLocation = 2u;
    attrs[3].format = WGPUVertexFormat_Uint32;    attrs[3].offset = 32u; attrs[3].shaderLocation = 3u;
    WGPUVertexBufferLayout vbl;
    memset(&vbl, 0, sizeof(vbl));
    vbl.arrayStride = sizeof(SangGpuVertex);
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.attributeCount = 4u;
    vbl.attributes = attrs;
    WGPUFragmentState gfrag1 = WGPU_FRAGMENT_STATE_INIT;
    gfrag1.module = s->r1_tex_shader;
    gfrag1.entryPoint = (WGPUStringView){ .data = "fs_gbuffer_tex", .length = 14u };
    gfrag1.targetCount = SANG_GPU_GBUF_COUNT;
    gfrag1.targets = gtargets;
    WGPURenderPipelineDescriptor g1 = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    g1.layout = s->r1_tex_pl;
    g1.vertex.module = s->r1_tex_shader;
    g1.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    g1.vertex.bufferCount = 1u;
    g1.vertex.buffers = &vbl;
    g1.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    g1.primitive.cullMode = WGPUCullMode_None;
    g1.depthStencil = &ds;
    g1.multisample.count = 1u;
    g1.multisample.mask = 0xFFFFFFFFu;
    g1.fragment = &gfrag1;
    // N1 : création dans des LOCALES — les champs ne sont assignés qu'en
    // DOUBLE succès ; en échec, release des locales créées et champs laissés
    // NULL (jamais de leak par frame d'erreur ni de pointeur résiduel : le
    // pre-pass D1 réessaiera au frame suivant depuis un état propre).
    WGPURenderPipeline p1 = sang_gpu_counted_pipeline(s, dev, &g1);
    WGPUFragmentState gfrag2 = WGPU_FRAGMENT_STATE_INIT;
    gfrag2.module = s->r2_tex_shader;
    gfrag2.entryPoint = (WGPUStringView){ .data = "fs_gbuffer_tex", .length = 14u };
    gfrag2.targetCount = SANG_GPU_GBUF_COUNT;
    gfrag2.targets = gtargets;
    WGPURenderPipelineDescriptor g2 = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    g2.layout = s->r2_tex_pl;
    g2.vertex.module = s->r2_tex_shader;
    g2.vertex.entryPoint = (WGPUStringView){ .data = "vs_main", .length = 7u };
    g2.vertex.bufferCount = 0u;
    g2.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    g2.primitive.cullMode = WGPUCullMode_None;
    g2.depthStencil = &ds;
    g2.multisample.count = 1u;
    g2.multisample.mask = 0xFFFFFFFFu;
    g2.fragment = &gfrag2;
    WGPURenderPipeline p2 = sang_gpu_counted_pipeline(s, dev, &g2);
    if (!p1 || !p2) {
        if (p1) wgpuRenderPipelineRelease(p1);
        if (p2) wgpuRenderPipelineRelease(p2);
        s->gbuf_tex_ready = 0;
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }
    s->r1_gbuf_tex_pipeline = p1;
    s->r2_gbuf_tex_pipeline = p2;
    s->gbuf_tex_ready = 1;
    return 1;
}

// Libère tous les objets GPU R6 (idempotent). Les copies CPU des textures
// sont conservées (ré-upload possible au pre-pass suivant si ré-armé).
static void sang_gpu_release_tex(SangGpu *s) {
    for (uint64_t i = 0u; i < SANG_GPU_MAX_TEXTURES; i++) {
        SangGpuTexture *t = &s->textures[i];
        if (t->view) wgpuTextureViewRelease(t->view);
        if (t->samp) wgpuSamplerRelease(t->samp);
        if (t->tex) wgpuTextureRelease(t->tex);
        t->view = NULL;
        t->samp = NULL;
        t->tex = NULL;
        t->gpu_ready = 0;
    }
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        SangGpuModel *m = &s->models[i];
        if (m->tex_bg) wgpuBindGroupRelease(m->tex_bg);
        if (m->mat_slots_buf) wgpuBufferRelease(m->mat_slots_buf);
        if (m->tex_info_buf) wgpuBufferRelease(m->tex_info_buf);
        m->tex_bg = NULL;
        m->mat_slots_buf = NULL;
        m->tex_info_buf = NULL;
        m->tex_bg_generation = 0u;
    }
    if (s->r1_tex_bg) wgpuBindGroupRelease(s->r1_tex_bg);
    if (s->r1_mat_slots_buf) wgpuBufferRelease(s->r1_mat_slots_buf);
    if (s->r1_tex_info_buf) wgpuBufferRelease(s->r1_tex_info_buf);
    s->r1_tex_bg = NULL;
    s->r1_mat_slots_buf = NULL;
    s->r1_tex_info_buf = NULL;
    s->r1_tex_bg_cfg_version = 0u;
    s->r1_tex_bg_tex_generation = 0u;
    s->r1_tex_bg_material_count = 0u;
    if (s->tex_bg_dummy) wgpuBindGroupRelease(s->tex_bg_dummy);
    if (s->dummy_mat_slots_buf) wgpuBufferRelease(s->dummy_mat_slots_buf);
    if (s->dummy_tex_info_buf) wgpuBufferRelease(s->dummy_tex_info_buf);
    s->tex_bg_dummy = NULL;
    s->dummy_mat_slots_buf = NULL;
    s->dummy_tex_info_buf = NULL;
    if (s->white_view) wgpuTextureViewRelease(s->white_view);
    if (s->white_samp) wgpuSamplerRelease(s->white_samp);
    if (s->white_tex) wgpuTextureRelease(s->white_tex);
    s->white_view = NULL;
    s->white_samp = NULL;
    s->white_tex = NULL;
    s->white_ready = 0;
    if (s->r1_tex_pipeline) wgpuRenderPipelineRelease(s->r1_tex_pipeline);
    if (s->r2_tex_pipeline) wgpuRenderPipelineRelease(s->r2_tex_pipeline);
    if (s->r1_gbuf_tex_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_tex_pipeline);
    if (s->r2_gbuf_tex_pipeline) wgpuRenderPipelineRelease(s->r2_gbuf_tex_pipeline);
    s->r1_tex_pipeline = NULL;
    s->r2_tex_pipeline = NULL;
    s->r1_gbuf_tex_pipeline = NULL;
    s->r2_gbuf_tex_pipeline = NULL;
    s->gbuf_tex_ready = 0;
    if (s->r1_tex_pl) wgpuPipelineLayoutRelease(s->r1_tex_pl);
    if (s->r2_tex_pl) wgpuPipelineLayoutRelease(s->r2_tex_pl);
    s->r1_tex_pl = NULL;
    s->r2_tex_pl = NULL;
    if (s->r1_tex_shader) wgpuShaderModuleRelease(s->r1_tex_shader);
    if (s->r2_tex_shader) wgpuShaderModuleRelease(s->r2_tex_shader);
    s->r1_tex_shader = NULL;
    s->r2_tex_shader = NULL;
    if (s->tex_bgl) wgpuBindGroupLayoutRelease(s->tex_bgl);
    s->tex_bgl = NULL;
    s->tex_ready = 0;
}

// R8 : passe fullscreen vers une cible offscreen (SSAO / bloom pyramide).
static int sang_gpu_encode_fs_target(SangGpu *s, WGPUCommandEncoder enc, WGPURenderPipeline pipeline,
                                     WGPUBindGroup bg0, WGPUBindGroup bg1, WGPUTextureView target,
                                     int clear_white) {
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = target;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    if (clear_white) ca.clearValue = (WGPUColor){ 1.0, 1.0, 1.0, 1.0 };
    else ca.clearValue = (WGPUColor){ 0.0, 0.0, 0.0, 1.0 };
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1u;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) { s->last_error = SANG_GPU_ERR_POST; return 0; }
    wgpuRenderPassEncoderSetPipeline(rp, pipeline);
    wgpuRenderPassEncoderSetBindGroup(rp, 0u, bg0, 0u, NULL);
    wgpuRenderPassEncoderSetBindGroup(rp, 1u, bg1, 0u, NULL);
    wgpuRenderPassEncoderDraw(rp, 3u, 1u, 0u, 0u);
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    return 1;
}

// ---------------------------------------------------------------------------
// R14 : suréchantillonnage (SSAA) de la scène 3D.
// Le host appelle sang_gpu_pre_pass AVANT la passe UI sur la surface native ;
// offscreen_capture passe par la même fonction. Quand render_scale > 1, le
// wrapper rend la frame 3D dans une cible intermédiaire S× (toutes les passes
// internes suivent via les dims passées à pre_pass_impl : gbuffer, depth, hdr,
// ssao, bloom, ldr, fxaa), puis downsample dans la cible native par un
// fullscreen triangle à uv interpolée + sampler linéaire (box exact pour S=2).
// S = 1 : bypass strict, chemin d origine inchangé. UI native (dessinée par le
// host après pre_pass).
// ---------------------------------------------------------------------------
static float g_render_scale = 1.0f;
static float g_ss_last_scale = 1.0f;
static WGPUTexture g_ss_tex = NULL;
static WGPUTextureView g_ss_view = NULL;
static uint32_t g_ss_w = 0u;
static uint32_t g_ss_h = 0u;
static WGPUTextureFormat g_ss_fmt = WGPUTextureFormat_Undefined;
static WGPUShaderModule g_ss_shader = NULL;
static WGPUBindGroupLayout g_ss_bgl = NULL;
static WGPUPipelineLayout g_ss_pl = NULL;
static WGPURenderPipeline g_ss_pipeline = NULL;
static WGPURenderPipeline g_ss_pipeline_sharp = NULL;
static WGPURenderPipeline g_ss_pipeline_bicubic = NULL;
static int g_upscale_mode = 0;
static uint32_t g_ss_last_rw = 0u;
static uint32_t g_ss_last_rh = 0u;
static WGPUBindGroup g_ss_bg = NULL;
static WGPUSampler g_ss_sampler = NULL;

void sang_gpu_set_render_scale(float scale) {
    if (!isfinite(scale) || scale < 0.5f) { scale = 0.5f; }
    if (scale > 3.0f) { scale = 3.0f; }
    g_render_scale = scale;
}

float sang_gpu_get_render_scale(void) { return g_render_scale; }

void sang_gpu_set_upscale_mode(uint32_t mode) { g_upscale_mode = (mode <= 2u) ? (int)mode : 0; }
uint32_t sang_gpu_get_upscale_mode(void) { return (uint32_t)g_upscale_mode; }
uint64_t sang_gpu_internal_width(void) { return (uint64_t)g_ss_last_rw; }
uint64_t sang_gpu_internal_height(void) { return (uint64_t)g_ss_last_rh; }

float sang_gpu_last_render_scale(void) { return g_ss_last_scale; }

static const char SANG_GPU_DOWN_SAMPLE_WGSL[] =
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var src: texture_2d<f32>;\n"
    "@group(0) @binding(1) var samp: sampler;\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var o: VOut;\n"
    "    o.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    o.uv = vec2<f32>(p[vi].x * 0.5 + 0.5, 0.5 - p[vi].y * 0.5);\n"
    "    return o;\n"
    "}\n"
    "@fragment\n"
    "fn fs_downsample(@location(0) uv: vec2<f32>) -> @location(0) vec4<f32> {\n"
    "    return textureSampleLevel(src, samp, uv, 0.0);\n"
    "}\n"
    "@fragment\n"
    "fn fs_downsample_sharp(@location(0) uv: vec2<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<f32>(textureDimensions(src));\n"
    "    let tx = 1.0 / dims;\n"
    "    let c = textureSampleLevel(src, samp, uv, 0.0);\n"
    "    let n = textureSampleLevel(src, samp, uv + vec2<f32>(0.0, -tx.y), 0.0)\n"
    "        + textureSampleLevel(src, samp, uv + vec2<f32>(0.0, tx.y), 0.0)\n"
    "        + textureSampleLevel(src, samp, uv + vec2<f32>(-tx.x, 0.0), 0.0)\n"
    "        + textureSampleLevel(src, samp, uv + vec2<f32>(tx.x, 0.0), 0.0);\n"
    "    return clamp(c * 1.36 - n * 0.09, vec4<f32>(0.0), vec4<f32>(1.0));\n"
    "}\n"
    "@fragment\n"
    "fn fs_upscale_bicubic(@location(0) uv: vec2<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<f32>(textureDimensions(src));\n"
    "    let tx = 1.0 / dims;\n"
    "    let pos = uv * dims - vec2<f32>(0.5, 0.5);\n"
    "    let base = floor(pos);\n"
    "    let f = pos - base;\n"
    "    var wx = array<f32, 4>(\n"
    "        f.x * (-0.5 + f.x * (1.0 - 0.5 * f.x)),\n"
    "        f.x * f.x * (1.5 * f.x - 2.5) + 1.0,\n"
    "        f.x * (0.5 + f.x * (2.0 - 1.5 * f.x)),\n"
    "        f.x * f.x * (0.5 * f.x - 0.5));\n"
    "    var wy = array<f32, 4>(\n"
    "        f.y * (-0.5 + f.y * (1.0 - 0.5 * f.y)),\n"
    "        f.y * f.y * (1.5 * f.y - 2.5) + 1.0,\n"
    "        f.y * (0.5 + f.y * (2.0 - 1.5 * f.y)),\n"
    "        f.y * f.y * (0.5 * f.y - 0.5));\n"
    "    let lo = tx * 0.5;\n"
    "    let hi = vec2<f32>(1.0, 1.0) - tx * 0.5;\n"
    "    var acc = vec4<f32>(0.0, 0.0, 0.0, 0.0);\n"
    "    for (var j = 0; j < 4; j = j + 1) {\n"
    "        for (var i = 0; i < 4; i = i + 1) {\n"
    "            let off = vec2<f32>(f32(i) - 1.0, f32(j) - 1.0);\n"
    "            let suv = clamp((base + off + vec2<f32>(0.5, 0.5)) * tx, lo, hi);\n"
    "            acc = acc + textureSampleLevel(src, samp, suv, 0.0) * (wx[i] * wy[j]);\n"
    "        }\n"
    "    }\n"
    "    return acc;\n"
    "}\n";

static int sang_gpu_ensure_ssaa(SangGpu *s, WGPUDevice dev, uint32_t w, uint32_t h, WGPUTextureFormat fmt) {
    if (g_ss_view && g_ss_w == w && g_ss_h == h && g_ss_fmt == fmt && g_ss_pipeline && g_ss_pipeline_sharp && g_ss_pipeline_bicubic && g_ss_bg) return 1;
    if (g_ss_bg) { wgpuBindGroupRelease(g_ss_bg); g_ss_bg = NULL; }
    if (g_ss_view) { wgpuTextureViewRelease(g_ss_view); g_ss_view = NULL; }
    if (g_ss_tex) { wgpuTextureRelease(g_ss_tex); g_ss_tex = NULL; }
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.size = (WGPUExtent3D){ w, h, 1u };
    td.format = fmt;
    g_ss_tex = wgpuDeviceCreateTexture(dev, &td);
    g_ss_view = g_ss_tex ? wgpuTextureCreateView(g_ss_tex, NULL) : NULL;
    if (!g_ss_view) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    g_ss_w = w; g_ss_h = h; g_ss_fmt = fmt;
    if (!g_ss_pipeline) {
        g_ss_shader = sang_gpu_make_module(dev, SANG_GPU_DOWN_SAMPLE_WGSL);
        if (!g_ss_shader) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        WGPUBindGroupLayoutEntry le[2];
        memset(le, 0, sizeof(le));
        le[0].binding = 0u;
        le[0].visibility = WGPUShaderStage_Fragment;
        le[0].texture.sampleType = WGPUTextureSampleType_Float;
        le[0].texture.viewDimension = WGPUTextureViewDimension_2D;
        le[1].binding = 1u;
        le[1].visibility = WGPUShaderStage_Fragment;
        le[1].sampler.type = WGPUSamplerBindingType_Filtering;
        WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        bld.entryCount = 2u;
        bld.entries = le;
        g_ss_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);
        if (!g_ss_bgl) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pld.bindGroupLayoutCount = 1u;
        pld.bindGroupLayouts = &g_ss_bgl;
        g_ss_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
        if (!g_ss_pl) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        g_ss_sampler = sang_gpu_make_sampler(s, 1);
        if (!g_ss_sampler) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        g_ss_pipeline = sang_gpu_make_post_pipeline(s, g_ss_shader, g_ss_pl, "fs_downsample", fmt);
        if (!g_ss_pipeline) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        g_ss_pipeline_sharp = sang_gpu_make_post_pipeline(s, g_ss_shader, g_ss_pl, "fs_downsample_sharp", fmt);
        if (!g_ss_pipeline_sharp) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
        g_ss_pipeline_bicubic = sang_gpu_make_post_pipeline(s, g_ss_shader, g_ss_pl, "fs_upscale_bicubic", fmt);
        if (!g_ss_pipeline_bicubic) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    }
    WGPUBindGroupEntry e[2];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].textureView = g_ss_view;
    e[1].binding = 1u;
    e[1].sampler = g_ss_sampler;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = g_ss_bgl;
    bd.entryCount = 2u;
    bd.entries = e;
    g_ss_bg = wgpuDeviceCreateBindGroup(dev, &bd);
    if (!g_ss_bg) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    return 1;
}

static void sang_gpu_encode_downsample(SangGpu *s, WGPUCommandEncoder enc, WGPUTextureView target) {
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = target;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = (WGPUColor){ 0.0, 0.0, 0.0, 1.0 };
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1u;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) { s->last_error = SANG_GPU_ERR_POST; return; }
    WGPURenderPipeline up = g_ss_pipeline;
    if (g_upscale_mode == 1 && g_ss_pipeline_sharp) { up = g_ss_pipeline_sharp; }
    if (g_upscale_mode == 2 && g_ss_pipeline_bicubic) { up = g_ss_pipeline_bicubic; }
    wgpuRenderPassEncoderSetPipeline(rp, up);
    wgpuRenderPassEncoderSetBindGroup(rp, 0u, g_ss_bg, 0u, NULL);
    wgpuRenderPassEncoderDraw(rp, 3u, 1u, 0u, 0u);
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
}

static void sang_gpu_pre_pass_impl(void *ctx, void *device, void *encoder, void *target_view,
                                   uint32_t width, uint32_t height, uint32_t target_format);

static void sang_gpu_pre_pass(void *ctx, void *device, void *encoder, void *target_view,
                              uint32_t width, uint32_t height, uint32_t target_format) {
    SangGpu *s = (SangGpu *)ctx;
    float scale = g_render_scale;
    g_ss_last_scale = 1.0f;
    g_ss_last_rw = width; g_ss_last_rh = height;
    if (!s || !device || !encoder || !target_view || width == 0u || height == 0u || (scale <= 1.01f && scale >= 0.99f)) {
        sang_gpu_pre_pass_impl(ctx, device, encoder, target_view, width, height, target_format);
        return;
    }
    WGPUDevice dev = (WGPUDevice)device;
    if (!s->gpu_ready || s->device != dev || s->target_fmt != (WGPUTextureFormat)target_format) {
        (void)sang_gpu_init_gpu(s, dev, (WGPUTextureFormat)target_format);
    }
    uint32_t rw = (uint32_t)((float)width * scale + 0.5f);
    uint32_t rh = (uint32_t)((float)height * scale + 0.5f);
    if (rw == 0u) { rw = 1u; }
    if (rh == 0u) { rh = 1u; }
    g_ss_last_rw = rw; g_ss_last_rh = rh;
    if (!sang_gpu_ensure_ssaa(s, dev, rw, rh, (WGPUTextureFormat)target_format)) {
        sang_gpu_pre_pass_impl(ctx, device, encoder, target_view, width, height, target_format);
        return;
    }
    g_ss_last_scale = scale;
    sang_gpu_pre_pass_impl(ctx, device, encoder, (void *)g_ss_view, rw, rh, target_format);
    sang_gpu_encode_downsample(s, (WGPUCommandEncoder)encoder, (WGPUTextureView)target_view);
}
static void sang_gpu_pre_pass_impl(void *ctx, void *device, void *encoder, void *target_view,
                                   uint32_t width, uint32_t height, uint32_t target_format) {
    SangGpu *s = (SangGpu *)ctx;
    WGPUDevice dev = (WGPUDevice)device;
    WGPUCommandEncoder enc = (WGPUCommandEncoder)encoder;
    WGPUTextureView view = (WGPUTextureView)target_view;
    if (!s || !dev || !enc || !view || width == 0u || height == 0u) return;

    // Stats de la frame qui va être encodée.
    s->stat_draws = 0u;
    s->stat_instances = 0u;
    s->stat_indices = 0u;
    s->stat_bytes_frame = 0u;
    s->stat_shadow_draws = 0u;   // R4A : stats passe shadow SÉPARÉES
    s->stat_shadow_indices = 0u;
    // R9 : stats FX remises à zéro chaque frame (overflow cumulatif conservé).
    s->stat_fx_sprite_count = 0u;
    s->stat_fx_ribbon_count = 0u;
    s->stat_fx_ribbon_point_count = 0u;
    s->stat_fx_ribbon_segment_count = 0u;
    s->stat_fx_decal_count = 0u;
    s->stat_fx_draws = 0u;
    s->stat_fx_sprite_draws = 0u;
    s->stat_fx_ribbon_draws = 0u;
    s->stat_fx_decal_draws = 0u;
    s->stat_fx_silhouette_draws = 0u;
    s->stat_fx_cutout_active = 0u;

    if (!s->gpu_ready || s->device != dev || s->target_fmt != (WGPUTextureFormat)target_format) {
        (void)sang_gpu_init_gpu(s, dev, (WGPUTextureFormat)target_format);
    }
    if (!s->gpu_ready || !sang_gpu_ensure_depth(s, width, height) || !sang_gpu_ensure_capacity(s)) {
        // Fail-closed : au moins un clear couleur défini sous la passe UI.
        sang_gpu_encode_clear_only(s, enc, view);
        s->vert_count = 0u;
        s->index_count = 0u;
        s->mesh_count = 0u;
        return;
    }

    // ---- R9 : requêtes FX / découpe (opt-in ; aucun appel = inerte) ----
    int fx_active = (s->fx_sprites_add_count + s->fx_sprites_pre_count +
                     s->fx_rib_add_segs + s->fx_rib_pre_segs +
                     s->fx_decals_add_count + s->fx_decals_pre_count) > 0u
        || s->fx_silhouette_enabled;
    int any_model_cutout = 0;
    for (uint64_t mi = 0u; mi < SANG_GPU_MAX_MODELS; mi++) {
        if (s->models[mi].used && s->models[mi].cutout_enabled) { any_model_cutout = 1; break; }
    }
    int cutout_active = s->fx_cutout_enabled && (s->fx_cutout_mask_any || any_model_cutout);
    if ((fx_active || cutout_active) && !s->hdr_enabled) {
        // Les effets FX/cutout exigent le chemin HDR deferred (cible HDR).
        s->last_error = SANG_GPU_ERR_FX;
        sang_gpu_encode_clear_only(s, enc, view);
        s->vert_count = 0u;
        s->index_count = 0u;
        s->mesh_count = 0u;
        sang_gpu_fx_clear_staging(s);
        return;
    }

    // ---- R2 : préparatif des draws instanciés skinnés (AVANT les uploads,
    // pour conditionner les uploads R1 à une vraie soumission R1 — voir la
    // formule de stat_bytes_frame ci-dessous). ----
    int any_r2 = 0;
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        SangGpuModel *m = &s->models[i];
        m->frame_ok = 0;
        if (m->used && m->instance_count > 0u) any_r2 = 1;
    }
    if ((any_r2 || s->hdr_enabled || s->tex_enabled) && !s->skin_ready) {
        // R3A : le mode HDR arme aussit le module skin (ses pipelines geometry
        // → G-buffer en dépendent, même pour une frame 100 % R1).
        // R6 : tex_enabled arme aussi le module skin — les layouts des
        // pipelines texturés R2 référencent skin_bgl0/skin_bgl1.
        (void)sang_gpu_init_skin(s); // échec → skin_ready = 0, draws R2 sautés
    }
    int r2_active = any_r2 && s->skin_ready;
    // Un draw R1 a lieu ssi des indices sont soumis (et le pipeline R1 existe).
    int r1_draw = s->index_count > 0u && s->pipeline;

    // ---- R6 : préparatif textures (UNIQUEMENT si tex_enabled ; sinon ce
    // bloc est inerte et les chemins R1..R5 restent strictement inchangés).
    // Fail-closed explicite : si les textures sont demandées et que l'init ou
    // l'upload GPU échoue → last_error = TEX_STATE + clear + interruption,
    // JAMAIS de rendu silencieux sans textures.
    int tex_active = 0;
    WGPUBindGroup r1_tex_bg_frame = NULL;
    if (s->tex_enabled) {
        if (!s->tex_ready && !sang_gpu_init_tex(s)) {
            if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_TEX_STATE;
            sang_gpu_encode_clear_only(s, enc, view);
            s->vert_count = 0u;
            s->index_count = 0u;
            s->mesh_count = 0u;
            return;
        }
        // Objets GPU de toutes les textures vivantes (upload paresseux unique).
        for (uint64_t i = 0u; i < SANG_GPU_MAX_TEXTURES; i++) {
            SangGpuTexture *t = &s->textures[i];
            if (t->used && !t->gpu_ready && !sang_gpu_ensure_texture_gpu(s, t)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_TEX_STATE;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
        }
        tex_active = s->tex_ready;
        if (r1_draw) {
            r1_tex_bg_frame = (s->r1_mat_slots_count > 0u)
                ? sang_gpu_ensure_r1_tex_bg(s) : s->tex_bg_dummy;
            if (!r1_tex_bg_frame) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_TEX_STATE;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
        }
        // R6 D1 : activation TARDIVE / toggle OFF→ON pendant que le HDR
        // tourne. release_tex a détruit les pipelines G-buffer texturés et
        // try_init_hdr_format ne rejouera pas (hdr_ready déjà à 1) : on les
        // (re)crée ICI — gbuf_fmt est connu (hdr_ready implique
        // try_init_hdr_format réussi). Échec → TEX_STATE + clear +
        // interruption : fail-closed, JAMAIS de repli silencieux sur les
        // pipelines non texturés. (Premier frame avec les deux actifs :
        // hdr_ready = 0 ici, la création a lieu dans try_init_hdr_format.)
        if (s->hdr_enabled && s->hdr_ready && !s->gbuf_tex_ready) {
            if (!sang_gpu_ensure_gbuf_tex_pipelines(s)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_TEX_STATE;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
        }
    }

    // params.y porte le compte réel de la table matériaux pour le clamp shader R1.
    s->frame.params[1] = (float)s->material_count;
    WGPUQueue queue = s->queue;
    //
    // Formule EXACTE de stat_bytes_frame (preuve « seuls VP+instances+palettes
    // sont uploadés par frame sur le chemin R2 ») :
    //   uniforme frame (128 o)  : ssi r1_draw || r2_active (partagé R1+R2 ;
    //                             porter VP/œil/lumière/clear — nécessaire dès
    //                             qu'un shader tourne) ;
    //   R1 (matériaux 48 o/u + verts 36 o/u + indices 4 o/u) : ssi r1_draw —
    //                             AUCUN upload R1 (même pas le matériau default
    //                             de 48 o) sur une frame 100 % R2 ;
    //   R2 : palettes (64 o/matrice × palette_count) + instances (96 o/instance
    //        × instance_count par modèle) — jamais les vertices/indices de bind.
    if (r1_draw || r2_active) {
        wgpuQueueWriteBuffer(queue, s->uni_buf, 0u, &s->frame, sizeof(SangGpuFrame));
        s->stat_bytes_frame += sizeof(SangGpuFrame);
    }
    if (r1_draw) {
        if (s->material_count > 0u) {
            wgpuQueueWriteBuffer(queue, s->mat_buf, 0u, s->materials, (size_t)s->material_count * sizeof(SangGpuMaterial));
            s->stat_bytes_frame += s->material_count * sizeof(SangGpuMaterial);
        }
        if (s->vert_count > 0u) {
            wgpuQueueWriteBuffer(queue, s->vert_buf, 0u, s->verts, (size_t)s->vert_count * sizeof(SangGpuVertex));
            s->stat_bytes_frame += s->vert_count * sizeof(SangGpuVertex);
        }
        wgpuQueueWriteBuffer(queue, s->index_buf, 0u, s->indices, (size_t)s->index_count * sizeof(uint32_t));
        s->stat_bytes_frame += s->index_count * sizeof(uint32_t);
    }

    if (r2_active) {
        // Palettes de joints de la frame (staging global → buffer GPU global).
        if (s->palette_count > 0u) {
            wgpuQueueWriteBuffer(queue, s->palette_buf, 0u, s->palette_staging,
                                 (size_t)s->palette_count * 16u * sizeof(float));
            s->stat_bytes_frame += s->palette_count * 16u * sizeof(float);
        }
        for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
            SangGpuModel *m = &s->models[i];
            if (!m->used || m->instance_count == 0u) continue;
            // Upload UNIQUE des buffers du modèle au premier draw (jamais par frame).
            if (!sang_gpu_ensure_model_gpu(s, m)) continue;
            if (!sang_gpu_ensure_instance_capacity(s, m)) continue;
            // Seules les instances sont re-uploadées par frame.
            wgpuQueueWriteBuffer(queue, m->inst_buf, 0u, m->cpu_instances,
                                 (size_t)m->instance_count * sizeof(SangGpuInstance));
            s->stat_bytes_frame += m->instance_count * sizeof(SangGpuInstance);
            m->frame_ok = 1; // drawable pour cette frame
            // R6 : bind group texturé du modèle (group 2) si le modèle a une
            // config de slots. Échec (texture libérée entre-temps, etc.) →
            // frame_ok = 0 : draw sauté, last_error déjà posé — jamais de
            // texture périmée ou factice utilisée silencieusement.
            if (tex_active && m->has_tex_config) {
                if (!sang_gpu_model_tex_bind_group(s, m)) { m->frame_ok = 0; }
            }
        }
    }

    // ---- R3A : mode HDR deferred (activé uniquement par --hdr-pbr) ----
    // Geometry → G-buffer offscreen possédé par SANG (3 cibles HDR + depth),
    // puis passe deferred lighting/tonemap → target host, AVANT la passe UI
    // (qui charge par-dessus). Le headless screenshot utilise ce même chemin.
    if (s->hdr_enabled) {
        if (!s->hdr_ready && !sang_gpu_init_hdr(s)) {
            // Fail-closed explicite : clear couleur sous la passe UI.
            sang_gpu_encode_clear_only(s, enc, view);
            s->vert_count = 0u;
            s->index_count = 0u;
            s->mesh_count = 0u;
            return;
        }
        if (!sang_gpu_ensure_gbuf(s, width, height)) {
            sang_gpu_encode_clear_only(s, enc, view);
            s->vert_count = 0u;
            s->index_count = 0u;
            s->mesh_count = 0u;
            return;
        }
        // R6 D1 : défense en profondeur au moment du draw deferred — si les
        // textures sont actives et que les pipelines G-buffer texturés
        // manquent encore, échec EXPLICITE au lieu du repli silencieux sur
        // les pipelines non texturés (use_tex1/use_tex2 plus bas).
        if (tex_active && !s->gbuf_tex_ready) {
            if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_TEX_STATE;
            sang_gpu_encode_clear_only(s, enc, view);
            s->vert_count = 0u;
            s->index_count = 0u;
            s->mesh_count = 0u;
            return;
        }
        // ---- R7/R8 : préparation des options (toutes OFF par défaut) ----
        // Si tous les flags sont nuls, ce bloc est inerte et les pipelines
        // R3A/R5 d'origine restent utilisés (non-régression byte-à-byte).
        uint32_t env_flags = s->env_active_flags;
        uint32_t post_flags = s->post.flags;
        int debug_final = (s->deferred.params[2] == 0.0f);
        int ssao_run = ((post_flags & SANG_GPU_POST_FLAG_SSAO) != 0u) && debug_final;
        int fxaa_run = ((post_flags & SANG_GPU_POST_FLAG_FXAA) != 0u) && debug_final;
        int post_visual = ((post_flags & (SANG_GPU_POST_FLAG_GRADE | SANG_GPU_POST_FLAG_DITHER)) != 0u) && debug_final;
        int bloom_on_final = s->bloom_enabled && debug_final;
        int bloom_classic = bloom_on_final && (s->bloom_quality == SANG_GPU_BLOOM_QUALITY_CLASSIC);
        int bloom_pyr = bloom_on_final && (s->bloom_quality == SANG_GPU_BLOOM_QUALITY_PYRAMID);
        int need_ext_composite = bloom_pyr || post_visual || fxaa_run || (bloom_classic && (post_visual || fxaa_run));
        int r8_active = ssao_run || need_ext_composite;
        int detail_geo = (env_flags & (uint32_t)(SANG_GPU_ENV_FLAG_DETAIL | SANG_GPU_ENV_FLAG_WET)) != 0u;
        int env_any = env_flags != 0u;
        int ext_lighting = env_any || ssao_run;
        if ((ext_lighting || cutout_active) && !s->env_gpu_ready) {
            if (!sang_gpu_init_env(s)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_ENV;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
        }
        if (detail_geo && tex_active && !s->r1_gbuf_detail_tex_pipeline) {
            if (!sang_gpu_ensure_detail_tex_pipeline(s)) {
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
        }
        if (r8_active) {
            if (!s->post_ready && !sang_gpu_init_post(s)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_POST;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            if (bloom_pyr && !s->bloom_pyr_ready && !sang_gpu_init_bloom_pyr(s)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_BLOOM;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            if (!sang_gpu_ensure_post_tex(s, width, height)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_POST;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
        }
        if (ext_lighting || cutout_active) {
            WGPUTextureView ao_view = ssao_run ? s->ssao_blur_view : s->ao_dummy_view;
            if (!sang_gpu_ensure_env_bg(s, ao_view)) {
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
        }
        if (cutout_active) {
            if (!s->cutout_gpu_ready && !sang_gpu_init_cutout(s)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_FX;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            if (tex_active && !s->r1_gbuf_cutout_tex_pipeline) {
                s->last_error = SANG_GPU_ERR_FX;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            s->stat_fx_cutout_active = 1u;
        }

        // ---- R4A review : validation shadow AVANT les uploads ----
        // Dummy UNIQUEMENT quand les ombres sont OFF (enabled = 0 →
        // visibility 1.0, R3A préservé bit-à-bit). Si l'utilisateur DEMANDE
        // les ombres et que le caster est absent/non directionnel ou que la
        // création échoue : last_error EXPLICITE + fail-closed VISIBLE (clear
        // comme les erreurs HDR) — jamais de rendu silencieux sans ombre.
        int shadow_active = 0;
        if (s->shadow_enabled) {
            int caster_ok = s->shadow_caster < s->light_count
                && s->lights[s->shadow_caster].params[0] == 1.0f;
            if (!caster_ok) {
                s->last_error = SANG_GPU_ERR_SHADOW;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            if (!s->shadow_ready || s->shadow_tex_size != (uint32_t)s->shadow_size) {
                (void)sang_gpu_init_shadow(s);
            }
            if (!s->shadow_ready) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_SHADOW;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            shadow_active = 1;
        }
        WGPUBindGroup shadow_bg2 = shadow_active ? s->shadow_bg_deferred : s->shadow_bg_dummy;

        // Uniform deferred de la frame : params persistants (inv_view_proj,
        // exposition, ambient, debug) + clear_color/eye recopiés de la frame +
        // dimensions courantes + light_count. Formule bytes_frame étendue :
        // + sizeof(SangGpuDeferred) + light_count × sizeof(SangGpuLight)
        // UNIQUEMENT quand le mode HDR est actif (chemins existants inchangés).
        memcpy(s->deferred.clear_color, s->frame.clear_color, 4u * sizeof(float));
        memcpy(s->deferred.eye, s->frame.eye, 3u * sizeof(float));
        s->deferred.params[3] = (float)s->light_count;
        s->deferred.params2[0] = (float)width;
        s->deferred.params2[1] = (float)height;
        sang_gpu_apply_vol_uniform(s); // R21 : parametres volume persists
        wgpuQueueWriteBuffer(queue, s->deferred_uni_buf, 0u, &s->deferred, sizeof(SangGpuDeferred));
        s->stat_bytes_frame += sizeof(SangGpuDeferred);
        if (s->light_count > 0u) {
            wgpuQueueWriteBuffer(queue, s->lights_buf, 0u, s->lights,
                                 (size_t)s->light_count * sizeof(SangGpuLight));
            s->stat_bytes_frame += s->light_count * sizeof(SangGpuLight);
        }
        // R7/R8 : uniformes étendus, UNIQUEMENT quand une option correspondante
        // est active (chemins off strictement inchangés).
        if (ext_lighting || cutout_active) {
            SangGpuEnv envu = s->env;
            envu.flags[0] = (uint32_t)s->env_active_flags |
                            (ssao_run ? (uint32_t)SANG_GPU_ENV_FLAG_SSAO : 0u);
            wgpuQueueWriteBuffer(queue, s->env_uni_buf, 0u, &envu, sizeof(SangGpuEnv));
            s->stat_bytes_frame += sizeof(SangGpuEnv);
        }
        if (cutout_active) {
            SangGpuCutoutParams cp;
            memset(&cp, 0, sizeof(cp));
            for (int i = 0; i < 3; i++) cp.focus[i] = s->fx_cutout_focus[i];
            cp.focus[3] = 1.0f;
            cp.params[0] = s->fx_cutout_radius_px;
            cp.params[1] = s->fx_cutout_softness_px;
            cp.params[2] = (float)width;
            cp.params[3] = (float)height;
            cp.params2[0] = 1.0f;
            memcpy(cp.mask, s->fx_cutout_mask, sizeof(cp.mask));
            wgpuQueueWriteBuffer(queue, s->cutout_uni_buf, 0u, &cp, sizeof(SangGpuCutoutParams));
            s->stat_bytes_frame += sizeof(SangGpuCutoutParams);
        }
        if (s->xray_enabled && s->xray_uni_buf) {
            float xp[12];
            memset(xp, 0, sizeof(xp));
            memcpy(xp, s->xray_color, 3u * sizeof(float));
            xp[3] = 1.0f;
            memcpy(xp + 4, s->xray_params, 4u * sizeof(float));
            xp[8] = (float)width;
            xp[9] = (float)height;
            xp[10] = 2.0f;
            wgpuQueueWriteBuffer(queue, s->xray_uni_buf, 0u, xp, sizeof(xp));
            s->stat_bytes_frame += sizeof(xp);
        }
        if (ssao_run) {
            uint32_t hw = width / 2u; if (hw == 0u) hw = 1u;
            uint32_t hh = height / 2u; if (hh == 0u) hh = 1u;
            SangGpuSsaoFrame sf;
            memset(&sf, 0, sizeof(sf));
            memcpy(sf.view_proj, s->frame.view_proj, 16u * sizeof(float));
            memcpy(sf.inv_view_proj, s->deferred.inv_view_proj, 16u * sizeof(float));
            sf.params[0] = s->post.ssao_radius;
            sf.params[1] = s->post.ssao_bias;
            sf.params[2] = s->post.ssao_intensity;
            sf.params[3] = s->deferred.params2[2]; // near
            sf.params2[0] = s->deferred.params2[3]; // far
            sf.params2[1] = s->post.ssao_ortho ? 1.0f : 0.0f;
            sf.params2[2] = (float)width;
            sf.params2[3] = (float)height;
            sf.params3[0] = (float)hw;
            sf.params3[1] = (float)hh;
            wgpuQueueWriteBuffer(queue, s->ssao_uni_buf, 0u, &sf, sizeof(SangGpuSsaoFrame));
            s->stat_bytes_frame += sizeof(SangGpuSsaoFrame);
        }
        if (need_ext_composite) {
            SangGpuPostFrame pf;
            memset(&pf, 0, sizeof(pf));
            int grade_on = ((post_flags & SANG_GPU_POST_FLAG_GRADE) != 0u) && debug_final;
            int dither_on = ((post_flags & SANG_GPU_POST_FLAG_DITHER) != 0u) && debug_final;
            pf.params[0] = s->post.grade_contrast;
            pf.params[1] = s->post.grade_saturation;
            pf.params[2] = s->post.grade_vignette;
            pf.params[3] = dither_on ? 1.0f : 0.0f;
            for (int i = 0; i < 3; i++) {
                pf.shadows_tint[i] = s->post.shadows_tint[i];
                pf.highlights_tint[i] = s->post.highlights_tint[i];
            }
            pf.shadows_tint[3] = grade_on ? 1.0f : 0.0f;
            pf.bloom[0] = s->bloom.params[2];
            pf.bloom[1] = s->bloom.params2[0];
            pf.bloom[2] = s->bloom.params2[1];
            pf.bloom[3] = bloom_pyr ? 2.0f : (bloom_classic ? 1.0f : 0.0f);
            pf.fxaa[0] = s->post.fxaa_threshold;
            pf.fxaa[1] = s->post.fxaa_subpix;
            pf.fxaa[2] = fxaa_run ? 1.0f : 0.0f;
            pf.dither[0] = s->post.dither_strength;
            pf.dims[0] = (float)width;
            pf.dims[1] = (float)height;
            pf.dims[2] = 1.0f / (float)width;
            pf.dims[3] = 1.0f / (float)height;
            wgpuQueueWriteBuffer(queue, s->post_frame_buf, 0u, &pf, sizeof(SangGpuPostFrame));
            s->stat_bytes_frame += sizeof(SangGpuPostFrame);
        }

        // ---- R4B : timestamps GPU à la demande ----
        // Init paresseuse si demandés. Échec → last_error=TIMING (fail
        // explicite détecté par l'appelant via gpu_last_error/timing_info) ;
        // PAS de clear ici (les timings sont du debug, pas du rendu) — on
        // continue simplement SANS writes. Le viewer sort en erreur si
        // --gpu-timings est demandé et que ready=0 / last_error=TIMING.
#if SANG_GPU_HAS_WGPU
        if (s->timing_enabled && !s->timing_ready && s->timing_supported) {
            (void)sang_gpu_init_timing(s);
        }
        int timing_on = s->timing_enabled && s->timing_ready;
        // write 0 : début du pre-pass 3D (avant la passe shadow).
        if (timing_on) wgpuCommandEncoderWriteTimestamp(enc, s->timing_query_set, 0u);
#endif

        // ---- R4A : passe shadow depth-only AVANT la geometry G-buffer ----
        // shadow_active/shadow_bg2 validés plus haut (échec explicite si
        // ombres demandées et caster invalide). La shadow map n'est PAS
        // recréée au resize écran : init_shadow ne tourne que à la première
        // frame active ou si la TAILLE de config change.
        if (shadow_active && (r1_draw || r2_active)) {
            // Uniforme frame shadow (view_proj = light_vp dans le slot 0) +
            // params shadow. Formule bytes_frame étendue R4A :
            // + sizeof(SangGpuFrame) + sizeof(SangGpuShadow) UNIQUEMENT les
            // frames avec shadow actif ET géométrie soumise (documenté).
            SangGpuFrame shadow_frame;
            memset(&shadow_frame, 0, sizeof(shadow_frame));
            memcpy(shadow_frame.view_proj, s->shadow.light_vp, 16u * sizeof(float));
            wgpuQueueWriteBuffer(queue, s->shadow_uni_buf, 0u, &shadow_frame, sizeof(SangGpuFrame));
            s->stat_bytes_frame += sizeof(SangGpuFrame);
            s->shadow.params[2] = 1.0f / (float)s->shadow_tex_size; // texel_size
            s->shadow.params[3] = 1.0f;                             // enabled
            s->shadow.params2[2] = (float)s->shadow_caster;
            s->shadow.params2[3] = (float)s->shadow_tex_size;
            wgpuQueueWriteBuffer(queue, s->shadow_params_buf, 0u, &s->shadow, sizeof(SangGpuShadow));
            s->stat_bytes_frame += sizeof(SangGpuShadow);

            // Passe depth-only → shadow map : AUCUNE cible couleur, depth
            // clear 1.0 (far) + store. Mêmes géométries que la passe couleur.
            WGPURenderPassDepthStencilAttachment sda = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            sda.view = s->shadow_view;
            sda.depthLoadOp = WGPULoadOp_Clear;
            sda.depthStoreOp = WGPUStoreOp_Store;
            sda.depthClearValue = 1.0f;
            sda.depthReadOnly = WGPU_FALSE;
            WGPURenderPassDescriptor srpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            srpd.colorAttachmentCount = 0u;
            srpd.depthStencilAttachment = &sda;
            WGPURenderPassEncoder srp = wgpuCommandEncoderBeginRenderPass(enc, &srpd);
            if (!srp) {
                s->last_error = SANG_GPU_ERR_GPU_INIT;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            if (r1_draw && s->shadow_pipeline_r1 && s->shadow_bg_r1) {
                wgpuRenderPassEncoderSetPipeline(srp, s->shadow_pipeline_r1);
                wgpuRenderPassEncoderSetBindGroup(srp, 0u, s->shadow_bg_r1, 0u, NULL);
                wgpuRenderPassEncoderSetVertexBuffer(srp, 0u, s->vert_buf, 0u, (uint64_t)s->vert_count * sizeof(SangGpuVertex));
                wgpuRenderPassEncoderSetIndexBuffer(srp, s->index_buf, WGPUIndexFormat_Uint32, 0u, (uint64_t)s->index_count * sizeof(uint32_t));
                wgpuRenderPassEncoderDrawIndexed(srp, (uint32_t)s->index_count, 1u, 0u, 0, 0u);
                s->stat_shadow_draws += 1u;
                s->stat_shadow_indices += s->index_count;
            }
            if (r2_active && s->shadow_pipeline_r2 && s->shadow_bg_skin0) {
                for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
                    SangGpuModel *m = &s->models[i];
                    if (!m->used || !m->frame_ok || !m->gpu_ready || !m->bg) continue;
                    wgpuRenderPassEncoderSetPipeline(srp, s->shadow_pipeline_r2);
                    wgpuRenderPassEncoderSetBindGroup(srp, 0u, s->shadow_bg_skin0, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(srp, 1u, m->bg, 0u, NULL);
                    wgpuRenderPassEncoderSetIndexBuffer(srp, m->index_buf, WGPUIndexFormat_Uint32, 0u,
                                                        m->index_count * sizeof(uint32_t));
                    wgpuRenderPassEncoderDrawIndexed(srp, (uint32_t)m->index_count, (uint32_t)m->instance_count, 0u, 0, 0u);
                    s->stat_shadow_draws += 1u;
                    s->stat_shadow_indices += m->index_count * m->instance_count;
                }
            }
            wgpuRenderPassEncoderEnd(srp);
            wgpuRenderPassEncoderRelease(srp);
        }
#if SANG_GPU_HAS_WGPU
        // write 1 : après la passe shadow (0 ns si shadow inactif — t0/t1
        // encadrent le bloc shadow qu'il ait tourné ou non).
        if (timing_on) wgpuCommandEncoderWriteTimestamp(enc, s->timing_query_set, 1u);
#endif

        // Passe geometry → G-buffer : 3 cibles couleur clearées à 0 + depth 1.0.
        WGPURenderPassColorAttachment gca[SANG_GPU_GBUF_COUNT];
        for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
            gca[i] = (WGPURenderPassColorAttachment)WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            gca[i].view = s->gbuf_view[i];
            gca[i].loadOp = WGPULoadOp_Clear;
            gca[i].storeOp = WGPUStoreOp_Store;
            gca[i].clearValue = (WGPUColor){ 0.0, 0.0, 0.0, 0.0 };
        }
        WGPURenderPassDepthStencilAttachment gda = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        gda.view = s->depth_view;
        gda.depthLoadOp = WGPULoadOp_Clear;
        gda.depthStoreOp = WGPUStoreOp_Store;
        gda.depthClearValue = 1.0f;
        gda.depthReadOnly = WGPU_FALSE;
        WGPURenderPassDescriptor grpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        grpd.colorAttachmentCount = SANG_GPU_GBUF_COUNT;
        grpd.colorAttachments = gca;
        grpd.depthStencilAttachment = &gda;
        WGPURenderPassEncoder grp = wgpuCommandEncoderBeginRenderPass(enc, &grpd);
        if (!grp) {
            s->last_error = SANG_GPU_ERR_GPU_INIT;
            sang_gpu_encode_clear_only(s, enc, view);
            s->vert_count = 0u;
            s->index_count = 0u;
            s->mesh_count = 0u;
            return;
        }
        // R1 : un draw indexé fusionné via le pipeline G-buffer (mêmes buffers
        // et bind groups que le forward — seuls pipeline et cibles changent).
        if (r1_draw && s->r1_gbuf_pipeline) {
            if (cutout_active && s->r1_gbuf_cutout_pipeline && s->env_bg && s->cutout_bg) {
                // R9 : géométrie statique R1 avec découpe d'occlusion opt-in
                // par matériau (tramage ordonné Bayer 4x4 dans le FS).
                if (tex_active && s->r1_gbuf_cutout_tex_pipeline) {
                    wgpuRenderPassEncoderSetPipeline(grp, s->r1_gbuf_cutout_tex_pipeline);
                    wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->bind_group, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(grp, 1u, r1_tex_bg_frame, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(grp, 2u, s->env_bg, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(grp, 3u, s->cutout_bg, 0u, NULL);
                } else if (!tex_active) {
                    wgpuRenderPassEncoderSetPipeline(grp, s->r1_gbuf_cutout_pipeline);
                    wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->bind_group, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(grp, 1u, s->env_bg, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(grp, 2u, s->cutout_bg, 0u, NULL);
                } else {
                    s->last_error = SANG_GPU_ERR_FX;
                    wgpuRenderPassEncoderEnd(grp);
                    wgpuRenderPassEncoderRelease(grp);
                    sang_gpu_encode_clear_only(s, enc, view);
                    s->vert_count = 0u;
                    s->index_count = 0u;
                    s->mesh_count = 0u;
                    return;
                }
                wgpuRenderPassEncoderSetVertexBuffer(grp, 0u, s->vert_buf, 0u, (uint64_t)s->vert_count * sizeof(SangGpuVertex));
                wgpuRenderPassEncoderSetIndexBuffer(grp, s->index_buf, WGPUIndexFormat_Uint32, 0u, (uint64_t)s->index_count * sizeof(uint32_t));
                wgpuRenderPassEncoderDrawIndexed(grp, (uint32_t)s->index_count, 1u, 0u, 0, 0u);
                s->stat_draws += 1u;
                s->stat_indices += s->index_count;
            } else if (detail_geo && s->r1_gbuf_detail_pipeline && s->env_bg) {
                // R7 : détail procédural + wetness dans le G-buffer R1 seulement
                // (jamais sur les meshes skinnés R2). Pipeline et module séparés.
                if (tex_active && s->r1_gbuf_detail_tex_pipeline) {
                    wgpuRenderPassEncoderSetPipeline(grp, s->r1_gbuf_detail_tex_pipeline);
                    wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->bind_group, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(grp, 1u, r1_tex_bg_frame, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(grp, 2u, s->env_bg, 0u, NULL);
                } else if (!tex_active) {
                    wgpuRenderPassEncoderSetPipeline(grp, s->r1_gbuf_detail_pipeline);
                    wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->bind_group, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(grp, 1u, s->env_bg, 0u, NULL);
                } else {
                    // textures actives sans pipeline texturé : fail-closed explicite
                    s->last_error = SANG_GPU_ERR_ENV;
                    wgpuRenderPassEncoderEnd(grp);
                    wgpuRenderPassEncoderRelease(grp);
                    sang_gpu_encode_clear_only(s, enc, view);
                    s->vert_count = 0u;
                    s->index_count = 0u;
                    s->mesh_count = 0u;
                    return;
                }
                wgpuRenderPassEncoderSetVertexBuffer(grp, 0u, s->vert_buf, 0u, (uint64_t)s->vert_count * sizeof(SangGpuVertex));
                wgpuRenderPassEncoderSetIndexBuffer(grp, s->index_buf, WGPUIndexFormat_Uint32, 0u, (uint64_t)s->index_count * sizeof(uint32_t));
                wgpuRenderPassEncoderDrawIndexed(grp, (uint32_t)s->index_count, 1u, 0u, 0, 0u);
                s->stat_draws += 1u;
                s->stat_indices += s->index_count;
            } else {
                // R6 : pipeline G-buffer texturé si textures actives (le bind
                // group 1 n'est lié que dans CE cas — cohérent avec le layout).
                int use_tex1 = tex_active && s->r1_gbuf_tex_pipeline;
                wgpuRenderPassEncoderSetPipeline(grp, use_tex1 ? s->r1_gbuf_tex_pipeline : s->r1_gbuf_pipeline);
                wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->bind_group, 0u, NULL);
                if (use_tex1) wgpuRenderPassEncoderSetBindGroup(grp, 1u, r1_tex_bg_frame, 0u, NULL);
                wgpuRenderPassEncoderSetVertexBuffer(grp, 0u, s->vert_buf, 0u, (uint64_t)s->vert_count * sizeof(SangGpuVertex));
                wgpuRenderPassEncoderSetIndexBuffer(grp, s->index_buf, WGPUIndexFormat_Uint32, 0u, (uint64_t)s->index_count * sizeof(uint32_t));
                wgpuRenderPassEncoderDrawIndexed(grp, (uint32_t)s->index_count, 1u, 0u, 0, 0u);
                s->stat_draws += 1u;
                s->stat_indices += s->index_count;
            }
        }
        // R2 : UN draw indexé instancié par type de modèle via le pipeline
        // G-buffer skin (même VS skinning, entrée fs_gbuffer).
        if (r2_active && s->r2_gbuf_pipeline) {
            for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
                SangGpuModel *m = &s->models[i];
                if (!m->used || !m->frame_ok || !m->gpu_ready || !m->bg) continue;
                // R6 : pipeline G-buffer texturé + group 2 (bind group du
                // modèle s'il a une config, dummy « tout NONE » sinon).
                int use_tex2 = tex_active && s->r2_gbuf_tex_pipeline;
                int use_cut2 = cutout_active && m->cutout_enabled && s->r2_gbuf_cutout_pipeline;
                wgpuRenderPassEncoderSetPipeline(grp, use_cut2 ? s->r2_gbuf_cutout_pipeline
                    : (use_tex2 ? s->r2_gbuf_tex_pipeline : s->r2_gbuf_pipeline));
                wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->skin_frame_bg, 0u, NULL);
                wgpuRenderPassEncoderSetBindGroup(grp, 1u, m->bg, 0u, NULL);
                if (use_cut2) {
                    wgpuRenderPassEncoderSetBindGroup(grp, 2u, s->cutout_bg, 0u, NULL);
                } else if (use_tex2) {
                    wgpuRenderPassEncoderSetBindGroup(grp, 2u,
                        m->has_tex_config ? m->tex_bg : s->tex_bg_dummy, 0u, NULL);
                }
                wgpuRenderPassEncoderSetIndexBuffer(grp, m->index_buf, WGPUIndexFormat_Uint32, 0u,
                                                    m->index_count * sizeof(uint32_t));
                wgpuRenderPassEncoderDrawIndexed(grp, (uint32_t)m->index_count, (uint32_t)m->instance_count, 0u, 0, 0u);
                s->stat_draws += 1u;
                s->stat_instances += m->instance_count;
                s->stat_indices += m->index_count * m->instance_count;
            }
        }
        // XRAY : seconde passe des modèles instanciés, profondeur inversée.
        // Le FS ne dessine que les instances en mode fx 7 (opacité fx0.y) et
        // seulement leurs fragments cachés ; fusion additive sur g2 seul.
        if (s->xray_enabled && s->r2_gbuf_xray_pipeline && s->xray_bg && s->skin_frame_bg) {
            for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
                SangGpuModel *m = &s->models[i];
                if (!m->used || !m->frame_ok || !m->gpu_ready || !m->bg || m->instance_count == 0u || !m->has_xray) continue;
                wgpuRenderPassEncoderSetPipeline(grp, s->r2_gbuf_xray_pipeline);
                wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->skin_frame_bg, 0u, NULL);
                wgpuRenderPassEncoderSetBindGroup(grp, 1u, m->bg, 0u, NULL);
                wgpuRenderPassEncoderSetBindGroup(grp, 2u, s->xray_bg, 0u, NULL);
                wgpuRenderPassEncoderSetIndexBuffer(grp, m->index_buf, WGPUIndexFormat_Uint32, 0u,
                                                    m->index_count * sizeof(uint32_t));
                wgpuRenderPassEncoderDrawIndexed(grp, (uint32_t)m->index_count, (uint32_t)m->instance_count, 0u, 0, 0u);
                s->stat_draws += 1u;
            }
        }
        wgpuRenderPassEncoderEnd(grp);
        wgpuRenderPassEncoderRelease(grp);
#if SANG_GPU_HAS_WGPU
        if (timing_on) wgpuCommandEncoderWriteTimestamp(enc, s->timing_query_set, 2u); // après G-buffer
#endif

        // ---- R8 : SSAO demi-résolution (uniquement vue FINALE) ----
        // 2 passes offscreen AVANT le lighting : brut 12 échantillons spirale
        // (monde, ortho/perspective explicite) puis flou bilatéral 3×3.
        if (ssao_run) {
            if (!sang_gpu_encode_fs_target(s, enc, s->ssao_pipeline, s->ssao_bg0, s->ssao_src_bg, s->ssao_raw_view, 1) ||
                !sang_gpu_encode_fs_target(s, enc, s->ssao_blur_pipeline, s->ssao_bg0, s->ssao_blur_bg, s->ssao_blur_view, 1)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_POST;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            s->stat_draws += 2u;
        }

        // Passe LIGHTING → hdr_color offscreen : fullscreen triangle, lighting
        // PBR + émissif HDR, sortie LINÉAIRE HDR SANS exposition ni tonemap
        // (review orchestrateur : image HDR persistée pour le lot glow).
        WGPURenderPassColorAttachment lca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        lca.view = s->hdr_color_view;
        lca.loadOp = WGPULoadOp_Clear;
        lca.storeOp = WGPUStoreOp_Store;
        lca.clearValue = (WGPUColor){
            s->frame.clear_color[0], s->frame.clear_color[1],
            s->frame.clear_color[2], s->frame.clear_color[3]
        };
        WGPURenderPassDescriptor lrpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        lrpd.colorAttachmentCount = 1u;
        lrpd.colorAttachments = &lca;
        WGPURenderPassEncoder lrp = wgpuCommandEncoderBeginRenderPass(enc, &lrpd);
        if (!lrp) {
            s->last_error = SANG_GPU_ERR_GPU_INIT;
            sang_gpu_encode_clear_only(s, enc, view);
            s->vert_count = 0u;
            s->index_count = 0u;
            s->mesh_count = 0u;
            return;
        }
        if (ext_lighting && s->lighting_ext_pipeline && s->env_bg) {
            // R7 : lighting étendu (IBL analytique, vue directionnelle, fog, AO).
            wgpuRenderPassEncoderSetPipeline(lrp, s->lighting_ext_pipeline);
            wgpuRenderPassEncoderSetBindGroup(lrp, 0u, s->deferred_bg0, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(lrp, 1u, s->deferred_bg1, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(lrp, 2u, shadow_bg2, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(lrp, 3u, s->env_bg, 0u, NULL);
        } else {
            wgpuRenderPassEncoderSetPipeline(lrp, s->deferred_pipeline);
            wgpuRenderPassEncoderSetBindGroup(lrp, 0u, s->deferred_bg0, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(lrp, 1u, s->deferred_bg1, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(lrp, 2u, shadow_bg2, 0u, NULL); // R4A
        }
        wgpuRenderPassEncoderDraw(lrp, 3u, 1u, 0u, 0u);
        wgpuRenderPassEncoderEnd(lrp);
        wgpuRenderPassEncoderRelease(lrp);
        s->stat_draws += 1u; // passe lighting (fullscreen)
#if SANG_GPU_HAS_WGPU
        if (timing_on) wgpuCommandEncoderWriteTimestamp(enc, s->timing_query_set, 3u); // après lighting
#endif

        // ---- R9 : passe FX transparente dans hdr_color (APRÈS lighting, AVANT bloom) ----
        if (fx_active) {
            if (!s->fx_gpu_ready && !sang_gpu_init_fx(s)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_FX;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u; s->index_count = 0u; s->mesh_count = 0u;
                sang_gpu_fx_clear_staging(s);
                return;
            }
            if (!sang_gpu_ensure_fx_bg(s)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_FX;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u; s->index_count = 0u; s->mesh_count = 0u;
                sang_gpu_fx_clear_staging(s);
                return;
            }
            SangGpuFxFrame fxf;
            memset(&fxf, 0, sizeof(fxf));
            memcpy(fxf.view_proj, s->frame.view_proj, 16u * sizeof(float));
            memcpy(fxf.eye, s->frame.eye, 3u * sizeof(float));
            for (int i = 0; i < 3; i++) {
                fxf.view_dir[i] = s->fx_view_dir[i];
                fxf.sil_pos[i] = s->fx_sil_pos[i];
                fxf.sil_color[i] = s->fx_sil_color[i];
            }
            fxf.view_dir[3] = s->fx_ortho ? 1.0f : 0.0f;
            fxf.params[0] = s->fx_near;
            fxf.params[1] = s->fx_far;
            fxf.params[2] = s->fx_soft_distance;
            fxf.params[3] = s->fx_decal_offset;
            fxf.params2[0] = (float)width;
            fxf.params2[1] = (float)height;
            fxf.params2[2] = (float)s->fx_xray;
            fxf.sil_pos[3] = s->fx_sil_hw;
            fxf.sil_params[0] = s->fx_sil_hh;
            fxf.sil_params[1] = s->fx_sil_alpha;
            fxf.sil_params[2] = s->fx_silhouette_enabled ? 1.0f : 0.0f;
            wgpuQueueWriteBuffer(queue, s->fx_frame_buf, 0u, &fxf, sizeof(SangGpuFxFrame));
            s->stat_bytes_frame += sizeof(SangGpuFxFrame);
            if (s->fx_sprites_add_count > 0u) {
                wgpuQueueWriteBuffer(queue, s->fx_sprites_add_buf, 0u, s->fx_sprites_add, (size_t)s->fx_sprites_add_count * sizeof(SangGpuFxSprite));
                s->stat_bytes_frame += s->fx_sprites_add_count * sizeof(SangGpuFxSprite);
            }
            if (s->fx_sprites_pre_count > 0u) {
                wgpuQueueWriteBuffer(queue, s->fx_sprites_pre_buf, 0u, s->fx_sprites_pre, (size_t)s->fx_sprites_pre_count * sizeof(SangGpuFxSprite));
                s->stat_bytes_frame += s->fx_sprites_pre_count * sizeof(SangGpuFxSprite);
            }
            if (s->fx_rib_add_segs > 0u) {
                wgpuQueueWriteBuffer(queue, s->fx_ribbons_add_buf, 0u, s->fx_ribbons_add, (size_t)s->fx_rib_add_segs * sizeof(SangGpuFxRibbonSeg));
                s->stat_bytes_frame += s->fx_rib_add_segs * sizeof(SangGpuFxRibbonSeg);
            }
            if (s->fx_rib_pre_segs > 0u) {
                wgpuQueueWriteBuffer(queue, s->fx_ribbons_pre_buf, 0u, s->fx_ribbons_pre, (size_t)s->fx_rib_pre_segs * sizeof(SangGpuFxRibbonSeg));
                s->stat_bytes_frame += s->fx_rib_pre_segs * sizeof(SangGpuFxRibbonSeg);
            }
            if (s->fx_decals_add_count > 0u) {
                wgpuQueueWriteBuffer(queue, s->fx_decals_add_buf, 0u, s->fx_decals_add, (size_t)s->fx_decals_add_count * sizeof(SangGpuFxDecal));
                s->stat_bytes_frame += s->fx_decals_add_count * sizeof(SangGpuFxDecal);
            }
            if (s->fx_decals_pre_count > 0u) {
                wgpuQueueWriteBuffer(queue, s->fx_decals_pre_buf, 0u, s->fx_decals_pre, (size_t)s->fx_decals_pre_count * sizeof(SangGpuFxDecal));
                s->stat_bytes_frame += s->fx_decals_pre_count * sizeof(SangGpuFxDecal);
            }
            WGPURenderPassColorAttachment fxca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            fxca.view = s->hdr_color_view;
            fxca.loadOp = WGPULoadOp_Load;
            fxca.storeOp = WGPUStoreOp_Store;
            fxca.clearValue = (WGPUColor){ 0.0, 0.0, 0.0, 1.0 };
            WGPURenderPassDescriptor fxrpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            fxrpd.colorAttachmentCount = 1u;
            fxrpd.colorAttachments = &fxca;
            WGPURenderPassEncoder fxrp = wgpuCommandEncoderBeginRenderPass(enc, &fxrpd);
            if (!fxrp) {
                s->last_error = SANG_GPU_ERR_FX;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u; s->index_count = 0u; s->mesh_count = 0u;
                sang_gpu_fx_clear_staging(s);
                return;
            }
            wgpuRenderPassEncoderSetBindGroup(fxrp, 0u, s->fx_bg, 0u, NULL);
            uint64_t fx_draws = 0u, spr_draws = 0u, rib_draws = 0u, dec_draws = 0u, sil_draws = 0u;
            // Prémultiplié d'abord (alpha over), puis additif par-dessus.
            if (s->fx_decals_pre_count > 0u) {
                wgpuRenderPassEncoderSetPipeline(fxrp, s->fx_decal_pre_pipeline);
                wgpuRenderPassEncoderDraw(fxrp, 6u, (uint32_t)s->fx_decals_pre_count, 0u, 0u);
                dec_draws += 1u; fx_draws += 1u;
            }
            if (s->fx_rib_pre_segs > 0u) {
                wgpuRenderPassEncoderSetPipeline(fxrp, s->fx_ribbon_pre_pipeline);
                wgpuRenderPassEncoderDraw(fxrp, 6u, (uint32_t)s->fx_rib_pre_segs, 0u, 0u);
                rib_draws += 1u; fx_draws += 1u;
            }
            if (s->fx_sprites_pre_count > 0u) {
                wgpuRenderPassEncoderSetPipeline(fxrp, s->fx_sprite_pre_pipeline);
                wgpuRenderPassEncoderDraw(fxrp, 6u, (uint32_t)s->fx_sprites_pre_count, 0u, 0u);
                spr_draws += 1u; fx_draws += 1u;
            }
            if (s->fx_decals_add_count > 0u) {
                wgpuRenderPassEncoderSetPipeline(fxrp, s->fx_decal_add_pipeline);
                wgpuRenderPassEncoderDraw(fxrp, 6u, (uint32_t)s->fx_decals_add_count, 0u, 0u);
                dec_draws += 1u; fx_draws += 1u;
            }
            if (s->fx_rib_add_segs > 0u) {
                wgpuRenderPassEncoderSetPipeline(fxrp, s->fx_ribbon_add_pipeline);
                wgpuRenderPassEncoderDraw(fxrp, 6u, (uint32_t)s->fx_rib_add_segs, 0u, 0u);
                rib_draws += 1u; fx_draws += 1u;
            }
            if (s->fx_sprites_add_count > 0u) {
                wgpuRenderPassEncoderSetPipeline(fxrp, s->fx_sprite_add_pipeline);
                wgpuRenderPassEncoderDraw(fxrp, 6u, (uint32_t)s->fx_sprites_add_count, 0u, 0u);
                spr_draws += 1u; fx_draws += 1u;
            }
            if (s->fx_silhouette_enabled) {
                wgpuRenderPassEncoderSetPipeline(fxrp, s->fx_silhouette_pipeline);
                wgpuRenderPassEncoderDraw(fxrp, 6u, 1u, 0u, 0u);
                sil_draws += 1u; fx_draws += 1u;
            }
            wgpuRenderPassEncoderEnd(fxrp);
            wgpuRenderPassEncoderRelease(fxrp);
            s->stat_draws += fx_draws;
            s->stat_fx_draws = fx_draws;
            s->stat_fx_sprite_draws = spr_draws;
            s->stat_fx_ribbon_draws = rib_draws;
            s->stat_fx_decal_draws = dec_draws;
            s->stat_fx_silhouette_draws = sil_draws;
            s->stat_fx_sprite_count = s->fx_sprites_add_count + s->fx_sprites_pre_count;
            s->stat_fx_ribbon_count = s->fx_rib_add_ribbons + s->fx_rib_pre_ribbons;
            s->stat_fx_ribbon_point_count = s->fx_rib_add_points + s->fx_rib_pre_points;
            s->stat_fx_ribbon_segment_count = s->fx_rib_add_segs + s->fx_rib_pre_segs;
            s->stat_fx_decal_count = s->fx_decals_add_count + s->fx_decals_pre_count;
        }

        // ---- R5 : bloom HDR (UNIQUEMENT si activé ET vue debug FINAL) ----
        // Chaîne : bright (seuil soft-knee sur hdr_color) → flou séparable
        // demi-résolution (H puis V) → downsample box 2×2 → flou quart (H puis
        // V) → le composite+glow additionne les DEUX échelles AVANT
        // exposition/tonemap. 6 passes fullscreen + 1 uniforme de 64 octets
        // uploadé UNE fois (les queue writes sont ordonnés avant la soumission,
        // jamais entre passes). Les vues debug bypassent le bloom (comme le
        // tonemap) : pipeline composite R3A d'origine conservé dans ce cas.
        // Côté timestamps R4B, le temps GPU du bloom tombe dans le segment
        // « après lighting → après composite » (writes 3→4, inchangés).
        int bloom_active = 0;
        if (bloom_classic) {
            if (!s->bloom_ready && !sang_gpu_init_bloom(s)) {
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            if (!sang_gpu_ensure_bloom(s, width, height)) {
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            // Uniforme de frame bloom : config stagée + dimensions courantes
            // (dimensions bornées à >= 1, identiques à ensure_bloom).
            SangGpuBloomFrame bf;
            memset(&bf, 0, sizeof(bf));
            uint32_t bhw = width / 2u; if (bhw == 0u) bhw = 1u;
            uint32_t bhh = height / 2u; if (bhh == 0u) bhh = 1u;
            uint32_t bqw = width / 4u; if (bqw == 0u) bqw = 1u;
            uint32_t bqh = height / 4u; if (bqh == 0u) bqh = 1u;
            bf.params[0] = s->bloom.params[0];
            bf.params[1] = s->bloom.params[1];
            bf.params[2] = s->bloom.params[2];
            bf.params[3] = 1.0f; // enabled
            bf.params2[0] = s->bloom.params2[0];
            bf.params2[1] = s->bloom.params2[1];
            bf.params2[2] = (float)width;
            bf.params2[3] = (float)height;
            bf.params3[0] = (float)bhw;
            bf.params3[1] = (float)bhh;
            bf.params3[2] = (float)bqw;
            bf.params3[3] = (float)bqh;
            bf.params4[0] = s->bloom.params2[2]; // rayon demi (texels)
            bf.params4[1] = s->bloom.params2[3]; // rayon quart (texels)
            wgpuQueueWriteBuffer(queue, s->bloom_frame_buf, 0u, &bf, sizeof(SangGpuBloomFrame));
            s->stat_bytes_frame += sizeof(SangGpuBloomFrame);
            // 6 passes offscreen (draws comptés comme les passes lighting et
            // composite : fullscreen triangles du pre-pass 3D).
            if (!sang_gpu_encode_bloom_pass(s, enc, s->bloom_bright_pipeline, s->bloom_bg_bright, s->bloom_view[0]) ||
                !sang_gpu_encode_bloom_pass(s, enc, s->bloom_blur_h_half_pipeline, s->bloom_bg_blur_h0, s->bloom_view[1]) ||
                !sang_gpu_encode_bloom_pass(s, enc, s->bloom_blur_v_half_pipeline, s->bloom_bg_blur_v0, s->bloom_view[0]) ||
                !sang_gpu_encode_bloom_pass(s, enc, s->bloom_downsample_pipeline, s->bloom_bg_downsample, s->bloom_view[2]) ||
                !sang_gpu_encode_bloom_pass(s, enc, s->bloom_blur_h_quarter_pipeline, s->bloom_bg_blur_h1, s->bloom_view[3]) ||
                !sang_gpu_encode_bloom_pass(s, enc, s->bloom_blur_v_quarter_pipeline, s->bloom_bg_blur_v1, s->bloom_view[2])) {
                s->last_error = SANG_GPU_ERR_BLOOM;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            s->stat_draws += 6u;
            bloom_active = 1;
        } else if (bloom_pyr) {
            // ---- R8 : bloom pyramide 5 niveaux ----
            // prefilter/downsample 13 taps (sampler linéaire) → upsample tent
            // 3×3 additif ; 9 passes fullscreen, uniforme 16 o unique.
            if (!s->bloom_pyr_ready && !sang_gpu_init_bloom_pyr(s)) {
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            if (!sang_gpu_ensure_bloom_pyr(s, width, height)) {
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            SangGpuBloomPyrFrame bpf;
            memset(&bpf, 0, sizeof(bpf));
            bpf.params[0] = s->bloom.params[0];
            bpf.params[1] = s->bloom.params[1];
            bpf.params[2] = s->bloom_pyr_radius;
            wgpuQueueWriteBuffer(queue, s->bloom_pyr_uni_buf, 0u, &bpf, sizeof(SangGpuBloomPyrFrame));
            s->stat_bytes_frame += sizeof(SangGpuBloomPyrFrame);
            int pyr_ok = sang_gpu_encode_fs_target(s, enc, s->bloom_pyr_prefilter_pipeline, s->bloom_pyr_bg0,
                                                   s->bloom_pyr_bg_prefilter, s->bloom_pyr_view[0], 0);
            for (uint32_t k = 0u; pyr_ok && k < SANG_GPU_BLOOM_PYR_UPS; k++) {
                pyr_ok = sang_gpu_encode_fs_target(s, enc, s->bloom_pyr_down_pipeline, s->bloom_pyr_bg0,
                                                   s->bloom_pyr_bg_down[k], s->bloom_pyr_view[k + 1u], 0);
            }
            for (int k = (int)SANG_GPU_BLOOM_PYR_UPS - 1; pyr_ok && k >= 0; k--) {
                pyr_ok = sang_gpu_encode_fs_target(s, enc, s->bloom_pyr_up_pipeline, s->bloom_pyr_bg0,
                                                   s->bloom_pyr_bg_up[(uint32_t)k], s->bloom_up_view[(uint32_t)k], 0);
            }
            if (!pyr_ok) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_BLOOM;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            s->stat_draws += 9u;
        }

        // ---- R8 : composite étendu + FXAA optionnel (pipeline/module SÉPARÉS) ----
        if (need_ext_composite) {
            WGPUTextureView comp_target = fxaa_run ? s->ldr_view : view;
            WGPUTextureView bo_a = s->gbuf_view[0];
            WGPUTextureView bo_b = s->gbuf_view[0];
            if (bloom_pyr) {
                bo_a = s->bloom_up_view[0];
                bo_b = bo_a;
            } else if (bloom_classic && s->bloom_ready) {
                bo_a = s->bloom_view[0];
                bo_b = s->bloom_view[2];
            }
            if (!sang_gpu_ensure_post_ext_bg(s, bo_a, bo_b)) {
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            WGPURenderPassColorAttachment eca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            eca.view = comp_target;
            eca.loadOp = WGPULoadOp_Clear;
            eca.storeOp = WGPUStoreOp_Store;
            eca.clearValue = (WGPUColor){
                s->frame.clear_color[0], s->frame.clear_color[1],
                s->frame.clear_color[2], s->frame.clear_color[3]
            };
            WGPURenderPassDescriptor erpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            erpd.colorAttachmentCount = 1u;
            erpd.colorAttachments = &eca;
            WGPURenderPassEncoder erp = wgpuCommandEncoderBeginRenderPass(enc, &erpd);
            if (!erp) {
                s->last_error = SANG_GPU_ERR_POST;
                sang_gpu_encode_clear_only(s, enc, view);
                s->vert_count = 0u;
                s->index_count = 0u;
                s->mesh_count = 0u;
                return;
            }
            wgpuRenderPassEncoderSetPipeline(erp, s->composite_ext_pipeline);
            wgpuRenderPassEncoderSetBindGroup(erp, 0u, s->composite_bg0, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(erp, 1u, s->composite_bg1, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(erp, 2u, shadow_bg2, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(erp, 3u, s->post_ext_bg, 0u, NULL);
            wgpuRenderPassEncoderDraw(erp, 3u, 1u, 0u, 0u);
            wgpuRenderPassEncoderEnd(erp);
            wgpuRenderPassEncoderRelease(erp);
            s->stat_draws += 1u;
            if (fxaa_run) {
                if (!sang_gpu_ensure_fxaa_bg(s)) {
                    sang_gpu_encode_clear_only(s, enc, view);
                    s->vert_count = 0u;
                    s->index_count = 0u;
                    s->mesh_count = 0u;
                    return;
                }
                WGPURenderPassColorAttachment fca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
                fca.view = view;
                fca.loadOp = WGPULoadOp_Clear;
                fca.storeOp = WGPUStoreOp_Store;
                fca.clearValue = (WGPUColor){ 0.0, 0.0, 0.0, 1.0 };
                WGPURenderPassDescriptor frpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
                frpd.colorAttachmentCount = 1u;
                frpd.colorAttachments = &fca;
                WGPURenderPassEncoder frp = wgpuCommandEncoderBeginRenderPass(enc, &frpd);
                if (!frp) {
                    s->last_error = SANG_GPU_ERR_POST;
                    sang_gpu_encode_clear_only(s, enc, view);
                    s->vert_count = 0u;
                    s->index_count = 0u;
                    s->mesh_count = 0u;
                    return;
                }
                wgpuRenderPassEncoderSetPipeline(frp, s->fxaa_pipeline);
                wgpuRenderPassEncoderSetBindGroup(frp, 0u, s->fxaa_bg0, 0u, NULL);
                wgpuRenderPassEncoderSetBindGroup(frp, 1u, s->fxaa_bg1, 0u, NULL);
                wgpuRenderPassEncoderDraw(frp, 3u, 1u, 0u, 0u);
                wgpuRenderPassEncoderEnd(frp);
                wgpuRenderPassEncoderRelease(frp);
                s->stat_draws += 1u;
            }
        } else {
        // Passe COMPOSITE → target host : fullscreen triangle, lit hdr_color,
        // applique exposition + tonemap ACES, sortie linéaire (la vue sRGB du
        // host encode une seule fois). Les vues debug bypassent le tonemap.
        WGPURenderPassColorAttachment dca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        dca.view = view;
        dca.loadOp = WGPULoadOp_Clear;
        dca.storeOp = WGPUStoreOp_Store;
        dca.clearValue = (WGPUColor){
            s->frame.clear_color[0], s->frame.clear_color[1],
            s->frame.clear_color[2], s->frame.clear_color[3]
        };
        WGPURenderPassDescriptor drpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        drpd.colorAttachmentCount = 1u;
        drpd.colorAttachments = &dca;
        WGPURenderPassEncoder drp = wgpuCommandEncoderBeginRenderPass(enc, &drpd);
        if (!drp) {
            s->last_error = SANG_GPU_ERR_GPU_INIT;
            s->vert_count = 0u;
            s->index_count = 0u;
            s->mesh_count = 0u;
            return;
        }
        // R5 : bloom actif → pipeline composite+glow (module SÉPARÉ, group 2 =
        // uniforme bloom + les deux échelles floutées ; les groupes 0/1 sont
        // les bind groups composite R3A réutilisés). Bloom off → pipeline
        // composite R3A D'ORIGINE avec ses bind groups d'origine : les
        // commandes encodées sont strictement identiques (non-régression
        // byte-à-byte prouvée par SHA-256 dans scripts/verify).
        if (bloom_active) {
            wgpuRenderPassEncoderSetPipeline(drp, s->bloom_composite_pipeline);
            wgpuRenderPassEncoderSetBindGroup(drp, 0u, s->composite_bg0, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(drp, 1u, s->composite_bg1, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(drp, 2u, s->bloom_bg_composite, 0u, NULL);
        } else {
            wgpuRenderPassEncoderSetPipeline(drp, s->composite_pipeline);
            wgpuRenderPassEncoderSetBindGroup(drp, 0u, s->composite_bg0, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(drp, 1u, s->composite_bg1, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(drp, 2u, shadow_bg2, 0u, NULL); // R4A
        }
        wgpuRenderPassEncoderDraw(drp, 3u, 1u, 0u, 0u);
        wgpuRenderPassEncoderEnd(drp);
        wgpuRenderPassEncoderRelease(drp);
        s->stat_draws += 1u; // passe composite (fullscreen)
        } // fin else composite R3A/R5
#if SANG_GPU_HAS_WGPU
        // write 4 : après le composite (fin du pre-pass 3D) + resolve dans le
        // MÊME encoder — les ticks sont résolus dans timing_resolve_buf à la
        // soumission. Le pass UI/present qui suit n'est PAS mesuré.
        if (timing_on) {
            wgpuCommandEncoderWriteTimestamp(enc, s->timing_query_set, 4u);
            wgpuCommandEncoderResolveQuerySet(enc, s->timing_query_set, 0u, SANG_GPU_TIMING_QUERIES,
                                              s->timing_resolve_buf, 0u);
        }
#endif
        s->frames_rendered += 1u;

        // Soumission R1 consommée ; instances R2 persistent (begin_frame).
        s->vert_count = 0u;
        s->index_count = 0u;
        s->mesh_count = 0u;
        sang_gpu_fx_clear_staging(s);
        return;
    }

    // La passe 3D possède le clear : couleur (linéaire, la target sRGB encode) et
    // depth à 1.0 (far). Le clipping near/far est fait par le rasterizer sur les
    // positions clip produites par les vertex shaders (w inclus).
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = (WGPUColor){
        s->frame.clear_color[0], s->frame.clear_color[1],
        s->frame.clear_color[2], s->frame.clear_color[3]
    };
    WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    da.view = s->depth_view;
    da.depthLoadOp = WGPULoadOp_Clear;
    da.depthStoreOp = WGPUStoreOp_Store;
    da.depthClearValue = 1.0f;
    da.depthReadOnly = WGPU_FALSE;
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1u;
    rpd.colorAttachments = &ca;
    rpd.depthStencilAttachment = &da;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) { s->last_error = SANG_GPU_ERR_GPU_INIT; return; }
    // R1 : un draw indexé fusionné pour tous les meshes soumis.
    if (r1_draw) {
        // R6 : pipeline forward texturé si textures actives (group 1 lié
        // uniquement dans ce cas).
        int use_tex1 = tex_active && s->r1_tex_pipeline;
        wgpuRenderPassEncoderSetPipeline(rp, use_tex1 ? s->r1_tex_pipeline : s->pipeline);
        wgpuRenderPassEncoderSetBindGroup(rp, 0u, s->bind_group, 0u, NULL);
        if (use_tex1) wgpuRenderPassEncoderSetBindGroup(rp, 1u, r1_tex_bg_frame, 0u, NULL);
        wgpuRenderPassEncoderSetVertexBuffer(rp, 0u, s->vert_buf, 0u, (uint64_t)s->vert_count * sizeof(SangGpuVertex));
        wgpuRenderPassEncoderSetIndexBuffer(rp, s->index_buf, WGPUIndexFormat_Uint32, 0u, (uint64_t)s->index_count * sizeof(uint32_t));
        wgpuRenderPassEncoderDrawIndexed(rp, (uint32_t)s->index_count, 1u, 0u, 0, 0u);
        s->stat_draws += 1u;
        s->stat_indices += s->index_count;
    }
    // R2 : UN draw indexé instancié par type de modèle (toutes ses instances,
    // transforms/tints/poses différents, dans le même draw). frame_ok garantit
    // que le préparatif (buffers + upload instances) a réussi pour CETTE frame.
    if (r2_active && s->skin_pipeline) {
        for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
            SangGpuModel *m = &s->models[i];
            if (!m->used || !m->frame_ok || !m->gpu_ready || !m->bg) continue;
            // R6 : pipeline forward texturé + group 2 (config modèle ou dummy).
            int use_tex2 = tex_active && s->r2_tex_pipeline;
            wgpuRenderPassEncoderSetPipeline(rp, use_tex2 ? s->r2_tex_pipeline : s->skin_pipeline);
            wgpuRenderPassEncoderSetBindGroup(rp, 0u, s->skin_frame_bg, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(rp, 1u, m->bg, 0u, NULL);
            if (use_tex2) {
                wgpuRenderPassEncoderSetBindGroup(rp, 2u,
                    m->has_tex_config ? m->tex_bg : s->tex_bg_dummy, 0u, NULL);
            }
            wgpuRenderPassEncoderSetIndexBuffer(rp, m->index_buf, WGPUIndexFormat_Uint32, 0u,
                                                m->index_count * sizeof(uint32_t));
            wgpuRenderPassEncoderDrawIndexed(rp, (uint32_t)m->index_count, (uint32_t)m->instance_count, 0u, 0, 0u);
            s->stat_draws += 1u;
            s->stat_instances += m->instance_count;
            s->stat_indices += m->index_count * m->instance_count;
        }
    }
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    s->frames_rendered += 1u;

    // La soumission R1 est consommée par la passe. Les instances R2 persistent
    // jusqu'au prochain begin_frame (voir sang_gpu_begin_frame).
    s->vert_count = 0u;
    s->index_count = 0u;
    s->mesh_count = 0u;
}


// ---------------------------------------------------------------------------
// R10 — capture hors écran d'une frame stagée (portrait HUD mis en cache).
// Réutilise le MÊME pre-pass HDR/deferred que le rendu présenté, dans une
// texture temporaire au format de la target host, puis copie/readback CPU.
// Synchrone et à la demande (jamais par frame) ; le prochain present
// redimensionne le G-buffer à la taille réelle. frames_rendered n'est pas
// incrémenté (seules les frames présentées comptent).
// ---------------------------------------------------------------------------
uint64_t sang_gpu_offscreen_capture(uint64_t w, uint64_t h, uint8_t *out, uint64_t out_cap) {
    SangGpu *s = &g_sang;
    if (!out || w == 0uLL || h == 0uLL || w > 4096uLL || h > 4096uLL) {
        s->last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    if (w > (UINT64_MAX / 4uLL) / h) { s->last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    const uint64_t tight = w * h * 4uLL;
    if (out_cap < tight) { s->last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    if (!s->gpu_ready || !s->device || !s->queue || !s->target_fmt) {
        s->last_error = SANG_GPU_ERR_OFFSCREEN;
        return 0uLL;
    }
    WGPUDevice dev = s->device;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    td.dimension = WGPUTextureDimension_2D;
    td.size = (WGPUExtent3D){ (uint32_t)w, (uint32_t)h, 1u };
    td.format = s->target_fmt;
    td.mipLevelCount = 1u;
    td.sampleCount = 1u;
    WGPUTexture tex = wgpuDeviceCreateTexture(dev, &td);
    if (!tex) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0uLL; }
    WGPUTextureView view = wgpuTextureCreateView(tex, NULL);
    if (!view) { wgpuTextureRelease(tex); s->last_error = SANG_GPU_ERR_GPU_INIT; return 0uLL; }
    WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dev, &ed);
    if (!enc) {
        wgpuTextureViewRelease(view); wgpuTextureRelease(tex);
        s->last_error = SANG_GPU_ERR_GPU_INIT; return 0uLL;
    }
    const uint32_t bpr = (uint32_t)(((w * 4uLL) + 255uLL) & ~255uLL);
    const uint64_t total = (uint64_t)bpr * h;
    WGPUBuffer rb = sang_gpu_make_buffer(dev, WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead, total);
    if (!rb) {
        wgpuCommandEncoderRelease(enc);
        wgpuTextureViewRelease(view); wgpuTextureRelease(tex);
        s->last_error = SANG_GPU_ERR_GPU_INIT; return 0uLL;
    }
    const uint64_t saved_frames = s->frames_rendered;
    s->last_error = SANG_GPU_ERR_NONE;
    sang_gpu_pre_pass(s, dev, enc, view, (uint32_t)w, (uint32_t)h, (uint32_t)s->target_fmt);
    s->frames_rendered = saved_frames;
    if (s->last_error != SANG_GPU_ERR_NONE) {
        wgpuBufferRelease(rb);
        wgpuCommandEncoderRelease(enc);
        wgpuTextureViewRelease(view); wgpuTextureRelease(tex);
        return 0uLL;
    }
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = tex;
    WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = rb;
    dst.layout.bytesPerRow = bpr;
    dst.layout.rowsPerImage = (uint32_t)h;
    WGPUExtent3D ext = { (uint32_t)w, (uint32_t)h, 1u };
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &ext);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    if (!cb) {
        wgpuBufferRelease(rb);
        wgpuTextureViewRelease(view); wgpuTextureRelease(tex);
        s->last_error = SANG_GPU_ERR_OFFSCREEN; return 0uLL;
    }
    wgpuQueueSubmit(s->queue, 1u, &cb);
    wgpuCommandBufferRelease(cb);
    SangMapWait *wait = NULL;
    const uint8_t *data = sang_gpu_map_read(dev, rb, total, &wait);
    if (!data || !wait) {
        if (wait) sang_map_wait_release(wait);
        wgpuTextureViewRelease(view); wgpuTextureRelease(tex);
        s->last_error = SANG_GPU_ERR_OFFSCREEN; return 0uLL;
    }
    const int bgra = (s->target_fmt == WGPUTextureFormat_BGRA8UnormSrgb ||
                      s->target_fmt == WGPUTextureFormat_BGRA8Unorm);
    for (uint64_t y = 0u; y < h; y++) {
        const uint8_t *srow = data + y * (uint64_t)bpr;
        uint8_t *drow = out + y * (w * 4uLL);
        if (bgra) {
            for (uint64_t x = 0u; x < w; x++) {
                drow[x * 4u + 0u] = srow[x * 4u + 2u];
                drow[x * 4u + 1u] = srow[x * 4u + 1u];
                drow[x * 4u + 2u] = srow[x * 4u + 0u];
                drow[x * 4u + 3u] = 255u;
            }
        } else {
            for (uint64_t x = 0u; x < w; x++) {
                drow[x * 4u + 0u] = srow[x * 4u + 0u];
                drow[x * 4u + 1u] = srow[x * 4u + 1u];
                drow[x * 4u + 2u] = srow[x * 4u + 2u];
                drow[x * 4u + 3u] = 255u;
            }
        }
    }
    sang_map_wait_release(wait);
    wgpuTextureViewRelease(view);
    wgpuTextureRelease(tex);
    return 1uLL;
}

uint64_t sang_gpu_pipelines_created(void) {
    return g_sang.pipelines_created;
}

// Préchauffage : force la création de tous les pipelines paresseux (hdr, env,
// tex, shadow, compute, fx, cutout, post, bloom, gbuf texturé) pour qu aucun
// ne soit créé au premier usage en jeu. Best-effort : chaque init est gardée
// par son drapeau ready, last_error est préservé, et les inits dont l état
// n est pas prêt (formats, dimensions) resteront à leur chemin paresseux.
uint64_t sang_gpu_prewarm(void) {
    if (!g_sang.gpu_ready) return 0uLL;
    uint64_t saved_error = g_sang.last_error;
    uint64_t ok = 0uLL;
    if (!g_sang.hdr_ready) ok |= (uint64_t)sang_gpu_init_hdr(&g_sang);
    if (!g_sang.env_gpu_ready) ok |= (uint64_t)sang_gpu_init_env(&g_sang);
    if (!g_sang.tex_ready) ok |= (uint64_t)sang_gpu_init_tex(&g_sang);
    if (!g_sang.shadow_ready) ok |= (uint64_t)sang_gpu_init_shadow(&g_sang);
    if (!g_sang.compute_ready) ok |= (uint64_t)sang_gpu_init_compute(&g_sang);
    if (!g_sang.fx_gpu_ready) ok |= (uint64_t)sang_gpu_init_fx(&g_sang);
    if (!g_sang.cutout_gpu_ready) ok |= (uint64_t)sang_gpu_init_cutout(&g_sang);
    if (!g_sang.post_ready) ok |= (uint64_t)sang_gpu_init_post(&g_sang);
    if (!g_sang.bloom_ready) ok |= (uint64_t)sang_gpu_init_bloom(&g_sang);
    if (!g_sang.bloom_pyr_ready) ok |= (uint64_t)sang_gpu_init_bloom_pyr(&g_sang);
    if (!g_sang.gbuf_tex_ready) ok |= (uint64_t)sang_gpu_ensure_gbuf_tex_pipelines(&g_sang);
    g_sang.last_error = saved_error;
    return ok;
}
// ---------------------------------------------------------------------------
// R21 : volume de lumiere bakee — remplace la carte 2D (qui ignorait hauteur
// et orientation : facades et toits ne recevaient rien). 2 textures tableau
// 2D 128x128 x 12 couches RGBA16F (3,1 Mo au total) :
//   vol_w : RGBA = poids scalaire de chacun des 4 groupes de lampes ;
//   vol_d : RGB = direction dominante (x0.5+0.5), A = poids total.
// Bake : une passe fullscreen par couche (12 submits, un write uniform par
// couche AVANT chaque submit), MRT 2 cibles, occlusion ray-box contre les AABB
// du decor fournies par l application. Echantillonnage deferred : 2 samples
// tableau + lerp manuel entre couches (trilineaire), decalage le long de la
// normale contre les fuites (vol_inv.w).
// ---------------------------------------------------------------------------

static const char SANG_GPU_VOL_BAKE_WGSL[] =
    "struct VolParams {\n"
    "    origin: vec4<f32>,\n"
    "    inv_size: vec4<f32>,\n"
    "    counts: vec4<f32>,\n"
    "};\n"
    "struct Light {\n"
    "    pos_range: vec4<f32>,\n"
    "    dir_cone: vec4<f32>,\n"
    "    color_intensity: vec4<f32>,\n"
    "    params: vec4<f32>,\n"
    "};\n"
    "struct Box {\n"
    "    bmin: vec4<f32>,\n"
    "    bmax: vec4<f32>,\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> vp: VolParams;\n"
    "@group(0) @binding(1) var<storage, read> lights: array<Light>;\n"
    "@group(0) @binding(2) var<storage, read> boxes: array<Box>;\n"
    "struct VOut {\n"
    "    @builtin(position) pos: vec4<f32>,\n"
    "};\n"
    "@vertex\n"
    "fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> VOut {\n"
    "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
    "    var out: VOut;\n"
    "    out.pos = vec4<f32>(p[vi], 0.0, 1.0);\n"
    "    return out;\n"
    "}\n"
    "fn ray_box(o: vec3<f32>, d: vec3<f32>, tmax: f32, bmin: vec3<f32>, bmax: vec3<f32>) -> bool {\n"
    "    var t0 = 0.0;\n"
    "    var t1 = tmax;\n"
    "    if (abs(d.x) < 0.00001) {\n"
    "        if (o.x < bmin.x || o.x > bmax.x) { return false; }\n"
    "    } else {\n"
    "        let iv = 1.0 / d.x;\n"
    "        var ta = (bmin.x - o.x) * iv;\n"
    "        var tb = (bmax.x - o.x) * iv;\n"
    "        if (ta > tb) { let tmp = ta; ta = tb; tb = tmp; }\n"
    "        t0 = max(t0, ta);\n"
    "        t1 = min(t1, tb);\n"
    "        if (t0 > t1) { return false; }\n"
    "    }\n"
    "    if (abs(d.y) < 0.00001) {\n"
    "        if (o.y < bmin.y || o.y > bmax.y) { return false; }\n"
    "    } else {\n"
    "        let iv = 1.0 / d.y;\n"
    "        var ta = (bmin.y - o.y) * iv;\n"
    "        var tb = (bmax.y - o.y) * iv;\n"
    "        if (ta > tb) { let tmp = ta; ta = tb; tb = tmp; }\n"
    "        t0 = max(t0, ta);\n"
    "        t1 = min(t1, tb);\n"
    "        if (t0 > t1) { return false; }\n"
    "    }\n"
    "    if (abs(d.z) < 0.00001) {\n"
    "        if (o.z < bmin.z || o.z > bmax.z) { return false; }\n"
    "    } else {\n"
    "        let iv = 1.0 / d.z;\n"
    "        var ta = (bmin.z - o.z) * iv;\n"
    "        var tb = (bmax.z - o.z) * iv;\n"
    "        if (ta > tb) { let tmp = ta; ta = tb; tb = tmp; }\n"
    "        t0 = max(t0, ta);\n"
    "        t1 = min(t1, tb);\n"
    "        if (t0 > t1) { return false; }\n"
    "    }\n"
    "    return true;\n"
    "}\n"
    "struct VolOut {\n"
    "    @location(0) w: vec4<f32>,\n"
    "    @location(1) d: vec4<f32>,\n"
    "};\n"
    "@fragment\n"
    "fn fs_vol_bake(@builtin(position) fc: vec4<f32>) -> VolOut {\n"
    "    let uv = fc.xy / vp.counts.zw;\n"
    "    let wp = vec3<f32>(vp.origin.x + uv.x / vp.inv_size.x, vp.origin.y, vp.origin.z + uv.y / vp.inv_size.z);\n"
    "    var w = vec4<f32>(0.0, 0.0, 0.0, 0.0);\n"
    "    var dacc = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = u32(vp.counts.x);\n"
    "    let nb = u32(vp.counts.y);\n"
    "    for (var i = 0u; i < nl; i = i + 1u) {\n"
    "        let L = lights[i];\n"
    "        if (L.params.x != 0.0) { continue; }\n"
    "        if (L.params.z < 0.5) { continue; }\n"
    "        let to_l = L.pos_range.xyz - wp;\n"
    "        let dist = length(to_l);\n"
    "        let range = L.pos_range.w;\n"
    "        if (range > 0.0 && dist >= range) { continue; }\n"
    "        let dd = max(dist, 0.0001);\n"
    "        var att = 1.0 / (dd * dd);\n"
    "        if (range > 0.0) {\n"
    "            let r = dd / range;\n"
    "            let r2 = r * r;\n"
    "            let t = clamp(1.0 - r2 * r2, 0.0, 1.0);\n"
    "            att = att * t * t;\n"
    "        }\n"
    "        let dirl = to_l / dd;\n"
    "        var vis = true;\n"
    "        for (var b = 0u; b < nb; b = b + 1u) {\n"
    "            let B = boxes[b];\n"
    "            let bc = (B.bmin.xyz + B.bmax.xyz) * 0.5;\n"
    "            let rc = length(bc - wp);\n"
    "            let br = length(B.bmax.xyz - B.bmin.xyz);\n"
    "            if (rc > dd + br) { continue; }\n"
    "            if (ray_box(wp, dirl, dd, B.bmin.xyz, B.bmax.xyz)) { vis = false; break; }\n"
    "        }\n"
    "        if (!vis) { continue; }\n"
    "        let e = att * L.color_intensity.a;\n"
    "        let g = u32(L.params.w);\n"
    "        if (g == 0u) { w.x = w.x + e; }\n"
    "        else if (g == 1u) { w.y = w.y + e; }\n"
    "        else if (g == 2u) { w.z = w.z + e; }\n"
    "        else { w.w = w.w + e; }\n"
    "        dacc = dacc + dirl * e;\n"
    "    }\n"
    "    let cap = vp.inv_size.w;\n"
    "    w = min(w, vec4<f32>(cap, cap, cap, cap));\n"
    "    var dout = vec3<f32>(0.0, 1.0, 0.0);\n"
    "    let dl = length(dacc);\n"
    "    if (dl > 0.00001) { dout = dacc / dl; }\n"
    "    var o: VolOut;\n"
    "    o.w = w;\n"
    "    o.d = vec4<f32>(dout * 0.5 + vec3<f32>(0.5, 0.5, 0.5), w.x + w.y + w.z + w.w);\n"
    "    return o;\n"
    "}\n";

static int sang_gpu_ensure_vol(SangGpu *s) {
    if (s->vol_pipeline && s->vol_bg && s->vol_w_view && s->vol_d_view && s->vol_sampler && s->vol_uni_buf && s->vol_lights_buf && s->vol_boxes_buf) return 1;
    WGPUDevice dev = s->device;
    if (!dev) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
    if (!s->vol_w_view) {
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc;
        td.size = (WGPUExtent3D){ SANG_GPU_VOL_RES, SANG_GPU_VOL_RES, SANG_GPU_VOL_LAYERS };
        td.format = WGPUTextureFormat_RGBA16Float;
        s->vol_w_tex = wgpuDeviceCreateTexture(dev, &td);
        s->vol_d_tex = wgpuDeviceCreateTexture(dev, &td);
        s->vol_w_view = s->vol_w_tex ? wgpuTextureCreateView(s->vol_w_tex, NULL) : NULL;
        s->vol_d_view = s->vol_d_tex ? wgpuTextureCreateView(s->vol_d_tex, NULL) : NULL;
        if (!s->vol_w_view || !s->vol_d_view) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
        for (uint32_t z = 0u; z < SANG_GPU_VOL_LAYERS; z++) {
            WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
            vd.dimension = WGPUTextureViewDimension_2D;
            vd.baseArrayLayer = z;
            vd.arrayLayerCount = 1u;
            s->vol_layer_w[z] = wgpuTextureCreateView(s->vol_w_tex, &vd);
            s->vol_layer_d[z] = wgpuTextureCreateView(s->vol_d_tex, &vd);
            if (!s->vol_layer_w[z] || !s->vol_layer_d[z]) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
        }
        s->vol_sampler = sang_gpu_make_sampler(s, 1);
        if (!s->vol_sampler) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
        if (s->vol_noff == 0.0f) { s->vol_noff = 0.35f; }
        if (s->vol_wrap == 0.0f) { s->vol_wrap = 0.25f; }
    }
    if (!s->vol_pipeline) {
        s->vol_shader = sang_gpu_make_module(dev, SANG_GPU_VOL_BAKE_WGSL);
        if (!s->vol_shader) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
        WGPUBindGroupLayoutEntry le[3];
        memset(le, 0, sizeof(le));
        le[0].binding = 0u;
        le[0].visibility = WGPUShaderStage_Fragment;
        le[0].buffer.type = WGPUBufferBindingType_Uniform;
        le[1].binding = 1u;
        le[1].visibility = WGPUShaderStage_Fragment;
        le[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        le[2].binding = 2u;
        le[2].visibility = WGPUShaderStage_Fragment;
        le[2].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        bld.entryCount = 3u;
        bld.entries = le;
        s->vol_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);
        if (!s->vol_bgl) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
        WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pld.bindGroupLayoutCount = 1u;
        pld.bindGroupLayouts = &s->vol_bgl;
        s->vol_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
        if (!s->vol_pl) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
        s->vol_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, 48u);
        s->vol_lights_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage,
            (uint64_t)SANG_GPU_VOL_MAX_LIGHTS * sizeof(SangGpuLight));
        s->vol_boxes_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Storage,
            (uint64_t)SANG_GPU_VOL_MAX_BOXES * sizeof(SangGpuBox));
        if (!s->vol_uni_buf || !s->vol_lights_buf || !s->vol_boxes_buf) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
        WGPUBindGroupEntry be[3];
        memset(be, 0, sizeof(be));
        be[0].binding = 0u;
        be[0].buffer = s->vol_uni_buf;
        be[0].size = 48u;
        be[1].binding = 1u;
        be[1].buffer = s->vol_lights_buf;
        be[1].size = (uint64_t)SANG_GPU_VOL_MAX_LIGHTS * sizeof(SangGpuLight);
        be[2].binding = 2u;
        be[2].buffer = s->vol_boxes_buf;
        be[2].size = (uint64_t)SANG_GPU_VOL_MAX_BOXES * sizeof(SangGpuBox);
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = s->vol_bgl;
        bgd.entryCount = 3u;
        bgd.entries = be;
        s->vol_bg = wgpuDeviceCreateBindGroup(dev, &bgd);
        if (!s->vol_bg) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
        WGPUFragmentState dfrag;
        memset(&dfrag, 0, sizeof(dfrag));
        dfrag.module = s->vol_shader;
        dfrag.entryPoint = (WGPUStringView){ .data = "fs_vol_bake", .length = 11u };
        WGPUColorTargetState tgts[2];
        memset(tgts, 0, sizeof(tgts));
        tgts[0].format = WGPUTextureFormat_RGBA16Float;
        tgts[0].writeMask = WGPUColorWriteMask_All;
        tgts[1].format = WGPUTextureFormat_RGBA16Float;
        tgts[1].writeMask = WGPUColorWriteMask_All;
        dfrag.targetCount = 2u;
        dfrag.targets = tgts;
        WGPURenderPipelineDescriptor ddesc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        ddesc.layout = s->vol_pl;
        ddesc.vertex.module = s->vol_shader;
        ddesc.vertex.entryPoint = (WGPUStringView){ .data = "vs_fullscreen", .length = 13u };
        ddesc.vertex.bufferCount = 0u;
        ddesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        ddesc.primitive.cullMode = WGPUCullMode_None;
        ddesc.multisample.count = 1u;
        ddesc.multisample.mask = 0xFFFFFFFFu;
        ddesc.fragment = &dfrag;
        s->vol_pipeline = wgpuDeviceCreateRenderPipeline(dev, &ddesc);
        if (!s->vol_pipeline) { s->last_error = SANG_GPU_ERR_BAKE; return 0; }
    }
    return 1;
}

static void sang_gpu_apply_vol_uniform(SangGpu *s) {
    s->deferred.vol_xform[0] = s->vol_ox;
    s->deferred.vol_xform[1] = s->vol_oy;
    s->deferred.vol_xform[2] = s->vol_oz;
    s->deferred.vol_xform[3] = 0.0f;
    s->deferred.vol_inv[0] = s->vol_isx;
    s->deferred.vol_inv[1] = s->vol_isy;
    s->deferred.vol_inv[2] = s->vol_isz;
    s->deferred.vol_inv[3] = s->vol_noff;
    for (uint32_t i = 0u; i < 4u; i++) { s->deferred.vol_gain[i] = s->vol_gain[i]; }
    s->deferred.vol_col0[0] = s->vol_col[0][0];
    s->deferred.vol_col0[1] = s->vol_col[0][1];
    s->deferred.vol_col0[2] = s->vol_col[0][2];
    s->deferred.vol_col0[3] = s->vol_wrap;
    s->deferred.vol_col1[0] = s->vol_col[1][0];
    s->deferred.vol_col1[1] = s->vol_col[1][1];
    s->deferred.vol_col1[2] = s->vol_col[1][2];
    s->deferred.vol_col1[3] = s->vol_enabled ? 1.0f : 0.0f;
    s->deferred.vol_col2[0] = s->vol_col[2][0];
    s->deferred.vol_col2[1] = s->vol_col[2][1];
    s->deferred.vol_col2[2] = s->vol_col[2][2];
    s->deferred.vol_col2[3] = 0.0f;
    s->deferred.vol_col3[0] = s->vol_col[3][0];
    s->deferred.vol_col3[1] = s->vol_col[3][1];
    s->deferred.vol_col3[2] = s->vol_col[3][2];
    s->deferred.vol_col3[3] = 0.0f;
}

uint64_t sang_gpu_bake_volume(const SangGpuLight *lights, uint64_t count, const SangGpuBox *boxes, uint64_t box_count,
                              float ox, float oy, float oz, float sx, float sy, float sz) {
    SangGpu *s = &g_sang;
    s->last_error = SANG_GPU_ERR_NONE;
    if (count > (uint64_t)SANG_GPU_VOL_MAX_LIGHTS || box_count > (uint64_t)SANG_GPU_VOL_MAX_BOXES
        || (count > 0uLL && !lights) || (box_count > 0uLL && !boxes)) {
        s->last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    if (!isfinite(ox) || !isfinite(oy) || !isfinite(oz) || !isfinite(sx) || !isfinite(sy) || !isfinite(sz)
        || sx <= 0.0f || sy <= 0.0f || sz <= 0.0f) {
        s->last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    if (!s->device || !s->queue) { s->last_error = SANG_GPU_ERR_BAKE; return 0uLL; }
    if (!sang_gpu_ensure_vol(s)) return 0uLL;
    s->vol_ox = ox; s->vol_oy = oy; s->vol_oz = oz;
    s->vol_isx = 1.0f / sx; s->vol_isy = 1.0f / sy; s->vol_isz = 1.0f / sz;
    s->vol_enabled = 1u;
    sang_gpu_apply_vol_uniform(s);
    if (count > 0uLL) {
        wgpuQueueWriteBuffer(s->queue, s->vol_lights_buf, 0u, lights, (size_t)count * sizeof(SangGpuLight));
    }
    if (box_count > 0uLL) {
        wgpuQueueWriteBuffer(s->queue, s->vol_boxes_buf, 0u, boxes, (size_t)box_count * sizeof(SangGpuBox));
    }
    struct timespec t0;
    struct timespec t1;
    int measuring = s->vol_measure ? 1 : 0;
    if (measuring) { clock_gettime(CLOCK_MONOTONIC, &t0); }
    for (uint32_t z = 0u; z < SANG_GPU_VOL_LAYERS; z++) {
        float uni[12];
        uni[0] = ox;
        uni[1] = oy + ((float)z + 0.5f) * sy / (float)SANG_GPU_VOL_LAYERS;
        uni[2] = oz;
        uni[3] = 0.0f;
        uni[4] = s->vol_isx;
        uni[5] = s->vol_isy;
        uni[6] = s->vol_isz;
        uni[7] = SANG_GPU_VOL_CAP;
        uni[8] = (float)count;
        uni[9] = (float)box_count;
        uni[10] = (float)SANG_GPU_VOL_RES;
        uni[11] = (float)SANG_GPU_VOL_RES;
        wgpuQueueWriteBuffer(s->queue, s->vol_uni_buf, 0u, uni, sizeof(uni));
        WGPUCommandEncoderDescriptor ed = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
        WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(s->device, &ed);
        if (!enc) { s->last_error = SANG_GPU_ERR_BAKE; return 0uLL; }
        WGPURenderPassColorAttachment ca0 = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca0.view = s->vol_layer_w[z];
        ca0.loadOp = WGPULoadOp_Clear;
        ca0.storeOp = WGPUStoreOp_Store;
        ca0.clearValue = (WGPUColor){ 0.0, 0.0, 0.0, 1.0 };
        WGPURenderPassColorAttachment ca1 = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca1.view = s->vol_layer_d[z];
        ca1.loadOp = WGPULoadOp_Clear;
        ca1.storeOp = WGPUStoreOp_Store;
        ca1.clearValue = (WGPUColor){ 0.0, 0.0, 0.0, 1.0 };
        WGPURenderPassColorAttachment cas[2];
        cas[0] = ca0;
        cas[1] = ca1;
        WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rpd.colorAttachmentCount = 2u;
        rpd.colorAttachments = cas;
        WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
        if (!rp) {
            wgpuCommandEncoderRelease(enc);
            s->last_error = SANG_GPU_ERR_BAKE;
            return 0uLL;
        }
        wgpuRenderPassEncoderSetPipeline(rp, s->vol_pipeline);
        wgpuRenderPassEncoderSetBindGroup(rp, 0u, s->vol_bg, 0u, NULL);
        wgpuRenderPassEncoderDraw(rp, 3u, 1u, 0u, 0u);
        wgpuRenderPassEncoderEnd(rp);
        wgpuRenderPassEncoderRelease(rp);
        WGPUCommandBufferDescriptor cbd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
        WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, &cbd);
        wgpuCommandEncoderRelease(enc);
        if (!cmd) { s->last_error = SANG_GPU_ERR_BAKE; return 0uLL; }
        wgpuQueueSubmit(s->queue, 1u, &cmd);
        wgpuCommandBufferRelease(cmd);
    }
    if (measuring) {
        WGPUBuffer rb = sang_gpu_make_buffer(s->device, WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead, 1024u);
        if (rb) {
            WGPUCommandEncoderDescriptor ed2 = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
            WGPUCommandEncoder enc2 = wgpuDeviceCreateCommandEncoder(s->device, &ed2);
            if (enc2) {
                WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                src.texture = s->vol_w_tex;
                src.origin = (WGPUOrigin3D){ 0u, 0u, 0u };
                WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
                dst.layout.bytesPerRow = 1024u;
                dst.layout.rowsPerImage = 1u;
                dst.buffer = rb;
                WGPUExtent3D ext = { SANG_GPU_VOL_RES, 1u, 1u };
                wgpuCommandEncoderCopyTextureToBuffer(enc2, &src, &dst, &ext);
                WGPUCommandBufferDescriptor cbd2 = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
                WGPUCommandBuffer cmd2 = wgpuCommandEncoderFinish(enc2, &cbd2);
                wgpuCommandEncoderRelease(enc2);
                if (cmd2) {
                    wgpuQueueSubmit(s->queue, 1u, &cmd2);
                    wgpuCommandBufferRelease(cmd2);
                    SangMapWait *wait = NULL;
                    const uint8_t *mapped = sang_gpu_map_read(s->device, rb, 1024u, &wait);
                    clock_gettime(CLOCK_MONOTONIC, &t1);
                    s->vol_last_ms = (float)(t1.tv_sec - t0.tv_sec) * 1000.0f
                        + (float)(t1.tv_nsec - t0.tv_nsec) / 1000000.0f;
                    if (s->vol_measure) {
                        printf("sang: bake volume ms=%.3f\n", s->vol_last_ms);
                    }
                    if (mapped && wait) { sang_map_wait_release(wait); }
                } else {
                    wgpuBufferRelease(rb);
                }
            } else {
                wgpuBufferRelease(rb);
            }
        }
    }
    return count;
}

void sang_gpu_set_vol_group(uint64_t idx, float gain) {
    if (idx >= 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    g_sang.vol_gain[idx] = (isfinite(gain) && gain >= 0.0f) ? gain : 0.0f;
    sang_gpu_apply_vol_uniform(&g_sang);
}

void sang_gpu_set_vol_color(uint64_t idx, float r, float g, float b) {
    if (idx >= 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    g_sang.vol_col[idx][0] = isfinite(r) ? r : 0.0f;
    g_sang.vol_col[idx][1] = isfinite(g) ? g : 0.0f;
    g_sang.vol_col[idx][2] = isfinite(b) ? b : 0.0f;
    sang_gpu_apply_vol_uniform(&g_sang);
}

void sang_gpu_set_vol_wrap(float w) {
    g_sang.vol_wrap = (isfinite(w) && w >= 0.0f && w <= 1.0f) ? w : 0.25f;
    sang_gpu_apply_vol_uniform(&g_sang);
}

void sang_gpu_set_vol_noffset(float m) {
    g_sang.vol_noff = (isfinite(m) && m >= 0.0f) ? m : 0.35f;
    sang_gpu_apply_vol_uniform(&g_sang);
}

void sang_gpu_set_vol_measure(uint64_t on) {
    g_sang.vol_measure = on ? 1u : 0u;
}

float sang_gpu_vol_last_ms(void) {
    return g_sang.vol_last_ms;
}

#else // !SANG_GPU_HAS_WGPU : stub fail-closed, la soumission CPU reste testable.

static void sang_gpu_pre_pass(void *ctx, void *device, void *encoder, void *target_view,
                              uint32_t width, uint32_t height, uint32_t target_format) {
    (void)ctx; (void)device; (void)encoder; (void)target_view;
    (void)width; (void)height; (void)target_format;
}

uint64_t sang_gpu_debug_skinned(uint64_t model_id, uint64_t instance_ix,
                                float *out_pos, uint64_t out_pos_cap,
                                float *out_nrm, uint64_t out_nrm_cap) {
    (void)model_id; (void)instance_ix; (void)out_pos; (void)out_pos_cap;
    (void)out_nrm; (void)out_nrm_cap;
    return 0uLL; // pas de GPU : readback impossible, fail-closed
}

uint64_t sang_gpu_offscreen_capture(uint64_t w, uint64_t h, uint8_t *out, uint64_t out_cap) {
    (void)w; (void)h; (void)out; (void)out_cap;
    g_sang.last_error = SANG_GPU_ERR_OFFSCREEN;
    return 0uLL;
}


uint64_t sang_gpu_debug_read_hdr_color(uint64_t x, uint64_t y, uint64_t *out, uint64_t out_cap) {
    (void)x; (void)y; (void)out; (void)out_cap;
    return 0uLL; // pas de GPU : readback impossible, fail-closed
}

uint64_t sang_gpu_pipelines_created(void) { return 0uLL; }
uint64_t sang_gpu_prewarm(void) { return 0uLL; }

// R21 : stubs fail-closed (branche sans GPU).
uint64_t sang_gpu_bake_volume(const SangGpuLight *lights, uint64_t count, const SangGpuBox *boxes, uint64_t box_count,
                              float ox, float oy, float oz, float sx, float sy, float sz) {
    (void)lights; (void)count; (void)boxes; (void)box_count;
    (void)ox; (void)oy; (void)oz; (void)sx; (void)sy; (void)sz;
    return 0uLL; // pas de GPU : bake impossible, fail-closed
}
void sang_gpu_set_vol_group(uint64_t idx, float gain) { (void)idx; (void)gain; }
void sang_gpu_set_vol_color(uint64_t idx, float r, float g, float b) { (void)idx; (void)r; (void)g; (void)b; }
void sang_gpu_set_vol_wrap(float w) { (void)w; }
void sang_gpu_set_vol_noffset(float m) { (void)m; }
void sang_gpu_set_vol_measure(uint64_t on) { (void)on; }
float sang_gpu_vol_last_ms(void) { return 0.0f; }

#endif // SANG_GPU_HAS_WGPU
