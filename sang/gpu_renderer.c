// SANG GPU renderer (package sang, FFI C) — first real 3D GPU pass of the engine:
// depth buffer Depth32Float native, depth test/write, hardware near/far clipping by the
// rasterizer (clip positions with w), submission of indexed meshes (world position,
// normal, UV, material index) and camera uniforms.
//
// Architecture: this renderer creates NEITHER device NOR surface. It attaches to the ui host via the
// generic hook `blood_linux_pre_next` (vendor/ui/linux/ui_linux.h): at each frame
// presented, the host calls `sang_gpu_pre_pass` BEFORE the UI pass, on the same
// WGPUDevice, the same command encoder and the same target view. The 3D pass clears the
// color + the depth then draws the meshes; the UI pass then loads the target
// (loadOp Load) and composes the HUD on top. No CPU readback nor image upload
// between the two passes.
//
// Assumed R1 limits: a single renderer per process (singleton); no
// transparency blending (opaque output); no configured culling (cullMode None,
// back faces are shaded with the inverted normal); diffuse shading +
// emissive + approximated specular term (metallic/roughness flow up to the shader)
// — full PBR, shadows, glow and HDR/bloom are out of the R1 lot.
// The life cycle requires sang_gpu_detach() BEFORE closing the host (the GPU objects
// are created on the host device).
// _POSIX_C_SOURCE for nanosleep/timespec (readback timestamps R4B, WGPU path).
#define _POSIX_C_SOURCE 199309L
#include <float.h>
#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gpu_surface.h"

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
// Generic hook of the ui host. Authoritative definition: vendor/ui/linux/ui_linux.h
// (UiLinuxPrePass + blood_linux_pre_next). Declared here so that the package build
// sang does not depend on the layout of vendor includes; a sang test checks
// that this declaration stays identical to the host header.
// ---------------------------------------------------------------------------
typedef void (*SangUiLinuxPrePassFn)(void *ctx, void *device, void *encoder, void *target_view,
                                     uint32_t width, uint32_t height, uint32_t target_format);
extern uint64_t blood_linux_pre_next(uint64_t host, SangUiLinuxPrePassFn fn, void *ctx);

// PURE functions of sang/gpu_textures.c (real PNG/JPEG decoding via
// libpng/libjpeg, sRGB conversion, mipmaps) — declared here so that the
// renderer calls them without including a dedicated header.
uint64_t sang_gpu_tex_probe(const uint8_t *bytes, uint64_t len, uint64_t *out_info, uint64_t out_cap);
uint64_t sang_gpu_tex_decode(const uint8_t *bytes, uint64_t len, uint8_t *out_rgba, uint64_t cap,
                             uint64_t declared_format, uint64_t *out_info, uint64_t out_cap);
uint64_t sang_gpu_tex_mip_levels(uint64_t w, uint64_t h);
uint64_t sang_gpu_tex_generate_mip(const uint8_t *src, uint64_t src_len, uint64_t src_w, uint64_t src_h,
                                   uint8_t *dst, uint64_t dst_cap);
// R6 R2: mirror of the cap of sang/gpu_textures.c (separate units, no
// shared header) — 64 MiB level0, dimensions ≤ 4096 (see gpu_textures.c).
#define SANG_TEX_MAX_LEVEL0_BYTES (64uLL * 1024u * 1024u)

// ---------------------------------------------------------------------------
// Types shared with Blood (@repr(C) in sang/gpu.blood). Sizes verified by
// _Static_assert and by the Blood layout tests (sang_gpu_debug_read_*).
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
    float base_color[4]; // 0..16  (linear RGBA)
    float emissive[4];   // 16..32 (linear RGBA)
    float metallic;      // 32
    float roughness;     // 36
    float pad0;          // 40
    float pad1;          // 44
} SangGpuMaterial;       // 48 octets (stride WGSL : multiple de 16)

typedef struct {
    float view_proj[16];  // 0..64   mat4x4 column-major (layout math.Mat4)
    float eye[4];         // 64..80  xyz + pad
    float light_dir[4];   // 80..96  direction TOWARD the light, xyz + pad
    float clear_color[4]; // 96..112 linear RGBA
    float params[4];      // 112..128 x = ambient
} SangGpuFrame;           // 128 octets

_Static_assert(sizeof(SangGpuVertex) == 36u, "SangGpuVertex must stay 36 bytes");
_Static_assert(sizeof(SangGpuMaterial) == 48u, "SangGpuMaterial must stay 48 bytes");
_Static_assert(sizeof(SangGpuFrame) == 128u, "SangGpuFrame must stay 128 bytes");

// ---------------------------------------------------------------------------
// R2 types (GPU skinning + instancing). WGSL-native layouts: each member
// lands at the offset WGSL would give it (vec3 align 16, vec4 align 16,
// mat4x4 align 16), with explicit padding — NEVER array<vec3> in storage
// (WGSL stride 16 against 12 in C). Verified by _Static_assert and reread word by
// word on the Blood side via sang_gpu_debug_read_skin_vertex / _model_material.
// ---------------------------------------------------------------------------

// Bind vertex of an R2 GPU model: 96 bytes, layout identical to the struct
// WGSL SkinVertex (vertex pulling in storage, no vertex attributes).
typedef struct {
    float position[3];       // 0..12
    float pad0;              // 12..16
    float normal[3];         // 16..28
    float pad1;              // 28..32
    float uv[2];             // 32..40
    float pad2[2];           // 40..48
    uint32_t joints[4];      // 48..64  (indices de joints, 4 influences)
    float weights[4];        // 64..80  (weights, 4 influences)
    uint32_t mat_pad[4];     // 80..96  (x = material_index)
} SangGpuSkinVertex;         // 96 octets

// Material of an R2 model: 48 bytes. flags bit0 = double_sided.
typedef struct {
    float base_color[4];     // 0..16  (linear RGBA)
    float emissive[4];       // 16..32 (linear RGBA)
    float metallic;          // 32
    float roughness;         // 36
    uint32_t flags;          // 40     bit0 = double_sided
    uint32_t pad;            // 44
} SangGpuModelMaterial;      // 48 octets

// R2 instance: 144 bytes. model is applied AFTER skinning (T*R*S of the
// Blood ModelTransform); palette_base indexes the global joint palette.
// fx (R12): per-instance effects, 12 floats = 3 WGSL vec4.
//   fx[0..4]  = (mode, cut_y, band_w, grid_freq)
//   fx[4..8]  = (dark_mix, scan_r, scan_g, scan_b)
//   fx[8..12] = (edge_r, edge_g, edge_b, pad)
// mode 0 = no effect (memset default); mode 1 = reconstruction (cut by
// height + sweep band + edge grid, without transparency).
typedef struct {
    float model[16];         // 0..64   mat4 column-major
    float tint[4];           // 64..80  (linear RGBA)
    uint32_t palette_base;   // 80      first matrix of the palette of THIS instance
    uint32_t pad[3];         // 84..96
    float fx[12];            // 96..144 per-instance effects (0 = none)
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
// R3A types (HDR deferred lot): configurable direct lights + uniform of
// the deferred pass. WGSL-native layouts (vec4 align 16), verified by
// _Static_assert and reread word by word on the Blood side (sang_gpu_debug_read_light /
// sang_gpu_debug_hdr_info + tests de layout).
// ---------------------------------------------------------------------------

// Light types (params.x):
#define SANG_GPU_LIGHT_POINT 0u
#define SANG_GPU_LIGHT_DIRECTIONAL 1u
#define SANG_GPU_LIGHT_SPOT 2u

// Debug views of the deferred pass (deferred.params.z):
#define SANG_GPU_DEBUG_FINAL 0u
#define SANG_GPU_DEBUG_NORMAL 1u
#define SANG_GPU_DEBUG_ALBEDO 2u
#define SANG_GPU_DEBUG_DEPTH 3u
#define SANG_GPU_DEBUG_EMISSIVE 4u
#define SANG_GPU_DEBUG_METALLIC 5u
#define SANG_GPU_DEBUG_ROUGHNESS 6u
#define SANG_GPU_DEBUG_DEPTH_ORTHO 7u
#define SANG_GPU_DEBUG_SHADOW_MAP 8u  // R4A: depth of the shadow map (ortho linearized)
#define SANG_GPU_DEBUG_SHADOW_VIS 9u  // R4A: PCF visibility of the recalculated caster

// R4A: bounds of the shadow map size (bounded config, documented).
#define SANG_GPU_SHADOW_SIZE_DEFAULT 1024u
#define SANG_GPU_SHADOW_SIZE_MIN 256u
#define SANG_GPU_SHADOW_SIZE_MAX 4096u

#define SANG_GPU_MAX_LIGHTS 64u // same bound in the WGSL `lights` arrays
#define SANG_GPU_VOL_RES 128u
#define SANG_GPU_VOL_LAYERS 12u
#define SANG_GPU_VOL_MAX_LIGHTS 256u
#define SANG_GPU_VOL_MAX_BOXES 512u
#define SANG_GPU_VOL_CAP 4.0f
#define SANG_GPU_GBUF_COUNT 3u

// Direct light: 64 bytes (4 vec4). Conventions:
//   - directional: dir_cone.xyz = direction TOWARD the light (as R1), no
//     attenuation; pos_range ignored.
//   - point: pos_range.xyz = position, pos_range.w = range (0 = without window);
//     attenuation 1/d² × smooth range window.
//   - spot: as point + dir_cone.xyz = cone axis (direction in which
//     le spot pointe), dir_cone.w = cos_inner, params.y = cos_outer.
typedef struct {
    float pos_range[4];       // 0..16
    float dir_cone[4];        // 16..32
    float color_intensity[4]; // 32..48  linear rgb, a = intensity
    float params[4];          // 48..64  x = type, y = cos_outer, z = enabled, w = pad
} SangGpuLight;               // 64 octets

// Occlusion box for the R21 bake: world AABB (min/max + pad).
typedef struct {
    float bmin[4];
    float bmax[4];
} SangGpuBox;                // 32 octets

// Uniform of the deferred pass: 256 bytes (144 R3A + 112 volume R21).
typedef struct {
    float inv_view_proj[16]; // 0..64    inverse view-projection (world position reconstruction)
    float eye[4];            // 64..80   xyz eye + pad
    float ambient[4];        // 80..96   linear rgb + intensity in a (diffuse only)
    float clear_color[4];    // 96..112  linear background (pixels without geometry, WITHOUT tonemap)
    float params[4];         // 112..128 x = exposition, y = tonemap (0 = ACES), z = debug_view, w = light_count
    float params2[4];        // 128..144 x = width px, y = height px, z = near, w = far (debug views depth 3=persp/7=ortho)
    float vol_xform[4];   // 144..160 xyz = world origin of the volume, w = pad (R21)
    float vol_inv[4];      // 160..176 xyz = 1/size (x, height, z), w = anti-leak normal offset
    float vol_gain[4];     // 176..192 live gain of each lamp group
    float vol_col0[4];     // 192..208 rgb groupe 0, w = wrap (part ambient directionnelle)
    float vol_col1[4];     // 208..224 rgb groupe 1, w = enabled
    float vol_col2[4];     // 224..240 rgb groupe 2, w = pad
    float vol_col3[4];     // 240..256 rgb groupe 3, w = pad
} SangGpuDeferred;           // 256 octets (144 R3A + 112 R21)

// R4A: params of the directional shadow map (uniform lighting/composite).
// light_vp is computed on the Blood side (math.Mat4.look_at_rh + orthographic_rh_zo,
// pure function gpu_shadow_light_vp) then uploaded as is — the C does
// NEVER duplicate the matrix math.
// R4B: params3 added (PCSS) — the first 96 R4A bytes are UNCHANGED
// (same offsets), only the size goes from 96 to 112 bytes.
typedef struct {
    float light_vp[16];   // 0..64   mat4 column-major (layout math.Mat4)
    float params[4];      // 64..80  x = constant bias, y = world normal_offset,
                          //          z = texel_size (1/taille), w = enabled (frame)
    float params2[4];     // 80..96  x = near light, y = far light,
                          //          z = index caster (float), w = taille (float)
    float params3[4];     // 96..112 R4B PCSS : x = mode (0=PCF R4A, 1=PCSS),
                          //          y = softness (world penumbra / distance
                          //          receiver↔blocker), z = world-per-texel
                          //          (2·half_extents/size, precomputed Blood),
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
// R5 types (HDR bloom in the pre-pass, DISABLED by default): staged config
// on the CPU side + frame GPU uniform. WGSL-native layouts (vec4 align 16),
// verified by _Static_assert and reread word by word on the Blood side
// (sang_gpu_debug_read_bloom + layout tests WITHOUT GPU).
//
// Minimal insertion: the bloom runs ONLY in the HDR deferred path
// (hdr_enabled), between the LIGHTING pass (hdr_color) and the COMPOSITE pass,
// and ONLY when bloom_enabled AND debug view FINAL. When it is off,
// the R3A/R4A/R4B path is strictly unchanged: same WGSL modules, same
// pipelines, same bind groups, same uploads (no-regression byte-to-byte
// proven by SHA-256 in scripts/verify).
// ---------------------------------------------------------------------------

// Bounds of the bloom config (bounded, documented).
#define SANG_GPU_BLOOM_RADIUS_MIN 1.0f
#define SANG_GPU_BLOOM_RADIUS_MAX 8.0f

// Bloom config staged on the CPU side: 32 bytes (2 vec4).
//   params  : x = threshold, y = knee (threshold softening),
//             z = glow intensity, w = pad (enabled lives in bloom_enabled)
//   params2: x = weight of the half-resolution scale, y = weight of the scale
//             quarter resolution, z = radius of the half blur (texels, integer),
//             w = quarter blur radius (texels, integer)
typedef struct {
    float params[4];   // 0..16
    float params2[4];  // 16..32
} SangGpuBloom;         // 32 octets

// GPU uniform of the bloom frame: 64 bytes (4 vec4), built EVERY
// frame from SangGpuBloom + the current dimensions. ONE single write
// per frame (the queue writes are ordered BEFORE the submission of the command
// buffer — never between two passes of the same encoder): H/V direction and
// half/quarter scale are thus distinct WGSL entry points, not
// uniforms rewritten between passes.
//   params  : x = threshold, y = knee, z = intensity, w = enabled (1.0)
//   params2: x = half weight, y = quarter weight, z = width px, w = height px
//   params3 : x = half_w, y = half_h, z = quarter_w, w = quarter_h
//   params4 : x = half radius (texels), y = quarter radius (texels), z/w = pad
typedef struct {
    float params[4];   // 0..16
    float params2[4];  // 16..32
    float params3[4];  // 32..48
    float params4[4];  // 48..64
} SangGpuBloomFrame;    // 64 octets

_Static_assert(sizeof(SangGpuBloom) == 32u, "SangGpuBloom must stay 32 bytes");
_Static_assert(sizeof(SangGpuBloomFrame) == 64u, "SangGpuBloomFrame must stay 64 bytes");

// ---------------------------------------------------------------------------
// R7 types (analytic environment / procedural detail / fog):
// DISABLED by default (flags = 0 → R1..R6 path strictly unchanged).
// Single uniform SangGpuEnv (13 vec4 = 208 bytes, align 16) shared between the
// R1 geometry pipeline (detail + wetness in fs_gbuffer) and the
// extended lighting (analytic IBL, ortho view direction, fog, AO).
// ---------------------------------------------------------------------------

// Bits de SangGpuEnv.flags[0] :
#define SANG_GPU_ENV_FLAG_ENV 1u       // analytic IBL (sky/horizon/ground + neon)
#define SANG_GPU_ENV_FLAG_DETAIL 2u    // triplanar procedural detail (R1)
#define SANG_GPU_ENV_FLAG_WET 4u       // puddles (wetness) on upward faces
#define SANG_GPU_ENV_FLAG_FOG 8u       // distance fog + height
#define SANG_GPU_ENV_FLAG_VIEWDIR 16u  // constant view direction (ortho)
#define SANG_GPU_ENV_FLAG_SSAO 32u     // interne C : applique l'AO au terme ambiant/IBL
#define SANG_GPU_ENV_FLAG_NEON 64u     // analytic neon band
#define SANG_GPU_ENV_FLAG_MAP 128u     // baked environment map instead of the analytic terms
#define SANG_GPU_ENV_FLAG_SURFACE 256u // world-space materials on static models
#define SANG_MAT_FLAG_SURFACE 8u       // model material: takes the world-space materials

// Bounds validated on the Blood side (setters) and C.
#define SANG_GPU_ENV_DETAIL_SCALE_MIN 0.0001f

// R7 uniform (752 bytes). WGSL-native layout (vec4 align 16), verified by
// _Static_assert + tests de layout (sang_gpu_debug_read_env).
typedef struct {
    float sky[4];          // 0..16    linear rgb + material repeats per meter
    float horizon[4];      // 16..32   linear rgb + slab size in meters
    float ground[4];       // 32..48   linear rgb + pad
    float neon_color[4];   // 48..64   linear rgb + pad
    float neon_dir[4];     // 64..80   x,z = normalized horizontal direction; y = sharpness; w = active (0/1)
    float env_params[4];   // 80..96   x = env intensity; y = neon intensity; z = reflection height; w = map intensity
    float view_dir[4];     // 96..112  xyz = direction VERS l'observateur ; w = mode directionnel (0/1)
    float detail[4];       // 112..128 x = albedo strength; y = roughness strength; z = normal strength; w = scale
    float wet[4];          // 128..144 x = wetness [0,1]; y,z,w = material albedo, roughness, relief
    float fog_color[4];    // 144..160 linear rgb + w = density
    float fog_params[4];   // 160..176 x = start; y = end; z = base height; w = height falloff
    float fog_focus[4];    // 176..192 xyz = focal point (player); w = ortho mode (1) / eye distance (0)
    uint32_t flags[4];     // 192..208 x = bitmask (SANG_GPU_ENV_FLAG_*), y,z,w pad
    float ground_rect[4];  // 208..224 ground map: x0, z0, 1/size_x, 1/size_z
    float rain[4];         // 224..240 x = time; y = ring strength; z = dry zone count
    float dry[SANG_ENV_DRY_MAX][4]; // 240..752 x, z, outer radius, inner radius
} SangGpuEnv;              // 752 bytes

// Environment map description (WGSL struct EnvBake).
typedef struct {
    float sky[4], horizon[4], ground[4];
    float city[4];      // skyline height, window intensity, card count, seed
    float window_a[4], window_b[4];
    float cards[48][4]; // 24 cards: (direction, half width), (color, half height)
} SangGpuEnvBake;

// Scene reflections (WGSL struct SsrFrame).
typedef struct {
    float view_proj[16], inv_view_proj[16];
    float view_dir[4]; // toward the viewer, depth range
    float params[4];   // full size, strength, max distance
    float tile[4];     // size of a wet tile
    float tiles[SANG_SSR_TILES_MAX][2];
} SangGpuSsrFrame;

_Static_assert(sizeof(SangGpuEnv) == 752u, "SangGpuEnv must match the WGSL struct Env");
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
// R8 types (post-process: SSAO, pyramid bloom, FXAA, grading, dithering).
// DISABLED by default; SEPARATE pipeline/module when active to leave the
// off path textually and byte-to-byte unchanged.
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

// Post config staged on the CPU side (not bound as is to the GPU).
typedef struct {
    uint32_t flags;
    int ssao_ortho;              // 1 = projection orthographique (explicite)
    float ssao_radius;           // world radius
    float ssao_intensity;        // [0,1]
    float ssao_bias;             // world bias
    float fxaa_threshold;        // luma range threshold (luma sqrt)
    float fxaa_subpix;           // [0,1]
    float grade_contrast;        // > 0 (default 1)
    float grade_saturation;      // >= 0 (default 1)
    float grade_vignette;        // [0,1] (default 0)
    float shadows_tint[3];       // tint added to shadows
    float highlights_tint[3];    // tint added to highlights
    float dither_strength;       // [0,4] (default 1)
    int filmic;                  // tone curve: 0 = ACES fit, 1 = soft toe
} SangGpuPost;

// Extended composite / FXAA uniform: 112 bytes (7 vec4). WGSL-native layout.
typedef struct {
    float params[4];         // 0..16   x contraste, y saturation, z vignette, w dither (0/1)
    float shadows_tint[4];   // 16..32  rgb + w grade enabled (0/1)
    float highlights_tint[4];// 32..48  rgb + pad
    float bloom[4];          // 48..64  x intensity, y weight_a, z weight_b, w mode (0 none,1 classic,2 pyramid)
    float fxaa[4];           // 64..80  x threshold, y subpix, z enabled, w pad
    float dither[4];         // 80..96  x force, y,z,w pad
    float dims[4];           // 96..112 x w, y h, z 1/w, w 1/h
} SangGpuPostFrame;          // 112 octets

// SSAO uniform (half-resolution passes + bilateral blur): 176 bytes.
typedef struct {
    float view_proj[16];     // 0..64
    float inv_view_proj[16]; // 64..128
    float params[4];         // 128..144 x radius, y bias, z intensity, w near
    float params2[4];        // 144..160 x far, y ortho (1/0), z full_w, w full_h
    float params3[4];        // 160..176 x half_w, y half_h, z,w pad
} SangGpuSsaoFrame;          // 176 octets

// Uniform of the pyramid bloom pass: 16 bytes.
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
// R9 types (transparent effects + isometric readability): particles,
// ribbons, decals, occlusion cutout, silhouette. DISABLED by default
// (no call = no pass/upload/draw: bit-identical image).
// ---------------------------------------------------------------------------

#define SANG_GPU_FX_MAX_SPRITES 4096u          // per mode (add/premult)
#define SANG_GPU_FX_MAX_RIBBON_SEGMENTS 4096u  // per mode
#define SANG_GPU_FX_MAX_RIBBON_POINTS 4096u    // per mode
#define SANG_GPU_FX_MAX_DECALS 1024u           // per mode
#define SANG_GPU_FX_MAX_CUTOUT_MATERIALS 1024u // 32 mots u32

#define SANG_GPU_ERR_FX 18u          // R9: FX/cutout requested outside HDR or GPU init failed
#define SANG_GPU_ERR_FX_CAPACITY 19u // R9: FX budget exceeded (explicit rejection)
#define SANG_GPU_ERR_OFFSCREEN 20u   // R10: offscreen capture impossible (size/state/readback)
#define SANG_GPU_ERR_BAKE 21u          // R21: light volume bake failed

// GPU layouts 64 bytes (4 vec4), shared C/Blood/BGSL.
typedef struct {
    float pos[4];   // xyz world position, w seed
    float size[4];  // x = half_w, y = half_h, z = rotation, w = shape (0..6)
    float color[4]; // rgb HDR, w alpha
    float dir[4];   // xyz direction (orientation 2), w orientation (0/1/2)
} SangGpuFxSprite;  // 64 octets

typedef struct {
    float p0[4];        // xyz, w = width0 (total world width)
    float p1[4];        // xyz, w = width1
    float alpha_seed[4];// x = alpha0, y = alpha1, z = seed, w pad
    float color[4];     // rgb HDR, w pad
} SangGpuFxRibbonSeg;   // 64 octets

typedef struct {
    float pos_seed[4]; // xyz, w seed
    float size[4];     // x = half_w, y = half_h, z = rotation Y, w = shape (0..4)
    float color[4];    // rgb HDR, w alpha
    float params[4];   // x = fill 0..1, y = 1 if shown behind fixed scenery, z/w pad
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

// Occlusion cutout uniform: 192 bytes (align 16).
typedef struct {
    float focus[4];    // 0..16   focal point in NDC, w = lowest height the path opens
    float params[4];   // 16..32  x radius_px, y softness_px, z viewport_w, w viewport_h
    float path[4];     // 32..48  field origin x, z, 1 / span, 3 / path height (0 = none)
    float ray[4];      // 48..64  ground travelled along the view ray per metre down, pad
    uint32_t mask[32]; // 64..192 1024 bits (R1 materials opt-in)
} SangGpuCutoutParams; // 192 octets

// Ground field of the cutout path, in texels per side.
#define SANG_GPU_CUTOUT_PATH_SIZE 64u

_Static_assert(sizeof(SangGpuFxSprite) == 64u, "SangGpuFxSprite must stay 64 bytes");
_Static_assert(sizeof(SangGpuFxRibbonSeg) == 64u, "SangGpuFxRibbonSeg must stay 64 bytes");
_Static_assert(sizeof(SangGpuFxDecal) == 64u, "SangGpuFxDecal must stay 64 bytes");
_Static_assert(sizeof(SangGpuFxFrame) == 176u, "SangGpuFxFrame must stay 176 bytes");
_Static_assert(sizeof(SangGpuCutoutParams) == 192u, "SangGpuCutoutParams must stay 192 bytes");
_Static_assert(offsetof(SangGpuFxFrame, view_dir) == 80u, "fx view_dir offset");
_Static_assert(offsetof(SangGpuFxFrame, params) == 96u, "fx params offset");
_Static_assert(offsetof(SangGpuFxFrame, params2) == 112u, "fx params2 offset");
_Static_assert(offsetof(SangGpuFxFrame, sil_pos) == 128u, "fx sil_pos offset");
_Static_assert(offsetof(SangGpuFxFrame, sil_params) == 144u, "fx sil_params offset");
_Static_assert(offsetof(SangGpuFxFrame, sil_color) == 160u, "fx sil_color offset");
_Static_assert(offsetof(SangGpuCutoutParams, params) == 16u, "cutout params offset");
_Static_assert(offsetof(SangGpuCutoutParams, path) == 32u, "cutout path offset");
_Static_assert(offsetof(SangGpuCutoutParams, mask) == 64u, "cutout mask offset");

// R8: public type SSAO/grade/etc. — this C file only exposes functions
// sang_gpu_set_post_* / debug_read_post (no shared Blood struct).

// ---------------------------------------------------------------------------
// R6 types (textures/UV PBR): records of uploaded textures, params of
// glTF sampler, slots per material. PNG/JPEG decoding and generation of
// mipmaps live in gpu_textures.c (pure functions sang_gpu_tex_*); here:
// record table (CPU copies of levels + lazy GPU objects), upload,
// textured bind groups and pipelines. DISABLED by default (tex_enabled = 0):
// without activation, all R1..R5 paths are strictly unchanged.
// ---------------------------------------------------------------------------

#define SANG_GPU_MAX_TEXTURES 64u         // simultaneous live textures
#define SANG_GPU_TEX_MAX_SLOTS 8u         // texture slots per model/R1
#define SANG_GPU_TEX_MAX_LEVELS 16u       // max mip chain (16384 → 15)
#define SANG_GPU_TEX_SLOT_NONE 0xFFFFFFFFu // mat_slots[m] = NONE → factor only

// R6 error codes (sang_gpu_last_error), beyond the existing 0..12:
#define SANG_GPU_ERR_TEX 13u        // texture upload/decoding failed
#define SANG_GPU_ERR_TEX_SLOTS 14u  // configuration de slots invalide
#define SANG_GPU_ERR_TEX_STATE 15u  // textures requested but GPU init failed
#define SANG_GPU_ERR_ENV 16u        // R7: environment/detail requested but GPU creation failed
#define SANG_GPU_ERR_POST 17u       // R8: post-process requested but GPU creation failed

// glTF sampler params (raw values of glTF enums, validated at upload
// then mapped to WGPU at lazy GPU creation).
typedef struct {
    uint32_t mag_filter;  // 9728 NEAREST | 9729 LINEAR
    uint32_t min_filter;  // 9728 | 9729 | 9984..9987
    uint32_t wrap_s;      // 33071 CLAMP | 33648 MIRROR | 10497 REPEAT
    uint32_t wrap_t;
} SangGpuTexSamplerParams;

// Record of an uploaded texture. The CPU copies of ALL levels are
// kept (debug without GPU + lazy upload at pre-pass, the device being
// known only at that moment — same pattern as R2 models). The public id is
// generational ((generation << 8) | (slot + 1)) like R2 models.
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
    WGPUTextureView view;      // full chain (sampling at explicit lod)
    WGPUSampler samp;          // mapped from the glTF params
#endif
} SangGpuTexture;

#define SANG_GPU_KEEP_MATERIAL 0xFFFFFFFFu // submit_mesh: keeps the material_index of vertices
#define SANG_GPU_MAX_MATERIALS 1024u
#define SANG_GPU_MAX_VERTS (4u * 1024u * 1024u)
#define SANG_GPU_MAX_INDICES (8u * 1024u * 1024u)

// Budgets R2.
#define SANG_GPU_MAX_MODELS 320u           // simultaneous persistent GPU models (R12)
#define SANG_GPU_MAX_INSTANCES 256u        // instances per model and per frame
#define SANG_GPU_MAX_PALETTE (16384u)      // matrices de joints globales (1 Mio)
#define SANG_GPU_MAX_MODEL_VERTS (4u * 1024u * 1024u)
#define SANG_GPU_MAX_MODEL_INDICES (8u * 1024u * 1024u)

// Additional R2 error codes (sang_gpu_last_error):
#define SANG_GPU_ERR_MODEL_SLOTS 6u        // no free model slot left
#define SANG_GPU_ERR_BAD_MODEL 7u          // model_id inconnu / free double
#define SANG_GPU_ERR_INSTANCE_CAP 8u       // instance or palette budget exceeded
#define SANG_GPU_ERR_BAD_PALETTE 9u        // palette size != model joint_count
#define SANG_GPU_ERR_SHADOW 10u         // R4A: shadows requested but invalid caster or shadow creation failed
// Pass boundaries stamped by the HDR pre-pass, in encoding order. Boundary k
// closes pass k; boundary 0 is the start of the pre-pass.
#define SANG_GPU_STAMP_START 0u
#define SANG_GPU_STAMP_SHADOW 1u
#define SANG_GPU_STAMP_GBUFFER 2u
#define SANG_GPU_STAMP_SSAO 3u
#define SANG_GPU_STAMP_LIGHTING 4u
#define SANG_GPU_STAMP_REFLECT 5u
#define SANG_GPU_STAMP_FX 6u
#define SANG_GPU_STAMP_BLOOM 7u
#define SANG_GPU_STAMP_COMPOSITE 8u
#define SANG_GPU_STAMP_FXAA 9u
#define SANG_GPU_STAMP_UPSCALE 10u
#define SANG_GPU_TIMING_QUERIES 11u
#define SANG_GPU_ERR_TIMING 11u         // R4B: timestamps requested but features absent from device or creation failed
#define SANG_GPU_ERR_BLOOM 12u          // R5: bloom requested but bloom resource creation failed

// Error codes (sang_gpu_last_error): 0 = none.
#define SANG_GPU_ERR_NONE 0u
#define SANG_GPU_ERR_CAPACITY 1u      // vertices/indices/materials budget exceeded
#define SANG_GPU_ERR_BAD_ARG 2u       // slice lengths or indices invalid
#define SANG_GPU_ERR_GPU_INIT 4u      // GPU resource creation failed
#define SANG_GPU_ERR_NO_HOST 5u       // blood_linux_pre_next refused the attach


#define SANG_FACES_ONE 0  // single-sided materials: back faces culled
#define SANG_FACES_BOTH 1 // double-sided materials: nothing culled

// Axis-aligned box; empty while min[0] > max[0].
typedef struct { float min[3], max[3]; } SangBox3;

// Persistent R2 GPU model. The CPU copies are kept to allow the
// lazy creation of GPU buffers (the device is known only at pre-pass) and
// their recreation if the device changes. The GPU buffers are (re)created only at
// the model's first draw — UNIQUE upload, never re-uploaded per frame.
typedef struct {
    int used;
    // Slot generation: incremented at EVERY upload, preserved by free.
    // The public model_id encodes (generation << 8) | (slot + 1) — an old id
    // can never silently designate a new model reusing
    // the slot (validation of BOTH components in sang_gpu_model_of).
    uint32_t generation;
    uint64_t joint_count;
    // R9: static model (no joint, no palette per instance) and
    // opt-in occlusion cutout for static models (buildings/props).
    int is_static;
    int cutout_enabled;
    int cutout_prop;            // stands in the path: opened only above the prop height
    uint64_t vertex_count, index_count, material_count;
    // Copies CPU (upload_model).
    SangGpuSkinVertex *cpu_verts;
    uint32_t *cpu_indices;
    SangGpuModelMaterial *cpu_materials;
    // Staging of the current frame instances (begin_frame resets to zero).
    SangGpuInstance *cpu_instances;
    uint64_t instance_count, instance_cap;
    // Conservative culling bounds, built at upload. A skinned vertex is a convex
    // combination of its joint matrices applied to the bind position, so the
    // union of the posed joint boxes always contains the posed mesh.
    SangBox3 rest_box;          // vertices without any influence (static models: all)
    SangBox3 *joint_boxes;      // joint_count boxes of influenced bind positions
    // Ranges of inst_buf drawn this frame. [0, instance_count) always holds the
    // submission order; a culled view gets its own compacted copy after it.
    int no_shadow;              // never drawn in the shadow map
    uint64_t cam_first, cam_count;
    uint64_t cut_count;         // last instances of the camera range, near the cutout
    uint64_t one_sided_indices; // index_buf holds single-sided triangles first
    uint64_t shadow_first, shadow_count;
    int has_xray;
    // R6: texture slot configuration (upload_model_ex). cpu_mat_slots
    // has material_count entries (SANG_GPU_TEX_SLOT_NONE if no config);
    // cpu_slot_textures has slot_textures_count generational ids resolved at
    // again at bind group creation (a texture freed in the meantime →
    // explicit TEX_STATE failure, draw skipped — never a stale texture).
    uint32_t *cpu_mat_slots;
    uint64_t *cpu_slot_textures;
    uint64_t slot_textures_count;
    int has_tex_config;
    // Drawable for the current frame (pre-pass preparation succeeded).
    int frame_ok;
#if SANG_GPU_HAS_WGPU
    int gpu_ready;
    WGPUBuffer vert_buf;      // storage (vertex pulling) | CopyDst
    WGPUBuffer index_buf;     // index | CopyDst
    WGPUBuffer mat_buf;       // storage | CopyDst (taille exacte = material_count)
    WGPUBuffer inst_buf;      // storage | CopyDst
    uint64_t inst_buf_cap;
    WGPUBindGroup bg;         // group 1: materials + global palette + instances
    // R6: textured bind group (group 2) + its buffers.
    WGPUBuffer mat_slots_buf;   // storage | CopyDst (material_count × u32)
    WGPUBuffer tex_info_buf;    // uniform | CopyDst (8 × vec4 : w, h, max_lod, pad)
    WGPUBindGroup tex_bg;       // group 2 (shared tex_bgl layout)
    uint64_t tex_bg_generation; // global tex generation at bg creation
#endif
} SangGpuModel;

typedef struct {
    uint64_t host;
    int armed;
    int initialized;
    uint64_t last_error;

    // Submission of the current frame (CPU side), consumed by the pass at each
    // present. The camera, materials and clear persist between frames.
    SangGpuFrame frame;
    SangGpuVertex *verts;
    uint64_t vert_count, vert_cap;
    uint32_t *indices;
    uint64_t index_count, index_cap;
    SangGpuMaterial *materials;
    uint64_t material_count, material_cap;
    uint64_t mesh_count;
    uint64_t frames_rendered;

    // ---- R2: persistent GPU models + skinned instances ----
    // Models are uploaded ONCE (upload_model) and persist until
    // free_model; only the instances and joint palettes are
    // re-submitted each frame (begin_frame resets the R2 counters,
    // the pass does NOT consume the R2 instances — begin_frame discipline
    // explicit, documented in sang/gpu_skin.blood).
    SangGpuModel models[SANG_GPU_MAX_MODELS];
    uint64_t model_count;
    // Global staging of the frame joint palettes (mat4 column-major).
    float *palette_staging;
    uint64_t palette_count, palette_cap; // palette_count = staged matrices

    // Stats of the LAST passed frame (reset at the start of each
    // pre-pass) + static cumulative (model uploads, once each).
    uint64_t stat_draws, stat_instances, stat_indices, stat_bytes_frame;
    uint64_t stat_bytes_static;

    // ---- R3A: HDR deferred mode (CPU side) ----
    // Enabled only by sang_gpu_set_hdr_enabled (viewer flag --hdr-pbr);
    // otherwise the forward R1/R2 path is strictly unchanged.
    int hdr_enabled;
    SangGpuLight lights[SANG_GPU_MAX_LIGHTS];
    uint64_t light_count;
    SangGpuDeferred deferred; // params persistants (exposition, ambient, debug...)

    // ---- R4A: directional shadow map (CPU side) ----
    // Enabled only by sang_gpu_set_shadow_enabled (viewer flag --shadows,
    // combined with --hdr-pbr); otherwise all R1/R2/R3A paths are unchanged.
    int shadow_enabled;
    uint64_t shadow_caster;   // index into lights[] — MUST designate a directional
    SangGpuShadow shadow;     // light_vp + persistent bias/normal_offset/near/far
    uint64_t shadow_size;     // bounded [256, 4096], 1024 by default
    uint64_t stat_shadow_draws, stat_shadow_indices; // SEPARATE shadow pass stats

    // ---- R5: HDR bloom (CPU side) ----
    // Enabled only by sang_gpu_set_bloom_enabled (viewer flag --bloom,
    // combined with --hdr-pbr); DISABLED by default — without activation, all
    // R1/R2/R3A/R4A/R4B paths are strictly unchanged. Produces an effect
    // ONLY in the HDR deferred path (hdr_color exists only there) and ONLY
    // on the FINAL debug view (debug views bypass bloom as they
    // bypassent le tonemap).
    int bloom_enabled;
    SangGpuBloom bloom;       // staged config (threshold/knee/intensity/weights/radii)

    // ---- R7: environment / detail / fog (CPU side) ----
    // All DISABLED by default (flags = 0) → existing paths unchanged.
    SangGpuEnv env;           // staged uniform (flags = active bits + SSAO at upload)
    SangGpuEnvBake env_bake;
    uint8_t *ground_cpu; // ground map, RGBA8
    uint32_t ground_w, ground_h;
    int ground_dirty;
    float ssr_tiles[SANG_SSR_TILES_MAX][2]; // corners of the wet tiles
    uint32_t ssr_tile_count;
    float ssr_tiles_wet; // wetness they were listed for, < 0 = to do
    float ssr_strength; // reflections of the scene in water, 0 = off
    uint32_t env_active_flags; // handy copy of env.flags[0] on the CPU side (without SSAO bit)
    int env_any_ready;        // (unused outside GPU) R7 logical state armed

    // ---- R8: post-process (CPU side) ----
    // All flags are in post.flags (0 by default); bloom_quality = 0
    // (classic R5) by default, pyramid radius = 1.0. Without activation, the
    // R5/R3A path stays strictly unchanged.
    SangGpuPost post;
    int bloom_quality;         // 0 = classic R5 (default), 1 = 5-level pyramid
    float bloom_pyr_radius;    // radius of the taps (0.25..4.0)

    // ---- R9: FX (particles/ribbons/decals/cutout/silhouette, CPU) ----
    // Staged config + per-frame staging (the counters are reset to zero by
    // begin_frame and consumed by the pre-pass). Fixed capacities per mode.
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
    float fx_cutout_path[4];                 // origin x, z, span, height (0 = none)
    float fx_cutout_prop_height;
    float fx_cutout_path_box[4];             // ground min x, z, max x, z hidden by whatever hides it
    int fx_cutout_path_texels[4];            // first and last open texel of the field
    float fx_cutout_slope[2];                // ground travelled along the view ray per metre down
    uint8_t fx_cutout_sweep[SANG_GPU_CUTOUT_PATH_SIZE * SANG_GPU_CUTOUT_PATH_SIZE * 4u];
    int fx_cutout_swept, fx_cutout_sweep_dirty;
    uint8_t fx_cutout_path_px[SANG_GPU_CUTOUT_PATH_SIZE * SANG_GPU_CUTOUT_PATH_SIZE];
    int fx_cutout_path_dirty;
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
    uint64_t fx_overflow; // cumulative (capacity rejections), reset to zero by reset
    uint64_t stat_fx_sprite_count, stat_fx_ribbon_count, stat_fx_ribbon_point_count;
    uint64_t stat_fx_ribbon_segment_count, stat_fx_decal_count;
    uint64_t stat_fx_draws, stat_fx_sprite_draws, stat_fx_ribbon_draws, stat_fx_decal_draws;
    uint64_t stat_fx_silhouette_draws, stat_fx_cutout_active;

    // ---- R6: baseColor textures (CPU side) ----
    // Enabled only by sang_gpu_set_textures_enabled (viewer flag
    // --textures); DISABLED by default — without activation, all paths
    // R1..R5 are strictly unchanged (same WGSL modules, pipelines, bind
    // groups, uploads). Record table + global R1 slot config.
    int tex_enabled;
    SangGpuTexture textures[SANG_GPU_MAX_TEXTURES];
    uint64_t tex_count;         // records vivants
    uint64_t tex_generation;    // incremented at each upload/free (invalidates bind groups)
    // Global R1 config (sang_gpu_set_material_textures): parallel to the
    // R1 material table. r1_mat_slots[m] = slot or SANG_GPU_TEX_SLOT_NONE.
    uint32_t *r1_mat_slots;
    uint64_t r1_mat_slots_count;
    uint64_t *r1_slot_textures;
    uint64_t r1_slot_textures_count;
    uint64_t r1_tex_config_version; // incremented at each set_material_textures

#if SANG_GPU_HAS_WGPU
    // GPU objects, lazily created at the first pre-pass (we only have the device at
    // that moment). `device` is borrowed: it belongs to the host, never freed
    // here. `queue` is an OWNED reference (wgpuDeviceGetQueue is
    // ReturnedWithOwnership): obtained once at init, freed in
    // sang_gpu_release_gpu — never retaken each frame.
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
    WGPUBindGroupLayout skin_bgl0;      // group 0: frame uniform only
    WGPUBindGroupLayout skin_bgl1;      // group 1: materials + palette + instances
    WGPUPipelineLayout skin_pl;
    // R2 pipelines come in pairs, indexed by SANG_FACES_*: no fragment discard is
    // needed for back faces, so the depth is written before shading.
    WGPURenderPipeline skin_pipeline[2];
    WGPUBindGroup skin_frame_bg;        // group 0, uni_buf reference (shared R1)
    WGPUBuffer palette_buf;             // global storage of joint matrices
    // Compute readback (GPU vs CPU equivalence debug, created on demand).
    int compute_ready;
    WGPUShaderModule compute_shader;
    WGPUBindGroupLayout compute_bgl;
    WGPUPipelineLayout compute_pl;
    WGPUComputePipeline compute_pipeline;

    // ---- R3A GPU (HDR deferred) ----
    int hdr_ready;
    WGPUTextureFormat gbuf_fmt;         // HDR color: RGBA16Float, fallback RGBA32Float
    WGPUTexture gbuf_tex[SANG_GPU_GBUF_COUNT];
    WGPUTextureView gbuf_view[SANG_GPU_GBUF_COUNT];
    uint32_t gbuf_w, gbuf_h;
    uint64_t gbuf_recreations;
    WGPUTextureView gbuf_bg1_depth;     // depth_view used in deferred_bg1
    WGPUShaderModule deferred_shader;
    WGPUBindGroupLayout deferred_bgl0;  // uniform deferred + lights
    WGPUBindGroupLayout deferred_bgl1;  // 3 textures G-buffer + depth
    WGPUPipelineLayout deferred_pl;
    WGPURenderPipeline deferred_pipeline;
    WGPUBuffer deferred_uni_buf;
    WGPUBuffer lights_buf;
    WGPUBindGroup deferred_bg0;
    WGPUBindGroup deferred_bg1;
    // R21: baked light volume (2 2D array textures 128x128, 12 layers).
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
    WGPURenderPipeline r2_gbuf_pipeline[2]; // geometry R2 → G-buffer (entry fs_gbuffer)
    // R3A revised (review): linear HDR hdr_color image persisted between the
    // lighting pass and the composite pass (later glow lot). Never bound
    // as texture AND as attachment in the same pass.
    WGPUTexture hdr_color_tex;           // RGBA16Float (fallback RGBA32Float)
    WGPUTextureView hdr_color_view;      // RenderAttachment|TextureBinding|CopySrc
    WGPUShaderModule composite_shader;
    WGPUBindGroupLayout composite_bgl0;  // deferred uniform only
    WGPUBindGroupLayout composite_bgl1; // hdr_color + 3 G-buffer + depth
    WGPUPipelineLayout composite_pl;
    WGPURenderPipeline composite_pipeline;
    WGPUBindGroup composite_bg0;
    WGPUBindGroup composite_bg1;

    // ---- R4A GPU (shadow map directionnelle) ----
    // Shared group 2 lighting/composite: params + shadow map + sampler_comparison.
    // Created in try_init_hdr_format (always present, dummy when shadows off).
    WGPUBindGroupLayout shadow_bgl;
    WGPUSampler shadow_sampler;        // comparison LessEqual, nearest, clamp
    WGPUBuffer shadow_params_buf;      // real SangGpuShadow (written iff shadow active)
    WGPUBuffer shadow_dummy_params_buf;// zeroed forever (enabled = 0)
    WGPUTexture shadow_dummy_tex;      // 1×1 Depth32Float initialized to 1.0
    WGPUTextureView shadow_dummy_view;
    WGPUBindGroup shadow_bg_dummy;     // params dummy + map dummy + sampler
    // Lazily created at the first active shadow frame (init_shadow):
    int shadow_ready;
    WGPUTexture shadow_tex;            // Depth32Float RenderAttachment|TextureBinding
    WGPUTextureView shadow_view;
    uint32_t shadow_tex_size;
    uint64_t shadow_recreations;       // ONLY if size/config changes (not at screen resize)
    WGPUBuffer shadow_uni_buf;         // layout SangGpuFrame, view_proj = light_vp (VS depth-only)
    WGPUBindGroup shadow_bg_r1;        // bgl R1 : shadow_uni_buf + mat_buf
    WGPUBindGroup shadow_bg_skin0;     // skin_bgl0 : shadow_uni_buf
    WGPUBindGroup shadow_bg_deferred;  // shadow_bgl: real params + real map + sampler
    WGPURenderPipeline shadow_pipeline_r1; // depth-only, real R1 VS (vs_main)
    WGPURenderPipeline shadow_pipeline_r2; // depth-only, real skin VS (vs_main)

    // ---- R4B GPU (GPU timestamps on demand) ----
    // Timestamp QuerySet (5 writes: start of 3D pre-pass, after shadow, after
    // G-buffer, after lighting, after composite) + persistent resolve buffer.
    // The READBACK buffer is a TEMPORARY allocation at each call
    // (proven SangMapWait/sang_gpu_map_read pattern of the file — never a
    // reused persistent MapRead buffer, never a UAF on late callback).
    // Lazily created (init_timing) ONLY if the device has the features
    // (TimestampQuery + InsideEncoders) AND a period > 0; otherwise
    // timing_supported = 0 and any timing request → explicit error.
    int cull_enabled;               // out-of-view instances skipped (default on)
    uint64_t stat_cull_submitted, stat_cull_camera, stat_cull_shadow;
    int timing_supported;           // features present AND period > 0
    int timing_enabled;             // requested by the caller (gpu_timing_set_enabled)
    int timing_ready;               // QuerySet + resolve buffer created
    float timing_period_ns;         // wgpuQueueGetTimestampPeriod (ns/tick)
    WGPUQuerySet timing_query_set;  // SANG_GPU_TIMING_QUERIES timestamps
    WGPUBuffer timing_resolve_buf;  // QueryResolve | CopySrc (one u64 per query) — persistent
    uint64_t timing_last_ns[SANG_GPU_TIMING_QUERIES]; // last ticks read back (raw, before ×period)
    int timing_frame_complete;      // every pass boundary of the current pre-pass was stamped
    int timing_last_valid;          // are the timing_last_ns up to date AND ordered?

    // ---- R5 GPU (HDR bloom, DISABLED by default) ----
    // Lazily created at the first active bloom frame (init_bloom) then
    // recreated at resize / when hdr_color_view changes (ensure_bloom). Never
    // bound when bloom is off: the R3A/R4A/R4B path keeps its modules,
    // ORIGINAL pipelines and bind groups (SHA-256 no-regression).
    // Pass chain (fullscreen triangles, same encoder as the pre-pass):
    //   bright   : hdr_color → bloom[0] (half-resolution, soft-knee threshold)
    //   blur H   : bloom[0] → bloom[1] (half)      blur V : bloom[1] → bloom[0]
    //   down     : bloom[0] → bloom[2] (quarter, box 2×2)
    //   blur H   : bloom[2] → bloom[3] (quarter)     blur V : bloom[3] → bloom[2]
    //   composite+glow: hdr_color + weight×(bloom[0], bloom[2]) BEFORE
    //   exposure/tonemap → host target (SEPARATE bloom_composite pipeline).
    int bloom_ready;
    WGPUShaderModule bloom_shader;           // bright + blur + downsample
    WGPUShaderModule bloom_composite_shader; // composite + glow (SEPARATE module:
    // the original R3A composite module stays intact for the bloom off path)
    WGPUBindGroupLayout bloom_bgl0;          // group 0 : uniforme SangGpuBloomFrame
    WGPUBindGroupLayout bloom_bgl1;          // group 1: ONE source texture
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
    WGPUBindGroup bloom_bg0;                 // group 0 shared by offscreen passes
    // Ping-pong targets: [0]/[1] = half-resolution, [2]/[3] = quarter of
    // resolution. Format = gbuf_fmt (RGBA16Float, fallback RGBA32Float).
    WGPUTexture bloom_tex[4];
    WGPUTextureView bloom_view[4];
    uint32_t bloom_w, bloom_h;               // FULL SCREEN dimensions of the targets
    WGPUTextureView bloom_src_hdr_view;      // hdr_color_view bound in the bind groups
    WGPUBindGroup bloom_bg_bright;           // src = hdr_color_view
    WGPUBindGroup bloom_bg_blur_h0;          // src = view[0] → cible view[1]
    WGPUBindGroup bloom_bg_blur_v0;          // src = view[1] → cible view[0]
    WGPUBindGroup bloom_bg_downsample;       // src = view[0] → cible view[2]
    WGPUBindGroup bloom_bg_blur_h1;          // src = view[2] → cible view[3]
    WGPUBindGroup bloom_bg_blur_v1;          // src = view[3] → cible view[2]
    WGPUBindGroup bloom_bg_composite;        // group 3 : uniforme + view[0] + view[2]
    uint64_t bloom_recreations;              // creations/recreations of the targets

    // ---- R7 GPU (analytic environment / detail / fog) ----
    // Lazily created at the first frame where an R7 option is active
    // (init_env). Never bound when all is off → R3A pipelines/modules
    // original intact (byte-to-byte no-regression).
    int env_gpu_ready;
    WGPUBindGroupLayout env_bgl;      // group 3 lighting / group 1-2 geometry R1 : env uniform + AO texture
    WGPUShaderModule lighting_ext_shader;
    WGPUPipelineLayout lighting_ext_pl; // [deferred_bgl0, deferred_bgl1, shadow_bgl, env_bgl]
    WGPURenderPipeline lighting_ext_pipeline;
    WGPUBuffer env_uni_buf;           // SangGpuEnv
    WGPUShaderModule r1_detail_shader;     // R1 G-buffer + detail (without textures)
    WGPUShaderModule r1_detail_tex_shader; // R1 G-buffer + detail + textures
    WGPUPipelineLayout r1_detail_pl;       // [bgl, env_bgl]
    WGPUPipelineLayout r1_detail_tex_pl;   // [bgl, tex_bgl, env_bgl]
    WGPURenderPipeline r1_gbuf_detail_pipeline;
    WGPURenderPipeline r1_gbuf_detail_tex_pipeline;
    WGPUTexture env_map_tex, mat_tex;      // see gpu_surface.h
    WGPUTextureView env_map_view, mat_view;
    WGPUSampler env_map_samp, mat_samp;
    WGPUBuffer env_map_buf;                // SangGpuEnvBake
    WGPUBindGroupLayout env_map_bgl;
    WGPUBindGroup env_map_bg;
    WGPURenderPipeline env_map_pipeline;
    int env_map_dirty;
    WGPUTexture ground_tex;                // from ground_cpu
    WGPUTextureView ground_view;
    WGPUTexture ssr_tex;                   // half-resolution scene reflections
    WGPUTextureView ssr_view;
    WGPUBuffer ssr_buf;                    // SangGpuSsrFrame
    WGPUBindGroupLayout ssr_bgl, ssr_add_bgl;
    WGPUBindGroup ssr_bg, ssr_add_bg;      // reference the G-buffer views
    WGPURenderPipeline ssr_pipeline, ssr_add_pipeline;
    WGPUBindGroup env_bg;             // group env : env_uni_buf + vue AO (dummy si SSAO off)
    WGPUTextureView env_bg_ao_view;   // bound AO view (resize detection / SSAO)
    WGPUTexture ao_dummy_tex;         // 1×1 fake (never sampled when SSAO off)
    WGPUTextureView ao_dummy_view;
    WGPUSampler ao_sampler;          // linear (RGBA16Float) or nearest (fallback)
    uint64_t env_bg_gbuf_w, env_bg_gbuf_h;

    // ---- R8 GPU (post-process: SSAO, pyramid bloom, FXAA, extended composite) ----
    // Lazily created at the first frame where an R8 option is active
    // (init_post / init_bloom_pyr) then freed by release_post (called by
    // release_hdr). Never bound when all is off.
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
    WGPUTexture ldr_tex;              // offscreen tonemapped target for FXAA (format target_fmt)
    WGPUTextureView ldr_view;
    uint32_t post_tex_w, post_tex_h;
    uint64_t post_epoch;              // incremented at each ssao/ldr recreation (invalidates env_bg)
    uint64_t ssao_recreations;
    uint64_t env_bg_epoch;
    // Extended composite / FXAA
    WGPUShaderModule composite_ext_shader;
    WGPUBindGroupLayout post_comp_bgl3; // group 3 : uniforme post + bloom_a + bloom_b + sampler
    WGPUPipelineLayout composite_ext_pl; // [composite_bgl0, composite_bgl1, shadow_bgl, post_comp_bgl3]
    WGPURenderPipeline composite_ext_pipeline; // cible target_fmt
    WGPUBuffer post_frame_buf;          // SangGpuPostFrame
    WGPUBindGroup post_ext_bg;
    WGPUTextureView post_ext_view_a, post_ext_view_b;
    WGPUSampler post_linear_sampler;    // linear if gbuf_fmt filterable, nearest otherwise
    WGPUShaderModule fxaa_shader;
    WGPUBindGroupLayout fxaa_bgl0;      // group 0 : uniforme post
    WGPUBindGroupLayout fxaa_bgl1;      // group 1 : ldr texture + sampler
    WGPUPipelineLayout fxaa_pl;
    WGPURenderPipeline fxaa_pipeline;
    WGPUBindGroup fxaa_bg0;
    WGPUBindGroup fxaa_bg1;
    WGPUTextureView fxaa_ldr_view;
    WGPUSampler fxaa_sampler;          // linear clamp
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

    // ---- R9 GPU (transparent FX + cutout/silhouette) ----
    int fx_gpu_ready;
    WGPUBindGroupLayout fx_bgl;
    WGPUPipelineLayout fx_pl;
    WGPUShaderModule fx_shader;
    WGPUBindGroup fx_bg;
    WGPUTextureView fx_bg_depth_view, fx_bg_g0_view;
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
    WGPUBindGroup cutout_bg, cutout_prop_bg;
    WGPUBuffer cutout_uni_buf, cutout_prop_buf;
    WGPUTexture cutout_path_tex;
    WGPUTextureView cutout_path_view;
    WGPUSampler cutout_path_samp;
    WGPUShaderModule r1_cutout_shader, r1_cutout_tex_shader, r2_cutout_shader;
    WGPUPipelineLayout r1_cutout_pl, r1_cutout_tex_pl, r2_cutout_pl;
    WGPURenderPipeline r1_gbuf_cutout_pipeline, r1_gbuf_cutout_tex_pipeline;
    WGPURenderPipeline r2_gbuf_cutout_pipeline[2];

    // ---- XRAY: masked silhouette (fx mode 7), pass with inverted depth ----
    int xray_enabled;
    float xray_color[3];
    float xray_params[4];
    WGPUBindGroupLayout xray_bgl;
    WGPUBindGroup xray_bg;
    WGPUBuffer xray_uni_buf;
    WGPUPipelineLayout xray_pl;
    WGPUShaderModule xray_shader;
    WGPURenderPipeline r2_gbuf_xray_pipeline;

    // ---- R6 GPU (baseColor textures, DISABLED by default) ----
    // Lazily created at the first pre-pass with tex_enabled (init_tex),
    // then the GPU objects of textures as the draws that
    // reference them (ensure_texture_gpu). Never bound when tex_enabled = 0:
    // the original modules/pipelines/bind groups remain the ones used.
    int tex_ready;
    WGPUBindGroupLayout tex_bgl;             // shared layout (group 1 R1 / group 2 R2)
    WGPUShaderModule r1_tex_shader;          // textured R1 module (shared vs_main)
    WGPUShaderModule r2_tex_shader;          // textured R2 module (shared vs_main)
    WGPUPipelineLayout r1_tex_pl;            // [bgl R1, tex_bgl]
    WGPUPipelineLayout r2_tex_pl;            // [skin_bgl0, skin_bgl1, tex_bgl]
    WGPURenderPipeline r1_tex_pipeline;      // textured forward R1 (fs_main_tex)
    WGPURenderPipeline r2_tex_pipeline[2];      // textured forward R2 (fs_main_tex)
    WGPURenderPipeline r1_gbuf_tex_pipeline; // geometry R1 → textured G-buffer
    WGPURenderPipeline r2_gbuf_tex_pipeline[2]; // geometry R2 → textured G-buffer
    int gbuf_tex_ready;                      // textured gbuf pipelines created (gbuf format known)
    // INTERNAL 1×1 white fallback (not in the id table): occupies the slots
    // unused by the bind groups (WebGPU requires valid views everywhere); it
    // is NEVER sampled for a NONE slot (early-return shader).
    int white_ready;
    WGPUTexture white_tex;
    WGPUTextureView white_view;
    WGPUSampler white_samp;
    // Shared 'all NONE' bind group: mat_slots = [NONE], 8 × fallback
    // white. Used for models WITHOUT texture config and for R1
    // without config — at any group index (same layout).
    WGPUBuffer dummy_mat_slots_buf;
    WGPUBuffer dummy_tex_info_buf;
    WGPUBindGroup tex_bg_dummy;
    // Global R1: buffers + textured bind group (group 1), rebuilt when the
    // config or the tex generation changes (key = version + generation + count).
    WGPUBuffer r1_mat_slots_buf;
    WGPUBuffer r1_tex_info_buf;
    WGPUBindGroup r1_tex_bg;
    // R6 R1: validity key of the R1 bind group in THREE fields compared
    // separately — the old XOR key (config_version ^ generation<<8 ^
    // material_count<<20) had fields that overlapped and could
    // collide (false 'unchanged' → stale bind group reused).
    uint64_t r1_tex_bg_cfg_version;
    uint64_t r1_tex_bg_tex_generation;
    uint64_t r1_tex_bg_material_count;
#endif
    uint64_t pipelines_created;
} SangGpu;

// Pipeline counter: every creation goes through this wrapper so that the
// tests check that no pipeline is created at first use in game.
static WGPURenderPipeline sang_gpu_counted_pipeline(SangGpu *s, WGPUDevice dev,
                                                    const WGPURenderPipelineDescriptor *desc) {
    WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(dev, desc);
    if (p) s->pipelines_created += 1uLL;
    return p;
}

// Builds the SANG_FACES_ONE / SANG_FACES_BOTH pair of an R2 pipeline. On failure
// both slots stay NULL and 0 is returned.
static int sang_gpu_make_faces(SangGpu *s, WGPUDevice dev, WGPURenderPipelineDescriptor *desc,
                               WGPURenderPipeline out[2]) {
    desc->primitive.cullMode = WGPUCullMode_Back;
    WGPURenderPipeline one = sang_gpu_counted_pipeline(s, dev, desc);
    desc->primitive.cullMode = WGPUCullMode_None;
    WGPURenderPipeline both = sang_gpu_counted_pipeline(s, dev, desc);
    if (!one || !both) {
        if (one) wgpuRenderPipelineRelease(one);
        if (both) wgpuRenderPipelineRelease(both);
        out[SANG_FACES_ONE] = out[SANG_FACES_BOTH] = NULL;
        return 0;
    }
    out[SANG_FACES_ONE] = one;
    out[SANG_FACES_BOTH] = both;
    return 1;
}

// Format of G-buffer target `i` (layout: see SANG_GBUF_OUT_WGSL).
static WGPUTextureFormat sang_gpu_gbuf_format(const SangGpu *s, uint32_t i) {
    if (i == 0u) return WGPUTextureFormat_RGB10A2Unorm;
    if (i == 1u) return WGPUTextureFormat_RGBA8UnormSrgb;
    return wgpuDeviceHasFeature(s->device, WGPUFeatureName_RG11B10UfloatRenderable)
        ? WGPUTextureFormat_RG11B10Ufloat : s->gbuf_fmt;
}

static void sang_gpu_release_faces(WGPURenderPipeline p[2]) {
    for (int i = 0; i < 2; i++) {
        if (p[i]) wgpuRenderPipelineRelease(p[i]);
        p[i] = NULL;
    }
}

static SangGpu g_sang;
static int sang_gpu_ensure_vol(SangGpu *s);
static void sang_gpu_apply_vol_uniform(SangGpu *s);

static void sang_gpu_pre_pass(void *ctx, void *device, void *encoder, void *target_view,
                              uint32_t width, uint32_t height, uint32_t target_format);
static void sang_gpu_free_model_slot(SangGpuModel *m);
// R6: texture helpers (defined below; used from sang_gpu_reset).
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
// R6: textured module/pipeline helpers (defined below, used by
// init_gpu/init_skin and the pre-pass).
static WGPUShaderModule sang_gpu_make_module2(WGPUDevice dev, const char *prefix, const char *src);
static char *sang_gpu_concat4(const char *a, const char *b, const char *c, const char *d);
static char *sang_gpu_concat5(const char *a, const char *b, const char *c, const char *d, const char *e);
static int sang_gpu_init_tex(SangGpu *s);
static void sang_gpu_release_tex(SangGpu *s);
static int sang_gpu_ensure_texture_gpu(SangGpu *s, SangGpuTexture *t);
static int sang_gpu_ensure_gbuf_tex_pipelines(SangGpu *s);
// R7: environment helpers (freed by release_hdr).
static void sang_gpu_release_env(SangGpu *s);
static int sang_gpu_init_env(SangGpu *s);
static int sang_gpu_ensure_env_bg(SangGpu *s, WGPUTextureView ao_view);
static WGPURenderPipeline sang_gpu_make_post_pipeline(SangGpu *s, WGPUShaderModule module, WGPUPipelineLayout layout,
                                                      const char *entry, WGPUTextureFormat fmt);
static WGPURenderPipeline sang_gpu_make_blended_pipeline(SangGpu *s, WGPUShaderModule module, WGPUPipelineLayout layout,
                                                         const char *entry, WGPUTextureFormat fmt,
                                                         const WGPUBlendState *blend);
static char *sang_gpu_concat_n(const char *const *parts, size_t count);
// R8: post-process helpers (freed by release_hdr).
static void sang_gpu_release_post(SangGpu *s);
static int sang_gpu_init_post(SangGpu *s);
static int sang_gpu_ensure_post_tex(SangGpu *s, uint32_t w, uint32_t h);
static int sang_gpu_ensure_post_ext_bg(SangGpu *s, WGPUTextureView a, WGPUTextureView b);
static int sang_gpu_ensure_fxaa_bg(SangGpu *s);
static void sang_gpu_release_bloom_pyr(SangGpu *s);
static int sang_gpu_init_bloom_pyr(SangGpu *s);
static int sang_gpu_ensure_bloom_pyr(SangGpu *s, uint32_t w, uint32_t h);
// R9: FX + cutout (freed by release_hdr).
static void sang_gpu_release_fx(SangGpu *s);
static int sang_gpu_init_fx(SangGpu *s);
static int sang_gpu_ensure_fx_bg(SangGpu *s);
static void sang_gpu_release_cutout(SangGpu *s);
static int sang_gpu_init_cutout(SangGpu *s);
static void sang_gpu_fx_clear_staging(SangGpu *s);
static int sang_gpu_fx_alloc_staging(SangGpu *s);
#endif

// ---------------------------------------------------------------------------
// Renderer WGSL: world positions → clip via view_proj (the rasterizer does the
// near/far clipping on clip positions, w included); depth test/write wired
// on the pipeline side. R1 shading: lambertian diffuse + ambient + emissive + specular
// Blinn approximated driven by metallic/roughness. Linear output: the target
// sRGB du host encode.
// The WGSL sources are only used by the WGPU path: kept under
// #if so that the build without webgpu headers stays clean under -Werror.
// ---------------------------------------------------------------------------
#if SANG_GPU_HAS_WGPU
// G-buffer layout, 12 bytes per pixel:
//   g0 RGB10A2Unorm   : octahedral normal (xy), roughness (z), w in thirds:
//                       0 = no normal, 1 = plain, 2 = fixed scenery (static model):
//                       takes the world-space materials, reveals flagged decals
//   g1 RGBA8UnormSrgb : base color (rgb), metallic (a)
//   g2 RG11B10Ufloat  : emissive HDR; the HDR color format on adapters that
//                       cannot render to RG11B10
#define SANG_GBUF_OUT_WGSL \
    "struct GOut {\n" \
    "    @location(0) g0: vec4<f32>,\n" \
    "    @location(1) g1: vec4<f32>,\n" \
    "    @location(2) g2: vec4<f32>,\n" \
    "};\n" \
    "fn gbuf_pack(n: vec3<f32>, rough: f32, surface: bool) -> vec4<f32> {\n" \
    "    let s = abs(n.x) + abs(n.y) + abs(n.z);\n" \
    "    if (!(s > 0.0)) { return vec4<f32>(0.0, 0.0, rough, 0.0); }\n" \
    "    var o = n.xy / s;\n" \
    "    if (n.z < 0.0) {\n" \
    "        o = (1.0 - abs(o.yx)) * select(vec2<f32>(-1.0), vec2<f32>(1.0), o >= vec2<f32>(0.0));\n" \
    "    }\n" \
    "    // 1022 steps: 0 and +-1 are exact, so axis-aligned faces keep their normal.\n" \
    "    return vec4<f32>((o * 511.0 + 511.0) / 1023.0, rough, select(1.0, 2.0, surface) / 3.0);\n" \
    "}\n"
#define SANG_GBUF_UNPACK_WGSL \
    "fn gbuf_unpack(g: vec4<f32>) -> vec4<f32> {\n" \
    "    if (g.w < 0.2) { return vec4<f32>(0.0, 0.0, 0.0, g.z); }\n" \
    "    let o = (g.xy * 1023.0 - 511.0) / 511.0;\n" \
    "    var n = vec3<f32>(o, 1.0 - abs(o.x) - abs(o.y));\n" \
    "    let k = max(-n.z, 0.0);\n" \
    "    n = vec3<f32>(n.xy + select(vec2<f32>(k), vec2<f32>(-k), n.xy >= vec2<f32>(0.0)), n.z);\n" \
    "    return vec4<f32>(normalize(n), g.z);\n" \
    "}\n"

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
    "    // Clamp of the material index on the shader side against the real count (params.y),\n"
    "    // so that a submission stays valid whatever the order of calls.\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    // Degenerate normal: length then division only if > 0, otherwise 0\n"
    "    // (never a NaN produced by normalize of a zero vector).\n"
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
    "    // Specular antialiasing (R13): widen the roughness according to the variation\n"
    "    // of normal at the screen — softens the specular highlights (curved metal).\n"
    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    let rough_aa = clamp(rough + nvar * 0.8, 0.0, 1.0);\n"

    "    let spec_power = 8.0 + 120.0 * (1.0 - rough_aa);\n"
    "    let spec = pow(max(dot(n, h), 0.0), spec_power) * clamp(m.metallic, 0.0, 1.0) * (1.0 - rough_aa);\n"
    "    let lit = m.base_color.rgb * (ambient + (1.0 - ambient) * ndl)\n"
    "        + m.emissive.rgb + vec3<f32>(spec * 0.25);\n"
    "    return vec4<f32>(lit, 1.0);\n"
    "}\n"
    // R3A: second fragment entry of the R1 module — writes the deferred G-buffer
    // (3 targets, see SANG_GBUF_OUT_WGSL) instead of shading in forward. Same VS, same
    // bind groups.
    SANG_GBUF_OUT_WGSL
    "@fragment\n"
    "fn fs_gbuffer(in: FIn) -> GOut {\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    var out: GOut;\n"
    "    out.g0 = gbuf_pack(n, clamp(m.roughness, 0.0, 1.0), false);\n"
    "    out.g1 = vec4<f32>(m.base_color.rgb, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

// ---------------------------------------------------------------------------
// WGSL R2 — GPU skinning 4 influences + instancing, in vertex pulling: the
// vertex shader reads the vertices in a storage buffer indexed by
// @builtin(vertex_index) (which, in indexed draw, equals the value of the index buffer
// + baseVertex). NO vertex buffer / attribute layout: the layout is that of
// the WGSL struct, shared with the readback compute. The skinning function
// is a SINGLE C text inserted in both modules (render and compute): it
// cannot diverge. It references a global named `palette`, declared by
// each module at its own group/binding.
//
// Semantics reproduced from the CPU (sang/glb.blood skin_rigged_primitive):
//   - influences with weight <= 0 ignored (the joint index is read only if w>0);
//   - acc_p += (palette[base+j] * vec4(p,1)).xyz * w, same for normal with w=0;
//   - wsum > 1e-6 : position = acc_p * (1/wsum), normale = normalize(acc_n/wsum) ;
//   - otherwise: BIND position and normal kept (bit-exact).
// Documented difference: WGSL normalization (length then division) is not
// bit-identical to the CPU normalization scaled by max-component; the equivalence
// is measured with a tolerance (1e-4), not claimed bit-exact outside cases
// zero weights.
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
    "    model: mat4x4<f32>,\n"     // 0..64, applied AFTER skinning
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

// Shared skinning function (references the global `palette`).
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

// R2 render module: group 0 = frame uniform (shared with R1 via uni_buf);
// group 1 = model materials (FS), global palette (VS), instances (VS).
// Storage buffers per stage: VS reads verts+palette+instances (3 storage +
// 1 uniform), FS reads materials (1 storage + 1 uniform) — within the limits
// default WebGPU (8 storage per stage).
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
    "    // Model transformation AFTER skinning (like the CPU: full point,\n"
    "    // normal: linear part then renormalized).\n"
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
    "    if (mode == 7u) { return out; } // XRAY: masked silhouette, drawn by fs_gbuffer_xray\n"
    "    let cut = fx0.y;\n"
    "    let band_w = max(fx0.z, 0.01);\n"
    "    let freq = max(fx0.w, 0.01);\n"
    "    let dark_mix = clamp(fx1.x, 0.0, 1.0);\n"
    "    let scan = fx1.yzw;\n"
    "    let edge = fx2.xyz;\n"
    "    // fx2.w: global multiplier of the above emissive (1.0 if <= 0),\n"
    "    // attenuates the first plane without touching the finished bottom nor the dark volume.\n"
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
    "    // Clamp against the real count of the model: the bind group bounds the buffer\n"
    "    // materials to material_count * 48 bytes, arrayLength gives the exact count.\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    // Back faces of single-sided materials never get here: they are culled by\n"
    "    // the pipeline. An inverted face can only be a double-sided material.\n"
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
    "    // Specular antialiasing (R13): widen the roughness according to the variation\n"
    "    // of normal at the screen — softens the specular highlights (curved metal).\n"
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
    // R3A: second fragment entry of the skin module — writes the deferred G-buffer.
    // Same VS (skinning + instancing), same single-face backface discard and
    // normal flip as fs_main; instance tint applied to base/emissive.
    SANG_GBUF_OUT_WGSL
    "@fragment\n"
    "fn fs_gbuffer(in: FIn) -> GOut {\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let base = m.base_color * in.tint;\n"
    "    let emis = m.emissive * in.tint;\n"
    "    let glow = skin_glow_emissive(emis.rgb, m.flags, m.pad, in.world_pos, frame.params.z);\n"
    "    let fxr = apply_instance_fx(base.rgb, glow, in.world_pos, in.fx0, in.fx1, in.fx2, frame.params.z);\n"
    "    var out: GOut;\n"
    "    out.g0 = gbuf_pack(n, clamp(m.roughness, 0.0, 1.0), (m.flags & 8u) != 0u);\n"
    "    out.g1 = vec4<f32>(fxr.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(fxr.glow, 0.0);\n"
    "    return out;\n"
    "}\n";

// ---------------------------------------------------------------------------
// WGSL XRAY — masked silhouette (fx mode 7). Redrawn in the
// G-buffer with INVERSE depth test (Greater, without write) and fusion
// additive on the only emissive target g2 (g0/g1 in writeMask None): only
// the fragments HIDDEN by a decor pass, the visible part stays normal.
// Stable grid at the screen, contour by Fresnel, slow sweep of a line of
// scan. Global parameters in xray (group 2); opacity/density per instance
// in fx0.y / fx0.z (mode 7, set by sang_gpu_submit_instance_fx).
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
// WGSL R6 — shared texture group (R1: group 1 / R2: group 2) + function
// baseColor sampling. The group number is injected by the macro
// SANG_TEX_GROUP_WGSL(G). Contenu du groupe :
//   binding 0       : uniform TexInfo (8 × vec4: w, h, max_lod, pad per slot)
//   binding 1       : storage mat_slots (1 u32 per material; 0xFFFFFFFF=NONE)
//   bindings 2..9   : 8 samplers (one per slot, mapped from the glTF params)
//   bindings 10..17 : 8 2D textures RGBA8UnormSrgb (MATERIAL sRGB decoding)
// Sampling uses textureSampleLevel at EXPLICIT LOD (computed at the head
// of shader from dpdx/dpdy in UNIFORM flow): allowed in control flow
// not uniform (the slot varies per material in a same draw), unlike
// textureSample with implicit derivatives. Slot NONE → early-return (1,1,1) WITHOUT
// sampling: base_color × 1.0 is bit-identical (IEEE 754) to the path without
// textures — proven by A/B SHA-256 in the R6 proof script.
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

// Textured R1 FS: same computations as fs_main/fs_gbuffer, with the baseColor
// multiplied by the texture sample. Slot NONE → tex = (1,1,1) and
// fl(a × 1.0) = a (IEEE): output bit-identical to the path without textures.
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
    "    // Specular antialiasing (R13): widen the roughness according to the variation\n"
    "    // of normal at the screen — softens the specular highlights (curved metal).\n"
    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    let rough_aa = clamp(rough + nvar * 0.8, 0.0, 1.0);\n"

    "    let spec_power = 8.0 + 120.0 * (1.0 - rough_aa);\n"
    "    let spec = pow(max(dot(n, h), 0.0), spec_power) * clamp(m.metallic, 0.0, 1.0) * (1.0 - rough_aa);\n"
    "    let tex = sample_base_color(in.mat_ix, in.uv, dx, dy);\n"
    "    let lit = (m.base_color.rgb * tex) * (ambient + (1.0 - ambient) * ndl)\n"
    "        + m.emissive.rgb + vec3<f32>(spec * 0.25);\n"
    "    return vec4<f32>(lit, 1.0);\n"
    "}\n"
    SANG_GBUF_OUT_WGSL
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
    "    out.g0 = gbuf_pack(n, clamp(m.roughness, 0.0, 1.0), false);\n"
    "    out.g1 = vec4<f32>(m.base_color.rgb * tex, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

// Textured R2 FS: same computations as fs_main/fs_gbuffer of the skin module
// (single-face backface discard + normal flip + instance tint), with
// the baseColor multiplied by the sample. dx/dy are computed BEFORE the
// discard (uniform flow for the derivatives). Slot NONE → bit-identical.
static const char SANG_GPU_SKIN_RENDER_TEX_FS_WGSL[] =
    "@fragment\n"
    "fn fs_main_tex(in: FIn) -> @location(0) vec4<f32> {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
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
    "    // Specular antialiasing (R13): widen the roughness according to the variation\n"
    "    // of normal at the screen — softens the specular highlights (curved metal).\n"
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
    SANG_GBUF_OUT_WGSL
    "@fragment\n"
    "fn fs_gbuffer_tex(in: FIn) -> GOut {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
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
    "    out.g0 = gbuf_pack(n, clamp(m.roughness, 0.0, 1.0), (m.flags & 8u) != 0u);\n"
    "    out.g1 = vec4<f32>(fxr.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(fxr.glow, 0.0);\n"
    "    return out;\n"
    "}\n";

// R2 compute module (equivalence debug): reapplies the SAME skinning as the
// vertex shader (same function text) and writes world positions/normals
// skinned into storage buffers reread by sang_gpu_debug_skinned.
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
// WGSL R3A — TWO separate modules (orchestrator review: hdr_color image
// linear HDR persisted between lighting and composite, for the glow lot).
//   1. SANG_GPU_LIGHTING_WGSL: fullscreen, reads the G-buffer + depth by
//      textureLoad (no sampler), world position reconstruction via
//      inv_view_proj, lighting direct PBR (GGX/Smith/Schlick, attenuation
//      1/d² + range window, spot cone smoothstep), diffuse ambient,
//      added HDR emissive -> writes the LINEAR HDR color in hdr_color
//      (RGBA16Float, fallback RGBA32Float), WITHOUT exposure nor tonemap.
//      The background (depth == 1) writes linear clear_color there: the composite
//      tonemaps the WHOLE image, including the background (coherent exposure —
//      documented choice, revised in review).
//   2. SANG_GPU_COMPOSITE_WGSL : fullscreen, lit hdr_color (+ G-buffer
//      for the debug views) -> exposure + ACES fitted tonemap then
//      LINEAR output to the host sRGB view (hardware encoding once
//      only). The debug views read the G-buffer directly and
//      BYPASS the tonemap. hdr_color is never bound as texture AND
//      as attachment in the same pass (lighting writes it, composite
//      reads it) — no usage conflict.
// The maths are the MIRROR of sang/hdr_math.blood (tested against
// independent Python values); absence of divergence proven by the probes
// of end-to-end pixels of the viewer --hdr-pbr and the hdr_color readback.
// ---------------------------------------------------------------------------
// R4A: WGSL shadow chunk SHARED between the lighting and composite modules
// (concatenated at module creation — ONE single source of truth).
// Group 2 : params shadow + shadow map Depth32Float + sampler_comparison.
// The visibility only multiplies the direct contribution of the caster light
// designated (index in params2.z); ambient/emissive/other lights unchanged.
static const char SANG_GPU_SHADOW_WGSL[] =
    "struct ShadowParams {\n"
    "    light_vp: mat4x4<f32>,\n"
    "    params: vec4<f32>,   // x = constant bias, y = normal_offset, z = texel_size, w = enabled\n"
    "    params2: vec4<f32>,  // x = near, y = far, z = index caster, w = taille map\n"
    "    params3: vec4<f32>,  // R4B PCSS : x = mode (0=PCF,1=PCSS), y = softness,\n"
    "                         // z = world_per_texel, w = max_radius_texels\n"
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
    // EXACT mirror of the pure Blood maths sang::gpu_pcss (tested vs Python).
    // RAW depth read by textureLoad (nearest, clamped coords):
    // no sampler_comparison here — we compare manually z_ref <= d,
    // like the pure one. textureLoad is exempt from uniform flow (fs_lighting has
    // early-returns that are not uniform on the background).
    "fn pcss_load(ouv: vec2<f32>) -> f32 {\n"
    "    let dims = vec2<i32>(textureDimensions(shadow_map));\n"
    "    let coord = clamp(vec2<i32>(ouv * vec2<f32>(dims)), vec2<i32>(0), dims - vec2<i32>(1));\n"
    "    return textureLoad(shadow_map, coord, 0);\n"
    "}\n"
    // Unit disk table (8 samples) — IDENTICAL to gpu_pcss_disk.
    "const PCSS_DISK = array<vec2<f32>, 8>(\n"
    "    vec2<f32>(-0.326, -0.406), vec2<f32>(-0.840, -0.074),\n"
    "    vec2<f32>(-0.696, 0.457), vec2<f32>(-0.203, 0.621),\n"
    "    vec2<f32>(0.962, -0.195), vec2<f32>(0.473, -0.480),\n"
    "    vec2<f32>(0.519, 0.767), vec2<f32>(0.185, -0.893),\n"
    ");\n"
    // Filtering radius in texels — ORTHOGRAPHIC: NO (zr−zb)/zb
    // perspective. Δd_world = max(z_ref−avg_zb,0)×(far−near); penumbra =
    // Δd×softness; radius = clamp(penumbra/world-per-texel, 1, max_radius).
    "fn pcss_radius(z_ref: f32, avg_zb: f32) -> f32 {\n"
    "    let mpt = sh.params3.z;\n"
    "    let maxr = sh.params3.w;\n"
    "    if (mpt <= 0.0 || sh.params2.y <= sh.params2.x || maxr < 1.0) { return 1.0; }\n"
    "    let dz = max(z_ref - avg_zb, 0.0);\n"
    "    let dist_world = dz * (sh.params2.y - sh.params2.x);\n"
    "    let r = dist_world * sh.params3.y / mpt;\n"
    "    return clamp(r, 1.0, maxr);\n"
    "}\n"
    // Full PCSS: blocker search (4×4 grid in the radius square
    // max_radius texels) → average depth of blockers → variable radius →
    // filtering center + 8 disk. No blocker → 1.0 EXACT. Contact (dz→0) →
    // min radius 1 texel (sharp); distant blocker → larger radius (soft).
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
    // Blocker search: 4×4 grid; taps outside map ignored (not blockers).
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
    // Filtering: center + 8 disk at the scale of the variable radius.
    "    var fs = 0.0;\n"
    "    let dc = pcss_load(uv);\n"
    "    if (z_ref <= dc) { fs = fs + 1.0; }\n"
    "    for (var k = 0; k < 8; k = k + 1) {\n"
    "        let ouv = uv + PCSS_DISK[k] * radius * texel;\n"
    // R4A review (kept in PCSS): EVERY tap outside [0,1] → 1.0 (lit),
    // NEVER clamp-to-edge reusing the edge depth.
    "        if (ouv.x < 0.0 || ouv.x > 1.0 || ouv.y < 0.0 || ouv.y > 1.0) {\n"
    "            fs = fs + 1.0;\n"
    "        } else {\n"
    "            let d = pcss_load(ouv);\n"
    "            if (z_ref <= d) { fs = fs + 1.0; }\n"
    "        }\n"
    "    }\n"
    "    return fs / 9.0;\n"
    "}\n"
    // PCF 3×3 visibility of the caster. EXPLICIT and safe behavior outside map:
    // behind the light camera (w <= 0) or outside [0,1]³ in ndc → 1.0 (lit),
    // never NaN. textureSampleCompareLevel (explicit level 0): exempt from
    // the uniform flow requirement (fs_lighting has early-returns not
    // uniform on the background). CONSTANT bias subtracted from the reference +
    // world normal-offset applied to the position (slope-scale not implemented
    // in R4A — documented limit).
    "fn shadow_visibility(wp: vec3<f32>, n: vec3<f32>) -> f32 {\n"
    // R4B: mode dispatch AT THE HEAD — when the mode is PCF (params3.x = 0,
    // default), this if is false and the R4A PCF code below executes
    // TEXTUALLY IDENTICAL (byte-to-byte no-regression proven by SHA-256
    // in scripts/verify — R4A fma lesson: never change the expression
    // PCF itself). fs_lighting and fs_composite are UNCHANGED.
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
    // R4A review: z_ref outside [0,1] AFTER bias → explicit lit (1.0),
    // never a degenerate comparison.
    "    if (z_ref < 0.0 || z_ref > 1.0) { return 1.0; }\n"
    "    let t = sh.params.z;\n"
    "    var sum = 0.0;\n"
    "    for (var dy = -1; dy <= 1; dy = dy + 1) {\n"
    "        for (var dx = -1; dx <= 1; dx = dx + 1) {\n"
    "            let ouv = uv + vec2<f32>(f32(dx), f32(dy)) * t;\n"
    // R4A review: EVERY tap outside [0,1] contributes 1.0 (lit) — NEVER
    // clamp-to-edge that would reuse the edge depth and create a false
    // shadow outside map. The center is already validated above; here these are the
    // 8 neighbor taps near the edges/corners of the light camera.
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
    "@group(0) @binding(1) var<uniform> lights: array<Light, 64>;\n"
    "@group(1) @binding(0) var gb0: texture_2d<f32>;\n"
    SANG_GBUF_UNPACK_WGSL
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
    "    let g0 = gbuf_unpack(textureLoad(gb0, coord, 0));\n"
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

    "    // Specular antialiasing (R13): roughness widened by the variation of\n"
    "    // screen normal read in the G-buffer.\n"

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
    "    let count = min(u32(def.params.w), 64u);\n"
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
    // R4A: the PCF visibility only multiplies the direct contribution of the
    // designated caster light (index params2.z). vis = 1.0 exact when the
    // shadows are off → multiplication by 1.0 bit-identical in f32 (the
    // R3A proofs stay strictly unchanged).
    // R4A review fix 3: the path WITHOUT shadow keeps the R3A expression
    // TEXTUALLY IDENTICAL (else branch) — the byte-to-byte no-regression
    // is proven by SHA-256 in scripts/verify (a simple '× vis' with
    // vis=1.0 changed 1 byte out of 1.2 M due to different fma contraction).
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
    SANG_GBUF_UNPACK_WGSL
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
    "        let g0 = gbuf_unpack(textureLoad(gb0, coord, 0));\n"
    "        return vec4<f32>(g0.xyz * 0.5 + vec3<f32>(0.5), 1.0);\n"
    "    }\n"
    "    if (debug_view == 2u) {\n"
    "        let g1 = textureLoad(gb1, coord, 0);\n"
    "        return vec4<f32>(g1.rgb, 1.0);\n"
    "    }\n"
    "    if (debug_view == 3u) {\n"
    "        // Depth PERSPECTIVE linearized: lin = (n·f)/(f − z·(f−n)).\n"
    "        let z = textureLoad(gb_depth, coord, 0);\n"
    "        let n = def.params2.z;\n"
    "        let f = def.params2.w;\n"
    "        let lin = (n * f) / max(f - z * (f - n), 1e-6);\n"
    "        return vec4<f32>(vec3<f32>(clamp01(lin / f)), 1.0);\n"
    "    }\n"
    "    if (debug_view == 7u) {\n"
    "        // Depth ORTHOGRAPHIC: already linear, lin = n + z·(f−n).\n"
    "        // EXPLICIT formula chosen by the caller (iso/Directive camera) —\n"
    "        // never silently deduced from the matrix.\n"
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
    "        let g0 = gbuf_unpack(textureLoad(gb0, coord, 0));\n"
    "        return vec4<f32>(vec3<f32>(g0.a), 1.0);\n"
    "    }\n"
    // R4A view 8: shadow map (light depth linearized ORTHO near/far — the
    // light camera is orthographic, depth already linear). Black if off.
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
    // R4A view 9: PCF visibility of the caster recomputed here (SAME function as
    // the lighting). Background (depth >= 1) = lit (1.0). White if off.
    "    if (debug_view == 9u) {\n"
    "        if (sh.params.w < 0.5) { return vec4<f32>(1.0, 1.0, 1.0, 1.0); }\n"
    "        let g0 = gbuf_unpack(textureLoad(gb0, coord, 0));\n"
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

// WGSL R5 — HDR bloom (DISABLED by default). Single module for the passes
// offscreen (bright / separable blur 9 taps / downsample box 2×2). The direction
// H/V and the half/quarter scale are distinct ENTRY POINTS: the queue
// writes are ordered BEFORE the command buffer submission, so we cannot
// rewrite a uniform between two passes of the same encoder. Exact mirror
// of the pure maths sang::gpu_bloom (soft-knee threshold, blur weights) — tested
// against independent Python values in sang/gpu_bloom_tests.blood.
static const char SANG_GPU_BLOOM_WGSL[] =
    "struct BloomFrame {\n"
    "    params: vec4<f32>,\n"   // threshold, knee, intensity, enabled
    "    params2: vec4<f32>,\n"  // weight_half, weight_quarter, full_w, full_h
    "    params3: vec4<f32>,\n"  // half_w, half_h, quarter_w, quarter_h
    "    params4: vec4<f32>,\n"  // half_radius, quarter_radius, pad, pad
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
    // Soft-knee threshold — EXACT MIRROR of sang::gpu_bloom_soft_knee:
    //   soft = clamp(b − seuil + knee, 0, 2·knee)² / (4·knee + 1e-5)
    //   contribution = clamp(max(soft, b − seuil) / max(b, 1e-4), 0, 1)
    // b and knee bounded to >= 0 (identical guards on the Blood side).
    "fn bloom_soft_knee(b_in: f32, threshold: f32, knee_in: f32) -> f32 {\n"
    "    let b = max(b_in, 0.0);\n"
    "    let knee = max(knee_in, 0.0);\n"
    "    var soft = clamp(b - threshold + knee, 0.0, 2.0 * knee);\n"
    "    soft = soft * soft / (4.0 * knee + 0.00001);\n"
    "    let contrib = max(soft, b - threshold) / max(b, 0.0001);\n"
    "    return clamp(contrib, 0.0, 1.0);\n"
    "}\n"
    // BRIGHT pass (half-resolution target, full-resolution hdr_color source):
    // brightness = max channel (preserves the tint by scaling).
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
    // Separable gaussian blur 9 taps (classic weights, sum = 1) — MIRROR of
    // sang::gpu_bloom_convolve9. textureLoad + clamp at edges: NO sampler
    // (also works on the RGBA32Float fallback which is not filterable).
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
    // FOUR blur entry points: direction (H/V) × scale (half/quarter).
    // dims and radius read in the frame uniform (ONE write per frame).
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
    // Downsample half → quarter: 2×2 box bounded at edges (textureLoad, no
    // sampler). The source is the BLURRED result of the half scale (pyramid).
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

// WGSL R5 — composite + glow (SEPARATE module from the original R3A composite, which
// stays intact for the bloom off path — byte-to-byte no-regression). USED
// ONLY when bloom is active AND the debug view FINAL (selection of the
// pipeline on the pre-pass side): the debug views keep the R3A pipeline (they
// bypass tonemap AND bloom). The glow is added BEFORE exposure/tonemap:
// col = hdr + (glow_half×weight_half + glow_quarter×weight_quarter) × intensity —
// EXACT mirror of sang::gpu_bloom_combine. Groups: 0 = deferred uniform
// (reused), 1 = hdr_color + G-buffer (reused), 2 = bloom (uniform +
// the TWO blurred scales).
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

// R7 — WGSL: Env struct (208 o uniform, exact mirror of SangGpuEnv).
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
    "    ground_rect: vec4<f32>,\n"
    "    rain: vec4<f32>,\n"
    "    dry: array<vec4<f32>, 32>,\n"
    "};\n";

// R7 — WGSL: analytic environment (sky/horizon/ground gradient, neon, irradiance, EnvBRDFApprox of Karis, fog). Mirror of the pure functions of sang/gpu_env.blood.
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

// R7 — WGSL: triplanar procedural detail (value/fBm), micro-relief, puddles (wetness) — applied in the R1 G-buffer only (never the R2 skinned meshes).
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
    "    // Large irregular puddles: low-frequency noise deformed by a warp,\n"
    "    // two octaves, high threshold and wide transition (soft irregular edge).\n"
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
    SANG_GBUF_OUT_WGSL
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
    "    out.g0 = gbuf_pack(surf.n, clamp(surf.rough, 0.0, 1.0), false);\n"
    "    out.g1 = vec4<f32>(surf.base, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb, 0.0);\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_R1_DETAIL_TEX_FS_WGSL[] =
    SANG_GBUF_OUT_WGSL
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
    "    out.g0 = gbuf_pack(surf.n, clamp(surf.rough, 0.0, 1.0), false);\n"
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
    "@group(0) @binding(1) var<uniform> lights: array<Light, 64>;\n"
    "@group(1) @binding(0) var gb0: texture_2d<f32>;\n"
    SANG_GBUF_UNPACK_WGSL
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
    // Metallic-roughness BRDF (GGX, Smith, Schlick), same result as hdr_brdf_direct.
    // Everything that does not depend on the light is computed once per pixel.
    "struct BrdfSurf {\n"
    "    n: vec3<f32>,\n"
    "    v: vec3<f32>,\n"
    "    f0: vec3<f32>,\n"
    "    diff: vec3<f32>,\n"
    "    a2: f32,\n"
    "    k: f32,\n"
    "    vis_v: f32,\n"
    "};\n"
    "fn brdf_surf(n: vec3<f32>, v: vec3<f32>, f0: vec3<f32>, base: vec3<f32>, metallic: f32, rough: f32) -> BrdfSurf {\n"
    "    let alpha = alpha_of(rough);\n"
    "    let k = alpha * 0.5;\n"
    "    let nv = max(dot(n, v), 0.0001);\n"
    "    return BrdfSurf(n, v, f0, base * ((1.0 - metallic) / 3.14159265), alpha * alpha, k, 0.25 / (nv * (1.0 - k) + k));\n"
    "}\n"
    "fn brdf_spec(s: BrdfSurf, l: vec3<f32>, nl: f32) -> vec3<f32> {\n"
    "    let h = norm_guard(s.v + l);\n"
    "    let nh = clamp01(dot(s.n, h));\n"
    "    let den = nh * nh * (s.a2 - 1.0) + 1.0;\n"
    "    let spec = s.a2 / (3.14159265 * den * den) * s.vis_v / (nl * (1.0 - s.k) + s.k);\n"
    "    return fresnel_schlick(s.f0, dot(s.v, h)) * (spec * nl);\n"
    "}\n"
    "fn brdf_light(s: BrdfSurf, l: vec3<f32>, nl: f32) -> vec3<f32> {\n"
    "    let h = norm_guard(s.v + l);\n"
    "    let nh = clamp01(dot(s.n, h));\n"
    "    let den = nh * nh * (s.a2 - 1.0) + 1.0;\n"
    "    let spec = s.a2 / (3.14159265 * den * den) * s.vis_v / (nl * (1.0 - s.k) + s.k);\n"
    "    let f = fresnel_schlick(s.f0, dot(s.v, h));\n"
    "    return ((vec3<f32>(1.0) - f) * s.diff + f * spec) * nl;\n"
    "}\n"
    "@fragment\n"
    "fn fs_lighting_ext(@builtin(position) fc: vec4<f32>) -> @location(0) vec4<f32> {\n"
    "    let dims = vec2<i32>(i32(def.params2.x), i32(def.params2.y));\n"
    "    let coord = vec2<i32>(i32(fc.x), i32(fc.y));\n"
    "    if (coord.x < 0 || coord.y < 0 || coord.x >= dims.x || coord.y >= dims.y) {\n"
    "        return vec4<f32>(def.clear_color.rgb, 1.0);\n"
    "    }\n"
    "    let raw0 = textureLoad(gb0, coord, 0);\n"
    "    let g0 = gbuf_unpack(raw0);\n"
    "    let g1 = textureLoad(gb1, coord, 0);\n"
    "    let g2 = textureLoad(gb2, coord, 0);\n"
    "    let depth = textureLoad(gb_depth, coord, 0);\n"
    "    if (depth >= 1.0) {\n"
    "        return vec4<f32>(def.clear_color.rgb, select(1.0, 0.0, (env.flags.x & 256u) != 0u));\n"
    "    }\n"
    "    let uv = vec2<f32>(fc.x / def.params2.x, fc.y / def.params2.y);\n"
    "    let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);\n"
    "    let wp4 = def.inv_view_proj * ndc;\n"
    "    let wp = wp4.xyz / wp4.w;\n"
    "    var n = g0.xyz;\n"
    "    let rough = clamp01(g0.a);\n"

    "    // Specular antialiasing (R13): roughness widened by the variation of\n"
    "    // screen normal read in the G-buffer.\n"

    "    let nvar = length(dpdx(n)) + length(dpdy(n));\n"

    "    var rough_aa = clamp01(rough + nvar * 0.8);\n"
    "    var base = g1.rgb;\n"
    "    let metallic = clamp01(g1.a);\n"
    "    var v = norm_guard(def.eye.xyz - wp);\n"
    "    if ((env.flags.x & 16u) != 0u) {\n"
    "        let vd = norm_guard(env.view_dir.xyz);\n"
    "        if (dot(vd, vd) > 0.5) { v = vd; }\n"
    "    }\n"
    "    var pool = 0.0;\n"
    "    var crest = 0.0;\n"
    "    if ((env.flags.x & 256u) != 0u && raw0.w > 0.5) {\n"
    "        let px = 2.0 * length(def.inv_view_proj[0].xyz) / (def.params2.x * wp4.w);\n"
    "        let sf = surface_apply(wp, n, base, metallic, rough_aa, abs(dot(n, v)), px);\n"
    "        n = sf.n;\n"
    "        base = sf.base;\n"
    "        rough_aa = sf.rough;\n"
    "        pool = sf.pool;\n"
    "        crest = sf.crest;\n"
    "    }\n"
    "    let nv = max(dot(n, v), 0.0);\n"
    "    let f0 = vec3<f32>(0.04) * (1.0 - metallic) + base * metallic;\n"
    "    let surf = brdf_surf(n, v, f0, base, metallic, rough_aa);\n"
    "    var vol_spec = vec3<f32>(0.0, 0.0, 0.0);\n"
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
    // The lamps also shine on metal and wet ground: one highlight per pixel,
    // in the dominant direction of the volume.
    "            if ((env.flags.x & 128u) != 0u && ndl > 0.0 && max(lc.r, max(lc.g, lc.b)) > 0.02) {\n"
    "                let soft = brdf_surf(n, v, f0, base, metallic, max(rough_aa, 0.34));\n"
    "                vol_spec = min(brdf_spec(soft, dirv, ndl) * lc, vec3<f32>(0.6));\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    if (u32(def.params.z) == 10u) { return vec4<f32>(vol * base, 1.0); }\n"
    "    if ((env.flags.x & 1u) != 0u) {\n"
    "        let r = norm_guard(reflect(-v, n));\n"
    "        let f_env = fresnel_schlick(f0, nv);\n"
    "        let kd = (vec3<f32>(1.0) - f_env) * (1.0 - metallic);\n"
    "        let env_f = env_brdf_approx(f0, rough_aa, nv);\n"
    "        if ((env.flags.x & 128u) != 0u) {\n"
    "            // Lamp-lit areas keep their color: the ambient light yields to them.\n"
    "            let fill = 1.0 / (1.0 + 2.5 * dot(vol, vec3<f32>(0.2126, 0.7152, 0.0722)));\n"
    "            let refl = env_map_reflect(wp, r, rough_aa);\n"
    "            col = (env_map_at(n, 1.0) * base * kd * fill + mix(refl, min(refl, env.sky.rgb * env.env_params.w), pool) * env_f) * ao;\n"
    "            // Water at this angle reflects 4 %: only what outshines the sky is\n"
    "            // pushed, so a puddle stays darker than the ground around it.\n"
    "            if (pool > 0.0) {\n"
    "                let sky = env.sky.rgb * env.env_params.w;\n"
    "                let hi = max(refl - sky * 3.0, vec3<f32>(0.0)) * (0.20 * pool);\n"
    "                col = col + sky * (0.045 * pool) + hi / (1.0 + 6.0 * max(hi.r, max(hi.g, hi.b))) + (sky + vol * 0.5) * (0.30 * crest);\n"
    "            }\n"
    "        } else {\n"
    "            col = (env_irradiance(n) * base * kd + env_radiance(r, rough_aa) * env_f) * ao;\n"
    "        }\n"
    "    } else {\n"
    "        col = base * def.ambient.rgb * (def.ambient.a * (1.0 - metallic)) * ao;\n"
    "    }\n"
    "    let count = min(u32(def.params.w), 64u);\n"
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
    "        let nl = dot(n, l_dir);\n"
    "        if (nl <= 0.0) { continue; }\n"
    "        var c = brdf_light(surf, l_dir, nl) * L.color_intensity.rgb * (L.color_intensity.a * att);\n"
    "        if (sh.params.w > 0.5 && i == u32(sh.params2.z)) { c = c * shadow_visibility(wp, n); }\n"
    "        col = col + c;\n"
    "    }\n"
    "    col = col + vol * base + vol_spec * (1.0 - pool);\n"
    "    col = col + g2.rgb;\n"
    "    if ((env.flags.x & 8u) != 0u) {\n"
    "        let fg = env_fog_factor(wp, def.eye.xyz);\n"
    "        col = mix(col, env.fog_color.rgb, fg);\n"
    "    }\n"
    // Alpha: water, read by the reflection passes.
    "    return vec4<f32>(col, select(1.0, pool, (env.flags.x & 256u) != 0u));\n"
    "}\n";

// R8 — WGSL: half-resolution SSAO 12 spiral samples + noise rotation (world, ortho or explicit perspective) + 3×3 bilateral blur sensitive to depth.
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
    SANG_GBUF_UNPACK_WGSL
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
    "    let g0 = gbuf_unpack(textureLoad(src_tex, full, 0));\n"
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

// R8 — WGSL: extended composite (classic or pyramid bloom, ACES, grading contrast/saturation/shadow-highlight tints/vignette, dithering) + all R3A/R4A debug views.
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
    "    bloom: vec4<f32>,           // x intensity, y weight_a, z weight_b, w mode\n"
    "    fxaa: vec4<f32>,            // x threshold, y subpix, z active, w pad\n"
    "    dither: vec4<f32>,          // x force\n"
    "    dims: vec4<f32>,            // x w, y h, z 1/w, w 1/h\n"
    "};\n"
    "@group(0) @binding(0) var<uniform> def: DefParams;\n"
    "@group(1) @binding(0) var hdr_color: texture_2d<f32>;\n"
    "@group(1) @binding(1) var gb0: texture_2d<f32>;\n"
    SANG_GBUF_UNPACK_WGSL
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
    // Same mid tones and shoulder as the ACES fit, 1.5 times more light in the
    // deep shadows (mirror of hdr_filmic_fit).
    "fn filmic_fit(x: vec3<f32>) -> vec3<f32> {\n"
    "    let v = max(x, vec3<f32>(0.0));\n"
    "    return clamp(v * (2.51 * v + 0.14) / (v * (2.43 * v + 0.67) + 0.22), vec3<f32>(0.0), vec3<f32>(1.0));\n"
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
    "        let g0 = gbuf_unpack(textureLoad(gb0, coord, 0));\n"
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
    "        let g0 = gbuf_unpack(textureLoad(gb0, coord, 0));\n"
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
    "        let g0 = gbuf_unpack(textureLoad(gb0, coord, 0));\n"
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
    "    if (post.dither.y > 0.5) {\n"
    "        // Applied to the luminance: lifted shadows keep their hue.\n"
    "        let l = vec3<f32>(dot(exposed, vec3<f32>(0.2126, 0.7152, 0.0722)));\n"
    "        ldr = ldr * (filmic_fit(l).x / max(aces_fit(l.x), 0.00001));\n"
    "    }\n"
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

// R8 — WGSL: FXAA (luma sqrt, 5 taps + directional search + subpix blend) + final dithering.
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

// R8 — WGSL: 5-level pyramid bloom — prefilter/downsample 13 taps + additive 3×3 upsample (provided linear sampler, filterable RGBA16Float format).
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

// R9 — WGSL: occlusion cutout uniform (192 o, mirror SangGpuCutoutParams).
static const char SANG_GPU_CUTOUT_TYPES_WGSL[] =
    "struct CutoutParams {\n"
    "    focus: vec4<f32>,   // xyz focal point in NDC, w lowest height the path opens\n"
    "    params: vec4<f32>,  // x radius_px, y softness_px, z viewport_w, w viewport_h\n"
    "    path: vec4<f32>,    // x,y field origin (world x,z), z 1/span, w 3/height (0 = none)\n"
    "    ray: vec4<f32>,     // x,y ground travelled along the view ray per metre down\n"
    "    mask: array<vec4<u32>, 8>,\n"
    "};\n";

static const char SANG_GPU_CUTOUT_BIND_G2_WGSL[] =
    "@group(2) @binding(0) var<uniform> cut: CutoutParams;\n"
    "@group(2) @binding(1) var cut_path: texture_2d<f32>;\n"
    "@group(2) @binding(2) var cut_samp: sampler;\n";

static const char SANG_GPU_CUTOUT_BIND_G3_WGSL[] =
    "@group(3) @binding(0) var<uniform> cut: CutoutParams;\n"
    "@group(3) @binding(1) var cut_path: texture_2d<f32>;\n"
    "@group(3) @binding(2) var cut_samp: sampler;\n";

// R9 — WGSL: opening cut through the opted-in static meshes, between the camera
// and what they hide. One smooth value adds a screen disc around the focus and a
// walkable path read from a ground field; the mesh is removed above 0.5 and
// darkens just before, so both shapes share one clean edge without any noise.
static const char SANG_GPU_CUTOUT_FN_WGSL[] =
    "fn fx_cutout_opted(mat_ix: u32) -> bool {\n"
    "    let mi = min(mat_ix, 1023u);\n"
    "    let wi = mi >> 5u;\n"
    "    return ((cut.mask[wi >> 2u][wi & 3u] >> (mi & 31u)) & 1u) != 0u;\n"
    "}\n"
    // Round part at a screen place, whatever the depth.
    "fn fx_cutout_disc(ndc: vec2<f32>) -> f32 {\n"
    "    let dist = length((ndc - cut.focus.xy) * 0.5 * cut.params.zw);\n"
    "    return 1.0 - smoothstep(cut.params.x - cut.params.y, cut.params.x + cut.params.y, dist);\n"
    "}\n"
    // Path as seen from the ground point behind a place: see sang_gpu_sweep_path.
    "fn fx_cutout_path(ground: vec2<f32>) -> vec4<f32> {\n"
    "    let uv = (ground - cut.path.xy) * cut.path.z;\n"
    "    return textureSampleLevel(cut_path, cut_samp, uv, 0.0);\n"
    "}\n"
    "fn fx_cutout_value(wp: vec3<f32>) -> f32 {\n"
    "    var value = 0.0;\n"
    "    if (cut.params.x >= 1.0) {\n"
    "        let clip = frame.view_proj * vec4<f32>(wp, 1.0);\n"
    "        let ndc = clip.xyz / max(clip.w, 0.00001);\n"
    "        if (ndc.z < cut.focus.z - 0.0001) { value = fx_cutout_disc(ndc.xy); }\n"
    "    }\n"
    "    let y = wp.y - 0.1;\n" // what lies on the path itself stays
    "    if (cut.path.w > 0.0 && y >= max(cut.focus.w, 0.0)) {\n"
    "        let open = fx_cutout_path(wp.xz + cut.ray.xy * wp.y);\n"
    "        let t = min(y * cut.path.w, 3.0);\n"
    "        var low = open.x;\n"
    "        var high = open.y;\n"
    "        if (t >= 2.0) { low = open.z; high = open.w; } else if (t >= 1.0) { low = open.y; high = open.z; }\n"
    "        value += mix(low, high, t - min(floor(t), 2.0));\n"
    "    }\n"
    "    return value;\n"
    "}\n"
    "fn fx_cutout_edge(value: f32) -> f32 {\n"
    "    return 1.0 - 0.5 * smoothstep(0.25, 0.5, value);\n"
    "}\n";

static const char SANG_GPU_R2_CUTOUT_FS_WGSL[] =
    "@fragment\n"
    "fn fs_gbuffer_cutout_skin(in: FIn) -> GOut {\n"
    "    let value = fx_cutout_value(in.world_pos);\n"
    "    if (value > 0.5) { discard; }\n"
    "    let edge = fx_cutout_edge(value);\n"
    "    let mat_count = max(arrayLength(&materials), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let base = m.base_color * in.tint;\n"
    "    let emis = m.emissive * in.tint;\n"
    "    let glow = skin_glow_emissive(emis.rgb, m.flags, m.pad, in.world_pos, frame.params.z);\n"
    "    let fxr = apply_instance_fx(base.rgb, glow, in.world_pos, in.fx0, in.fx1, in.fx2, frame.params.z);\n"
    "    var out: GOut;\n"
    "    out.g0 = gbuf_pack(n, clamp(m.roughness, 0.0, 1.0), (m.flags & 8u) != 0u);\n"
    "    out.g1 = vec4<f32>(fxr.base * edge, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(fxr.glow * edge, 0.0);\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_R1_CUTOUT_FS_WGSL[] =
    SANG_GBUF_OUT_WGSL
    "@fragment\n"
    "fn fs_gbuffer_cutout(in: FIn) -> GOut {\n"
    "    var value = 0.0;\n"
    "    if (fx_cutout_opted(in.mat_ix)) { value = fx_cutout_value(in.world_pos); }\n"
    "    if (value > 0.5) { discard; }\n"
    "    let edge = fx_cutout_edge(value);\n"
    "    let mat_count = max(u32(frame.params.y), 1u);\n"
    "    let m = materials[min(in.mat_ix, mat_count - 1u)];\n"
    "    var n = vec3<f32>(0.0, 0.0, 0.0);\n"
    "    let nl = length(in.normal);\n"
    "    if (nl > 0.0) { n = in.normal / nl; }\n"
    "    if (!in.front) { n = -n; }\n"
    "    let surf = env_apply_detail(in.world_pos, n, m.base_color.rgb, clamp(m.roughness, 0.0, 1.0));\n"
    "    var out: GOut;\n"
    "    out.g0 = gbuf_pack(surf.n, clamp(surf.rough, 0.0, 1.0), false);\n"
    "    out.g1 = vec4<f32>(surf.base * edge, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb * edge, 0.0);\n"
    "    return out;\n"
    "}\n";

static const char SANG_GPU_R1_CUTOUT_TEX_FS_WGSL[] =
    SANG_GBUF_OUT_WGSL
    "@fragment\n"
    "fn fs_gbuffer_cutout_tex(in: FIn) -> GOut {\n"
    "    let dx = dpdx(in.uv);\n"
    "    let dy = dpdy(in.uv);\n"
    "    var value = 0.0;\n"
    "    if (fx_cutout_opted(in.mat_ix)) { value = fx_cutout_value(in.world_pos); }\n"
    "    if (value > 0.5) { discard; }\n"
    "    let edge = fx_cutout_edge(value);\n"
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
    "    out.g0 = gbuf_pack(surf.n, clamp(surf.rough, 0.0, 1.0), false);\n"
    "    out.g1 = vec4<f32>(surf.base * edge, clamp(m.metallic, 0.0, 1.0));\n"
    "    out.g2 = vec4<f32>(m.emissive.rgb * edge, 0.0);\n"
    "    return out;\n"
    "}\n";

// R9 — WGSL: procedural particles (7 shapes), ribbons, ground decals (5 shapes), fallback silhouette; depth test without write + soft fade via depth G-buffer, additive/premultiplied modes via separate pipelines.
static const char SANG_GPU_FX_WGSL[] =
    "struct FxSprite {\n"
    "    pos: vec4<f32>,   // xyz world position, w seed\n"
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
    "    params: vec4<f32>, // fill, reveal\n"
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
    "@group(0) @binding(8) var scene_g0: texture_2d<f32>;\n"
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
    "// ---- ribbons ----\n"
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
    "// ---- decals ----\n"
    "struct DecalOut {\n"
    "    @builtin(position) clip: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "    @location(1) color: vec4<f32>,\n"
    "    @location(2) seed: f32,\n"
    "    @location(3) shape: f32,\n"
    "    @location(4) fill: f32,\n"
    "    @location(5) @interpolate(flat) reveal: f32,\n"
    "};\n"
    "struct DecalIn {\n"
    "    @builtin(position) fc: vec4<f32>,\n"
    "    @location(0) uv: vec2<f32>,\n"
    "    @location(1) color: vec4<f32>,\n"
    "    @location(2) seed: f32,\n"
    "    @location(3) shape: f32,\n"
    "    @location(4) fill: f32,\n"
    "    @location(5) @interpolate(flat) reveal: f32,\n"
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
    "    out.reveal = d.params.y * fx.params2.z;\n"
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
    "        // Hidden: only a flagged decal shows, only through fixed scenery (g0.w\n"
    "        // = 2/3), as an even tint. A character hides it whatever its size.\n"
    "        if (in.reveal < 0.5 || textureLoad(scene_g0, coord, 0).w < 0.5) { discard; }\n"
    "        let dim = a * 0.5;\n"
    "        return vec4<f32>(in.color.rgb * dim, dim);\n"
    "    }\n"
    "    return vec4<f32>(in.color.rgb * a, a);\n"
    "}\n"
    "// ---- fallback silhouette ----\n"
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

// Default value of uniforms: identity view-projection, camera at the origin
// looking -Z, directional light top-right-front, dark opaque clear.
// Default values of deferred R3A parameters: inv_view_proj identity,
// faint white ambient (0.08), exposure 1, ACES tonemap, final debug view.
// R9: FX defaults (all OFF) + camera/cutout/silhouette parameters.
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
    s->fx_cutout_path[3] = 0.0f;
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

// R8: defaults (all OFF) of post-process. bloom_quality = classic R5.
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

// R7: defaults (all OFF) of environment / detail / fog.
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
    s->deferred.params[1] = 0.0f; // tonemap ACES (only implemented in R3A)
    s->deferred.params[2] = 0.0f; // vue debug finale
    s->deferred.params2[2] = 0.1f;   // near (debug depth view linearization)
    s->deferred.params2[3] = 100.0f; // far

    // R4A: CPU shadow defaults (bias/normal_offset justified by the sweep
    // measured of the viewer --shadows — see docs/API.md section R4A).
    s->shadow_enabled = 0;
    s->shadow_caster = 0u;
    s->shadow_size = SANG_GPU_SHADOW_SIZE_DEFAULT;
    memset(&s->shadow, 0, sizeof(s->shadow));
    s->shadow.light_vp[0] = 1.0f;
    s->shadow.light_vp[5] = 1.0f;
    s->shadow.light_vp[10] = 1.0f;
    s->shadow.light_vp[15] = 1.0f;
    s->shadow.params[0] = 0.002f;  // constant bias (measured default, R4A sweep)
    s->shadow.params[1] = 0.02f;   // world normal_offset (measured default)
    s->shadow.params2[0] = 0.5f;   // near light (demo default)
    s->shadow.params2[1] = 20.0f;  // far light
    // R4B: PCSS defaults — PCF mode (R4A unchanged), realistic softness
    // softness = tan(half-angle source): 0.01 ≈ half-angle 0.573°;
    // world-per-texel of the demo (half_extents 4/1024),
    // max_radius 8 texels. While the mode is PCF, params3 is not read by
    // the PCF path (byte-to-byte no-regression proven by SHA-256).
    s->shadow.params3[0] = 0.0f;   // mode 0 = PCF (R4A default)
    s->shadow.params3[1] = 0.01f;  // softness
    s->shadow.params3[2] = 0.0078125f; // world-per-texel (2*4/1024)
    s->shadow.params3[3] = 8.0f;   // max_radius_texels
    s->stat_shadow_draws = 0u;
    s->stat_shadow_indices = 0u;

    // R5: bloom defaults — OFF by default (byte-to-byte no-regression of the
    // R3A/R4A/R4B gates proven by SHA-256 in scripts/verify; activation
    // is done by --bloom). Threshold 1.0 (only HDR > 1 glows), knee 0.5,
    // intensity 1.0, weights 0.6 (half) / 0.4 (quarter), radii 2 texels.
    s->bloom_enabled = 0;
    memset(&s->bloom, 0, sizeof(s->bloom));
    s->bloom.params[0] = 1.0f;   // threshold
    s->bloom.params[1] = 0.5f;   // knee
    s->bloom.params[2] = 1.0f;   // intensity
    s->bloom.params2[0] = 0.6f;  // half-resolution weight
    s->bloom.params2[1] = 0.4f;  // quarter-resolution weight
    s->bloom.params2[2] = 2.0f;  // half blur radius (texels)
    s->bloom.params2[3] = 2.0f;  // quarter blur radius (texels)
}

static void sang_gpu_reset_frame(SangGpu *s) {
    memset(&s->frame, 0, sizeof(s->frame));
    // Column-major identity.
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
    free(s->ground_cpu);
    memset(s, 0, sizeof(*s));
    s->initialized = 1;
    s->vert_cap = 4096u;
    s->index_cap = 8192u;
    s->material_cap = 64u;
    s->verts = (SangGpuVertex *)calloc((size_t)s->vert_cap, sizeof(SangGpuVertex));
    s->indices = (uint32_t *)calloc((size_t)s->index_cap, sizeof(uint32_t));
    s->materials = (SangGpuMaterial *)calloc((size_t)s->material_cap, sizeof(SangGpuMaterial));
    // Material 0 by default: diffuse white, so that a submission without table of
    // materials stays visible and that the material buffer is never empty.
    s->material_count = 1u;
    s->materials[0].base_color[0] = 1.0f;
    s->materials[0].base_color[1] = 1.0f;
    s->materials[0].base_color[2] = 1.0f;
    s->materials[0].base_color[3] = 1.0f;
    s->materials[0].roughness = 0.9f;
    s->cull_enabled = 1;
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
    // Resets the frame submission (vertices, indices, meshes). The camera,
    // the materials and the clear persist until their next set. The pass
    // also consumes the submission after each present: begin_frame is thus
    // idempotent and optional if each frame presents exactly once.
    g_sang.vert_count = 0u;
    g_sang.index_count = 0u;
    g_sang.mesh_count = 0u;
    // R2: resets the instances and staged palettes. UNLIKE the
    // R1 submission, the pass does NOT consume the R2 instances (otherwise the debug
    // readback after present would no longer find the drawn frame): the path
    // R2 REQUIRES a begin_frame per frame — documented in sang/gpu_skin.blood.
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        g_sang.models[i].instance_count = 0u;
        g_sang.models[i].has_xray = 0;
    }
    g_sang.palette_count = 0u;
    // R9: FX submissions consumed per frame (like R1).
    sang_gpu_fx_clear_staging(&g_sang);
}

// Full reset of the CPU state (submission, uniforms, materials, counters);
// also frees the R2 models (CPU copies and GPU buffers). No effect on the
// other GPU objects already created nor on the attach. Mainly for tests.
// Note: sang_gpu_init_state only memsets at the very first call, where nothing
// is yet attached nor created — nothing to preserve in that case.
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
    g_sang.cull_enabled = 1;
    g_sang.light_count = 0u;
    g_sang.last_error = SANG_GPU_ERR_NONE;
    // R2: frees all models and resets the counters to zero.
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
    // R6: frees all textures and the R1 slot config.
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

// R11: global visual clock for the R2 glow modes (BREATHE/FLOW/
// OVERDRIVE). Stored in frame.params.z (free in the R1/R2 shaders).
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
        // No CPU clamp of material_index: the shader bounds it against the count
        // real of the table (frame.params.y), whatever the order set_materials /
        // submit_mesh. Only the explicit stamp replaces the value of vertices.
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

// Stats of the current frame + global counters, for tests without GPU:
// out[0]=vertices, out[1]=indices, out[2]=meshes, out[3]=materials,
// out[4]=frames rendered by the GPU pass, out[5]=gpu_ready.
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

// Debug reads for the Blood layout tests (no GPU required): return
// the raw u32 words of the stored vertex/material (one float per u64 word, bits in
// the low 32 bits), proving that the Blood @repr(C) layout matches byte for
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

// Stored rebased index of index `i` (proves the rebasing of indices local to the mesh).
uint64_t sang_gpu_debug_read_index(uint64_t i) {
    if (i >= g_sang.index_count) return UINT64_MAX;
    return (uint64_t)g_sang.indices[i];
}

// Raw u32 words of the frame uniforms (32 words = 128 bytes, one float per word):
// proves the column-major packing of the view-projection and the place of each
// uniforme.
uint64_t sang_gpu_debug_read_frame(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 32uLL) return 0uLL;
    const float *f = (const float *)&g_sang.frame;
    for (int k = 0; k < 32; k++) out[k] = sang_f32_word(f[k]);
    return 32uLL;
}

// ---------------------------------------------------------------------------
// R3A — HDR deferred mode: activation, lights, deferred parameters, debug.
// The CPU setters work WITHOUT GPU (staging reread by the debug_*).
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
    // Used ONLY by the debug depth view (linearization of z_ndc).
    // Bounded to avoid a degenerate division in the shader; no effect
    // on the lighting (which does not reconstruct the position from the depth).
    if (!isfinite(near_plane) || !isfinite(far_plane)) return;
    if (!(near_plane > 0.0f) || !(far_plane > near_plane)) return;
    g_sang.deferred.params2[2] = near_plane;
    g_sang.deferred.params2[3] = far_plane;
}

// ---------------------------------------------------------------------------
// R4A — directional shadow map: CPU API (staged state, reread word by word by
// sang_gpu_debug_read_shadow for the layout tests WITHOUT GPU).
// ---------------------------------------------------------------------------

void sang_gpu_set_shadow_enabled(uint64_t on) {
    g_sang.shadow_enabled = on ? 1 : 0;
}

void sang_gpu_set_shadow_caster(uint64_t index) {
    // Validated at the frame: must designate an existing DIRECTIONAL light,
    // otherwise the shadow pass is skipped (documented fail-closed).
    g_sang.shadow_caster = index;
}

void sang_gpu_set_shadow_light_vp(const float *m, uint64_t n) {
    // light_vp computed on the Blood side (gpu_shadow_light_vp, pure) — the C does
    // not duplicate the matrix maths.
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
    // Bounded: out-of-bounds requests are ignored (default kept).
    if (size < (uint64_t)SANG_GPU_SHADOW_SIZE_MIN || size > (uint64_t)SANG_GPU_SHADOW_SIZE_MAX) return;
    g_sang.shadow_size = size;
}

// R4B — shadow filtering mode: 0 = PCF 3×3 (R4A default unchanged),
// 1 = PCSS (blocker search + orthographic penumbra + variable radius).
// Any other value falls back to PCF (safe default).
void sang_gpu_set_shadow_mode(uint64_t mode) {
    g_sang.shadow.params3[0] = (mode == 1uLL) ? 1.0f : 0.0f;
}

// R4B — PCSS settings: softness (width of world penumbra per unit of
// distance receiver↔blocker along the light dir; softness =
// tan(half-angle source)), world-per-texel (world width covered by 1 shadow map texel
// = 2·half_extents/size, PRECOMPUTED on the caller side), max_radius_texels
// (upper bound of the filtering radius; min = 1 fixed texel, sharp contact).
// Inputs not finite or degenerate ignored (defaults kept).
void sang_gpu_set_shadow_pcss(float softness, float monde_par_texel, float max_radius_texels) {
    if (!isfinite(softness) || !isfinite(monde_par_texel) || !isfinite(max_radius_texels)) return;
    if (softness < 0.0f || !(monde_par_texel > 0.0f) || max_radius_texels < 1.0f) return;
    g_sang.shadow.params3[1] = softness;
    g_sang.shadow.params3[2] = monde_par_texel;
    g_sang.shadow.params3[3] = max_radius_texels;
}

// Raw u32 words of the staged shadow state — proves the Blood ↔ C layout WITHOUT GPU.
// R4A (27 words, positions PRESERVED in R4B): out[0..15] = light_vp,
// out[16..19] = params, out[20..23] = params2, out[24] = enabled,
// out[25] = caster, out[26] = size.
// R4B (4 words added AT THE END): out[27..30] = params3 (mode, softness,
// world-per-texel, max_radius_texels). Returns 31.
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
    // R4B: params3 (4 floats at offsets 96..112 of SangGpuShadow).
    for (uint64_t k = 0u; k < 4uLL; k++) {
        uint32_t w;
        memcpy(&w, &g_sang.shadow.params3[k], 4u);
        out[27uLL + k] = (uint64_t)w;
    }
    return 31uLL;
}

// Shadow pass stats SEPARATE from color draws (never hidden in
// draw_stats) : out[0] = shadow_draws, out[1] = shadow_indices,
// out[2] = taille map, out[3] = recreations, out[4] = ready, out[5] = enabled,
// out[6] = caster, out[7] = last_error (detects the explicit R4A review failure).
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
// R4B — GPU timestamps on demand. Measures the 3D passes of the HDR pre-pass
// (shadow, G-buffer, lighting, composite + total) via un QuerySet Timestamp.
// The writes take place in the pre-pass encoder (features TimestampQuery +
// InsideEncoders); the resolve is encoded at the end of the pre-pass. The READBACK
// (mapAsync) only happens ON demand (sang_gpu_timing_read), AFTER present,
// ordered on the queue — never in normal frames (no stall).
// The measured time is the GPU time of the 3D passes, WITHOUT the UI pass nor the
// present (which come after the pre-pass in the same encoder).
// ---------------------------------------------------------------------------

// Stamps boundary `k` of the current pre-pass (no-op when timings are off). A
// pass that does not run still stamps its boundary, so its duration reads 0.
static void sang_gpu_stamp(SangGpu *s, WGPUCommandEncoder enc, uint32_t k) {
    if (s->timing_enabled && s->timing_ready) wgpuCommandEncoderWriteTimestamp(enc, s->timing_query_set, k);
}

#if SANG_GPU_HAS_WGPU
static void sang_gpu_release_timing(SangGpu *s) {
    if (s->timing_query_set) { wgpuQuerySetRelease(s->timing_query_set); s->timing_query_set = NULL; }
    if (s->timing_resolve_buf) { wgpuBufferRelease(s->timing_resolve_buf); s->timing_resolve_buf = NULL; }
    s->timing_ready = 0;
    s->timing_last_valid = 0;
}

static int sang_gpu_init_timing(SangGpu *s) {
    if (s->timing_ready) return 1;
    // supported requires features PRESENT and period > 0 (R4B review).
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

// Activates/deactivates the writing of timestamps in the pre-pass. If requested
// while the device does NOT have the features → last_error = SANG_GPU_ERR_TIMING
// (explicit fail-closed, never simulated time). The effective writing is
// lazy (init_timing at the first HDR pre-pass where it is activated).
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
// raw reread (before ×period). Returns 10. WITHOUT GPU → supported=0.
uint64_t sang_gpu_timing_info(uint64_t *out, uint64_t out_cap) {
    const uint64_t words = 5uLL + SANG_GPU_TIMING_QUERIES;
    if (!out || out_cap < words) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
#if SANG_GPU_HAS_WGPU
    out[0] = (uint64_t)g_sang.timing_supported;
    out[1] = (uint64_t)g_sang.timing_enabled;
    out[2] = (uint64_t)g_sang.timing_ready;
    uint32_t pw;
    memcpy(&pw, &g_sang.timing_period_ns, 4u);
    out[3] = (uint64_t)pw;
    out[4] = (uint64_t)g_sang.timing_last_valid;
    for (uint32_t k = 0u; k < SANG_GPU_TIMING_QUERIES; k++) out[5u + k] = g_sang.timing_last_ns[k];
#else
    for (uint64_t k = 0u; k < words; k++) out[k] = 0uLL;
#endif
    return words;
}

// Readback ON DEMAND: sang_gpu_timing_read is defined AFTER the helpers
// sang_gpu_map_read / sang_map_wait_release (proven 2-owner pattern
// of the file) that it reuses — see below, section 'R4B readback'.

void sang_gpu_hdr_set_ambient(const float *v, uint64_t n) {
    if (!v || n < 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    memcpy(g_sang.deferred.ambient, v, 4u * sizeof(float));
}

void sang_gpu_set_debug_view(uint64_t view) {
    // 0..6 = vues G-buffer + FINAL, 7 = depth ortho, 8 = shadow map, 9 =
    // PCF visibility (R4A), 10 = contribution of the light volume alone (R21).
    // The depth projection is never deduced.
    if (view == 10u) {
        g_sang.deferred.params[2] = 10.0f;
        return;
    }
    g_sang.deferred.params[2] = (float)(view > (uint64_t)SANG_GPU_DEBUG_SHADOW_VIS ? SANG_GPU_DEBUG_FINAL : view);
}

void sang_gpu_set_tonemap(uint64_t mode) {
    // R3A: ONE single tonemap implemented (0 = ACES fitted, Narkowicz). Any
    // other value falls back to ACES — documented, no silent pseudo-AgX.
    (void)mode;
    g_sang.deferred.params[1] = 0.0f;
}

// ---------------------------------------------------------------------------
// R5 — HDR bloom: CPU API (staged state, reread word by word by
// sang_gpu_debug_read_bloom for the layout tests WITHOUT GPU). The bloom does
// produce an effect ONLY in the HDR deferred path, debug view FINAL; DISABLED
// by default (all existing paths strictly unchanged without activation).
// ---------------------------------------------------------------------------

void sang_gpu_set_bloom_enabled(uint64_t on) {
    g_sang.bloom_enabled = on ? 1 : 0;
}

// Threshold / knee / intensity of the glow. Inputs not finite or negative ignored
// (defaults kept) — never a NaN injected into the GPU uniform.
void sang_gpu_set_bloom_params(float threshold, float knee, float intensity) {
    if (!isfinite(threshold) || !isfinite(knee) || !isfinite(intensity)) return;
    if (threshold < 0.0f || knee < 0.0f || intensity < 0.0f) return;
    g_sang.bloom.params[0] = threshold;
    g_sang.bloom.params[1] = knee;
    g_sang.bloom.params[2] = intensity;
}

// Weights of the two scales + blur radii (texels, INTEGERS bounded [1, 8]).
// Same guards: not finite / negative / out-of-bounds → ignored.
void sang_gpu_set_bloom_shape(float weight_half, float weight_quarter, float radius_half, float radius_quarter) {
    if (!isfinite(weight_half) || !isfinite(weight_quarter) ||
        !isfinite(radius_half) || !isfinite(radius_quarter)) return;
    if (weight_half < 0.0f || weight_quarter < 0.0f) return;
    if (radius_half < SANG_GPU_BLOOM_RADIUS_MIN || radius_half > SANG_GPU_BLOOM_RADIUS_MAX ||
        radius_quarter < SANG_GPU_BLOOM_RADIUS_MIN || radius_quarter > SANG_GPU_BLOOM_RADIUS_MAX) return;
    // The contract is 'integer radius in texels': refuse a value
    // fractional instead of silently truncating it in WGSL.
    // The cast is safe here because the bounds above guarantee 1..8.
    if ((float)(uint32_t)radius_half != radius_half ||
        (float)(uint32_t)radius_quarter != radius_quarter) return;
    g_sang.bloom.params2[0] = weight_half;
    g_sang.bloom.params2[1] = weight_quarter;
    g_sang.bloom.params2[2] = radius_half;
    g_sang.bloom.params2[3] = radius_quarter;
}

// Raw u32 words of the staged bloom config — proves the Blood ↔ C layout WITHOUT
// GPU. out[0..3] = params (threshold, knee, intensity, pad), out[4..7] = params2
// (weight_half, weight_quarter, half_radius, quarter_radius), out[8] = enabled,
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
    // R8: backward compatibility — the first 10 words are unchanged;
    // quality (0 classic / 1 pyramid) and pyramid radius are added starting
    // from out[10]/out[11] when the caller provides 12 words.
    if (out_cap >= 12uLL) {
        out[10] = (uint64_t)g_sang.bloom_quality;
        out[11] = sang_f32_word(g_sang.bloom_pyr_radius);
        return 12uLL;
    }
    return 10uLL;
}


// ---------------------------------------------------------------------------
// R7 — analytic environment / detail / fog (staged CPU API, reread
// by sang_gpu_debug_read_env / sang_gpu_env_info for the tests WITHOUT GPU).
// All bits are DISABLED by default (reset → flags = 0).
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

// 10 floats: sky.rgb, horizon.rgb, ground.rgb, intensity. Not finite or
// negative → call ignored (defaults kept). n < 10 → BAD_ARG.
void sang_gpu_set_env_colors(const float *v, uint64_t n) {
    if (!v || n < 10uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 10; i++) {
        if (!isfinite(v[i]) || v[i] < 0.0f) return;
    }
    for (int i = 0; i < 3; i++) {
        g_sang.env.sky[i] = v[i];
        g_sang.env.horizon[i] = v[3 + i];
        g_sang.env.ground[i] = v[6 + i];
        if (g_sang.env_bake.sky[i] != v[i] || g_sang.env_bake.horizon[i] != v[3 + i] ||
            g_sang.env_bake.ground[i] != v[6 + i]) g_sang.env_map_dirty = 1;
    }
    g_sang.env.env_params[0] = v[9];
}

// Environment map (see SangGpuEnvBake). `v` = 12 floats: skyline height (rad),
// window intensity, seed, reflection height (m), map intensity, 0, then the two
// window colors; `cards` = 8 floats each: direction, half width, color, half height.
uint64_t sang_gpu_set_env_map(const float *v, uint64_t n, const float *cards, uint64_t cn) {
    SangGpu *s = &g_sang;
    const uint64_t count = cn / 8uLL;
    if (!v || n != 12uLL || cn % 8uLL != 0uLL || count > (uint64_t)SANG_ENV_CARDS_MAX || (cn > 0uLL && !cards)) {
        s->last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    for (uint64_t i = 0u; i < n; i++) if (!isfinite(v[i]) || v[i] < 0.0f) return 0uLL;
    for (uint64_t i = 0u; i < cn; i++) if (!isfinite(cards[i])) return 0uLL;
    SangGpuEnvBake b;
    memset(&b, 0, sizeof(b));
    b.city[0] = v[0];
    b.city[1] = v[1];
    b.city[2] = (float)count;
    b.city[3] = v[2];
    for (int i = 0; i < 3; i++) {
        b.window_a[i] = v[6 + i];
        b.window_b[i] = v[9 + i];
    }
    for (uint64_t i = 0u; i < count; i++) {
        const float *k = &cards[i * 8uLL];
        const float l = sqrtf(k[0] * k[0] + k[1] * k[1] + k[2] * k[2]);
        if (!(l > 0.000001f)) return 0uLL;
        for (int a = 0; a < 3; a++) b.cards[i * 2uLL][a] = k[a] / l;
        b.cards[i * 2uLL][3] = k[3];
        for (int a = 0; a < 4; a++) b.cards[i * 2uLL + 1uLL][a] = k[4 + a];
    }
    s->env.env_params[2] = v[3];
    s->env.env_params[3] = v[4];
    for (int i = 0; i < 3; i++) {
        b.sky[i] = s->env.sky[i];
        b.horizon[i] = s->env.horizon[i];
        b.ground[i] = s->env.ground[i];
    }
    if (memcmp(&b, &s->env_bake, sizeof(b)) != 0) {
        s->env_bake = b;
        s->env_map_dirty = 1;
    }
    return 1uLL;
}
void sang_gpu_set_env_map_enabled(uint64_t on) { sang_gpu_env_toggle(&g_sang, SANG_GPU_ENV_FLAG_MAP, on); }

// World-space materials: repeats per meter, albedo, roughness and
// relief strengths, slab size of the ground in meters.
void sang_gpu_set_env_surface(float repeat, float albedo, float rough, float relief, float slab) {
    if (!isfinite(slab) || slab < 0.1f) return;
    if (!isfinite(repeat) || !(repeat > 0.0f) || !isfinite(albedo) || !isfinite(rough) || !isfinite(relief)) return;
    if (albedo < 0.0f || albedo > 1.0f || rough < 0.0f || rough > 1.0f || relief < 0.0f || relief > 2.0f) return;
    g_sang.env.sky[3] = repeat;
    g_sang.env.horizon[3] = slab;
    g_sang.env.wet[1] = albedo;
    g_sang.env.wet[2] = rough;
    g_sang.env.wet[3] = relief;
}
void sang_gpu_set_env_surface_enabled(uint64_t on) { sang_gpu_env_toggle(&g_sang, SANG_GPU_ENV_FLAG_SURFACE, on); }

static SangGpuModel *sang_gpu_model_of(uint64_t model_id);

// Ground map seen from above, w × h texels of 4 bytes over the rectangle
// (x0, z0, size_x, size_z): water level, wear, slab strength, unused.
// w = 0 removes the map.
uint64_t sang_gpu_set_env_ground_map(const uint8_t *px, uint64_t n, uint64_t w, uint64_t h,
                                     float x0, float z0, float size_x, float size_z) {
    SangGpu *s = &g_sang;
    if (w == 0uLL) {
        free(s->ground_cpu);
        s->ground_cpu = NULL;
        s->ground_dirty = 1;
        s->ssr_tiles_wet = -1.0f;
        return 1uLL;
    }
    if (!px || h == 0uLL || w > 2048uLL || h > 2048uLL || n != w * h * 4uLL || !isfinite(x0) || !isfinite(z0)
        || !isfinite(size_x) || !isfinite(size_z) || size_x <= 0.0f || size_z <= 0.0f) {
        s->last_error = SANG_GPU_ERR_BAD_ARG;
        return 0uLL;
    }
    uint8_t *copy = (uint8_t *)malloc((size_t)n);
    if (!copy) { s->last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
    memcpy(copy, px, (size_t)n);
    free(s->ground_cpu);
    s->ground_cpu = copy;
    s->ground_w = (uint32_t)w;
    s->ground_h = (uint32_t)h;
    s->ground_dirty = 1;
    s->ssr_tiles_wet = -1.0f;
    s->env.ground_rect[0] = x0;
    s->env.ground_rect[1] = z0;
    s->env.ground_rect[2] = 1.0f / size_x;
    s->env.ground_rect[3] = 1.0f / size_z;
    return 1uLL;
}

// Rings where the ground stays dry: 4 floats each (x, z, outer, inner radius;
// inner < 0 = full disc). Zones past the capacity are ignored.
void sang_gpu_set_env_dry_zones(const float *v, uint64_t n) {
    uint64_t count = 0uLL;
    for (uint64_t i = 0u; v && i + 4uLL <= n && count < (uint64_t)SANG_ENV_DRY_MAX; i += 4uLL) {
        if (!isfinite(v[i]) || !isfinite(v[i + 1uLL]) || !isfinite(v[i + 2uLL]) || !isfinite(v[i + 3uLL])) continue;
        memcpy(g_sang.env.dry[count++], &v[i], 4u * sizeof(float));
    }
    g_sang.env.rain[2] = (float)count;
}

// Rain rings on water: time in seconds and strength (0 = still water).
void sang_gpu_set_env_rain(float time, float strength) {
    if (!isfinite(time) || !isfinite(strength) || strength < 0.0f || strength > 1.0f) return;
    g_sang.env.rain[0] = time;
    g_sang.env.rain[1] = strength;
}
// Strength of the scene reflections in water, 0..1 (0 = off).
void sang_gpu_set_env_reflections(float strength) {
    if (!isfinite(strength) || strength < 0.0f || strength > 1.0f) return;
    g_sang.ssr_strength = strength;
}

// Whether the model casts a shadow (default).
uint64_t sang_gpu_model_set_shadow(uint64_t model_id, uint64_t on) {
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    m->no_shadow = on ? 0 : 1;
    return 1uLL;
}

// Whether the model takes the world-space materials (static uploads do).
uint64_t sang_gpu_model_set_surface(uint64_t model_id, uint64_t on) {
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    for (uint64_t i = 0u; i < m->material_count; i++) {
        uint32_t *f = &m->cpu_materials[i].flags;
        *f = on ? (*f | SANG_MAT_FLAG_SURFACE) : (*f & ~SANG_MAT_FLAG_SURFACE);
    }
#if SANG_GPU_HAS_WGPU
    if (m->gpu_ready && g_sang.queue && m->mat_buf) {
        wgpuQueueWriteBuffer(g_sang.queue, m->mat_buf, 0u, m->cpu_materials,
                             (size_t)m->material_count * sizeof(SangGpuModelMaterial));
    }
#endif
    return 1uLL;
}
// 7 floats: color.rgb, dir_x, dir_z, intensity, sharpness. The direction
// horizontal is normalized (guard: zero length → call ignored).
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
    g_sang.env.neon_dir[1] = v[6]; // sharpness
    g_sang.env.neon_dir[2] = dz / l;
    g_sang.env.neon_dir[3] = 0.0f;
    g_sang.env.env_params[1] = v[5];
}

// 3 floats: direction TOWARD the observer (normalized with guard).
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
// [0,1], scale > 0. The whole lot is ignored if a value is invalid.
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

// 4 floats: linear rgb + density (>= 0). Ignored if invalid.
void sang_gpu_set_env_fog_color(const float *v, uint64_t n) {
    if (!v || n < 4uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 4; i++) {
        if (!isfinite(v[i]) || v[i] < 0.0f) return;
    }
    for (int i = 0; i < 4; i++) g_sang.env.fog_color[i] = v[i];
}

// start/end: end > start (otherwise ignored).
void sang_gpu_set_env_fog_span(float start, float end) {
    if (!isfinite(start) || !isfinite(end) || !(end > start)) return;
    g_sang.env.fog_params[0] = start;
    g_sang.env.fog_params[1] = end;
}

// base = reference height, falloff > 0 (vertical decrease).
void sang_gpu_set_env_fog_height(float base, float falloff) {
    if (!isfinite(base) || !isfinite(falloff) || !(falloff > 0.0f)) return;
    g_sang.env.fog_params[2] = base;
    g_sang.env.fog_params[3] = falloff;
}

// 3 floats: focal point (player) of the ortho fog.
void sang_gpu_set_env_fog_focus(const float *v, uint64_t n) {
    if (!v || n < 3uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    if (!isfinite(v[0]) || !isfinite(v[1]) || !isfinite(v[2])) return;
    for (int i = 0; i < 3; i++) g_sang.env.fog_focus[i] = v[i];
}

// Fog distance mode: 1 = horizontal distance to the focal point
// (orthographic camera), 0 = 3D distance to the eye (perspective). Explicit.
void sang_gpu_set_env_fog_ortho(uint64_t on) {
    g_sang.env.fog_focus[3] = on ? 1.0f : 0.0f;
}

// 12 mots : flags, env, neon, viewdir, detail, wet, fog, fog_ortho, puis bits
// of floats wetness, env intensity, detail scale, fog density. Returns 12.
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
// R8 — post-process: SSAO, FXAA, grading, dithering, pyramid bloom.
// Config staged on the CPU side, reread by sang_gpu_post_info / debug_read_post.
// ---------------------------------------------------------------------------

static void sang_gpu_post_toggle(SangGpu *s, uint32_t bit, uint64_t on) {
    if (on) s->post.flags |= bit; else s->post.flags &= ~bit;
}

void sang_gpu_set_post_ssao_enabled(uint64_t on) { sang_gpu_post_toggle(&g_sang, SANG_GPU_POST_FLAG_SSAO, on); }
void sang_gpu_set_post_fxaa_enabled(uint64_t on) { sang_gpu_post_toggle(&g_sang, SANG_GPU_POST_FLAG_FXAA, on); }
void sang_gpu_set_post_grade_enabled(uint64_t on) { sang_gpu_post_toggle(&g_sang, SANG_GPU_POST_FLAG_GRADE, on); }
void sang_gpu_set_post_dither_enabled(uint64_t on) { sang_gpu_post_toggle(&g_sang, SANG_GPU_POST_FLAG_DITHER, on); }

// SSAO: world radius > 0, intensity >= 0, bias >= 0 (not finite ignored).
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

// FXAA: luma range threshold [0,1] and subpix [0,1].
void sang_gpu_set_post_fxaa(float threshold, float subpix) {
    if (!isfinite(threshold) || !isfinite(subpix)) return;
    if (threshold < 0.0f || threshold > 1.0f || subpix < 0.0f || subpix > 1.0f) return;
    g_sang.post.fxaa_threshold = threshold;
    g_sang.post.fxaa_subpix = subpix;
}

// Grading: contrast > 0, saturation >= 0, vignette [0,1].
void sang_gpu_set_post_grade(float contrast, float saturation, float vignette) {
    if (!isfinite(contrast) || !isfinite(saturation) || !isfinite(vignette)) return;
    if (!(contrast > 0.0f) || saturation < 0.0f || vignette < 0.0f || vignette > 1.0f) return;
    g_sang.post.grade_contrast = contrast;
    g_sang.post.grade_saturation = saturation;
    g_sang.post.grade_vignette = vignette;
}

// 6 floats: linear tint added to shadows (rgb) then highlights (rgb).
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

// Tone curve of the extended composite: 1 = hdr_filmic_fit, 0 = hdr_aces_fit.
void sang_gpu_set_post_filmic(uint64_t on) { g_sang.post.filmic = on ? 1 : 0; }

// Dithering strength [0, 4].
void sang_gpu_set_post_dither(float strength) {
    if (!isfinite(strength) || strength < 0.0f || strength > 4.0f) return;
    g_sang.post.dither_strength = strength;
}

// Bloom: explicit quality mode (0 = classic 2 scales R5, 1 = pyramid
// 5 levels R8). Any other value is ignored (default kept).
void sang_gpu_set_bloom_quality(uint64_t mode) {
    if (mode > 1uLL) return;
    g_sang.bloom_quality = (int)mode;
}

// Radius of the pyramid bloom taps [0.25, 4.0] (out-of-bounds/not
// finite inputs ignored — never truncation).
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

// 20 words: flags, ortho, then f32 bits (radius, intensity, bias, fxaa threshold,
// subpix, contrast, saturation, vignette, shadows rgb, highlights rgb,
// dither force). Config proof WITHOUT GPU. Returns 20.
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
// R9 — FX API (particles/ribbons/decals/cutout/silhouette). Validation
// strict: not finite/invalid → BAD_ARG (2) without write; budget → rejection of the
// whole lot + FX_CAPACITY (19) + overflow++; never silent truncation.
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
        ok = ok && (f[13] == 0.0f || f[13] == 1.0f); // reveal
        ok = ok && isfinite(f[14]) && isfinite(f[15]);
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
    if (v[3] < 0.0f || v[4] < 0.0f) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return; }
    for (int i = 0; i < 3; i++) g_sang.fx_cutout_focus[i] = v[i];
    g_sang.fx_cutout_radius_px = v[3];
    g_sang.fx_cutout_softness_px = v[4];
}

// Path of the cutout: SIZE x SIZE bytes over a ground square, v = origin x,
// origin z, span, height, prop height. n = 0 removes it.
uint64_t sang_gpu_set_fx_cutout_path(const uint8_t *px, uint64_t n, const float *v, uint64_t vn) {
    SangGpu *s = &g_sang;
    const uint32_t size = SANG_GPU_CUTOUT_PATH_SIZE;
    if (n == 0uLL) { s->fx_cutout_path[3] = 0.0f; return 1uLL; }
    int ok = px && v && vn == 5uLL && n == (uint64_t)size * size;
    for (int i = 0; ok && i < 5; i++) ok = isfinite(v[i]);
    if (!ok || !(v[2] > 0.0f) || !(v[3] > 0.0f)) { s->last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    uint32_t lo[2] = { size, size }, hi[2] = { 0u, 0u };
    for (uint32_t j = 0u; j < size; j++) {
        for (uint32_t i = 0u; i < size; i++) {
            if (px[j * size + i] == 0u) continue;
            if (i < lo[0]) lo[0] = i;
            if (j < lo[1]) lo[1] = j;
            if (i > hi[0]) hi[0] = i;
            if (j > hi[1]) hi[1] = j;
        }
    }
    if (lo[0] == size) { s->fx_cutout_path[3] = 0.0f; return 1uLL; } // nothing open
    if (memcmp(s->fx_cutout_path, v, 4u * sizeof(float)) != 0) s->fx_cutout_path_dirty = 1;
    memcpy(s->fx_cutout_path, v, 4u * sizeof(float));
    s->fx_cutout_prop_height = v[4];
    for (int a = 0; a < 2; a++) {
        s->fx_cutout_path_texels[a] = (int)lo[a];
        s->fx_cutout_path_texels[2 + a] = (int)hi[a];
    }
    if (memcmp(s->fx_cutout_path_px, px, sizeof(s->fx_cutout_path_px)) != 0) {
        memcpy(s->fx_cutout_path_px, px, sizeof(s->fx_cutout_path_px));
        s->fx_cutout_path_dirty = 1;
    }
    return 1uLL;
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

uint64_t sang_gpu_set_fx_cutout_prop(uint64_t model_id, uint64_t on) {
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    m->cutout_prop = on ? 1 : 0;
    return 1uLL;
}

// R9: opt-in cutout for a persistent static model (building/prop).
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

// 24 words: flags/states + f32 bits of parameters (documented layout).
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

// 52 raw u32 words of the staged SangGpuEnv uniform (208 o) — layout proof
// Blood ↔ C WITHOUT GPU. Returns 52 (or 0 if cap < 52).
uint64_t sang_gpu_debug_read_env(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 52uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    const uint32_t *w = (const uint32_t *)&g_sang.env;
    for (uint64_t k = 0u; k < 52uLL; k++) out[k] = (uint64_t)w[k];
    return 52uLL;
}

// Raw u32 words of the staged light of index i (16 words = 64 bytes) — proves
// the @repr(C) Blood ↔ C layout without GPU.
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
// R2 — persistent GPU models, skinned instances, stats. The CPU functions
// (upload/free/submit/stats/debug layout) work WITHOUT GPU: the CPU copies
// are reread word by word by the debug_read_* for the layout tests.
// ---------------------------------------------------------------------------

#if SANG_GPU_HAS_WGPU
// Frees the GPU objects of a model (buffers + bind group) without touching the
// CPU copies: the model will be lazily recreated at the next draw.
static void sang_gpu_release_model_gpu(SangGpuModel *m) {
    if (m->bg) wgpuBindGroupRelease(m->bg);
    if (m->inst_buf) wgpuBufferRelease(m->inst_buf);
    if (m->mat_buf) wgpuBufferRelease(m->mat_buf);
    if (m->index_buf) wgpuBufferRelease(m->index_buf);
    if (m->vert_buf) wgpuBufferRelease(m->vert_buf);
    // R6: textured GPU objects of the model.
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

// Frees a model slot (CPU copies + GPU buffers if any) and resets it
// to zero, WHILE PRESERVING the generation: an already emitted model_id stays invalid
// until the generation wraps (2^32 uploads of the same slot).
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
    free(m->joint_boxes);
    free(m->cpu_mat_slots);      // R6
    free(m->cpu_slot_textures);  // R6
    memset(m, 0, sizeof(*m));
    m->generation = gen;
}

// Decodes and validates a generational model_id: (generation << 8) | (slot + 1).
// Returns NULL if the slot is out of range, if the generation is zero, if the slot
// is free, or if the generation does not match (old id after free +
// reupload: refused).
static SangGpuModel *sang_gpu_model_of(uint64_t model_id) {
    uint64_t slot_part = model_id & 0xFFuLL;
    uint64_t gen = model_id >> 8u;
    if (slot_part == 0uLL || slot_part > SANG_GPU_MAX_MODELS || gen == 0uLL || gen > 0xFFFFFFFFuLL) return NULL;
    SangGpuModel *m = &g_sang.models[slot_part - 1u];
    if (!m->used || m->generation != (uint32_t)gen) return NULL;
    return m;
}

// R11: updates the glow of a material of an R2 model (CPU copy + buffer
// GPU if already created). Strict validation: no partial write in case
// of invalid argument. The GPU write is ordered on the queue before the present.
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
    // flags: bit0 double_sided kept, bits 1..2 = glow mode.
    mm->flags = (mm->flags & ~6u) | ((uint32_t)(mode & 3uLL) << 1u);
    // pad: phase in milliradians (0..6283), read by the shader via f32(pad)*0.001.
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

// UNIQUE upload of a model: copies the bind vertices (position, normal, UV,
// joints, 4 weights, material index), the indices and the materials into a slot
// persistent. The GPU buffers are lazily created at the first draw and are
// NEVER re-uploaded per frame. Returns the generational model_id
// ((generation << 8) | (slot + 1)), 0 on error — an old id is refused
// after free + reupload of the same slot.
// ---------------------------------------------------------------------------
// View culling. Every test is conservative: a box is rejected only when it lies
// entirely behind one clip plane, so the image never depends on culling.
// ---------------------------------------------------------------------------
static const SangBox3 SANG_BOX3_EMPTY = { { FLT_MAX, FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX, -FLT_MAX } };

static void sang_box3_add(SangBox3 *b, const float p[3]) {
    for (int a = 0; a < 3; a++) {
        if (p[a] < b->min[a]) b->min[a] = p[a];
        if (p[a] > b->max[a]) b->max[a] = p[a];
    }
}

// Grows `out` with the box of `in` transformed by the affine column-major `m`.
static void sang_box3_add_transformed(SangBox3 *out, const float *m, const SangBox3 *in) {
    if (in->min[0] > in->max[0]) return;
    float lo[3], hi[3];
    for (int r = 0; r < 3; r++) {
        float c = m[12 + r], e = 0.0f;
        for (int k = 0; k < 3; k++) {
            c += m[k * 4 + r] * (in->min[k] + in->max[k]) * 0.5f;
            e += fabsf(m[k * 4 + r]) * (in->max[k] - in->min[k]) * 0.5f;
        }
        lo[r] = c - e;
        hi[r] = c + e;
    }
    sang_box3_add(out, lo);
    sang_box3_add(out, hi);
}

// 1 if the world box may touch the clip volume of `vp` (column-major, z in [0,w]).
// Extents are padded against rounding; NaN input compares false, hence visible.
static int sang_box3_in_view(const SangBox3 *b, const float *vp) {
    if (b->min[0] > b->max[0]) return 0;
    static const float PLANE[6][3] = { // sign of the x, y or z row, and w factor
        { 0, 1, 1 }, { 0, -1, 1 }, { 1, 1, 1 }, { 1, -1, 1 }, { 2, 1, 0 }, { 2, -1, 1 },
    };
    for (int i = 0; i < 6; i++) {
        const int row = (int)PLANE[i][0];
        float n[4];
        for (int k = 0; k < 4; k++) n[k] = PLANE[i][1] * vp[k * 4 + row] + PLANE[i][2] * vp[k * 4 + 3];
        float d = n[3];
        for (int k = 0; k < 3; k++) {
            d += n[k] * (b->min[k] + b->max[k]) * 0.5f;
            d += fabsf(n[k]) * ((b->max[k] - b->min[k]) * 0.5f * 1.001f + 0.005f);
        }
        if (d < 0.0f) return 0;
    }
    return 1;
}

// Builds the culling bounds of a freshly uploaded model. 0 on allocation failure.
static int sang_gpu_model_build_bounds(SangGpuModel *m) {
    m->rest_box = SANG_BOX3_EMPTY;
    m->joint_boxes = NULL;
    if (m->joint_count > 0u) {
        m->joint_boxes = (SangBox3 *)malloc((size_t)m->joint_count * sizeof(SangBox3));
        if (!m->joint_boxes) return 0;
        for (uint64_t j = 0u; j < m->joint_count; j++) m->joint_boxes[j] = SANG_BOX3_EMPTY;
    }
    for (uint64_t i = 0u; i < m->vertex_count; i++) {
        const SangGpuSkinVertex *v = &m->cpu_verts[i];
        float sum = 0.0f;
        for (int k = 0; k < 4; k++) {
            if (!(v->weights[k] > 0.0f)) continue;
            sum += v->weights[k];
            sang_box3_add(&m->joint_boxes[v->joints[k]], v->position);
        }
        // Same rule as skin_vertex: without influence the bind position is kept.
        if (!(sum > 1e-6f)) sang_box3_add(&m->rest_box, v->position);
    }
    return 1;
}

static SangBox3 sang_gpu_instance_box(const SangGpu *s, const SangGpuModel *m, const SangGpuInstance *inst) {
    SangBox3 local = m->rest_box;
    for (uint64_t j = 0u; j < m->joint_count; j++) {
        sang_box3_add_transformed(&local, s->palette_staging + ((uint64_t)inst->palette_base + j) * 16u,
                                  &m->joint_boxes[j]);
    }
    SangBox3 world = SANG_BOX3_EMPTY;
    sang_box3_add_transformed(&world, inst->model, &local);
    return world;
}

void sang_gpu_set_cull_enabled(uint64_t on) {
    sang_gpu_init_state(&g_sang);
    g_sang.cull_enabled = on ? 1 : 0;
}

// Instances of the last pre-pass: out[0] submitted, out[1] drawn for the
// camera, out[2] drawn in the shadow map.
uint64_t sang_gpu_cull_stats(uint64_t *out, uint64_t out_cap) {
    if (!out || out_cap < 3uLL) { g_sang.last_error = SANG_GPU_ERR_BAD_ARG; return 0uLL; }
    out[0] = g_sang.stat_cull_submitted;
    out[1] = g_sang.stat_cull_camera;
    out[2] = g_sang.stat_cull_shadow;
    return 3uLL;
}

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
    // Validation of joint indices: only count influences with weight > 0
    // (same rule as the CPU, which only reads the index if w > 0).
    for (uint64_t i = 0u; i < vert_count; i++) {
        for (int k = 0; k < 4; k++) {
            if (verts[i].weights[k] > 0.0f && (allow_static || verts[i].joints[k] >= joint_count)) {
                g_sang.last_error = SANG_GPU_ERR_BAD_ARG;
                return 0uLL;
            }
        }
    }
    // R6: EXPLICIT validation of the texture slot configuration.
    // slots_count == 0 → no slot (pre-R6 behavior strictly
    // preserved). Otherwise: slots_count must equal mat_count, each slot in
    // [0, SANG_GPU_TEX_MAX_SLOTS) or NONE, at most MAX_SLOTS textures, and
    // each id must resolve to a LIVING texture (valid generation) —
    // never a fake texture nor a stale id silently accepted.
    if (slots_count > 0uLL || textures_count > 0uLL) {
        if (!mat_slots || slots_count != mat_count ||
            textures_count > SANG_GPU_TEX_MAX_SLOTS ||
            (!slot_textures && textures_count > 0uLL)) {
            g_sang.last_error = SANG_GPU_ERR_TEX_SLOTS;
            return 0uLL;
        }
        for (uint64_t i = 0u; i < slots_count; i++) {
            // Slot out of range OR referencing a slot without associated texture
            // (slot >= textures_count) → explicit error, never a slot
            // fake silently falling back to the white fallback.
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
        // used not yet at 1: free_model_slot would return early — free here.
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
    // R6: copy of the texture slots (NULL if no config).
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
    // Generation incremented at each upload (never 0: 0 is invalid);
    // preserved by free, so an old id stays refused after free + reupload.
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
    if (!sang_gpu_model_build_bounds(m)) {
        sang_gpu_free_model_slot(m);
        g_sang.last_error = SANG_GPU_ERR_CAPACITY;
        return 0uLL;
    }
    g_sang.model_count += 1u;
    // model_id = (generation << 8) | (slot + 1).
    return ((uint64_t)m->generation << 8u) | (slot + 1u);
}

// Historical R2 API: upload WITHOUT texture slots (pre-R6 behavior).
uint64_t sang_gpu_upload_model(const SangGpuSkinVertex *verts, uint64_t vert_count,
                               const uint32_t *indices, uint64_t index_count,
                               const SangGpuModelMaterial *mats, uint64_t mat_count,
                               uint64_t joint_count) {
    return sang_gpu_upload_model_impl(verts, vert_count, indices, index_count, mats, mat_count,
                                      joint_count, NULL, 0uLL, NULL, 0uLL, 0);
}

// R9: upload of a static model (joint_count = 0, zero weights, no palette).
uint64_t sang_gpu_upload_static_model(const SangGpuSkinVertex *verts, uint64_t vert_count,
                                      const uint32_t *indices, uint64_t index_count,
                                      const SangGpuModelMaterial *mats, uint64_t mat_count) {
    const uint64_t id = sang_gpu_upload_model_impl(verts, vert_count, indices, index_count, mats, mat_count,
                                                   0uLL, NULL, 0uLL, NULL, 0uLL, 1);
    if (id != 0uLL) (void)sang_gpu_model_set_surface(id, 1uLL);
    return id;
}

// R6: upload WITH texture slots (mat_slots per material + ids per slot).
uint64_t sang_gpu_upload_model_ex(const SangGpuSkinVertex *verts, uint64_t vert_count,
                                  const uint32_t *indices, uint64_t index_count,
                                  const SangGpuModelMaterial *mats, uint64_t mat_count,
                                  uint64_t joint_count,
                                  const uint32_t *mat_slots, uint64_t slots_count,
                                  const uint64_t *slot_textures, uint64_t textures_count) {
    return sang_gpu_upload_model_impl(verts, vert_count, indices, index_count, mats, mat_count,
                                      joint_count, mat_slots, slots_count, slot_textures, textures_count, 0);
}

// Frees a model (CPU copies + GPU buffers). Returns 1 if the model existed.
uint64_t sang_gpu_free_model(uint64_t model_id) {
    g_sang.last_error = SANG_GPU_ERR_NONE;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m) { g_sang.last_error = SANG_GPU_ERR_BAD_MODEL; return 0uLL; }
    sang_gpu_free_model_slot(m);
    if (g_sang.model_count > 0u) g_sang.model_count -= 1u;
    return 1uLL;
}

// Submits a skinned instance of the current frame: model transformation
// (applied AFTER skinning), tint, and joint palette OF THIS instance
// (palette_base in the instance). The palette is copied into the global staging;
// only instances + palettes + uniforms are re-uploaded per frame. Returns 1 if
// accepted, 0 on error (see sang_gpu_last_error).
// ---------------------------------------------------------------------------
// R6 — textures API (CPU side; the GPU objects are lazily created at the
// pre-pass). Decoding and mipmaps are delegated to the pure functions of
// gpu_textures.c; here: record table, generational ids, debug without GPU.
// ---------------------------------------------------------------------------

static SangGpuTexture *sang_gpu_tex_of(uint64_t tex_id) {
    uint64_t slot_part = tex_id & 0xFFuLL;
    uint64_t gen = tex_id >> 8u;
    if (slot_part == 0uLL || slot_part > SANG_GPU_MAX_TEXTURES || gen == 0uLL || gen > 0xFFFFFFFFuLL) return NULL;
    SangGpuTexture *t = &g_sang.textures[slot_part - 1u];
    if (!t->used || t->generation != (uint32_t)gen) return NULL;
    return t;
}

// Defensive validation of glTF sampler params (already validated on the Blood
// side by glb_sampler — double check, never a silently invalid value).
static int sang_gpu_tex_sampler_ok(uint64_t mag, uint64_t minf, uint64_t ws, uint64_t wt) {
    int mag_ok = (mag == 9728uLL || mag == 9729uLL);
    int min_ok = (minf == 9728uLL || minf == 9729uLL || minf == 9984uLL || minf == 9985uLL ||
                  minf == 9986uLL || minf == 9987uLL);
    int wrap_ok = (ws == 33071uLL || ws == 33648uLL || ws == 10497uLL) &&
                  (wt == 33071uLL || wt == 33648uLL || wt == 10497uLL);
    return mag_ok && min_ok && wrap_ok;
}

// Frees the CPU copies of a texture record (all levels).
static void sang_gpu_tex_free_cpu(SangGpuTexture *t) {
    for (uint64_t i = 0u; i < SANG_GPU_TEX_MAX_LEVELS; i++) {
        free(t->cpu_levels[i]);
        t->cpu_levels[i] = NULL;
    }
}

// Upload of a texture from the bytes of an embedded PNG/JPEG image.
// REAL decoding (gpu_textures.c) + COMPLETE mipmap chain generated in
// linear space; CPU copies kept for debug and lazy GPU upload
// Returns the generational id or 0 (last_error: 13 = decoding/format,
// 14 = no free slot, 2 = invalid argument).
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

    // Probe (headers) then full decoding to RGBA8.
    uint64_t info[4] = { 0u, 0u, 0u, 0u };
    uint64_t rc = sang_gpu_tex_probe(bytes, len, info, 4u);
    if (rc != 0uLL) { g_sang.last_error = SANG_GPU_ERR_TEX; return 0uLL; }
    uint64_t w = info[0], h = info[1];
    uint64_t need = w * h * 4u;
    // R6 R2: byte cap BEFORE any allocation (the probe already refuses
    // dimensions beyond SANG_TEX_MAX_DIM / SANG_TEX_MAX_LEVEL0_BYTES;
    // double check here before the level 0 malloc).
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
    // Fills the record: level 0 + each generated level (linear 2×2 box).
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
    g_sang.tex_generation += 1u; // invalidates the existing textured bind groups
    return ((uint64_t)t->generation << 8u) | (slot + 1u);
}

// Frees a texture (CPU copies + GPU objects if any).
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
    t->generation = gen; // preserved: an old id stays refused
    g_sang.tex_count -= 1u;
    g_sang.tex_generation += 1u;
    return 1uLL;
}

// Arms/disarms the textured pipelines (default: disabled).
void sang_gpu_set_textures_enabled(uint64_t on) {
    sang_gpu_init_state(&g_sang);
    g_sang.tex_enabled = on ? 1 : 0;
#if SANG_GPU_HAS_WGPU
    if (!g_sang.tex_enabled) {
        // Frees the textured GPU objects: exact return to the original pipelines.
        sang_gpu_release_tex(&g_sang);
    }
#endif
}

// Configures the texture slots of the R1 path (global table parallel to the
// materials). Explicit validation; returns 1 if accepted, 0 otherwise (last_error).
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

// Number of living textures.
uint64_t sang_gpu_tex_count(void) {
    sang_gpu_init_state(&g_sang);
    return g_sang.tex_count;
}

// Debug WITHOUT GPU: infos of a texture (w, h, levels, format, gpu_ready,
// generation). Returns 6 if found, 0 otherwise.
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

// Debug WITHOUT GPU: rereads the 4 RGBA bytes of a texel of a mip level
// (CPU copy). Returns 4 if in bounds, 0 otherwise (fail-closed).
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

// Debug WITHOUT GPU: rereads the slot configuration of an uploaded model.
// Output layout: [0]=count mat_slots, then the u32 slots, then
// [base]=count slot_textures, then the u64 ids. Returns the number of words
// written (bounded to out_cap), 0 if unknown model.
uint64_t sang_gpu_debug_read_model_tex_slots(uint64_t model_id, uint64_t *out, uint64_t out_cap) {
    sang_gpu_init_state(&g_sang);
    if (!out || out_cap == 0uLL) return 0uLL;
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m) return 0uLL;
    uint64_t mc = m->has_tex_config ? m->material_count : 0uLL;
    // D3: capacity computed BEFORE any write. If the required layout
    // exceeds out_cap → EXPLICIT failure (last_error + return 0, NO
    // write): never a buffer overflow, never an n inflated beyond
    // the real writes (the old code incremented n even when
    // the write was skipped → out-of-buffer read on the caller side).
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
    // Global palette staging (growing capacity, never shrunk).
    if (g_sang.palette_count + m->joint_count > g_sang.palette_cap) {
        uint64_t cap = g_sang.palette_cap ? g_sang.palette_cap : 1024u;
        while (cap < g_sang.palette_count + m->joint_count) cap *= 2u;
        float *next = (float *)realloc(g_sang.palette_staging, (size_t)cap * 16u * sizeof(float));
        if (!next) { g_sang.last_error = SANG_GPU_ERR_CAPACITY; return 0uLL; }
        g_sang.palette_staging = next;
        g_sang.palette_cap = cap;
    }
    // Model instance staging.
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

// XRAY: skinned submission with per-instance effects — same contract as
// sang_gpu_submit_instance, with 12 fx floats copied into the instance
// (mode 7 = masked silhouette, opacity fx[1], density fx[2]).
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

// R12: static submission with per-instance effects. fx = 12 floats
// (layout documented on SangGpuInstance); null fx or fx_n == 0 = no effect.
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
// R9: submits a static model instance (no palette). Same budget
// of 256 instances per model; bytes_frame only contains the instance (96 o).
uint64_t sang_gpu_submit_static_instance(uint64_t model_id,
                                         const float *model, uint64_t model_n,
                                         const float *tint, uint64_t tint_n) {
    return sang_gpu_submit_static_instance_fx(model_id, model, model_n, tint, tint_n, 0, 0uLL);
}
// Stats of the LAST passed frame + static cumulative:
// out[0]=draws, out[1]=instances, out[2]=drawn indices, out[3]=uploaded bytes
// during the frame (uniforms + instances + palettes + R1 submission),
// out[4]=cumulative static bytes (model uploads, once each),
// out[5]=living models, out[6]=rendered frames.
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

// Infos of a model: out[0]=vertices, out[1]=indices, out[2]=materials,
// out[3]=joints, out[4]=gpu_ready, out[5]=instances of the current frame.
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

// Rereads the 24 u32 words of the stored bind vertex of index `i` of a model (96
// octets) : position[3], pad0, normal[3], pad1, uv[2], pad2[2], joints[4],
// weights[4], mat_pad[4]. Proves the Blood ↔ C ↔ WGSL layout byte by byte,
// WITHOUT GPU (read of the CPU copy).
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

// Rereads the 12 u32 words of the stored material of index `i` of a model (48 bytes):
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

// Stored index of index `i` of a model (u64 max if out of range).
uint64_t sang_gpu_debug_read_model_index(uint64_t model_id, uint64_t i) {
    SangGpuModel *m = sang_gpu_model_of(model_id);
    if (!m || i >= m->index_count) return UINT64_MAX;
    return (uint64_t)m->cpu_indices[i];
}

#if SANG_GPU_HAS_WGPU

static void sang_gpu_release_gpu(SangGpu *s) {
    // R6: frees the textured objects first (they reference the device/queue).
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
    // R2: skin pipeline, global palette, readback compute, model buffers.
    sang_gpu_release_compute(s);
    sang_gpu_release_skin(s);
    // R3A : G-buffer, passe deferred, pipelines geometry → G-buffer.
    sang_gpu_release_hdr(s);
    // R4B : QuerySet/buffers de timestamps (device change / detach).
    sang_gpu_release_timing(s);
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        SangGpuModel *m = &s->models[i];
        if (!m->used) continue;
        sang_gpu_release_model_gpu(m); // lazily recreated from the CPU copies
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
    // The R2 fields are already nullified by sang_gpu_release_skin /
    // sang_gpu_release_compute / sang_gpu_release_model_gpu above.
}

static WGPUBuffer sang_gpu_make_buffer(WGPUDevice dev, WGPUBufferUsage usage, uint64_t size) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = usage | WGPUBufferUsage_CopyDst;
    bd.size = size;
    return wgpuDeviceCreateBuffer(dev, &bd);
}

// Encodes a pass that only clears the color (fail-closed: used
// when the GPU resources are not ready, to never leave stale content
// under the UI pass which loads the target).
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

// Creates the shader, the pipeline (depth Depth32Float, test Less, write enabled) and the
// buffers for the target format received from the hook. Fails cleanly (gpu_ready = 0).
static int sang_gpu_init_gpu(SangGpu *s, WGPUDevice dev, WGPUTextureFormat fmt) {
    sang_gpu_release_gpu(s);
    s->device = dev;
    s->target_fmt = fmt;
    // Owned reference, kept for all frames until release_gpu.
    s->queue = wgpuDeviceGetQueue(dev);
    if (!s->queue) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    // R4B: detection of GPU timestamp support on THIS device (the ui host
    // activates the features conditionally — see vendor/wgpu_linux.c).
    // writeTimestamp on the encoder requires TimestampQuery + InsideEncoders
    // (wgpu-native 29). R4B review: supported also requires a period
    // different from 0 (period == 0 → no ticks→ns conversion possible → not supported).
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
    // R4B review: if timings were requested BEFORE the device init and
    // that THIS device does not have the features (or a zero period) → fail
    // EXPLICIT set here (the viewer exits with code != 0 via gpu_last_error).
    if (s->timing_enabled && !s->timing_supported) {
        s->last_error = SANG_GPU_ERR_TIMING;
    }

    // R6: the R1 module is assembled from TWO chunks (HEAD = structs +
    // vs_main + FIn, FS = fs_main + fs_gbuffer) whose concatenation is
    // byte-identical to the old monolithic SANG_GPU_WGSL — the HEAD chunk is
    // reused as is by the TEXTURED R6 module (same vs_main, a single
    // source of truth).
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
    // R1: no blend (opaque output, alpha forced to 1 in the shader).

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
    desc.primitive.cullMode = WGPUCullMode_None; // R1: no configured culling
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

// Forgets which views the cached bind groups were built from. A new view can
// land at the address of a released one, so comparing addresses alone would keep
// a bind group that still reads the previous target (effects tested against a
// stale depth after a resolution change). Called whenever targets are recreated.
static void sang_gpu_forget_bound_views(SangGpu *s) {
    s->fx_bg_depth_view = NULL;
    s->fx_bg_g0_view = NULL;
    s->gbuf_bg1_depth = NULL;
    s->ssao_src_depth_view = NULL;
    s->ssao_src_gb0_view = NULL;
    s->bloom_src_hdr_view = NULL;
    s->bloom_pyr_src_hdr_view = NULL;
    s->env_bg_ao_view = NULL;
    s->post_ext_view_a = NULL;
    s->post_ext_view_b = NULL;
    if (s->ssr_bg) wgpuBindGroupRelease(s->ssr_bg);
    s->ssr_bg = NULL; // the target follows, see sang_gpu_ensure_ssr_target
}

// (Re)creates the depth texture at the target dimensions.
static int sang_gpu_ensure_depth(SangGpu *s, uint32_t w, uint32_t h) {
    if (s->depth_view && s->depth_w == w && s->depth_h == h) return 1;
    if (s->depth_view) wgpuTextureViewRelease(s->depth_view);
    if (s->depth_tex) wgpuTextureRelease(s->depth_tex);
    s->depth_view = NULL;
    s->depth_tex = NULL;
    sang_gpu_forget_bound_views(s);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    // R3A: TextureBinding additionally — the deferred pass rereads the depth by
    // textureLoad (reconstruction of the world position + debug depth view).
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

// Grows the GPU buffers if the CPU submission has grown since their creation.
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
        // The bind group references mat_buf: it must be recreated with the bind group.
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
        // R4A: shadow_bg_r1 references mat_buf — recreate it too.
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
// R2 GPU — skin pipeline (vertex pulling), persistent model buffers,
// readback compute for the GPU vs CPU equivalence proof.
// ---------------------------------------------------------------------------

// Concatenates three WGSL texts into one module (static sources, no format).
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

// R6: concatenation of 4 WGSL chunks (textured modules: COMMON + FN + HEAD
// + texture group + textured FS is done in two nested calls).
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

// Concatenates N WGSL chunks (assembly of the extended R7/R8 modules).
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

// Module = shared chunk + own source (ONE source of truth for the chunk
// shadow R4A, concatenated to the lighting and composite modules at creation).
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

// Creates the R2 skin pipelines (vertex pulling, depth Less + write, one per
// face mode), the group 0 bind group (frame uniform shared with R1) and the
// global joint palette buffer. Fails cleanly (skin_ready = 0) WITHOUT
// leaking already created objects: every failure goes through sang_gpu_release_skin,
// and a retry at the next frame starts from a clean state.

// Frees all R2 'skin' objects (pipeline, layouts, palette). Idempotent.
// The models reference palette_buf in their bind group: the caller must
// invalidate them (sang_gpu_release_model_gpu) after a skin release.
static void sang_gpu_release_skin(SangGpu *s) {
    if (s->skin_frame_bg) wgpuBindGroupRelease(s->skin_frame_bg);
    sang_gpu_release_faces(s->skin_pipeline);
    if (s->skin_pl) wgpuPipelineLayoutRelease(s->skin_pl);
    if (s->skin_bgl1) wgpuBindGroupLayoutRelease(s->skin_bgl1);
    if (s->skin_bgl0) wgpuBindGroupLayoutRelease(s->skin_bgl0);
    if (s->skin_shader) wgpuShaderModuleRelease(s->skin_shader);
    if (s->palette_buf) wgpuBufferRelease(s->palette_buf);
    s->skin_frame_bg = NULL;
    s->skin_pl = NULL;
    s->skin_bgl1 = NULL;
    s->skin_bgl0 = NULL;
    s->skin_shader = NULL;
    s->palette_buf = NULL;
    s->skin_ready = 0;
}

// Frees all readback compute objects. Idempotent.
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

// Invalidates the GPU state of all models (they will be recreated from their
// CPU copies at the next draw) — necessary after a (re)create of the pipeline
// skin, because their bind groups reference palette_buf.
static void sang_gpu_invalidate_models_gpu(SangGpu *s) {
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        if (s->models[i].used) sang_gpu_release_model_gpu(&s->models[i]);
    }
}

static int sang_gpu_init_skin(SangGpu *s) {
    WGPUDevice dev = s->device;
    sang_gpu_release_skin(s); // clean retry: nothing leaked from a previous attempt
    // R6: module assembled from 4 chunks (COMMON + FN + RENDER_HEAD +
    // RENDER_FS) — concatenation byte-identical to the old monolithic module
    // (the R6 split preserves the exact text; RENDER_HEAD is reused as
    // is by the textured module, same vs_main).
    char *src = sang_gpu_concat4(SANG_GPU_SKIN_COMMON_WGSL, SANG_GPU_SKIN_FN_WGSL,
                                 SANG_GPU_SKIN_RENDER_HEAD_WGSL, SANG_GPU_SKIN_RENDER_FS_WGSL);
    if (!src) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    s->skin_shader = sang_gpu_make_module(dev, src);
    free(src);
    if (!s->skin_shader) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

    // Group 0: frame uniform only (same content as R1, shared uni_buf).
    WGPUBindGroupLayoutEntry e0[1];
    memset(e0, 0, sizeof(e0));
    e0[0].binding = 0u;
    e0[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    e0[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor bld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld0.entryCount = 1u;
    bld0.entries = e0;
    s->skin_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &bld0);

    // Group 1: materials (FS), palette (VS), instances (VS), vertices (VS).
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
    desc.depthStencil = &ds;
    desc.multisample.count = 1u;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    if (!sang_gpu_make_faces(s, dev, &desc, s->skin_pipeline)) { sang_gpu_release_skin(s); s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }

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

    // The model bind groups reference palette_buf: we invalidate them
    // so that they are recreated against THIS buffer (retry after failure, or
    // pipeline recreation on a changing device).
    sang_gpu_invalidate_models_gpu(s);
    s->skin_ready = 1;
    return 1;
}

// (Re)creates the group 1 bind group of a model (materials + global palette +
// instances + vertices). To call again when inst_buf changes size.
static int sang_gpu_model_bind_group(SangGpu *s, SangGpuModel *m) {
    if (m->bg) wgpuBindGroupRelease(m->bg);
    m->bg = NULL;
    WGPUBindGroupEntry be[4];
    memset(be, 0, sizeof(be));
    be[0].binding = 0u;
    be[0].buffer = m->mat_buf;
    be[0].size = m->material_count * sizeof(SangGpuModelMaterial); // exact count → arrayLength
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

// Creates and uploads ONCE the GPU buffers of a model from its CPU copies
// (bind vertices, indices, materials), then its bind group. Counts the
// uploaded static bytes. No effect if already ready. The buffers are created
// in LOCALS then assigned in one block: no partial state leaks on
// failure (clean retry at the next frame).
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
    // Triangles grouped by face mode, in source order inside each group. The
    // material of a triangle is that of its first vertex (flat interpolation).
    uint32_t *grouped = (uint32_t *)malloc((size_t)m->index_count * sizeof(uint32_t));
    if (!grouped) {
        wgpuBufferRelease(vb);
        wgpuBufferRelease(ib);
        wgpuBufferRelease(mb);
        wgpuBufferRelease(nb);
        s->last_error = SANG_GPU_ERR_CAPACITY;
        return 0;
    }
    uint64_t at = 0u;
    for (uint32_t both = 0u; both < 2u; both++) {
        for (uint64_t i = 0u; i < m->index_count; i += 3u) {
            uint64_t mat = m->cpu_verts[m->cpu_indices[i]].mat_pad[0];
            if (mat >= m->material_count) mat = m->material_count - 1u; // same clamp as the shader
            if ((m->cpu_materials[mat].flags & 1u) != both) continue;
            memcpy(&grouped[at], &m->cpu_indices[i], 3u * sizeof(uint32_t));
            at += 3u;
        }
        if (both == 0u) m->one_sided_indices = at;
    }
    wgpuQueueWriteBuffer(q, ib, 0u, grouped, (size_t)m->index_count * sizeof(uint32_t));
    free(grouped);
    wgpuQueueWriteBuffer(q, mb, 0u, m->cpu_materials, (size_t)m->material_count * sizeof(SangGpuModelMaterial));
    m->vert_buf = vb;
    m->index_buf = ib;
    m->mat_buf = mb;
    m->inst_buf = nb;
    m->inst_buf_cap = inst_cap;
    if (!sang_gpu_model_bind_group(s, m)) {
        sang_gpu_release_model_gpu(m); // nothing remains half-referenced
        s->last_error = SANG_GPU_ERR_GPU_INIT;
        return 0;
    }
    s->stat_bytes_static += m->vertex_count * sizeof(SangGpuSkinVertex)
                          + m->index_count * sizeof(uint32_t)
                          + m->material_count * sizeof(SangGpuModelMaterial);
    m->gpu_ready = 1;
    return 1;
}

// Grows the instance buffer of a model if the frame requests more.
// Creates the NEW buffer before freeing the old one: on failure, the old
// state (buffer + bind group) stays intact and valid, and the caller skips the
// model draw for this frame (frame_ok = 0) instead of drawing out of
// plage.
static int sang_gpu_ensure_instance_capacity(SangGpu *s, SangGpuModel *m, uint64_t count) {
    if (count <= m->inst_buf_cap) return 1;
    uint64_t cap = m->inst_buf_cap;
    while (cap < count) cap *= 2u;
    WGPUBuffer nb = sang_gpu_make_buffer(s->device, WGPUBufferUsage_Storage, cap * sizeof(SangGpuInstance));
    if (!nb) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    if (m->inst_buf) wgpuBufferRelease(m->inst_buf);
    m->inst_buf = nb;
    m->inst_buf_cap = cap;
    if (!sang_gpu_model_bind_group(s, m)) { // the bind group references inst_buf
        sang_gpu_release_model_gpu(m);
        s->last_error = SANG_GPU_ERR_GPU_INIT;
        return 0;
    }
    return 1;
}

// Appends to `list` the instances whose box touches `vp`, in submission order
// (ties in depth keep resolving the same way as without culling).
static uint64_t sang_gpu_cull_list(const SangGpuModel *m, const SangBox3 *boxes, const float *vp,
                                   SangGpuInstance *list) {
    uint64_t n = 0u;
    for (uint64_t i = 0u; i < m->instance_count; i++) {
        if (sang_box3_in_view(&boxes[i], vp)) list[n++] = m->cpu_instances[i];
    }
    return n;
}

// Turns the path given on the ground into what the view rays need. A ray that
// reaches the ground at a texel crossed the path earlier, up to its height: each
// texel keeps the widest opening met on the ground, then up to 1/3, 2/3 and all
// of the height. One bilinear read per fragment replaces a walk along the ray.
// The rays are parallel: orthographic views only.
static void sang_gpu_sweep_path(SangGpu *s) {
    enum { N = SANG_GPU_CUTOUT_PATH_SIZE };
    const float *vp = s->frame.view_proj;
    s->fx_cutout_swept = 0;
    if (!(s->fx_cutout_path[3] > 0.0f) || vp[3] != 0.0f || vp[7] != 0.0f || vp[11] != 0.0f) return;
    const float ray[3] = {
        vp[4] * vp[9] - vp[8] * vp[5], vp[8] * vp[1] - vp[0] * vp[9], vp[0] * vp[5] - vp[4] * vp[1],
    };
    if (fabsf(ray[1]) < 1e-9f) return;
    const float slope[2] = { -ray[0] / ray[1], -ray[2] / ray[1] };
    s->fx_cutout_swept = 1;
    if (!s->fx_cutout_path_dirty && memcmp(slope, s->fx_cutout_slope, sizeof(slope)) == 0) return;
    memcpy(s->fx_cutout_slope, slope, sizeof(slope));
    s->fx_cutout_path_dirty = 0;
    s->fx_cutout_sweep_dirty = 1;
    memset(s->fx_cutout_sweep, 0, sizeof(s->fx_cutout_sweep));
    int lo[2] = { N, N }, hi[2] = { -1, -1 };
    const float texel = s->fx_cutout_path[2] / (float)N;
    for (int k = 0; k <= 12; k++) {
        // The path at this height is the ground field moved along the rays.
        const float h = s->fx_cutout_path[3] * (float)k / 12.0f;
        const float mx = slope[0] * h / texel, mz = slope[1] * h / texel;
        const int ix = (int)floorf(mx), iz = (int)floorf(mz);
        const int fx = (int)((mx - (float)ix) * 256.0f), fz = (int)((mz - (float)iz) * 256.0f);
        const int *b = s->fx_cutout_path_texels;
        for (int j = b[1] + iz; j <= b[3] + iz + 1; j++) {
            if (j < 1 || j >= N - 1) continue; // the border stays closed
            for (int i = b[0] + ix; i <= b[2] + ix + 1; i++) {
                if (i < 1 || i >= N - 1) continue;
                const int u = i - ix, v = j - iz;
                #define SANG_AT(x, y) (((x) < 0 || (y) < 0 || (x) >= N || (y) >= N) ? 0 : (int)s->fx_cutout_path_px[(y) * N + (x)])
                const int a = SANG_AT(u, v) * (256 - fx) + SANG_AT(u - 1, v) * fx;
                const int c = SANG_AT(u, v - 1) * (256 - fx) + SANG_AT(u - 1, v - 1) * fx;
                #undef SANG_AT
                const uint8_t open = (uint8_t)((a * (256 - fz) + c * fz) >> 16);
                uint8_t *out = &s->fx_cutout_sweep[(j * N + i) * 4];
                for (int q = (k + 3) / 4; q < 4; q++) if (open > out[q]) out[q] = open;
                if (open < 60u) continue; // below the darkened edge
                if (i < lo[0]) lo[0] = i;
                if (j < lo[1]) lo[1] = j;
                if (i > hi[0]) hi[0] = i;
                if (j > hi[1]) hi[1] = j;
            }
        }
    }
    for (int a = 0; a < 2; a++) {
        s->fx_cutout_path_box[a] = s->fx_cutout_path[a] + ((float)lo[a] - 0.5f) * texel;
        s->fx_cutout_path_box[2 + a] = s->fx_cutout_path[a] + ((float)hi[a] + 1.5f) * texel;
    }
}

// 1 if the world box may hide the open path: its shadow along the view rays,
// down to the ground, reaches the open part of the swept field.
static int sang_gpu_box_near_path(const SangGpu *s, const SangBox3 *b) {
    if (!s->fx_cutout_swept) return 0;
    const float *box = s->fx_cutout_path_box, *slope = s->fx_cutout_slope;
    // The box and its shadow must also meet across the view.
    for (int a = 0; a < 2; a++) {
        const float move = slope[a] * (b->max[1] > 0.0f ? b->max[1] : 0.0f);
        const float lo = b->min[a * 2] + (move < 0.0f ? move : 0.0f);
        const float hi = b->max[a * 2] + (move > 0.0f ? move : 0.0f);
        if (hi < box[a] || lo > box[2 + a]) return 0;
    }
    const float n[2] = { -slope[1], slope[0] };
    float r[2][2] = { { FLT_MAX, -FLT_MAX }, { FLT_MAX, -FLT_MAX } };
    for (int c = 0; c < 4; c++) {
        const float at[2] = {
            n[0] * ((c & 1) ? b->max[0] : b->min[0]) + n[1] * ((c & 2) ? b->max[2] : b->min[2]),
            n[0] * ((c & 1) ? box[2] : box[0]) + n[1] * ((c & 2) ? box[3] : box[1]),
        };
        for (int q = 0; q < 2; q++) {
            if (at[q] < r[q][0]) r[q][0] = at[q];
            if (at[q] > r[q][1]) r[q][1] = at[q];
        }
    }
    return r[0][0] <= r[1][1] && r[1][0] <= r[0][1];
}
// 1 if the cutout may remove a fragment of the world box: conservative on the
// screen disc and on the depth of the focus. Same projection as the shaders.
static int sang_gpu_box_near_cutout(const SangGpu *s, const SangBox3 *b, uint32_t width, uint32_t height) {
    if (sang_gpu_box_near_path(s, b)) return 1;
    if (s->fx_cutout_radius_px < 1.0f) return 0;
    const float *vp = s->frame.view_proj;
    float f[4];
    for (int r = 0; r < 4; r++) {
        f[r] = vp[r] * s->fx_cutout_focus[0] + vp[4 + r] * s->fx_cutout_focus[1] +
               vp[8 + r] * s->fx_cutout_focus[2] + vp[12 + r];
    }
    if (!(f[3] > 0.00001f)) return 1;
    float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
    for (int c = 0; c < 8; c++) {
        const float x = (c & 1) ? b->max[0] : b->min[0];
        const float y = (c & 2) ? b->max[1] : b->min[1];
        const float z = (c & 4) ? b->max[2] : b->min[2];
        float p[4];
        for (int r = 0; r < 4; r++) p[r] = vp[r] * x + vp[4 + r] * y + vp[8 + r] * z + vp[12 + r];
        if (!(p[3] > 0.00001f)) return 1; // crosses the eye plane: keep the exact test
        for (int a = 0; a < 3; a++) {
            const float q = p[a] / p[3];
            if (q < lo[a]) lo[a] = q;
            if (q > hi[a]) hi[a] = q;
        }
    }
    const float reach = s->fx_cutout_radius_px + s->fx_cutout_softness_px + 2.0f;
    const float rx = reach * 2.0f / (float)width;
    const float ry = reach * 2.0f / (float)height;
    const float cx = f[0] / f[3], cy = f[1] / f[3], cz = f[2] / f[3];
    return !(lo[0] > cx + rx || hi[0] < cx - rx || lo[1] > cy + ry || hi[1] < cy - ry || lo[2] > cz);
}

// Camera list of a cutout model: the instances the cutout cannot touch first,
// drawn without its discard, then the others. Returns the list length.
static uint64_t sang_gpu_split_cutout(const SangGpu *s, SangGpuModel *m, const SangBox3 *boxes, uint64_t count,
                                      uint32_t width, uint32_t height, SangGpuInstance *list) {
    uint64_t n = 0u;
    for (int near_cutout = 0; near_cutout < 2; near_cutout++) {
        for (uint64_t i = 0u; i < m->instance_count; i++) {
            if (!sang_box3_in_view(&boxes[i], s->frame.view_proj)) continue;
            if (sang_gpu_box_near_cutout(s, &boxes[i], width, height) != near_cutout) continue;
            list[n++] = m->cpu_instances[i];
        }
        if (!near_cutout) m->cut_count = count - n;
    }
    // Nearest first: a discard gives up the early depth write, so the order is
    // what still spares the hidden faces.
    const float *vp = s->frame.view_proj;
    #define SANG_DEPTH(q) (vp[2] * (q).model[12] + vp[6] * (q).model[13] + vp[10] * (q).model[14])
    for (uint64_t i = count - m->cut_count + 1u; i < count; i++) {
        const SangGpuInstance held = list[i];
        uint64_t j = i;
        for (; j > count - m->cut_count && SANG_DEPTH(list[j - 1u]) > SANG_DEPTH(held); j--) list[j] = list[j - 1u];
        list[j] = held;
    }
    #undef SANG_DEPTH
    return n;
}

// Culls and uploads the instances of one model for this frame, and sets the
// camera and shadow ranges. Extra lists are uploaded only when something is
// culled, so a fully visible model uploads its instances exactly once.
static int sang_gpu_upload_instances(SangGpu *s, SangGpuModel *m, int shadow_wanted, int cutout,
                                     uint32_t width, uint32_t height) {
    static SangGpuInstance lists[2u * SANG_GPU_MAX_INSTANCES];
    const uint64_t total = m->instance_count;
    if (m->no_shadow) shadow_wanted = 0;
    m->cam_first = 0u;
    m->cam_count = total;
    m->cut_count = cutout ? total : 0u;
    m->shadow_first = 0u;
    m->shadow_count = shadow_wanted ? total : 0u;
    uint64_t extra = 0u;
    if (s->cull_enabled) {
        SangBox3 boxes[SANG_GPU_MAX_INSTANCES];
        for (uint64_t i = 0u; i < total; i++) boxes[i] = sang_gpu_instance_box(s, m, &m->cpu_instances[i]);
        uint64_t n = sang_gpu_cull_list(m, boxes, s->frame.view_proj, lists);
        if (cutout) n = sang_gpu_split_cutout(s, m, boxes, n, width, height, lists);
        if (n < total || (m->cut_count > 0u && m->cut_count < n)) { m->cam_first = total; m->cam_count = n; extra = n; }
        if (shadow_wanted) {
            n = sang_gpu_cull_list(m, boxes, s->shadow.light_vp, lists + extra);
            if (n < total) { m->shadow_first = total + extra; m->shadow_count = n; extra += n; }
        }
    }
    s->stat_cull_submitted += total;
    s->stat_cull_camera += m->cam_count;
    s->stat_cull_shadow += m->shadow_count;
    if (!sang_gpu_ensure_instance_capacity(s, m, total + extra)) return 0;
    wgpuQueueWriteBuffer(s->queue, m->inst_buf, 0u, m->cpu_instances, (size_t)total * sizeof(SangGpuInstance));
    if (extra > 0u) {
        wgpuQueueWriteBuffer(s->queue, m->inst_buf, total * sizeof(SangGpuInstance), lists,
                             (size_t)extra * sizeof(SangGpuInstance));
    }
    s->stat_bytes_frame += (total + extra) * sizeof(SangGpuInstance);
    return 1;
}

// Draws `count` instances from `first`, one draw per face mode the model uses.
// Bind groups and index buffer are already set.
static void sang_gpu_draw_faces(SangGpu *s, WGPURenderPassEncoder pass, const SangGpuModel *m,
                                WGPURenderPipeline const pipes[2], uint64_t first, uint64_t count) {
    const uint64_t one = m->one_sided_indices;
    const uint64_t start[2] = { 0u, one }, len[2] = { one, m->index_count - one };
    for (int f = 0; f < 2; f++) {
        if (len[f] == 0u || count == 0u) continue;
        wgpuRenderPassEncoderSetPipeline(pass, pipes[f]);
        wgpuRenderPassEncoderDrawIndexed(pass, (uint32_t)len[f], (uint32_t)count, (uint32_t)start[f], 0, (uint32_t)first);
        s->stat_draws += 1u;
        s->stat_indices += len[f] * count;
    }
}

// Creates the readback compute pipeline (same skinning function as the VS).
// Clean retry: prior release + release on any failure (nothing leaks).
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

// Async map wait (2-owner pattern of the ui host, simplified: the
// readback buffers are created at each debug call, never reused).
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

// Maps a buffer for reading and waits for the callback (device poll). TAKES
// ownership of the `buf` reference in ALL paths: the caller must
// no longer free it itself. On success, returns the mapped pointer and *out_wait
// (to pass to sang_map_wait_release, which unmaps and frees the buffer); otherwise
// returns NULL (the buffer will be freed by the wait state, potentially via the
// late callback on timeout — never a double release nor a UAF).
static const uint8_t *sang_gpu_map_read(WGPUDevice dev, WGPUBuffer buf, uint64_t size, SangMapWait **out_wait) {
    *out_wait = NULL;
    SangMapWait *mw = (SangMapWait *)calloc(1u, sizeof(*mw));
    if (!mw) { wgpuBufferRelease(buf); return NULL; }
    atomic_init(&mw->refs, 2u);
    atomic_init(&mw->done, false);
    mw->status = WGPUMapAsyncStatus_Error;
    mw->buf = buf; // the wait state owns the buffer reference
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
        // Timeout: we drop the caller ref; the late callback will free.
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
    *out_wait = mw; // refs = 1 (caller); the final release unmaps + frees buf
    return mapped;
}

// ---------------------------------------------------------------------------
// R4B readback timestamps — REUSES the sang_gpu_map_read /
// sang_map_wait_release proven above (HEAP wait state with 2 refs, buffer
// MapRead TEMPORARY created at each call, late callback/timeout handled without
// UAF nor double release). The persistent resolve_buf stays; the buffer of
// readback is disposable (debug on demand, acceptable allocation).
//
// To call AFTER the present of the measured frame: the resolve→readback copy
// is submitted NOW, ordered on the queue AFTER the previous frames —
// it reads the ticks of the LAST resolved frame (documented).
// ---------------------------------------------------------------------------
uint64_t sang_gpu_timing_read(void) {
#if SANG_GPU_HAS_WGPU
    SangGpu *s = &g_sang;
    s->timing_last_valid = 0; // invalidate BEFORE any failure path (fail-closed)
    if (!s->timing_enabled || !s->timing_ready || !s->device || !s->queue ||
        !(s->timing_period_ns > 0.0f)) {
        s->last_error = SANG_GPU_ERR_TIMING;
        return 0uLL;
    }
    const uint64_t bytes = SANG_GPU_TIMING_QUERIES * sizeof(uint64_t);
    // TEMPORARY readback buffer (never reused — file pattern).
    WGPUBuffer rb = sang_gpu_make_buffer(s->device, WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead, bytes);
    if (!rb) { s->last_error = SANG_GPU_ERR_TIMING; return 0uLL; }
    // Resolve → readback copy in an encoder submitted NOW.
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
    // Map via the proven pattern: TAKES ownership of rb in ALL paths.
    SangMapWait *wait = NULL;
    const uint8_t *data = sang_gpu_map_read(s->device, rb, bytes, &wait);
    if (!data || !wait) {
        // sang_gpu_map_read already freed rb (late callback included).
        s->last_error = SANG_GPU_ERR_TIMING;
        return 0uLL;
    }
    uint64_t ticks[SANG_GPU_TIMING_QUERIES];
    memcpy(ticks, data, bytes);
    sang_map_wait_release(wait); // unmaps + frees rb
    // R4B review: validate the ORDER of ticks BEFORE setting last_valid — a
    // reset/invalid value must never underflow into a huge duration.
    for (uint32_t k = 1u; k < SANG_GPU_TIMING_QUERIES; k++) {
        if (ticks[k] < ticks[k - 1u]) {
            s->last_error = SANG_GPU_ERR_TIMING;
            return 0uLL; // last_valid already at 0 — durations never computed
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

// Debug readback: reapplies the GPU skinning (compute, SAME WGSL function as
// the vertex shader) for the instance `instance_ix` of the LAST passed frame and
// writes the skinned world positions (out_pos, 3 floats per vertex) and the
// normalized world normals (out_nrm, 3 floats per vertex). Returns the number
// of written vertices, 0 on error (without GPU, unknown model, absent instance,
// insufficient capacity). GPU vs glb_rigged_scene_skin equivalence proof.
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

    // FAIL-CLOSED: NULL enc or NULL compute pass = explicit failure. We
    // encode NEITHER copies NOR submit from uninitialized buffers, and we
    // free everything without mapping invalid data.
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
    // Both maps are attempted in all cases: sang_gpu_map_read takes
    // ownership of the buffer in all paths (no leak if one fails).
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
    if (wpos) sang_map_wait_release(wpos); // unmaps + frees rb_pos
    if (wnrm) sang_map_wait_release(wnrm); // unmaps + frees rb_nrm
    // rb_pos/rb_nrm are freed by the wait states (ownership transferred to
    // sang_gpu_map_read): do NOT release them a second time here.
    wgpuBindGroupRelease(bg);
    wgpuBufferRelease(out_buf);
    wgpuBufferRelease(nrm_buf);
    wgpuBufferRelease(prm_buf);
    return written;
}


// ---------------------------------------------------------------------------
// R3A — HDR deferred: release, (re)creation of the G-buffer at resize, init of
// pipelines. Everything is created in LOCALS then assigned in one block when
// possible; on failure, sang_gpu_release_hdr resets everything to NULL (retry
// clean at the next frame, no partial object leaks).
// ---------------------------------------------------------------------------

// R4A: frees the GPU objects of the shadow map (lazily created by
// init_shadow). Call from release_hdr (device change/detach) and from
// init_shadow failure paths. Does NOT touch the recreations counter.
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

// R4A: lazily creates the Depth32Float shadow map + the pipelines
// depth-only R1/R2 (SAME vertex shaders as the color passes: vs_main R1
// and vs_main skin — REAL skinning, palettes and instances) + the bind groups
// shadow. The light_vp arrives already computed from the Blood side in the uniform
// frame shadow (slot view_proj) — never a camera VP overwritten between passes.
// Failure → full release + shadow_ready = 0 + last_error: the pre-pass binds
// then the DUMMY bind group (no shadow, fail-closed, never a panic).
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

    // R1 shadow bind group: same bgl as forward R1; binding 0 =
    // shadow_uni_buf (view_proj = light_vp), binding 1 = shared mat_buf.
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

    // Deferred shadow bind group: real params + real map + sampler.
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

    // Depth state shared by the two depth-only pipelines.
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;

    // R1 depth-only pipeline: same module/entry/vertex layout as the forward
    // R1, NULL fragment (no color), cullMode None (winding preserved).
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

    // R2 depth-only pipeline: skin module (real skinning VS, vertex pulling),
    // skin_pl layout (group 0 = shadow_uni_buf, group 1 = reused m->bg).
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
    s->shadow_recreations += 1u; // initial creation OR config change
    s->shadow_ready = 1;
    return 1;
fail:
    sang_gpu_release_shadow(s);
    s->last_error = SANG_GPU_ERR_GPU_INIT;
    return 0;
}

// Frees all R5 GPU objects (bloom). Idempotent. Called from
// sang_gpu_release_hdr (device change / detach / HDR re-init): the targets
// bloom depend on gbuf_fmt and hdr_color_view, they survive NONE of
// these transitions.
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
// R7 GPU — analytic environment / detail / fog.
// Lazily created at the first frame where an R7 option is active. All the
// objects are freed by release_env (called by release_hdr: device change,
// detach, HDR re-init). Creation failure → SANG_GPU_ERR_ENV + fail-closed.
// ---------------------------------------------------------------------------

#if SANG_GPU_HAS_WGPU
// ---------------------------------------------------------------------------
// Environment map and world-space materials (WGSL and layout: gpu_surface.h).
// ---------------------------------------------------------------------------

static void sang_gpu_release_surface(SangGpu *s) {
    if (s->ground_view) wgpuTextureViewRelease(s->ground_view);
    if (s->ground_tex) wgpuTextureRelease(s->ground_tex);
    s->ground_view = NULL;
    s->ground_tex = NULL;
    if (s->env_map_bg) wgpuBindGroupRelease(s->env_map_bg);
    if (s->env_map_pipeline) wgpuRenderPipelineRelease(s->env_map_pipeline);
    if (s->env_map_bgl) wgpuBindGroupLayoutRelease(s->env_map_bgl);
    if (s->env_map_buf) wgpuBufferRelease(s->env_map_buf);
    if (s->env_map_samp) wgpuSamplerRelease(s->env_map_samp);
    if (s->env_map_view) wgpuTextureViewRelease(s->env_map_view);
    if (s->env_map_tex) wgpuTextureRelease(s->env_map_tex);
    if (s->mat_samp) wgpuSamplerRelease(s->mat_samp);
    if (s->mat_view) wgpuTextureViewRelease(s->mat_view);
    if (s->mat_tex) wgpuTextureRelease(s->mat_tex);
    s->env_map_bg = NULL;
    s->env_map_pipeline = NULL;
    s->env_map_bgl = NULL;
    s->env_map_buf = NULL;
    s->env_map_samp = NULL;
    s->env_map_view = NULL;
    s->env_map_tex = NULL;
    s->mat_samp = NULL;
    s->mat_view = NULL;
    s->mat_tex = NULL;
}

// Mip-mapped texture rendered level by level then sampled, with its default view.
static int sang_gpu_make_baked_tex(SangGpu *s, uint32_t size, uint32_t layers, uint32_t levels,
                                   WGPUTextureFormat fmt, WGPUTexture *tex, WGPUTextureView *view) {
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.size = (WGPUExtent3D){ size, size, layers };
    td.mipLevelCount = levels;
    td.format = fmt;
    *tex = wgpuDeviceCreateTexture(s->device, &td);
    if (!*tex) return 0;
    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    vd.dimension = layers > 1u ? WGPUTextureViewDimension_2DArray : WGPUTextureViewDimension_2D;
    *view = wgpuTextureCreateView(*tex, &vd);
    return *view != NULL;
}

static WGPUTextureView sang_gpu_level_view(WGPUTexture tex, uint32_t layer, uint32_t level) {
    WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    vd.dimension = WGPUTextureViewDimension_2D;
    vd.baseMipLevel = level;
    vd.mipLevelCount = 1u;
    vd.baseArrayLayer = layer;
    vd.arrayLayerCount = 1u;
    return wgpuTextureCreateView(tex, &vd);
}

// One fullscreen draw into `view`; `slot` reaches the shader as the instance index.
static int sang_gpu_bake_pass(WGPUCommandEncoder enc, WGPUTextureView view, WGPURenderPipeline pipe,
                              WGPUBindGroup bg, uint32_t slot) {
    if (!view) return 0;
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor pd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    pd.colorAttachmentCount = 1u;
    pd.colorAttachments = &ca;
    WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc, &pd);
    if (!p) return 0;
    wgpuRenderPassEncoderSetPipeline(p, pipe);
    if (bg) wgpuRenderPassEncoderSetBindGroup(p, 0u, bg, 0u, NULL);
    wgpuRenderPassEncoderDraw(p, 3u, 1u, 0u, slot);
    wgpuRenderPassEncoderEnd(p);
    wgpuRenderPassEncoderRelease(p);
    return 1;
}

static int sang_gpu_submit_encoder(SangGpu *s, WGPUCommandEncoder enc) {
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    if (!cb) return 0;
    wgpuQueueSubmit(s->queue, 1u, &cb);
    wgpuCommandBufferRelease(cb);
    return 1;
}

static WGPUPipelineLayout sang_gpu_single_group_layout(SangGpu *s, WGPUBindGroupLayout bgl) {
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = bgl ? 1u : 0u;
    pld.bindGroupLayouts = bgl ? &bgl : NULL;
    return wgpuDeviceCreatePipelineLayout(s->device, &pld);
}

// Generates the material layers and their mip chain (once per device).
static int sang_gpu_bake_materials(SangGpu *s) {
    WGPUDevice dev = s->device;
    int ok = 0;
    WGPUShaderModule bake = sang_gpu_make_module2(dev, SANG_SURF_VS_WGSL, SANG_MAT_BAKE_WGSL);
    WGPUShaderModule down = sang_gpu_make_module2(dev, SANG_SURF_VS_WGSL, SANG_MAT_DOWN_WGSL);
    WGPUBindGroupLayoutEntry le;
    memset(&le, 0, sizeof(le));
    le.visibility = WGPUShaderStage_Fragment;
    le.texture.sampleType = WGPUTextureSampleType_Float;
    le.texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.entryCount = 1u;
    bld.entries = &le;
    WGPUBindGroupLayout bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);
    WGPUPipelineLayout pl0 = sang_gpu_single_group_layout(s, NULL);
    WGPUPipelineLayout pl1 = bgl ? sang_gpu_single_group_layout(s, bgl) : NULL;
    const WGPUTextureFormat fmt = WGPUTextureFormat_RGBA8Unorm;
    WGPURenderPipeline p0 = bake && pl0 ? sang_gpu_make_post_pipeline(s, bake, pl0, "fs_mat_bake", fmt) : NULL;
    WGPURenderPipeline p1 = down && pl1 ? sang_gpu_make_post_pipeline(s, down, pl1, "fs_mat_down", fmt) : NULL;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dev, NULL);
    if (p0 && p1 && enc && sang_gpu_make_baked_tex(s, SANG_MAT_TEX_SIZE, SANG_MAT_TEX_LAYERS, SANG_MAT_TEX_LEVELS,
                                                   fmt, &s->mat_tex, &s->mat_view)) {
        ok = 1;
        for (uint32_t layer = 0u; ok && layer < SANG_MAT_TEX_LAYERS; layer++) {
            WGPUTextureView prev = sang_gpu_level_view(s->mat_tex, layer, 0u);
            ok = sang_gpu_bake_pass(enc, prev, p0, NULL, layer);
            for (uint32_t level = 1u; ok && level < SANG_MAT_TEX_LEVELS; level++) {
                WGPUBindGroupEntry e;
                memset(&e, 0, sizeof(e));
                e.textureView = prev;
                WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bd.layout = bgl;
                bd.entryCount = 1u;
                bd.entries = &e;
                WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dev, &bd);
                WGPUTextureView next = sang_gpu_level_view(s->mat_tex, layer, level);
                ok = bg && sang_gpu_bake_pass(enc, next, p1, bg, 0u);
                if (bg) wgpuBindGroupRelease(bg);
                if (prev) wgpuTextureViewRelease(prev);
                prev = next;
            }
            if (prev) wgpuTextureViewRelease(prev);
        }
        ok = ok && sang_gpu_submit_encoder(s, enc);
    }
    if (enc) wgpuCommandEncoderRelease(enc);
    if (p0) wgpuRenderPipelineRelease(p0);
    if (p1) wgpuRenderPipelineRelease(p1);
    if (pl0) wgpuPipelineLayoutRelease(pl0);
    if (pl1) wgpuPipelineLayoutRelease(pl1);
    if (bgl) wgpuBindGroupLayoutRelease(bgl);
    if (bake) wgpuShaderModuleRelease(bake);
    if (down) wgpuShaderModuleRelease(down);
    return ok;
}

static int sang_gpu_init_surface(SangGpu *s) {
    WGPUDevice dev = s->device;
    int ok = sang_gpu_bake_materials(s) &&
             sang_gpu_make_baked_tex(s, SANG_ENV_MAP_SIZE, 1u, SANG_ENV_MAP_LEVELS, WGPUTextureFormat_RGBA16Float,
                                     &s->env_map_tex, &s->env_map_view);
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.magFilter = WGPUFilterMode_Linear;
    sd.minFilter = WGPUFilterMode_Linear;
    sd.mipmapFilter = WGPUMipmapFilterMode_Linear;
    s->env_map_samp = wgpuDeviceCreateSampler(dev, &sd);
    sd.addressModeU = WGPUAddressMode_Repeat;
    sd.addressModeV = WGPUAddressMode_Repeat;
    s->mat_samp = wgpuDeviceCreateSampler(dev, &sd);
    s->env_map_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuEnvBake));
    WGPUBindGroupLayoutEntry le;
    memset(&le, 0, sizeof(le));
    le.visibility = WGPUShaderStage_Fragment;
    le.buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.entryCount = 1u;
    bld.entries = &le;
    s->env_map_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);
    ok = ok && s->env_map_samp && s->mat_samp && s->env_map_buf && s->env_map_bgl;
    if (ok) {
        WGPUBindGroupEntry e;
        memset(&e, 0, sizeof(e));
        e.buffer = s->env_map_buf;
        e.size = sizeof(SangGpuEnvBake);
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.layout = s->env_map_bgl;
        bd.entryCount = 1u;
        bd.entries = &e;
        s->env_map_bg = wgpuDeviceCreateBindGroup(dev, &bd);
        const char *parts[3] = { SANG_SURF_VS_WGSL, SANG_ENV_OCT_WGSL, SANG_ENV_BAKE_WGSL };
        char *src = sang_gpu_concat_n(parts, 3u);
        WGPUShaderModule mod = src ? sang_gpu_make_module(dev, src) : NULL;
        free(src);
        WGPUPipelineLayout pl = sang_gpu_single_group_layout(s, s->env_map_bgl);
        if (mod && pl) {
            s->env_map_pipeline = sang_gpu_make_post_pipeline(s, mod, pl, "fs_env_bake", WGPUTextureFormat_RGBA16Float);
        }
        if (pl) wgpuPipelineLayoutRelease(pl);
        if (mod) wgpuShaderModuleRelease(mod);
    }
    s->env_map_dirty = 1;
    return ok && s->env_map_bg && s->env_map_pipeline;
}

// Uploads the ground map if it changed; one neutral texel without any map.
static int sang_gpu_refresh_ground_map(SangGpu *s) {
    if (s->ground_view && !s->ground_dirty) return 1;
    static const uint8_t neutral[4] = { 0u, 128u, 0u, 0u };
    const uint8_t *px = s->ground_cpu ? s->ground_cpu : neutral;
    const uint32_t w = s->ground_cpu ? s->ground_w : 1u, h = s->ground_cpu ? s->ground_h : 1u;
    if (s->env_bg) wgpuBindGroupRelease(s->env_bg);
    if (s->ground_view) wgpuTextureViewRelease(s->ground_view);
    if (s->ground_tex) wgpuTextureRelease(s->ground_tex);
    s->env_bg = NULL;
    s->ground_view = NULL;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
    td.size = (WGPUExtent3D){ w, h, 1u };
    td.format = WGPUTextureFormat_RGBA8Unorm;
    s->ground_tex = wgpuDeviceCreateTexture(s->device, &td);
    if (!s->ground_tex) return 0;
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = s->ground_tex;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = w * 4u;
    layout.rowsPerImage = h;
    wgpuQueueWriteTexture(s->queue, &dst, px, (size_t)w * h * 4u, &layout, &td.size);
    s->ground_view = wgpuTextureCreateView(s->ground_tex, NULL);
    s->ground_dirty = 0;
    return s->ground_view != NULL;
}
// Renders the environment map again if its description changed.
static int sang_gpu_refresh_env_map(SangGpu *s) {
    if (!s->env_map_dirty) return 1;
    for (int i = 0; i < 3; i++) {
        s->env_bake.sky[i] = s->env.sky[i];
        s->env_bake.horizon[i] = s->env.horizon[i];
        s->env_bake.ground[i] = s->env.ground[i];
    }
    wgpuQueueWriteBuffer(s->queue, s->env_map_buf, 0u, &s->env_bake, sizeof(SangGpuEnvBake));
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(s->device, NULL);
    if (!enc) return 0;
    int ok = 1;
    for (uint32_t level = 0u; ok && level < SANG_ENV_MAP_LEVELS; level++) {
        WGPUTextureView v = sang_gpu_level_view(s->env_map_tex, 0u, level);
        ok = sang_gpu_bake_pass(enc, v, s->env_map_pipeline, s->env_map_bg, level);
        if (v) wgpuTextureViewRelease(v);
    }
    ok = ok && sang_gpu_submit_encoder(s, enc);
    wgpuCommandEncoderRelease(enc);
    if (ok) s->env_map_dirty = 0;
    return ok;
}
#endif
#if SANG_GPU_HAS_WGPU
// ---------------------------------------------------------------------------
// Reflections of the scene in water: half-resolution ray march after the
// lighting, added where the lighting left a puddle in the HDR alpha.
// ---------------------------------------------------------------------------

static void sang_gpu_release_ssr_target(SangGpu *s) {
    if (s->ssr_bg) wgpuBindGroupRelease(s->ssr_bg);
    if (s->ssr_add_bg) wgpuBindGroupRelease(s->ssr_add_bg);
    if (s->ssr_view) wgpuTextureViewRelease(s->ssr_view);
    if (s->ssr_tex) wgpuTextureRelease(s->ssr_tex);
    s->ssr_bg = NULL;
    s->ssr_add_bg = NULL;
    s->ssr_view = NULL;
    s->ssr_tex = NULL;
}

static void sang_gpu_release_ssr(SangGpu *s) {
    sang_gpu_release_ssr_target(s);
    if (s->ssr_pipeline) wgpuRenderPipelineRelease(s->ssr_pipeline);
    if (s->ssr_add_pipeline) wgpuRenderPipelineRelease(s->ssr_add_pipeline);
    if (s->ssr_bgl) wgpuBindGroupLayoutRelease(s->ssr_bgl);
    if (s->ssr_add_bgl) wgpuBindGroupLayoutRelease(s->ssr_add_bgl);
    if (s->ssr_buf) wgpuBufferRelease(s->ssr_buf);
    s->ssr_pipeline = NULL;
    s->ssr_add_pipeline = NULL;
    s->ssr_bgl = NULL;
    s->ssr_add_bgl = NULL;
    s->ssr_buf = NULL;
}

static int sang_gpu_init_ssr(SangGpu *s) {
    if (s->ssr_pipeline && s->ssr_add_pipeline) return 1;
    sang_gpu_release_ssr(s);
    WGPUDevice dev = s->device;
    s->ssr_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuSsrFrame));
    WGPUBindGroupLayoutEntry e[3];
    memset(e, 0, sizeof(e));
    for (uint32_t i = 0u; i < 3u; i++) {
        e[i].binding = i;
        e[i].visibility = WGPUShaderStage_Fragment;
    }
    e[0].visibility |= WGPUShaderStage_Vertex;
    e[0].buffer.type = WGPUBufferBindingType_Uniform;
    e[1].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    e[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    e[2].texture.sampleType = WGPUTextureSampleType_Depth;
    e[2].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.entryCount = 3u;
    bld.entries = e;
    s->ssr_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);
    WGPUBindGroupLayoutEntry ae[3];
    memset(ae, 0, sizeof(ae));
    ae[0] = e[0];
    ae[1].binding = 1u;
    ae[1].visibility = WGPUShaderStage_Fragment;
    ae[1].texture.sampleType = WGPUTextureSampleType_Float;
    ae[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    ae[2].binding = 2u;
    ae[2].visibility = WGPUShaderStage_Fragment;
    ae[2].sampler.type = WGPUSamplerBindingType_Filtering;
    bld.entryCount = 3u;
    bld.entries = ae;
    s->ssr_add_bgl = wgpuDeviceCreateBindGroupLayout(dev, &bld);
    WGPUShaderModule m0 = sang_gpu_make_module2(dev, SANG_SSR_VS_WGSL, SANG_SSR_WGSL);
    WGPUShaderModule m1 = sang_gpu_make_module2(dev, SANG_SSR_VS_WGSL, SANG_SSR_ADD_WGSL);
    WGPUPipelineLayout p0 = s->ssr_bgl ? sang_gpu_single_group_layout(s, s->ssr_bgl) : NULL;
    WGPUPipelineLayout p1 = s->ssr_add_bgl ? sang_gpu_single_group_layout(s, s->ssr_add_bgl) : NULL;
    if (s->ssr_buf && m0 && m1 && p0 && p1) {
        s->ssr_pipeline = sang_gpu_make_post_pipeline(s, m0, p0, "fs_ssr", WGPUTextureFormat_RGBA16Float);
        WGPUBlendState blend;
        memset(&blend, 0, sizeof(blend));
        blend.color.operation = WGPUBlendOperation_Add;
        blend.color.srcFactor = WGPUBlendFactor_DstAlpha;
        blend.color.dstFactor = WGPUBlendFactor_One;
        blend.alpha.operation = WGPUBlendOperation_Add;
        blend.alpha.srcFactor = WGPUBlendFactor_Zero;
        blend.alpha.dstFactor = WGPUBlendFactor_One;
        s->ssr_add_pipeline = sang_gpu_make_blended_pipeline(s, m1, p1, "fs_ssr_add", s->gbuf_fmt, &blend);
    }
    if (p0) wgpuPipelineLayoutRelease(p0);
    if (p1) wgpuPipelineLayoutRelease(p1);
    if (m0) wgpuShaderModuleRelease(m0);
    if (m1) wgpuShaderModuleRelease(m1);
    if (s->ssr_pipeline && s->ssr_add_pipeline) return 1;
    sang_gpu_release_ssr(s);
    return 0;
}

// Half-resolution target and its bind groups; the target is dropped by
// sang_gpu_forget_bound_views whenever the G-buffer is recreated.
static int sang_gpu_ensure_ssr_target(SangGpu *s) {
    if (s->ssr_bg && s->ssr_add_bg) return 1;
    sang_gpu_release_ssr_target(s);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.size = (WGPUExtent3D){ (s->gbuf_w + 1u) / 2u, (s->gbuf_h + 1u) / 2u, 1u };
    td.format = WGPUTextureFormat_RGBA16Float;
    s->ssr_tex = wgpuDeviceCreateTexture(s->device, &td);
    s->ssr_view = s->ssr_tex ? wgpuTextureCreateView(s->ssr_tex, NULL) : NULL;
    if (!s->ssr_view) return 0;
    WGPUBindGroupEntry e[3];
    memset(e, 0, sizeof(e));
    e[0].buffer = s->ssr_buf;
    e[0].size = sizeof(SangGpuSsrFrame);
    e[1].binding = 1u;
    e[1].textureView = s->hdr_color_view;
    e[2].binding = 2u;
    e[2].textureView = s->depth_view;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = s->ssr_bgl;
    bd.entryCount = 3u;
    bd.entries = e;
    s->ssr_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    WGPUBindGroupEntry ae[3];
    memset(ae, 0, sizeof(ae));
    ae[0] = e[0];
    ae[1].binding = 1u;
    ae[1].textureView = s->ssr_view;
    ae[2].binding = 2u;
    ae[2].sampler = s->env_map_samp;
    bd.layout = s->ssr_add_bgl;
    bd.entryCount = 3u;
    bd.entries = ae;
    s->ssr_add_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    return s->ssr_bg && s->ssr_add_bg;
}

// Lists the tiles of the ground map holding water, so that the reflection
// passes only touch those.
static void sang_gpu_find_wet_tiles(SangGpu *s) {
    if (s->ssr_tiles_wet == s->env.wet[0]) return;
    s->ssr_tiles_wet = s->env.wet[0];
    s->ssr_tile_count = 0u;
    if (!s->ground_cpu) return;
    const uint32_t side = SANG_SSR_TILES_SIDE;
    // Same water level as surface_apply, minus the grain of the ground.
    const float edge = 0.86f - 0.36f * s->env.wet[0] - 0.12f;
    for (uint32_t t = 0u; t < side * side && s->ssr_tile_count < SANG_SSR_TILES_MAX; t++) {
        const uint32_t tx = t % side, tz = t / side;
        int wet = 0;
        for (uint32_t y = tz * s->ground_h / side; !wet && y < (tz + 1u) * s->ground_h / side; y++) {
            for (uint32_t x = tx * s->ground_w / side; !wet && x < (tx + 1u) * s->ground_w / side; x++) {
                wet = (float)s->ground_cpu[(y * s->ground_w + x) * 4u] >= edge * 255.0f;
            }
        }
        if (!wet) continue;
        float *o = s->ssr_tiles[s->ssr_tile_count++];
        o[0] = s->env.ground_rect[0] + (float)tx / ((float)side * s->env.ground_rect[2]);
        o[1] = s->env.ground_rect[1] + (float)tz / ((float)side * s->env.ground_rect[3]);
    }
}
// Encodes both passes. On failure the frame simply has no reflections and
// last_error is set.
static void sang_gpu_encode_ssr(SangGpu *s, WGPUCommandEncoder enc) {
    sang_gpu_find_wet_tiles(s);
    if (s->ssr_tile_count == 0u) return;
    if (!sang_gpu_init_ssr(s) || !sang_gpu_ensure_ssr_target(s)) {
        s->last_error = SANG_GPU_ERR_ENV;
        return;
    }
    SangGpuSsrFrame f;
    memset(&f, 0, sizeof(f));
    memcpy(f.view_proj, s->frame.view_proj, sizeof(f.view_proj));
    memcpy(f.inv_view_proj, s->deferred.inv_view_proj, sizeof(f.inv_view_proj));
    memcpy(f.view_dir, s->env.view_dir, 3u * sizeof(float));
    f.view_dir[3] = s->deferred.params2[3] - s->deferred.params2[2];
    f.params[0] = (float)s->gbuf_w;
    f.params[1] = (float)s->gbuf_h;
    f.params[2] = s->ssr_strength;
    f.params[3] = 16.0f;
    f.tile[0] = 1.0f / ((float)SANG_SSR_TILES_SIDE * s->env.ground_rect[2]);
    f.tile[1] = 1.0f / ((float)SANG_SSR_TILES_SIDE * s->env.ground_rect[3]);
    memcpy(f.tiles, s->ssr_tiles, s->ssr_tile_count * sizeof(f.tiles[0]));
    const size_t used = offsetof(SangGpuSsrFrame, tiles) + ((s->ssr_tile_count + 1u) / 2u) * 2u * sizeof(f.tiles[0]);
    wgpuQueueWriteBuffer(s->queue, s->ssr_buf, 0u, &f, used);
    s->stat_bytes_frame += used;
    for (int pass = 0; pass < 2; pass++) {
        WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca.view = pass == 0 ? s->ssr_view : s->hdr_color_view;
        ca.loadOp = pass == 0 ? WGPULoadOp_Clear : WGPULoadOp_Load;
        ca.storeOp = WGPUStoreOp_Store;
        WGPURenderPassDescriptor pd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        pd.colorAttachmentCount = 1u;
        pd.colorAttachments = &ca;
        WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc, &pd);
        if (!p) return;
        wgpuRenderPassEncoderSetPipeline(p, pass == 0 ? s->ssr_pipeline : s->ssr_add_pipeline);
        wgpuRenderPassEncoderSetBindGroup(p, 0u, pass == 0 ? s->ssr_bg : s->ssr_add_bg, 0u, NULL);
        wgpuRenderPassEncoderDraw(p, 6u, s->ssr_tile_count, 0u, 0u);
        wgpuRenderPassEncoderEnd(p);
        wgpuRenderPassEncoderRelease(p);
    }
    s->stat_draws += 2u;
}
#endif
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
    sang_gpu_release_ssr(s);
    sang_gpu_release_surface(s);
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

// Creates (if tex_bgl is available) the detail R1 geometry module + pipeline
// TEXTURED (avoids creating it in init_env when textures activate later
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
        gtargets[i].format = sang_gpu_gbuf_format(s, i);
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
    // texture (fragment). Used at group 3 of the extended lighting and at group
    // 1/2 of the detail R1 geometry (binding 1 not declared in the R1 shader).
    int filterable_ao = (s->gbuf_fmt != WGPUTextureFormat_RGBA32Float);
    WGPUBindGroupLayoutEntry ee[8];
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
    for (uint32_t i = 3u; i < 8u; i++) {
        ee[i].binding = i;
        ee[i].visibility = WGPUShaderStage_Fragment;
    }
    ee[3].texture.sampleType = WGPUTextureSampleType_Float;
    ee[3].texture.viewDimension = WGPUTextureViewDimension_2D;
    ee[4].sampler.type = WGPUSamplerBindingType_Filtering;
    ee[5].texture.sampleType = WGPUTextureSampleType_Float;
    ee[5].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    ee[6].sampler.type = WGPUSamplerBindingType_Filtering;
    ee[7].texture.sampleType = WGPUTextureSampleType_Float;
    ee[7].texture.viewDimension = WGPUTextureViewDimension_2D;
    ebd.entryCount = 8u;
    ebd.entries = ee;
    s->env_bgl = wgpuDeviceCreateBindGroupLayout(dev, &ebd);
    if (!s->env_bgl) goto fail;

    s->env_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuEnv));
    if (!s->env_uni_buf) goto fail;
    if (!sang_gpu_init_surface(s)) goto fail;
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
    // 1×1 fake texture for the AO binding when SSAO is OFF: never
    // bind gbuf0 (color target of the geometry pass) as a resource in the
    // same pass (WebGPU usage conflict), even if the shader does not read it.
    {
        WGPUTextureDescriptor adt = WGPU_TEXTURE_DESCRIPTOR_INIT;
        adt.usage = WGPUTextureUsage_TextureBinding;
        adt.size = (WGPUExtent3D){ 1u, 1u, 1u };
        adt.format = s->gbuf_fmt;
        s->ao_dummy_tex = wgpuDeviceCreateTexture(dev, &adt);
        s->ao_dummy_view = s->ao_dummy_tex ? wgpuTextureCreateView(s->ao_dummy_tex, NULL) : NULL;
        if (!s->ao_dummy_view) goto fail;
    }

    // Extended lighting: SHADOW (group 2) + Env + DefParams/lights/gb (groups
    // 0/1) + Env (group 3) + fonctions + fs_lighting_ext.
    const char *lparts[8] = {
        SANG_GPU_SHADOW_WGSL,
        SANG_GPU_ENV_TYPES_WGSL,
        SANG_GPU_LIGHTING_EXT_HEAD_WGSL,
        SANG_GPU_ENV_FN_WGSL,
        SANG_GPU_ENV_DETAIL_FN_WGSL,
        SANG_ENV_OCT_WGSL,
        SANG_SURFACE_WGSL,
        SANG_GPU_LIGHTING_EXT_FS_WGSL,
    };
    char *lwgsl = sang_gpu_concat_n(lparts, 8u);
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

    // Detail R1 geometry (without textures): R1_HEAD + Env (group 1) + FS.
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
        gtargets[i].format = sang_gpu_gbuf_format(s, i);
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
    // Textured pipeline if textures are already ready (otherwise lazy at pre-pass).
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
    WGPUBindGroupEntry e[8];
    memset(e, 0, sizeof(e));
    e[7].binding = 7u;
    e[7].textureView = s->ground_view;
    e[3].binding = 3u;
    e[3].textureView = s->env_map_view;
    e[4].binding = 4u;
    e[4].sampler = s->env_map_samp;
    e[5].binding = 5u;
    e[5].textureView = s->mat_view;
    e[6].binding = 6u;
    e[6].sampler = s->mat_samp;
    e[0].binding = 0u;
    e[0].buffer = s->env_uni_buf;
    e[0].size = sizeof(SangGpuEnv);
    e[1].binding = 1u;
    e[1].textureView = ao_view;
    e[2].binding = 2u;
    e[2].sampler = s->ao_sampler;
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = s->env_bgl;
    bd.entryCount = 8u;
    bd.entries = e;
    s->env_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    if (!s->env_bg) { s->last_error = SANG_GPU_ERR_ENV; return 0; }
    s->env_bg_ao_view = ao_view;
    s->env_bg_gbuf_w = (uint64_t)s->gbuf_w;
    s->env_bg_gbuf_h = (uint64_t)s->gbuf_h;
    return 1;
}


// ---------------------------------------------------------------------------
// R8 GPU — post-process (SSAO, pyramid bloom, FXAA, extended composite).
// All objects are lazily created when an R8 option is active and
// freed by release_post (called by release_hdr: device change, detach,
// HDR re-init; the targets depend on gbuf_fmt / target_fmt / dimensions).
// ---------------------------------------------------------------------------

static WGPURenderPipeline sang_gpu_make_post_pipeline(SangGpu *s, WGPUShaderModule module,
                                                      WGPUPipelineLayout layout, const char *entry,
                                                      WGPUTextureFormat fmt) {
    return sang_gpu_make_blended_pipeline(s, module, layout, entry, fmt, NULL);
}

static WGPURenderPipeline sang_gpu_make_blended_pipeline(SangGpu *s, WGPUShaderModule module,
                                                         WGPUPipelineLayout layout, const char *entry,
                                                         WGPUTextureFormat fmt, const WGPUBlendState *blend) {
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = fmt;
    target.blend = blend;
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

// Bind group '2 textures + sampler' of the bloom_pyr_bgl1 layout.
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
    // Frees targets + bind groups only (keeps pipelines/module).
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

    // ---- Extended composite ----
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
    s->fxaa_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &sbld0); // same uniform layout as SSAO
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
    // SSAO bind groups (source G-buffer + depth, and raw + depth for the blur).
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
// R9 GPU — FX pass (sprites/ribbons/decals/silhouette) + R1 cutout.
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
    s->fx_bg_g0_view = NULL;
    s->fx_gpu_ready = 0;
}

static void sang_gpu_release_cutout(SangGpu *s) {
    if (s->r1_gbuf_cutout_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_cutout_pipeline);
    if (s->r1_gbuf_cutout_tex_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_cutout_tex_pipeline);
    sang_gpu_release_faces(s->r2_gbuf_cutout_pipeline);
    if (s->r1_cutout_pl) wgpuPipelineLayoutRelease(s->r1_cutout_pl);
    if (s->r1_cutout_tex_pl) wgpuPipelineLayoutRelease(s->r1_cutout_tex_pl);
    if (s->r2_cutout_pl) wgpuPipelineLayoutRelease(s->r2_cutout_pl);
    if (s->r1_cutout_shader) wgpuShaderModuleRelease(s->r1_cutout_shader);
    if (s->r1_cutout_tex_shader) wgpuShaderModuleRelease(s->r1_cutout_tex_shader);
    if (s->r2_cutout_shader) wgpuShaderModuleRelease(s->r2_cutout_shader);
    if (s->cutout_bg) wgpuBindGroupRelease(s->cutout_bg);
    if (s->cutout_prop_bg) wgpuBindGroupRelease(s->cutout_prop_bg);
    if (s->cutout_prop_buf) wgpuBufferRelease(s->cutout_prop_buf);
    s->cutout_prop_bg = NULL; s->cutout_prop_buf = NULL;
    if (s->cutout_uni_buf) wgpuBufferRelease(s->cutout_uni_buf);
    if (s->cutout_path_samp) wgpuSamplerRelease(s->cutout_path_samp);
    if (s->cutout_path_view) wgpuTextureViewRelease(s->cutout_path_view);
    if (s->cutout_path_tex) wgpuTextureRelease(s->cutout_path_tex);
    s->cutout_path_samp = NULL; s->cutout_path_view = NULL; s->cutout_path_tex = NULL;
    if (s->cutout_bgl) wgpuBindGroupLayoutRelease(s->cutout_bgl);
    s->r1_gbuf_cutout_pipeline = NULL;
    s->r1_gbuf_cutout_tex_pipeline = NULL;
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
    WGPUBindGroupLayoutEntry e[9];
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
    e[8].binding = 8u;
    e[8].visibility = WGPUShaderStage_Fragment;
    e[8].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    e[8].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor bld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld.entryCount = 9u;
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
    if (s->fx_bg && s->fx_bg_depth_view == s->depth_view && s->fx_bg_g0_view == s->gbuf_view[0]) return 1;
    if (s->fx_bg) { wgpuBindGroupRelease(s->fx_bg); s->fx_bg = NULL; }
    if (!s->fx_gpu_ready || !s->fx_bgl || !s->fx_frame_buf || !s->depth_view || !s->gbuf_view[0]) {
        s->last_error = SANG_GPU_ERR_FX;
        return 0;
    }
    WGPUBindGroupEntry e[9];
    memset(e, 0, sizeof(e));
    e[0].binding = 0u; e[0].buffer = s->fx_frame_buf; e[0].size = sizeof(SangGpuFxFrame);
    e[1].binding = 1u; e[1].textureView = s->depth_view;
    e[2].binding = 2u; e[2].buffer = s->fx_sprites_add_buf; e[2].size = (uint64_t)SANG_GPU_FX_MAX_SPRITES * sizeof(SangGpuFxSprite);
    e[3].binding = 3u; e[3].buffer = s->fx_sprites_pre_buf; e[3].size = (uint64_t)SANG_GPU_FX_MAX_SPRITES * sizeof(SangGpuFxSprite);
    e[4].binding = 4u; e[4].buffer = s->fx_ribbons_add_buf; e[4].size = (uint64_t)SANG_GPU_FX_MAX_RIBBON_SEGMENTS * sizeof(SangGpuFxRibbonSeg);
    e[5].binding = 5u; e[5].buffer = s->fx_ribbons_pre_buf; e[5].size = (uint64_t)SANG_GPU_FX_MAX_RIBBON_SEGMENTS * sizeof(SangGpuFxRibbonSeg);
    e[6].binding = 6u; e[6].buffer = s->fx_decals_add_buf; e[6].size = (uint64_t)SANG_GPU_FX_MAX_DECALS * sizeof(SangGpuFxDecal);
    e[7].binding = 7u; e[7].buffer = s->fx_decals_pre_buf; e[7].size = (uint64_t)SANG_GPU_FX_MAX_DECALS * sizeof(SangGpuFxDecal);
    e[8].binding = 8u; e[8].textureView = s->gbuf_view[0];
    WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bd.layout = s->fx_bgl;
    bd.entryCount = 9u;
    bd.entries = e;
    s->fx_bg = wgpuDeviceCreateBindGroup(s->device, &bd);
    if (!s->fx_bg) { s->last_error = SANG_GPU_ERR_FX; return 0; }
    s->fx_bg_depth_view = s->depth_view;
    s->fx_bg_g0_view = s->gbuf_view[0];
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
    WGPUBindGroupLayoutEntry ce[3];
    memset(ce, 0, sizeof(ce));
    ce[0].binding = 0u;
    ce[0].visibility = WGPUShaderStage_Fragment;
    ce[0].buffer.type = WGPUBufferBindingType_Uniform;
    ce[1].binding = 1u;
    ce[1].visibility = WGPUShaderStage_Fragment;
    ce[1].texture.sampleType = WGPUTextureSampleType_Float;
    ce[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    ce[2].binding = 2u;
    ce[2].visibility = WGPUShaderStage_Fragment;
    ce[2].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor cbld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    cbld.entryCount = 3u;
    cbld.entries = ce;
    s->cutout_bgl = wgpuDeviceCreateBindGroupLayout(dev, &cbld);
    if (!s->cutout_bgl) goto fail;
    s->cutout_uni_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuCutoutParams));
    s->cutout_prop_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform, sizeof(SangGpuCutoutParams));
    if (!s->cutout_uni_buf || !s->cutout_prop_buf) goto fail;
    WGPUTextureDescriptor ptd = WGPU_TEXTURE_DESCRIPTOR_INIT;
    ptd.usage = WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
    ptd.size = (WGPUExtent3D){ SANG_GPU_CUTOUT_PATH_SIZE, SANG_GPU_CUTOUT_PATH_SIZE, 1u };
    ptd.format = WGPUTextureFormat_RGBA8Unorm;
    s->cutout_path_tex = wgpuDeviceCreateTexture(dev, &ptd);
    s->cutout_path_view = s->cutout_path_tex ? wgpuTextureCreateView(s->cutout_path_tex, NULL) : NULL;
    WGPUSamplerDescriptor psd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    psd.magFilter = WGPUFilterMode_Linear;
    psd.minFilter = WGPUFilterMode_Linear;
    s->cutout_path_samp = wgpuDeviceCreateSampler(dev, &psd);
    if (!s->cutout_path_view || !s->cutout_path_samp) goto fail;
    s->fx_cutout_sweep_dirty = 1;
    WGPUBindGroupEntry cbe[3];
    memset(cbe, 0, sizeof(cbe));
    cbe[0].binding = 0u;
    cbe[0].buffer = s->cutout_uni_buf;
    cbe[0].size = sizeof(SangGpuCutoutParams);
    cbe[1].binding = 1u;
    cbe[1].textureView = s->cutout_path_view;
    cbe[2].binding = 2u;
    cbe[2].sampler = s->cutout_path_samp;
    WGPUBindGroupDescriptor cbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    cbgd.layout = s->cutout_bgl;
    cbgd.entryCount = 3u;
    cbgd.entries = cbe;
    s->cutout_bg = wgpuDeviceCreateBindGroup(dev, &cbgd);
    cbe[0].buffer = s->cutout_prop_buf;
    s->cutout_prop_bg = wgpuDeviceCreateBindGroup(dev, &cbgd);
    if (!s->cutout_bg || !s->cutout_prop_bg) goto fail;

    // R1 cutout module without textures: R1_HEAD + env (group 1) + cutout (group 2).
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
        gtargets[i].format = sang_gpu_gbuf_format(s, i);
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

    // Textured variant if tex_bgl is already available.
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

    // R9: R2/static cutout variant (same skinning VS, group 2 cutout).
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
        r2pd.depthStencil = &ds;
        r2pd.multisample.count = 1u;
        r2pd.multisample.mask = 0xFFFFFFFFu;
        r2pd.fragment = &r2frag;
        if (!sang_gpu_make_faces(s, dev, &r2pd, s->r2_gbuf_cutout_pipeline)) goto fail;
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
    sang_gpu_release_fx(s); // R9: FX pipelines (depend on gbuf_fmt/depth)
    sang_gpu_release_cutout(s); // R9 : pipelines R1 cutout
    sang_gpu_release_post(s); // R8 : pipelines/cibles post + bloom pyramide
    sang_gpu_release_env(s); // R7: depends on HDR layouts (deferred/composite/shadow)
    sang_gpu_release_shadow(s);
    sang_gpu_release_bloom(s); // R5: the bloom targets depend on the G-buffer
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
    sang_gpu_release_faces(s->r2_gbuf_pipeline);
    if (s->r2_gbuf_xray_pipeline) wgpuRenderPipelineRelease(s->r2_gbuf_xray_pipeline);
    if (s->xray_shader) wgpuShaderModuleRelease(s->xray_shader);
    if (s->xray_pl) wgpuPipelineLayoutRelease(s->xray_pl);
    if (s->xray_bg) wgpuBindGroupRelease(s->xray_bg);
    if (s->xray_bgl) wgpuBindGroupLayoutRelease(s->xray_bgl);
    if (s->xray_uni_buf) wgpuBufferRelease(s->xray_uni_buf);
    // R6: the textured G-buffer pipelines depend on gbuf_fmt — they do
    // not survive an HDR re-init (format renegotiation, resize).
    if (s->r1_gbuf_tex_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_tex_pipeline);
    sang_gpu_release_faces(s->r2_gbuf_tex_pipeline);
    if (s->deferred_pipeline) wgpuRenderPipelineRelease(s->deferred_pipeline);
    if (s->deferred_pl) wgpuPipelineLayoutRelease(s->deferred_pl);
    if (s->deferred_bgl1) wgpuBindGroupLayoutRelease(s->deferred_bgl1);
    if (s->deferred_bgl0) wgpuBindGroupLayoutRelease(s->deferred_bgl0);
    if (s->deferred_shader) wgpuShaderModuleRelease(s->deferred_shader);
    if (s->lights_buf) wgpuBufferRelease(s->lights_buf);
    if (s->deferred_uni_buf) wgpuBufferRelease(s->deferred_uni_buf);
    // Revised R3A: hdr_color + composite pass.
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
    s->r2_gbuf_xray_pipeline = NULL;
    s->xray_shader = NULL;
    s->xray_pl = NULL;
    s->xray_bg = NULL;
    s->xray_bgl = NULL;
    s->xray_uni_buf = NULL;
    s->r1_gbuf_tex_pipeline = NULL;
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

// (Re)creates the 3 G-buffer textures + views + the deferred 1 bind group at
// the target dimensions. Recreated at resize (gbuf_recreations counter) and
// when the depth view changes (same life cycle). Fails cleanly.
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
    // R7: the env bind group references a G-buffer view (AO or placeholder) —
    // it does not survive the recreation of the views.
    if (s->env_bg) { wgpuBindGroupRelease(s->env_bg); s->env_bg = NULL; s->env_bg_ao_view = NULL; }
    sang_gpu_forget_bound_views(s);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    td.size = (WGPUExtent3D){ w, h, 1u };
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        td.format = sang_gpu_gbuf_format(s, i);
        s->gbuf_tex[i] = wgpuDeviceCreateTexture(s->device, &td);
        s->gbuf_view[i] = s->gbuf_tex[i] ? wgpuTextureCreateView(s->gbuf_tex[i], NULL) : NULL;
        if (!s->gbuf_view[i]) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    }
    // hdr_color: same format as the G-buffer (fallback coherence), usage
    // RenderAttachment (written by the lighting pass) | TextureBinding (read by
    // the composite pass) | CopySrc (debug readback on demand). Never
    // texture AND attachment in the same pass.
    WGPUTextureDescriptor htd = WGPU_TEXTURE_DESCRIPTOR_INIT;
    htd.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc;
    htd.size = (WGPUExtent3D){ w, h, 1u };
    htd.format = s->gbuf_fmt;
    s->hdr_color_tex = wgpuDeviceCreateTexture(s->device, &htd);
    s->hdr_color_view = s->hdr_color_tex ? wgpuTextureCreateView(s->hdr_color_tex, NULL) : NULL;
    if (!s->hdr_color_view) { s->last_error = SANG_GPU_ERR_GPU_INIT; return 0; }
    // Bind group lighting : 3 vues G-buffer + depth.
    // R21: the baked volume must exist before deferred_bg1 (bindings 4/5/6).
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

// Tries to create ALL the HDR state for a given G-buffer format (module
// deferred, BGLs, pipeline deferred, buffers, bind group 0, pipelines geometry
// R1/R2 → G-buffer). On failure: full release and return 0 (the caller
// tries the fallback format then fails explicitly).
static int sang_gpu_try_init_hdr_format(SangGpu *s, WGPUTextureFormat fmt) {
    WGPUDevice dev = s->device;
    s->gbuf_fmt = fmt;
    int ok = 0;

    s->deferred_shader = sang_gpu_make_module2(dev, SANG_GPU_SHADOW_WGSL, SANG_GPU_LIGHTING_WGSL);
    if (!s->deferred_shader) goto fail;
    s->composite_shader = sang_gpu_make_module2(dev, SANG_GPU_SHADOW_WGSL, SANG_GPU_COMPOSITE_WGSL);
    if (!s->composite_shader) goto fail;

    // Group 0 : deferred uniform + lights uniform (fragment stage).
    WGPUBindGroupLayoutEntry e0[2];
    memset(e0, 0, sizeof(e0));
    e0[0].binding = 0u;
    e0[0].visibility = WGPUShaderStage_Fragment;
    e0[0].buffer.type = WGPUBufferBindingType_Uniform;
    e0[1].binding = 1u;
    e0[1].visibility = WGPUShaderStage_Fragment;
    e0[1].buffer.type = WGPUBufferBindingType_Uniform; // 4 KiB, read for every pixel
    WGPUBindGroupLayoutDescriptor bld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld0.entryCount = 2u;
    bld0.entries = e0;
    s->deferred_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &bld0);

    // Group 1: 3 G-buffer textures + depth. The sample type follows the format:
    // RGBA16Float is filterable (Float), RGBA32Float requires UnfilterableFloat.
    // textureLoad never filters anyway — no sampler created.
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
    // R21: baked volume — weights of the 4 groups (2D array) + sampler + direction.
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

    // R4A group 2 (SHARED lighting/composite): shadow params (uniform) +
    // shadow map (texture_depth_2d) + sampler_comparison. Always created:
    // when shadows are off, the pre-pass binds the DUMMY bind group
    // (params enabled = 0 → visibility 1.0, no sampling).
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
    // revised R3A), WITHOUT depth (the depth is read as texture), no vertex
    // buffer. The host target (view_fmt) is that of the COMPOSITE pipeline.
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
    s->lights_buf = sang_gpu_make_buffer(dev, WGPUBufferUsage_Uniform,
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

    // ---- Composite pass (revised R3A): hdr_color -> host target ----
    // Group 0: deferred uniform only (exposure/debug live in def).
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
    // Comparison LessEqual: ref <= stored → 1.0 (lit). Nearest filters:
    // the 3×3 PCF is MANUAL (9 taps textureSampleCompareLevel), no
    // hidden hardware PCF. ClampToEdge: out-of-map taps fall back to the edge.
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
    // Dummy 1×1 Depth32Float: content never read (params dummy enabled = 0 →
    // the shader returns 1.0 BEFORE any sampling) — it only serves to
    // satisfy binding group 2 when shadows are off.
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

    // G-buffer targets shared by the two geometry pipelines.
    WGPUColorTargetState gtargets[SANG_GPU_GBUF_COUNT];
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        gtargets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
        gtargets[i].format = sang_gpu_gbuf_format(s, i);
        gtargets[i].writeMask = WGPUColorWriteMask_All;
    }
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = WGPUTextureFormat_Depth32Float;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;

    // Geometry R1 → G-buffer pipeline: same module/ VS/ vertex layout as the
    // forward R1, fragment entry fs_gbuffer, 3 targets.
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

    // Geometry R2 → G-buffer pipeline: skin module (shared skinning VS),
    // vertex pulling (no vertex buffer).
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
    gdesc2.depthStencil = &ds;
    gdesc2.multisample.count = 1u;
    gdesc2.multisample.mask = 0xFFFFFFFFu;
    gdesc2.fragment = &gfrag2;
    if (!sang_gpu_make_faces(s, dev, &gdesc2, s->r2_gbuf_pipeline)) goto fail;

    // XRAY: masked silhouette pipeline (fx mode 7). Same skin VS as the
    // R2 G-buffer, dedicated FS, INVERTED depth (Greater, without write) and
    // additive fusion on the only emissive target g2 (g0/g1 writeMask None):
    // only the fragments hidden by a decor pass the test.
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
            xtargets[i].format = sang_gpu_gbuf_format(s, i);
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

    // R6: TEXTURED G-buffer pipelines (same gbuf_fmt targets, modules and
    // text layouts created by init_tex earlier in the pre-pass). Created HERE
    // because gbuf_fmt is only known after HDR format negotiation — the
    // creating them in the tex block (before init_hdr) produced targets
    // Undefined ([None,None,None]) refused by wgpu validation.
    if (s->tex_enabled && !sang_gpu_ensure_gbuf_tex_pipelines(s)) goto fail;

    ok = 1;
fail:
    if (!ok) {
        sang_gpu_release_hdr(s);
        s->last_error = SANG_GPU_ERR_GPU_INIT;
    }
    return ok;
}

// Complete HDR init: RGBA16Float first (explicit HDR format validated by the
// effective creation of textures + pipelines), RGBA32Float fallback, otherwise
// explicit failure (hdr_ready = 0 → pre-pass fail-closed, NEVER a forward
// silent disguised as deferred).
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
// R5 — HDR bloom (DISABLED by default). Lazily created at the first frame
// bloom active, AFTER the HDR init (it reuses gbuf_fmt, target_fmt and the BGL
// composite 0/1). Failure → EXPLICIT error SANG_GPU_ERR_BLOOM + fail-closed
// (clear) in the pre-pass, never a silent pseudo-glow.
// ---------------------------------------------------------------------------

// Fullscreen triangle pipeline (no vertex buffer, no depth) to a
// target at the given format — common factor of the 7 bloom pipelines.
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

// Bind group 'single source' (group 1 of the offscreen bloom passes).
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

// Encodes ONE fullscreen bloom pass: offscreen target cleared to 0, group 0 =
// shared frame uniform, group 1 = source texture. Returns 0 if the begin
// fails (the caller fail-closed like the other passes).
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

// Creates modules, BGL, layouts, the 7 pipelines, the frame uniform buffer and
// the shared bind group 0. The TARGETS (textures + source bind groups) are
// created by ensure_bloom (they depend on the frame dimensions).
static int sang_gpu_init_bloom(SangGpu *s) {
    sang_gpu_release_bloom(s);
    if (!s->hdr_ready || !s->device || !s->composite_bgl0 || !s->composite_bgl1) {
        s->last_error = SANG_GPU_ERR_BLOOM;
        return 0;
    }
    WGPUDevice dev = s->device;
    int ok = 0;
    // The sample type follows the format like the G-buffer: filterable RGBA16Float,
    // RGBA32Float not filterable (textureLoad never filters anyway).
    WGPUTextureSampleType stex = (s->gbuf_fmt == WGPUTextureFormat_RGBA32Float)
        ? WGPUTextureSampleType_UnfilterableFloat : WGPUTextureSampleType_Float;

    s->bloom_shader = sang_gpu_make_module(dev, SANG_GPU_BLOOM_WGSL);
    if (!s->bloom_shader) goto fail;
    s->bloom_composite_shader = sang_gpu_make_module(dev, SANG_GPU_COMPOSITE_BLOOM_WGSL);
    if (!s->bloom_composite_shader) goto fail;

    // Group 0 (offscreen passes): BloomFrame uniform only.
    WGPUBindGroupLayoutEntry e0[1];
    memset(e0, 0, sizeof(e0));
    e0[0].binding = 0u;
    e0[0].visibility = WGPUShaderStage_Fragment;
    e0[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor bld0 = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bld0.entryCount = 1u;
    bld0.entries = e0;
    s->bloom_bgl0 = wgpuDeviceCreateBindGroupLayout(dev, &bld0);

    // Group 1 (offscreen passes): ONE source texture.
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

    // Composite+glow group 2: BloomFrame uniform + the TWO scales.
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

    // Layout of offscreen passes: groups 0 + 1.
    WGPUBindGroupLayout bl_layouts[2] = { s->bloom_bgl0, s->bloom_bgl1 };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 2u;
    pld.bindGroupLayouts = bl_layouts;
    s->bloom_pl = wgpuDeviceCreatePipelineLayout(dev, &pld);
    // Composite+glow layout: group 0 (deferred uniform, REUSED),
    // group 1 (hdr_color + G-buffer, REUSED), group 2 (bloom).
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

// (Re)creates the 4 ping-pong targets (half ×2, quarter ×2) + the bind groups that
// reference them. Recreated at resize AND when hdr_color_view changes (ensure_gbuf
// recreates it at resize — the bright bind group references it). Dimensions bounded
// to >= 1 (tiny window: 1×1 → half 1×1, quarter 1×1).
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
    // Source bind groups (group 1): bright reads hdr_color, the blurs/down
    // read the ping-pong targets.
    s->bloom_bg_bright = sang_gpu_make_bloom_src_bg(s, s->hdr_color_view);
    s->bloom_bg_blur_h0 = sang_gpu_make_bloom_src_bg(s, s->bloom_view[0]);
    s->bloom_bg_blur_v0 = sang_gpu_make_bloom_src_bg(s, s->bloom_view[1]);
    s->bloom_bg_downsample = sang_gpu_make_bloom_src_bg(s, s->bloom_view[0]);
    s->bloom_bg_blur_h1 = sang_gpu_make_bloom_src_bg(s, s->bloom_view[2]);
    s->bloom_bg_blur_v1 = sang_gpu_make_bloom_src_bg(s, s->bloom_view[3]);
    // Composite+glow bind group (group 2): uniform + view[0] (blurred half)
    // + view[2] (blurred quarter).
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
// Revised R3A: readback ON DEMAND of an hdr_color texel (LINEAR color
// HDR BEFORE exposure/tonemap) — proof that emissive > 1 survives in the HDR.
// CopyTextureToBuffer of a band of 32 texels aligned to 256 bytes (a single
// row: bytesPerRow padded to 256/512 depending on the format), submit on the queue of
// host (ordered AFTER the already submitted frame), map read. half_float decoding
// if RGBA16Float, direct float if RGBA32Float. Returns 4 u32 words (rgba) or 0.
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
    uint64_t row_bytes = strip_texels * texel_bytes; // 256 or 512, aligned 256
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
    if (wait) sang_map_wait_release(wait); // unmaps + frees rb (ownership transferred)
    return written;
}

// The pre-pass called by the ui host at each presented frame, BEFORE the UI pass,
// on the same device/encoder/target. Encodes the complete 3D pass: color clear +
// depth, then indexed draw of the submitted R1 meshes, then ONE instanced indexed draw per
// R2 model having instances (vertex pulling + GPU skinning). Consumes the
// R1 submission of the frame; the R2 instances persist until the next
// begin_frame (documented discipline, required for the debug readback).
// ---------------------------------------------------------------------------
// R6 GPU — baseColor textures (DISABLED by default; tex_enabled = 0 → these
// objects are never created nor bound, the R1..R5 paths stay strictly
// unchanged). Everything is lazily created at the pre-pass (the device is known
// only at that moment), on the SAME device/queue as the ui host.
// ---------------------------------------------------------------------------

// Maps glTF sampler params to a WGPU descriptor. Exact
// mapping of glTF enums: magFilter 9728/9729 → Nearest/Linear; minFilter
// 9728/9729 (WITHOUT mipmaps → lodMaxClamp = 0), 9984..9987 (mipmap modes →
// minFilter + mipmapFilter) ; wrap 33071/33648/10497 → Clamp/Mirror/Repeat.
static void sang_gpu_tex_map_sampler(const SangGpuTexSamplerParams *p, WGPUSamplerDescriptor *d) {
    *d = (WGPUSamplerDescriptor)WGPU_SAMPLER_DESCRIPTOR_INIT;
    d->magFilter = (p->mag_filter == 9728u) ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
    d->lodMinClamp = 0.0f;
    d->lodMaxClamp = 1000.0f;
    switch (p->min_filter) {
        case 9728u:
            d->minFilter = WGPUFilterMode_Nearest; d->mipmapFilter = WGPUMipmapFilterMode_Nearest;
            d->lodMaxClamp = 0.0f; break; // NEAREST without mipmaps
        case 9729u:
            d->minFilter = WGPUFilterMode_Linear; d->mipmapFilter = WGPUMipmapFilterMode_Linear;
            d->lodMaxClamp = 0.0f; break; // LINEAR without mipmaps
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

// Writes ONE mip level into a texture via wgpuQueueWriteTexture with a
// staging padded to 256 bytes per line (alignment required by some
// wgpu validations for bytesPerRow — robust whatever the backend).
// Counts the real bytes in stat_bytes_static.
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
    s->stat_bytes_static += row_bytes * h; // REAL bytes of the image
    return 1;
}

// Creates the GPU objects of a texture (RGBA8UnormSrgb texture + chain view
// complete + glTF mapped sampler) and uploads ALL mip levels.
// Failure → last_error = TEX_STATE, nothing leaks (locals freed).
static int sang_gpu_ensure_texture_gpu(SangGpu *s, SangGpuTexture *t) {
    if (t->gpu_ready) return 1;
    WGPUDevice dev = s->device;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size = (WGPUExtent3D){ (uint32_t)t->width, (uint32_t)t->height, 1u };
    td.format = WGPUTextureFormat_RGBA8UnormSrgb; // HARDWARE sRGB decoding at sampling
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

// INTERNAL 1×1 white fallback: occupies the unused slots of the bind groups
// (WebGPU requires valid views everywhere). It is NEVER sampled for
// a NONE slot (shader early-return) — it is a binding filler,
// not a 'fake texture': models without texture keep their factor
// alone, bit-identical (proven by A/B).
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
    sd.lodMaxClamp = 0.0f; // 1 single level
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

// Layout of the R6 texture group (18 bindings) — shared by group 1 of the
// R1 path and group 2 of the R2 path (a BindGroupLayout does not encode its
// group index). Fragment visibility only (the VS samples nothing).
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

// Builds a texture bind group from a slot table:
//   mat_slots_buf : count × u32 (slots per material)
//   tex_info_buf  : 8 × vec4 (w, h, max_lod, pad) per slot
//   slots 0..7    : sampler + view of the slot texture, or white fallback.
// `resolve` is called for each slot id; if it returns NULL (texture
// freed in the meantime) → EXPLICIT failure (TEX_STATE), never a fallback
// silent. Returns the bind group or NULL.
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
    // tex_info: dims + max_lod per slot (0 for unused slots).
    float info[32];
    memset(info, 0, sizeof(info));
    WGPUSampler samplers[8];
    WGPUTextureView views[8];
    for (uint32_t i = 0u; i < 8u; i++) {
        samplers[i] = s->white_samp;
        views[i] = s->white_view;
        if (i < ids_count) {
            SangGpuTexture *t = sang_gpu_tex_of(slot_ids[i]);
            if (!t) { // texture freed in the meantime → EXPLICIT error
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

// Textured bind group of an R2 model (group 2). Rebuilt if the generation
// global tex has changed (upload/free of a referenced texture). Models WITHOUT
// config → the caller uses the shared dummy. Failure → NULL + last_error.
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

// Global textured bind group of the R1 path (group 1). Rebuilt when the
// config, the tex generation or the material count changes. Without R1 config
// → the caller uses the shared dummy.
static WGPUBindGroup sang_gpu_ensure_r1_tex_bg(SangGpu *s) {
    // R6 R1: reuse ONLY if the three values are
    // identical (field-by-field comparison, no collision possible).
    if (s->r1_tex_bg && s->r1_tex_bg_cfg_version == s->r1_tex_config_version
        && s->r1_tex_bg_tex_generation == s->tex_generation
        && s->r1_tex_bg_material_count == s->material_count) return s->r1_tex_bg;
    if (s->r1_tex_bg) wgpuBindGroupRelease(s->r1_tex_bg);
    if (s->r1_mat_slots_buf) wgpuBufferRelease(s->r1_mat_slots_buf);
    if (s->r1_tex_info_buf) wgpuBufferRelease(s->r1_tex_info_buf);
    s->r1_tex_bg = NULL;
    s->r1_mat_slots_buf = NULL;
    s->r1_tex_info_buf = NULL;
    // Slot table bounded to max(material_count, r1_mat_slots_count), the
    // entries beyond the config filled to NONE (never a fake slot).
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

// Complete init of the textured path: layout, textured WGSL modules (SHARED VS
// with the original modules — same vs_main text), pipeline layouts,
// forward R1/R2 pipelines, 1×1 white fallback, 'all NONE' dummy bind group.
static int sang_gpu_init_tex(SangGpu *s) {
    WGPUDevice dev = s->device;
    sang_gpu_release_tex(s);
    if (!sang_gpu_init_tex_bgl(s)) { s->last_error = SANG_GPU_ERR_TEX_STATE; return 0; }
    if (!sang_gpu_ensure_white(s)) { sang_gpu_release_tex(s); return 0; }

    // Textured R1 module = shared HEAD + group(1) + sample + textured FS.
    char *r1_src = sang_gpu_concat4(SANG_GPU_R1_HEAD_WGSL, SANG_TEX_GROUP_WGSL(1),
                                    SANG_GPU_TEX_SAMPLE_WGSL, SANG_GPU_R1_TEX_FS_WGSL);
    // Textured R2 module = COMMON + FN + shared HEAD + group(2) + sample + FS.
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

    // Pipeline layouts: original layouts + tex_bgl as additional group.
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

    // Textured forward R1 pipeline (same 36 o vertex layout as forward R1).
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

    // Textured forward R2 pipeline (vertex pulling).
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
    d2.depthStencil = &ds;
    d2.multisample.count = 1u;
    d2.multisample.mask = 0xFFFFFFFFu;
    d2.fragment = &frag2;
    if (!s->r1_tex_pipeline || !sang_gpu_make_faces(s, dev, &d2, s->r2_tex_pipeline)) {
        sang_gpu_release_tex(s);
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }

    // Shared 'all NONE' dummy bind group (models/R1 without config):
    // mat_slots = [NONE], 8 × white fallback, zeroed tex_info.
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

// TEXTURED geometry → G-buffer pipelines (lazily created when the mode
// HDR is active AND tex_enabled, the G-buffer format being known only then).
static int sang_gpu_ensure_gbuf_tex_pipelines(SangGpu *s) {
    if (s->gbuf_tex_ready) return 1;
    // N1: secures any residual pointer BEFORE creation (the old code
    // assigned the fields directly and could leave r1_gbuf_tex_pipeline
    // not NULL after a partial failure R1 ok / R2 ko).
    if (s->r1_gbuf_tex_pipeline) { wgpuRenderPipelineRelease(s->r1_gbuf_tex_pipeline); s->r1_gbuf_tex_pipeline = NULL; }
    sang_gpu_release_faces(s->r2_gbuf_tex_pipeline);
    WGPUDevice dev = s->device;
    WGPUColorTargetState gtargets[SANG_GPU_GBUF_COUNT];
    for (uint32_t i = 0u; i < SANG_GPU_GBUF_COUNT; i++) {
        gtargets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
        gtargets[i].format = sang_gpu_gbuf_format(s, i);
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
    // N1: creation in LOCALS — the fields are assigned only on
    // DOUBLE success; on failure, release of the created locals and fields left
    // NULL (never a leak per error frame nor a residual pointer: the
    // pre-pass D1 will retry at the next frame from a clean state).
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
    g2.depthStencil = &ds;
    g2.multisample.count = 1u;
    g2.multisample.mask = 0xFFFFFFFFu;
    g2.fragment = &gfrag2;
    if (!p1 || !sang_gpu_make_faces(s, dev, &g2, s->r2_gbuf_tex_pipeline)) {
        if (p1) wgpuRenderPipelineRelease(p1);
        s->gbuf_tex_ready = 0;
        s->last_error = SANG_GPU_ERR_TEX_STATE;
        return 0;
    }
    s->r1_gbuf_tex_pipeline = p1;
    s->gbuf_tex_ready = 1;
    return 1;
}

// Frees all R6 GPU objects (idempotent). The CPU copies of textures
// are kept (re-upload possible at the next pre-pass if re-armed).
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
    sang_gpu_release_faces(s->r2_tex_pipeline);
    if (s->r1_gbuf_tex_pipeline) wgpuRenderPipelineRelease(s->r1_gbuf_tex_pipeline);
    sang_gpu_release_faces(s->r2_gbuf_tex_pipeline);
    s->r1_tex_pipeline = NULL;
    s->r1_gbuf_tex_pipeline = NULL;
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

// R8: fullscreen pass to an offscreen target (SSAO / pyramid bloom).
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
// R14: supersampling (SSAA) of the 3D scene.
// The host calls sang_gpu_pre_pass BEFORE the UI pass on the native surface;
// offscreen_capture goes through the same function. When render_scale > 1, the
// wrapper renders the 3D frame in an intermediate S× target (all passes
// internal follow via the dims passed to pre_pass_impl: gbuffer, depth, hdr,
// ssao, bloom, ldr, fxaa), then downsample into the native target by a
// fullscreen triangle with interpolated uv + linear sampler (exact box for S=2).
// S = 1: strict bypass, original path unchanged. Native UI (drawn by the
// host after pre_pass).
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

// Closes the timing of one pre-pass: last boundary (upscale) + resolve in the
// SAME encoder. A pre-pass that failed half-way left unwritten queries, so
// nothing is resolved for it. The UI pass and the present are NOT measured.
static void sang_gpu_timing_finish(SangGpu *s, WGPUCommandEncoder enc) {
    if (!s->timing_frame_complete) return;
    sang_gpu_stamp(s, enc, SANG_GPU_STAMP_UPSCALE);
    wgpuCommandEncoderResolveQuerySet(enc, s->timing_query_set, 0u, SANG_GPU_TIMING_QUERIES,
                                      s->timing_resolve_buf, 0u);
    s->timing_frame_complete = 0;
}

static void sang_gpu_pre_pass(void *ctx, void *device, void *encoder, void *target_view,
                              uint32_t width, uint32_t height, uint32_t target_format) {
    SangGpu *s = (SangGpu *)ctx;
    float scale = g_render_scale;
    g_ss_last_scale = 1.0f;
    g_ss_last_rw = width; g_ss_last_rh = height;
    if (!s || !device || !encoder || !target_view || width == 0u || height == 0u || (scale <= 1.01f && scale >= 0.99f)) {
        sang_gpu_pre_pass_impl(ctx, device, encoder, target_view, width, height, target_format);
        if (s && encoder) sang_gpu_timing_finish(s, (WGPUCommandEncoder)encoder);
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
        sang_gpu_timing_finish(s, (WGPUCommandEncoder)encoder);
        return;
    }
    g_ss_last_scale = scale;
    sang_gpu_pre_pass_impl(ctx, device, encoder, (void *)g_ss_view, rw, rh, target_format);
    sang_gpu_encode_downsample(s, (WGPUCommandEncoder)encoder, (WGPUTextureView)target_view);
    sang_gpu_timing_finish(s, (WGPUCommandEncoder)encoder);
}
static void sang_gpu_pre_pass_impl(void *ctx, void *device, void *encoder, void *target_view,
                                   uint32_t width, uint32_t height, uint32_t target_format) {
    SangGpu *s = (SangGpu *)ctx;
    WGPUDevice dev = (WGPUDevice)device;
    WGPUCommandEncoder enc = (WGPUCommandEncoder)encoder;
    WGPUTextureView view = (WGPUTextureView)target_view;
    if (!s || !dev || !enc || !view || width == 0u || height == 0u) return;

    // Stats of the frame about to be encoded.
    s->stat_draws = 0u;
    s->stat_instances = 0u;
    s->stat_indices = 0u;
    s->stat_bytes_frame = 0u;
    s->stat_shadow_draws = 0u;   // R4A: SEPARATE shadow pass stats
    s->stat_shadow_indices = 0u;
    s->stat_cull_submitted = 0u;
    s->stat_cull_camera = 0u;
    s->stat_cull_shadow = 0u;
    // R9: FX stats reset to zero each frame (cumulative overflow kept).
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
        // Fail-closed: at least one color clear defined under the UI pass.
        sang_gpu_encode_clear_only(s, enc, view);
        s->vert_count = 0u;
        s->index_count = 0u;
        s->mesh_count = 0u;
        return;
    }

    // ---- R9: FX / cutout requests (opt-in; no call = inert) ----
    int fx_active = (s->fx_sprites_add_count + s->fx_sprites_pre_count +
                     s->fx_rib_add_segs + s->fx_rib_pre_segs +
                     s->fx_decals_add_count + s->fx_decals_pre_count) > 0u
        || s->fx_silhouette_enabled;
    int any_model_cutout = 0;
    for (uint64_t mi = 0u; mi < SANG_GPU_MAX_MODELS; mi++) {
        if (s->models[mi].used && s->models[mi].cutout_enabled) { any_model_cutout = 1; break; }
    }
    int cutout_active = s->fx_cutout_enabled && (s->fx_cutout_mask_any || any_model_cutout);
    if (cutout_active) sang_gpu_sweep_path(s);
    if ((fx_active || cutout_active) && !s->hdr_enabled) {
        // FX/cutout effects require the HDR deferred path (HDR target).
        s->last_error = SANG_GPU_ERR_FX;
        sang_gpu_encode_clear_only(s, enc, view);
        s->vert_count = 0u;
        s->index_count = 0u;
        s->mesh_count = 0u;
        sang_gpu_fx_clear_staging(s);
        return;
    }

    // ---- R2: preparation of skinned instanced draws (BEFORE the uploads,
    // to gate the R1 uploads on a real R1 submission — see the
    // stat_bytes_frame formula below). ----
    int any_r2 = 0;
    for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
        SangGpuModel *m = &s->models[i];
        m->frame_ok = 0;
        if (m->used && m->instance_count > 0u) any_r2 = 1;
    }
    if ((any_r2 || s->hdr_enabled || s->tex_enabled) && !s->skin_ready) {
        // R3A: HDR mode also arms the skin module (its geometry pipelines
        // → G-buffer depend on it, even for a 100% R1 frame).
        // R6: tex_enabled also arms the skin module — the layouts of
        // textured R2 pipelines reference skin_bgl0/skin_bgl1.
        (void)sang_gpu_init_skin(s); // failure → skin_ready = 0, R2 draws skipped
    }
    int r2_active = any_r2 && s->skin_ready;
    // An R1 draw happens iff indices are submitted (and the R1 pipeline exists).
    int r1_draw = s->index_count > 0u && s->pipeline;

    // ---- R6: texture preparation (ONLY if tex_enabled; otherwise this
    // block is inert and the R1..R5 paths stay strictly unchanged).
    // Explicit fail-closed: if textures are requested and the init or
    // the GPU upload fails → last_error = TEX_STATE + clear + interruption,
    // NEVER a silent render without textures.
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
        // GPU objects of all living textures (single lazy upload).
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
        // R6 D1: LATE activation / OFF→ON toggle while the HDR
        // runs. release_tex destroyed the textured G-buffer pipelines and
        // try_init_hdr_format will not replay (hdr_ready already at 1): we
        // (re)create them HERE — gbuf_fmt is known (hdr_ready implies
        // successful try_init_hdr_format). Failure → TEX_STATE + clear +
        // interruption: fail-closed, NEVER a silent fallback to the
        // untextured pipelines. (First frame with both active:
        // hdr_ready = 0 here, creation happens in try_init_hdr_format.)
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

    // params.y carries the real count of the material table for the R1 shader clamp.
    s->frame.params[1] = (float)s->material_count;
    WGPUQueue queue = s->queue;
    //
    // EXACT formula of stat_bytes_frame (proof 'only VP+instances+palettes
    // are uploaded per frame on the R2 path)':
    //   frame uniform (128 o)  : iff r1_draw || r2_active (shared R1+R2;
    //                             carry VP/eye/light/clear — needed from
    //                             qu'un shader tourne) ;
    //   R1 (materials 48 o/u + verts 36 o/u + indices 4 o/u) : iff r1_draw —
    //                             NO R1 upload (not even the default material
    //                             of 48 o) on a 100% R2 frame;
    //   R2 : palettes (64 o/matrice × palette_count) + instances (96 o/instance
    //        × instance_count per model) — never the bind vertices/indices.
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
        // Frame joint palettes (global staging → global GPU buffer).
        if (s->palette_count > 0u) {
            wgpuQueueWriteBuffer(queue, s->palette_buf, 0u, s->palette_staging,
                                 (size_t)s->palette_count * 16u * sizeof(float));
            s->stat_bytes_frame += s->palette_count * 16u * sizeof(float);
        }
        for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
            SangGpuModel *m = &s->models[i];
            if (!m->used || m->instance_count == 0u) continue;
            // UNIQUE upload of the model buffers at the first draw (never per frame).
            if (!sang_gpu_ensure_model_gpu(s, m)) continue;
            // Only the instances are re-uploaded per frame.
            if (!sang_gpu_upload_instances(s, m, s->hdr_enabled && s->shadow_enabled,
                                           cutout_active && m->cutout_enabled, width, height)) continue;
            m->frame_ok = 1; // drawable for this frame
            // R6: textured bind group of the model (group 2) if the model has a
            // slot config. Failure (texture freed in the meantime, etc.) →
            // frame_ok = 0: draw skipped, last_error already set — never a
            // stale or fake texture silently used.
            if (tex_active && m->has_tex_config) {
                if (!sang_gpu_model_tex_bind_group(s, m)) { m->frame_ok = 0; }
            }
        }
    }

    // ---- R3A: HDR deferred mode (enabled only by --hdr-pbr) ----
    // Geometry → G-buffer offscreen owned by SANG (3 HDR targets + depth),
    // then deferred lighting/tonemap pass → host target, BEFORE the UI pass
    // (which loads on top). The headless screenshot uses this same path.
    if (s->hdr_enabled) {
        if (!s->hdr_ready && !sang_gpu_init_hdr(s)) {
            // Explicit fail-closed: color clear under the UI pass.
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
        // R6 D1: defense in depth at the deferred draw — if the
        // textures are active and the textured G-buffer pipelines
        // are still missing, EXPLICIT failure instead of silent fallback to
        // the untextured pipelines (use_tex1/use_tex2 below).
        if (tex_active && !s->gbuf_tex_ready) {
            if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_TEX_STATE;
            sang_gpu_encode_clear_only(s, enc, view);
            s->vert_count = 0u;
            s->index_count = 0u;
            s->mesh_count = 0u;
            return;
        }
        // ---- R7/R8: preparation of options (all OFF by default) ----
        // If all flags are zero, this block is inert and the pipelines
        // original R3A/R5 stay used (byte-to-byte no-regression).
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
            const int map_on = (env_flags & (uint32_t)SANG_GPU_ENV_FLAG_MAP) != 0u;
            if (!sang_gpu_refresh_ground_map(s) || (map_on && !sang_gpu_refresh_env_map(s)) || !sang_gpu_ensure_env_bg(s, ao_view)) {
                if (s->last_error == SANG_GPU_ERR_NONE) s->last_error = SANG_GPU_ERR_ENV;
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

        // ---- R4A review: shadow validation BEFORE the uploads ----
        // Dummy ONLY when shadows are OFF (enabled = 0 →
        // visibility 1.0, R3A preserved bit-to-bit). If the user REQUESTS
        // shadows and the caster is absent/not directional or that the
        // creation fails: EXPLICIT last_error + VISIBLE fail-closed (clear
        // like HDR errors) — never a silent render without shadow.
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

        // Frame deferred uniform: persistent params (inv_view_proj,
        // exposure, ambient, debug) + clear_color/eye copied from the frame +
        // current dimensions + light_count. Extended bytes_frame formula:
        // + sizeof(SangGpuDeferred) + light_count × sizeof(SangGpuLight)
        // ONLY when HDR mode is active (existing paths unchanged).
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
        // R7/R8: extended uniforms, ONLY when a corresponding option
        // is active (off paths strictly unchanged).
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
            const float *vp = s->frame.view_proj, *f = s->fx_cutout_focus;
            float fc[4];
            for (int r = 0; r < 4; r++) fc[r] = vp[r] * f[0] + vp[4 + r] * f[1] + vp[8 + r] * f[2] + vp[12 + r];
            if (fc[3] > 0.00001f) {
                for (int i = 0; i < 3; i++) cp.focus[i] = fc[i] / fc[3];
                cp.params[0] = s->fx_cutout_radius_px;
            }
            cp.params[1] = s->fx_cutout_softness_px > 0.5f ? s->fx_cutout_softness_px : 0.5f;
            cp.params[2] = (float)width;
            cp.params[3] = (float)height;
            if (s->fx_cutout_swept) {
                cp.path[0] = s->fx_cutout_path[0];
                cp.path[1] = s->fx_cutout_path[1];
                cp.path[2] = 1.0f / s->fx_cutout_path[2];
                cp.path[3] = 3.0f / s->fx_cutout_path[3];
                cp.ray[0] = s->fx_cutout_slope[0];
                cp.ray[1] = s->fx_cutout_slope[1];
                if (s->fx_cutout_sweep_dirty) {
                    WGPUTexelCopyTextureInfo pdst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
                    pdst.texture = s->cutout_path_tex;
                    WGPUTexelCopyBufferLayout play = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
                    play.bytesPerRow = SANG_GPU_CUTOUT_PATH_SIZE * 4u;
                    play.rowsPerImage = SANG_GPU_CUTOUT_PATH_SIZE;
                    const WGPUExtent3D pext = { SANG_GPU_CUTOUT_PATH_SIZE, SANG_GPU_CUTOUT_PATH_SIZE, 1u };
                    wgpuQueueWriteTexture(queue, &pdst, s->fx_cutout_sweep, sizeof(s->fx_cutout_sweep), &play, &pext);
                    s->stat_bytes_frame += sizeof(s->fx_cutout_sweep);
                    s->fx_cutout_sweep_dirty = 0;
                }
            }
            memcpy(cp.mask, s->fx_cutout_mask, sizeof(cp.mask));
            wgpuQueueWriteBuffer(queue, s->cutout_uni_buf, 0u, &cp, sizeof(SangGpuCutoutParams));
            cp.focus[3] = s->fx_cutout_prop_height;
            wgpuQueueWriteBuffer(queue, s->cutout_prop_buf, 0u, &cp, sizeof(SangGpuCutoutParams));
            s->stat_bytes_frame += 2u * sizeof(SangGpuCutoutParams);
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
            pf.dither[1] = s->post.filmic ? 1.0f : 0.0f;
            pf.dims[0] = (float)width;
            pf.dims[1] = (float)height;
            pf.dims[2] = 1.0f / (float)width;
            pf.dims[3] = 1.0f / (float)height;
            wgpuQueueWriteBuffer(queue, s->post_frame_buf, 0u, &pf, sizeof(SangGpuPostFrame));
            s->stat_bytes_frame += sizeof(SangGpuPostFrame);
        }

        // ---- R4B: GPU timestamps on demand ----
        // Lazy init if requested. Failure → last_error=TIMING (fail
        // explicit detected by the caller via gpu_last_error/timing_info);
        // NO clear here (timings are debug, not rendering) — we
        // simply continue WITHOUT writes. The viewer exits with error if
        // --gpu-timings is requested and ready=0 / last_error=TIMING.
#if SANG_GPU_HAS_WGPU
        if (s->timing_enabled && !s->timing_ready && s->timing_supported) {
            (void)sang_gpu_init_timing(s);
        }
        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_START);
#endif

        // ---- R4A: depth-only shadow pass BEFORE the G-buffer geometry ----
        // shadow_active/shadow_bg2 validated above (explicit failure if
        // shadows requested and invalid caster). The shadow map is NOT
        // recreated at screen resize: init_shadow only runs at the first
        // active frame or if the config SIZE changes.
        if (shadow_active && (r1_draw || r2_active)) {
            // Shadow frame uniform (view_proj = light_vp in slot 0) +
            // shadow params. Extended R4A bytes_frame formula:
            // + sizeof(SangGpuFrame) + sizeof(SangGpuShadow) ONLY the
            // frames with active shadow AND submitted geometry (documented).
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

            // Depth-only pass → shadow map: NO color target, depth
            // clear 1.0 (far) + store. Same geometries as the color pass.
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
                    if (!m->used || !m->frame_ok || !m->gpu_ready || !m->bg || m->shadow_count == 0u) continue;
                    wgpuRenderPassEncoderSetPipeline(srp, s->shadow_pipeline_r2);
                    wgpuRenderPassEncoderSetBindGroup(srp, 0u, s->shadow_bg_skin0, 0u, NULL);
                    wgpuRenderPassEncoderSetBindGroup(srp, 1u, m->bg, 0u, NULL);
                    wgpuRenderPassEncoderSetIndexBuffer(srp, m->index_buf, WGPUIndexFormat_Uint32, 0u,
                                                        m->index_count * sizeof(uint32_t));
                    wgpuRenderPassEncoderDrawIndexed(srp, (uint32_t)m->index_count, (uint32_t)m->shadow_count, 0u, 0, (uint32_t)m->shadow_first);
                    s->stat_shadow_draws += 1u;
                    s->stat_shadow_indices += m->index_count * m->shadow_count;
                }
            }
            wgpuRenderPassEncoderEnd(srp);
            wgpuRenderPassEncoderRelease(srp);
        }
#if SANG_GPU_HAS_WGPU
        // write 1: after the shadow pass (0 ns if shadow inactive — t0/t1
        // bracket the shadow block whether it ran or not).
        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_SHADOW);
#endif

        // Geometry pass → G-buffer: 3 color targets cleared to 0 + depth 1.0.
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
        // R1: one merged indexed draw via the G-buffer pipeline (same buffers
        // and bind groups as the forward — only pipeline and targets change).
        if (r1_draw && s->r1_gbuf_pipeline) {
            if (cutout_active && s->r1_gbuf_cutout_pipeline && s->env_bg && s->cutout_bg) {
                // R9: static R1 geometry with opt-in occlusion cutout
                // per material (smooth outline, no dithering).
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
                // R7: procedural detail + wetness in the R1 G-buffer only
                // (never on R2 skinned meshes). Separate pipeline and module.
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
                    // active textures without textured pipeline: explicit fail-closed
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
                // R6: textured G-buffer pipeline if textures active (the bind
                // group 1 is bound only in THIS case — coherent with the layout).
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
        // R2: ONE instanced indexed draw per model type via the pipeline
        // G-buffer skin (same skinning VS, fs_gbuffer entry).
        if (r2_active && s->r2_gbuf_pipeline[0]) {
            for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
                SangGpuModel *m = &s->models[i];
                if (!m->used || !m->frame_ok || !m->gpu_ready || !m->bg || m->cam_count == 0u) continue;
                // R6: textured G-buffer pipeline + group 2 (bind group of the
                // model if it has a config, 'all NONE' dummy otherwise).
                int use_tex2 = tex_active && s->r2_gbuf_tex_pipeline[0];
                wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->skin_frame_bg, 0u, NULL);
                wgpuRenderPassEncoderSetBindGroup(grp, 1u, m->bg, 0u, NULL);
                wgpuRenderPassEncoderSetIndexBuffer(grp, m->index_buf, WGPUIndexFormat_Uint32, 0u,
                                                    m->index_count * sizeof(uint32_t));
                const uint64_t plain = m->cam_count - m->cut_count;
                if (plain > 0u) {
                    if (use_tex2) {
                        wgpuRenderPassEncoderSetBindGroup(grp, 2u,
                            m->has_tex_config ? m->tex_bg : s->tex_bg_dummy, 0u, NULL);
                    }
                    sang_gpu_draw_faces(s, grp, m, use_tex2 ? s->r2_gbuf_tex_pipeline : s->r2_gbuf_pipeline,
                                        m->cam_first, plain);
                }
                if (m->cut_count > 0u) {
                    wgpuRenderPassEncoderSetBindGroup(grp, 2u, m->cutout_prop ? s->cutout_prop_bg : s->cutout_bg, 0u, NULL);
                    sang_gpu_draw_faces(s, grp, m, s->r2_gbuf_cutout_pipeline, m->cam_first + plain, m->cut_count);
                }
                s->stat_instances += m->cam_count;
            }
        }
        // XRAY: second pass of instanced models, inverted depth.
        // The FS only draws instances in fx mode 7 (opacity fx0.y) and
        // only their hidden fragments; additive fusion on g2 alone.
        if (s->xray_enabled && s->r2_gbuf_xray_pipeline && s->xray_bg && s->skin_frame_bg) {
            for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
                SangGpuModel *m = &s->models[i];
                if (!m->used || !m->frame_ok || !m->gpu_ready || !m->bg || m->cam_count == 0u || !m->has_xray) continue;
                wgpuRenderPassEncoderSetPipeline(grp, s->r2_gbuf_xray_pipeline);
                wgpuRenderPassEncoderSetBindGroup(grp, 0u, s->skin_frame_bg, 0u, NULL);
                wgpuRenderPassEncoderSetBindGroup(grp, 1u, m->bg, 0u, NULL);
                wgpuRenderPassEncoderSetBindGroup(grp, 2u, s->xray_bg, 0u, NULL);
                wgpuRenderPassEncoderSetIndexBuffer(grp, m->index_buf, WGPUIndexFormat_Uint32, 0u,
                                                    m->index_count * sizeof(uint32_t));
                wgpuRenderPassEncoderDrawIndexed(grp, (uint32_t)m->index_count, (uint32_t)m->cam_count, 0u, 0, (uint32_t)m->cam_first);
                s->stat_draws += 1u;
            }
        }
        wgpuRenderPassEncoderEnd(grp);
        wgpuRenderPassEncoderRelease(grp);
#if SANG_GPU_HAS_WGPU
        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_GBUFFER);
#endif

        // ---- R8: half-resolution SSAO (FINAL view only) ----
        // 2 offscreen passes BEFORE lighting: raw 12 spiral samples
        // (world, explicit ortho/perspective) then 3×3 bilateral blur.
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

        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_SSAO);

        // LIGHTING pass → hdr_color offscreen: fullscreen triangle, lighting
        // PBR + HDR emissive, LINEAR HDR output WITHOUT exposure nor tonemap
        // (orchestrator review: HDR image persisted for the glow lot).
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
        const uint32_t ssr_need = SANG_GPU_ENV_FLAG_SURFACE | SANG_GPU_ENV_FLAG_WET | SANG_GPU_ENV_FLAG_VIEWDIR;
        const int ssr_on = ext_lighting && debug_final && s->ssr_strength > 0.0f && (env_flags & ssr_need) == ssr_need;
        if (ext_lighting && s->lighting_ext_pipeline && s->env_bg) {
            // R7: extended lighting (analytic IBL, directional view, fog, AO).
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
        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_LIGHTING);
        if (ssr_on) sang_gpu_encode_ssr(s, enc);
        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_REFLECT);
#endif

        // ---- R9: transparent FX pass in hdr_color (AFTER lighting, BEFORE bloom) ----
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
            // Premultiplied first (alpha over), then additive on top.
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

        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_FX);

        // ---- R5: HDR bloom (ONLY if enabled AND debug view FINAL) ----
        // Chain: bright (soft-knee threshold on hdr_color) → separable blur
        // half-resolution (H then V) → 2×2 box downsample → quarter blur (H then
        // V) → the composite+glow adds the TWO scales BEFORE
        // exposition/tonemap. 6 passes fullscreen + 1 uniforme de 64 octets
        // uploaded ONCE (the queue writes are ordered before the submission,
        // never between passes). The debug views bypass bloom (like the
        // tonemap): original R3A composite pipeline kept in this case.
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
            // Bloom frame uniform: staged config + current dimensions
            // (dimensions bounded to >= 1, identical to ensure_bloom).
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
            bf.params4[0] = s->bloom.params2[2]; // half radius (texels)
            bf.params4[1] = s->bloom.params2[3]; // quarter radius (texels)
            wgpuQueueWriteBuffer(queue, s->bloom_frame_buf, 0u, &bf, sizeof(SangGpuBloomFrame));
            s->stat_bytes_frame += sizeof(SangGpuBloomFrame);
            // 6 offscreen passes (draws counted like the lighting passes and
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
            // prefilter/downsample 13 taps (linear sampler) → triangular upsample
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

        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_BLOOM);

        // ---- R8: extended composite + optional FXAA (SEPARATE pipeline/module) ----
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
            sang_gpu_stamp(s, enc, SANG_GPU_STAMP_COMPOSITE);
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
        // applies exposure + ACES tonemap, linear output (the host sRGB view
        // encodes once). The debug views bypass the tonemap.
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
        // R5: active bloom → composite+glow pipeline (SEPARATE module, group 2 =
        // bloom uniform + the two blurred scales; groups 0/1 are
        // the reused R3A composite bind groups). Bloom off → pipeline
        // ORIGINAL R3A composite with its original bind groups: the
        // encoded commands are strictly identical (no-regression
        // byte-to-byte proven by SHA-256 in scripts/verify).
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
        s->stat_draws += 1u; // composite pass (fullscreen)
        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_COMPOSITE);
        } // fin else composite R3A/R5
#if SANG_GPU_HAS_WGPU
        // End of the pre-pass body. The upscale boundary and the resolve are
        // encoded by the wrapper, once every boundary has been stamped.
        sang_gpu_stamp(s, enc, SANG_GPU_STAMP_FXAA);
        s->timing_frame_complete = s->timing_enabled && s->timing_ready;
#endif
        s->frames_rendered += 1u;

        // R1 submission consumed; R2 instances persist (begin_frame).
        s->vert_count = 0u;
        s->index_count = 0u;
        s->mesh_count = 0u;
        sang_gpu_fx_clear_staging(s);
        return;
    }

    // The 3D pass owns the clear: color (linear, the sRGB target encodes) and
    // depth at 1.0 (far). The near/far clipping is done by the rasterizer on the
    // clip positions produced by the vertex shaders (w included).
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
    // R1: one merged indexed draw for all submitted meshes.
    if (r1_draw) {
        // R6: textured forward pipeline if textures active (group 1 bound
        // only in this case).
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
    // R2: ONE instanced indexed draw per model type (all its instances,
    // different transforms/tints/poses, in the same draw). frame_ok guarantees
    // that the preparation (buffers + instance upload) succeeded for THIS frame.
    if (r2_active && s->skin_pipeline[0]) {
        for (uint64_t i = 0u; i < SANG_GPU_MAX_MODELS; i++) {
            SangGpuModel *m = &s->models[i];
            if (!m->used || !m->frame_ok || !m->gpu_ready || !m->bg || m->cam_count == 0u) continue;
            // R6: textured forward pipeline + group 2 (model config or dummy).
            int use_tex2 = tex_active && s->r2_tex_pipeline[0];
            wgpuRenderPassEncoderSetBindGroup(rp, 0u, s->skin_frame_bg, 0u, NULL);
            wgpuRenderPassEncoderSetBindGroup(rp, 1u, m->bg, 0u, NULL);
            if (use_tex2) {
                wgpuRenderPassEncoderSetBindGroup(rp, 2u,
                    m->has_tex_config ? m->tex_bg : s->tex_bg_dummy, 0u, NULL);
            }
            wgpuRenderPassEncoderSetIndexBuffer(rp, m->index_buf, WGPUIndexFormat_Uint32, 0u,
                                                m->index_count * sizeof(uint32_t));
            sang_gpu_draw_faces(s, rp, m, use_tex2 ? s->r2_tex_pipeline : s->skin_pipeline, m->cam_first, m->cam_count);
            s->stat_instances += m->cam_count;
        }
    }
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    s->frames_rendered += 1u;

    // The R1 submission is consumed by the pass. The R2 instances persist
    // until the next begin_frame (see sang_gpu_begin_frame).
    s->vert_count = 0u;
    s->index_count = 0u;
    s->mesh_count = 0u;
}


// ---------------------------------------------------------------------------
// R10 — offscreen capture of a staged frame (cached HUD portrait).
// Reuses the SAME HDR/deferred pre-pass as the presented render, in a
// temporary texture at the host target format, then CPU copy/readback.
// Synchronous and on demand (never per frame); the next present
// resizes the G-buffer to the real size. frames_rendered is not
// incremented (only presented frames count).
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

// Warmup: forces the creation of all lazy pipelines (hdr, env,
// tex, shadow, compute, fx, cutout, post, bloom, textured gbuf) so that none
// is created at first use in game. Best-effort: each init is guarded
// by its ready flag, last_error is preserved, and the inits whose state
// is not ready (formats, dimensions) will stay on their lazy path.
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
// R21: baked light volume — replaces the 2D map (which ignored height
// and orientation: facades and roofs received nothing). 2 array textures
// 2D 128x128 x 12 couches RGBA16F (3,1 Mo au total) :
//   vol_w : RGBA = scalar weight of each of the 4 lamp groups;
//   vol_d : RGB = dominant direction (x0.5+0.5), A = total weight.
// Bake: one fullscreen pass per layer (12 submits, one uniform write per
// layer BEFORE each submit), MRT 2 targets, ray-box occlusion against the AABBs
// of decor provided by the application. Deferred sampling: 2 samples
// array + manual lerp between layers (trilinear), offset along the
// normal against leaks (vol_inv.w).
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

#else // !SANG_GPU_HAS_WGPU: fail-closed stub, CPU submission remains testable.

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
    return 0uLL; // no GPU: readback impossible, fail-closed
}

uint64_t sang_gpu_offscreen_capture(uint64_t w, uint64_t h, uint8_t *out, uint64_t out_cap) {
    (void)w; (void)h; (void)out; (void)out_cap;
    g_sang.last_error = SANG_GPU_ERR_OFFSCREEN;
    return 0uLL;
}


uint64_t sang_gpu_debug_read_hdr_color(uint64_t x, uint64_t y, uint64_t *out, uint64_t out_cap) {
    (void)x; (void)y; (void)out; (void)out_cap;
    return 0uLL; // no GPU: readback impossible, fail-closed
}

uint64_t sang_gpu_pipelines_created(void) { return 0uLL; }
uint64_t sang_gpu_prewarm(void) { return 0uLL; }

// R21: fail-closed stubs (branch without GPU).
uint64_t sang_gpu_bake_volume(const SangGpuLight *lights, uint64_t count, const SangGpuBox *boxes, uint64_t box_count,
                              float ox, float oy, float oz, float sx, float sy, float sz) {
    (void)lights; (void)count; (void)boxes; (void)box_count;
    (void)ox; (void)oy; (void)oz; (void)sx; (void)sy; (void)sz;
    return 0uLL; // no GPU: bake impossible, fail-closed
}
void sang_gpu_set_vol_group(uint64_t idx, float gain) { (void)idx; (void)gain; }
void sang_gpu_set_vol_color(uint64_t idx, float r, float g, float b) { (void)idx; (void)r; (void)g; (void)b; }
void sang_gpu_set_vol_wrap(float w) { (void)w; }
void sang_gpu_set_vol_noffset(float m) { (void)m; }
void sang_gpu_set_vol_measure(uint64_t on) { (void)on; }
float sang_gpu_vol_last_ms(void) { return 0.0f; }

#endif // SANG_GPU_HAS_WGPU
