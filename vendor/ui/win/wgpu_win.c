// Owned wgpu-native (D3D12) renderer for ui on Windows (pkg/ui/win/wgpu_win.c): the
// Windows port of vendor/ui/linux/wgpu_linux.c. Same instanced draws through the same
// WGSL shaders (embedded from ../linux/shaders_wgsl.h, whose #embed paths resolve next
// to that header, so the shader bytes are identical to the Linux host), same unified
// banded layer order (base then overlay; within each ascending draw band: quads, tris,
// images, strokes, glyphs), same scene-frost backdrop and same bundled PNG encoder,
// into a D3D12 swapchain on an HWND or an offscreen target written out as a PNG.
// Built against wgpu-native v29 (webgpu.h + wgpu.h).
//
// Lot 5 (branch windows): windowed HWND surfaces and the full UI primitive set.
// DirectComposition surfaces are refused (wgpu-native exposes no DComp swapchain), so
// the shell's init_windowed_surface falls back to its HWND attempt. Present modes mirror
// the Linux host (automatic mailbox -> immediate -> fifo, UI_WIN_PRESENT_MODE override,
// UI_WIN_PROFILE logging). UI_PRESENT_OFFSCREEN frames draw into the offscreen target
// instead of the swapchain; read_pixels/save_png capture that target, which is how a
// live window is captured.
#include "ui_win.h"

#include <windows.h>

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>

// C23 embeds shaders.wgsl.inc and backdrop.wgsl.inc as NUL-terminated arrays.
#include "../linux/shaders_wgsl.h"
#include "../ui_clips.h"

#define MAX_QUADS       4096u
#define MAX_TRIS        65536u
#define MAX_STROKES     4096u
#define MAX_GLYPHS      32768u
#define MAX_CLIPS       16384u
_Static_assert(MAX_CLIPS == UI_CLIP_CAP, "MAX_CLIPS must match ui_clips.h UI_CLIP_CAP");
#define MAX_IMAGE_INSTS 1024u
// Image ids are 1..MAX_IMAGES; 0 names none.
#define MAX_IMAGES      256u
#define MAX_IMAGE_DIM   16384u

// One uploaded image: its texture and the bind group image_fs reads it through. Releasing them
// while a submitted frame still reads them is safe: wgpu keeps a resource alive for its work.
typedef struct {
    WGPUTexture     tex;
    WGPUTextureView view;
    WGPUBindGroup   group;
} Image;

struct UiGpu {
    UiWinPrePass      pre_next;
    void             *pre_ctx;
    WGPUInstance      instance;
    WGPUSurface       surface;
    WGPUAdapter       adapter;
    WGPUDevice        device;
    WGPUQueue         queue;
    WGPUShaderModule  shader;
    WGPUBindGroupLayout frame_bgl;
    WGPUBindGroupLayout image_bgl;
    WGPUPipelineLayout  frame_pl;
    WGPUPipelineLayout  image_pl;
    WGPURenderPipeline  quad_pso;
    WGPURenderPipeline  vibrancy_pso;
    WGPURenderPipeline  glyph_pso;
    WGPURenderPipeline  stroke_pso;
    WGPURenderPipeline  image_pso;
    WGPURenderPipeline  tri_pso;
    WGPUBuffer        uni_buf;
    WGPUBuffer        quad_buf;
    WGPUBuffer        glyph_buf;
    WGPUBuffer        clip_buf;
    WGPUBuffer        tri_buf;
    WGPUBuffer        stroke_buf;
    WGPUBuffer        image_buf;
    TriInst          *tris;
    WGPUTexture       atlas_tex;
    WGPUTextureView   atlas_view;
    WGPUSampler       nearest;
    WGPUSampler       linear;
    WGPUBindGroup     frame_bg;
    // Scene frost: the pre-pass shrunk to 1/4, 1/8 and 1/16 and blurred back up into the first,
    // only in frames that draw a QUAD_SCENE_FROST quad. frame_bg_frost is frame_bg with that
    // texture in place of the 1x1 stand-in.
    WGPUShaderModule  bd_shader;
    WGPUPipelineLayout  bd_pl;
    WGPURenderPipeline  bd_shrink_pso, bd_down_pso, bd_up_pso;
    WGPUTexture       bd_tex[3], bd_none_tex;
    WGPUTextureView   bd_view[3], bd_none_view;
    WGPUBindGroup     bd_src_bg[3];
    WGPUBindGroup     frame_bg_frost;
    // Whichever of the two this frame's UI pass binds: image draws must restore it.
    WGPUBindGroup     pass_bg;
    uint32_t          bd_w, bd_h;
    bool              sampleable;
    Image             images[MAX_IMAGES + UI_MAX_EXTERNAL];
    // The offscreen target every offscreen frame draws into and save_png reads. It exists
    // on windowed hosts too (UI_PRESENT_OFFSCREEN frames and live-window captures).
    WGPUTexture       target_tex;
    WGPUTextureView   target_view;
    WGPUBuffer        readback_buf;
    uint64_t          readback_cap;
    // The swapchain's own format, and the sRGB format the pipelines draw through views of it.
    WGPUTextureFormat   surface_fmt;
    WGPUTextureFormat   view_fmt;
    WGPUCompositeAlphaMode alpha_mode;
    WGPUPresentMode     present_mode;
    bool                surface_ok;
    bool                surface_configured;
    uint32_t            surf_w, surf_h;
    bool                headless;
    bool                is_warp;
    void               *hwnd;
    uint32_t            width_pt, height_pt;
    uint32_t            px_w, px_h;
    float               scale;
    uint32_t            frame_ix;
    UiText             *text;
    QuadInst           *quads;
    GlyphInst          *glyphs;
    ClipRect           *clips;
    uint32_t            prev_clip_count;
    StrokeInst         *strokes;
    ImageInst          *imgs;
    uint32_t            icon_run_prefix;
    uint64_t            swapchain_gen;
    uint64_t            presents_ok;
    uint64_t            acquire_failures;
    // Lot 5 runner proof: one presented windowed frame written to a PNG.
    char                capture_path[520];
    uint32_t            capture_frame;
    bool                capture_done;
};

// ui.engine.QUAD_SCENE_FROST (gpu/abi.blood).
#define UI_QUAD_SCENE_FROST 128u

// Uncaptured wgpu errors seen through on_error (ui_gpu_debug_error_count drains it).
static atomic_uint win_error_count;

static void drop_image(Image *im);
static void drop_backdrop(UiGpu *g);
static uint64_t read_pixels_from(UiGpu *g, WGPUTexture src_tex, uint8_t *dst, uint64_t dst_cap);
static bool save_png_pixels(UiGpu *g, const char *path, uint8_t *px, uint64_t total);

static WGPUStringView sv(const char *s) {
    return (WGPUStringView){ .data = s, .length = s ? strlen(s) : 0 };
}

static uint64_t now_ns(void) {
    LARGE_INTEGER freq, ctr;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&ctr);
    uint64_t f = (uint64_t)freq.QuadPart;
    uint64_t c = (uint64_t)ctr.QuadPart;
    return (c / f) * 1000000000uLL + ((c % f) * 1000000000uLL) / f;
}

static float srgb_to_lin(uint8_t c) {
    float s = (float)c / 255.0f;
    return s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
}

static uint8_t lin_to_srgb_u8(float c) {
    if (!(c > 0.0f)) return 0u;
    if (c >= 1.0f) return 255u;
    float s = c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
    if (!(s > 0.0f)) return 0u;
    if (s >= 1.0f) return 255u;
    return (uint8_t)roundf(s * 255.0f);
}

// Heap-allocated 2-owner wait states (refs = 2: caller + callback) for
// AllowSpontaneous callbacks. Same discipline as wgpu_linux.c: if the caller
// stops waiting early it drops its ref and never touches the payload; the late
// callback releases any unclaimed GPU object and frees the state.
typedef struct {
    atomic_uint refs;
    atomic_bool done;
    WGPUAdapter adapter;
} AdapterWait;

static void adapter_wait_release(AdapterWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1u, memory_order_acq_rel) == 1u) {
        if (w->adapter) wgpuAdapterRelease(w->adapter);
        free(w);
    }
}

static void on_adapter(WGPURequestAdapterStatus st, WGPUAdapter a, WGPUStringView msg, void *u1, void *u2) {
    (void)u2;
    AdapterWait *w = (AdapterWait *)u1;
    if (!w) { if (a) wgpuAdapterRelease(a); return; }
    if (st == WGPURequestAdapterStatus_Success) {
        w->adapter = a;
    } else {
        if (a) wgpuAdapterRelease(a);
        fprintf(stderr, "ui wgpu win: no adapter (%d): %.*s", (int)st, (int)msg.length, msg.data ? msg.data : "");
        fputc(10, stderr);
    }
    atomic_store_explicit(&w->done, true, memory_order_release);
    adapter_wait_release(w);
}

typedef struct {
    atomic_uint refs;
    atomic_bool done;
    WGPUDevice  device;
} DeviceWait;

static void device_wait_release(DeviceWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1u, memory_order_acq_rel) == 1u) {
        if (w->device) wgpuDeviceRelease(w->device);
        free(w);
    }
}

static void on_device(WGPURequestDeviceStatus st, WGPUDevice d, WGPUStringView msg, void *u1, void *u2) {
    (void)u2;
    DeviceWait *w = (DeviceWait *)u1;
    if (!w) { if (d) wgpuDeviceRelease(d); return; }
    if (st == WGPURequestDeviceStatus_Success) {
        w->device = d;
    } else {
        if (d) wgpuDeviceRelease(d);
        fprintf(stderr, "ui wgpu win: no device (%d): %.*s", (int)st, (int)msg.length, msg.data ? msg.data : "");
        fputc(10, stderr);
    }
    atomic_store_explicit(&w->done, true, memory_order_release);
    device_wait_release(w);
}

static void on_error(WGPUDevice const *d, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
    (void)d; (void)u1; (void)u2;
    atomic_fetch_add_explicit(&win_error_count, 1u, memory_order_relaxed);
    fprintf(stderr, "ui wgpu win error (%d): %.*s", (int)type, (int)msg.length, msg.data ? msg.data : "");
    fputc(10, stderr);
}

typedef struct {
    atomic_uint        refs;
    atomic_bool        done;
    WGPUMapAsyncStatus status;
    // Owned buffer transferred to callback if the caller times out while map is still pending.
    WGPUBuffer         buf;
} MapWait;

static void map_wait_release(MapWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1u, memory_order_acq_rel) == 1u) {
        if (w->buf) {
            if (w->status == WGPUMapAsyncStatus_Success) wgpuBufferUnmap(w->buf);
            wgpuBufferRelease(w->buf);
        }
        free(w);
    }
}

static void on_map(WGPUMapAsyncStatus st, WGPUStringView msg, void *u1, void *u2) {
    (void)msg; (void)u2;
    MapWait *w = (MapWait *)u1;
    if (!w) return;
    w->status = st;
    atomic_store_explicit(&w->done, true, memory_order_release);
    map_wait_release(w);
}

static void drop_readback_buf(UiGpu *g) {
    if (g->readback_buf) {
        wgpuBufferRelease(g->readback_buf);
        g->readback_buf = NULL;
    }
    g->readback_cap = 0uLL;
}

// One adapter request on the D3D12 backend; force_fallback selects the WARP
// software rasterizer (the wgpu forceFallbackAdapter option), which is what
// GPU-less machines such as CI runners provide.
static WGPUAdapter request_adapter(WGPUInstance instance, WGPUSurface surface, bool force_fallback) {
    WGPURequestAdapterOptions aopts = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    aopts.backendType = WGPUBackendType_D3D12;
    aopts.compatibleSurface = surface;
    aopts.forceFallbackAdapter = force_fallback ? WGPU_TRUE : WGPU_FALSE;
    AdapterWait *aw = calloc(1, sizeof(*aw));
    if (!aw) return NULL;
    atomic_init(&aw->refs, 2u);
    atomic_init(&aw->done, false);
    WGPURequestAdapterCallbackInfo aci = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    aci.mode = WGPUCallbackMode_AllowSpontaneous;
    aci.callback = on_adapter;
    aci.userdata1 = aw;
    wgpuInstanceRequestAdapter(instance, &aopts, aci);
    for (int i = 0; i < 1000 && !atomic_load_explicit(&aw->done, memory_order_acquire); i++) {
        wgpuInstanceProcessEvents(instance);
        if (i >= 16 && !atomic_load_explicit(&aw->done, memory_order_acquire)) Sleep(1u);
    }
    WGPUAdapter adapter = NULL;
    if (atomic_load_explicit(&aw->done, memory_order_acquire)) {
        adapter = aw->adapter;
        aw->adapter = NULL;
    }
    adapter_wait_release(aw);
    return adapter;
}

// Device request mirroring wgpu_linux.c: uncaptured errors to stderr, plus the
// conditional features the sang GPU module relies on (GPU timestamps and the
// compact R11G11B10 HDR render target) when the adapter supports them.
static WGPUDevice request_device(WGPUAdapter adapter, WGPUInstance instance) {
    WGPUDeviceDescriptor ddesc = WGPU_DEVICE_DESCRIPTOR_INIT;
    ddesc.uncapturedErrorCallbackInfo.callback = on_error;
    WGPUFeatureName features[4];
    size_t feature_count = 0;
    if (wgpuAdapterHasFeature(adapter, WGPUFeatureName_TimestampQuery) &&
        wgpuAdapterHasFeature(adapter, (WGPUFeatureName)WGPUNativeFeature_TimestampQueryInsideEncoders)) {
        features[feature_count++] = WGPUFeatureName_TimestampQuery;
        features[feature_count++] = (WGPUFeatureName)WGPUNativeFeature_TimestampQueryInsideEncoders;
    }
    if (wgpuAdapterHasFeature(adapter, WGPUFeatureName_RG11B10UfloatRenderable)) {
        features[feature_count++] = WGPUFeatureName_RG11B10UfloatRenderable;
    }
    if (wgpuAdapterHasFeature(adapter, WGPUFeatureName_TextureCompressionBC)) {
        features[feature_count++] = WGPUFeatureName_TextureCompressionBC;
    }
    ddesc.requiredFeatures = features;
    ddesc.requiredFeatureCount = feature_count;
    DeviceWait *dw = calloc(1, sizeof(*dw));
    if (!dw) return NULL;
    atomic_init(&dw->refs, 2u);
    atomic_init(&dw->done, false);
    WGPURequestDeviceCallbackInfo dci = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dci.mode = WGPUCallbackMode_AllowSpontaneous;
    dci.callback = on_device;
    dci.userdata1 = dw;
    wgpuAdapterRequestDevice(adapter, &ddesc, dci);
    for (int i = 0; i < 1000 && !atomic_load_explicit(&dw->done, memory_order_acquire); i++) {
        wgpuInstanceProcessEvents(instance);
        if (i >= 16 && !atomic_load_explicit(&dw->done, memory_order_acquire)) Sleep(1u);
    }
    WGPUDevice device = NULL;
    if (atomic_load_explicit(&dw->done, memory_order_acquire)) {
        device = dw->device;
        dw->device = NULL;
    }
    device_wait_release(dw);
    return device;
}

static WGPURenderPipeline make_pso_with_blend(UiGpu *g, WGPUPipelineLayout pl, const char *vs, const char *fs, WGPUBlendState blend) {
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = g->view_fmt;
    target.blend = &blend;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = g->shader;
    frag.entryPoint = sv(fs);
    frag.targetCount = 1;
    frag.targets = &target;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = pl;
    desc.vertex.module = g->shader;
    desc.vertex.entryPoint = sv(vs);
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    return wgpuDeviceCreateRenderPipeline(g->device, &desc);
}

// Standard pipelines blend premultiplied source-over, as metal_mac.m's do.
static WGPURenderPipeline make_pso(UiGpu *g, WGPUPipelineLayout pl, const char *vs, const char *fs) {
    WGPUBlendState blend = {
        .color = { .operation = WGPUBlendOperation_Add, .srcFactor = WGPUBlendFactor_One, .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha },
        .alpha = { .operation = WGPUBlendOperation_Add, .srcFactor = WGPUBlendFactor_One, .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha },
    };
    return make_pso_with_blend(g, pl, vs, fs, blend);
}

static WGPUBuffer make_buffer(UiGpu *g, WGPUBufferUsage usage, uint64_t size) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = usage | WGPUBufferUsage_CopyDst;
    bd.size = size;
    return wgpuDeviceCreateBuffer(g->device, &bd);
}

static WGPUTextureFormat srgb_of(WGPUTextureFormat f) {
    if (f == WGPUTextureFormat_BGRA8Unorm) return WGPUTextureFormat_BGRA8UnormSrgb;
    if (f == WGPUTextureFormat_RGBA8Unorm) return WGPUTextureFormat_RGBA8UnormSrgb;
    return f;
}

static void choose_surface_format(UiGpu *g) {
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(g->surface, g->adapter, &caps) != WGPUStatus_Success) return;
    WGPUTextureFormat pick = WGPUTextureFormat_Undefined;
    for (size_t i = 0; i < caps.formatCount && pick == WGPUTextureFormat_Undefined; i++) {
        if (caps.formats[i] == WGPUTextureFormat_BGRA8UnormSrgb || caps.formats[i] == WGPUTextureFormat_RGBA8UnormSrgb) pick = caps.formats[i];
    }
    for (size_t i = 0; i < caps.formatCount && pick == WGPUTextureFormat_Undefined; i++) {
        if (srgb_of(caps.formats[i]) != caps.formats[i]) pick = caps.formats[i];
    }
    if (pick == WGPUTextureFormat_Undefined && caps.formatCount > 0) pick = caps.formats[0];
    if (pick != WGPUTextureFormat_Undefined) {
        g->surface_fmt = pick;
        g->view_fmt = srgb_of(pick);
    }
    g->sampleable = (caps.usages & WGPUTextureUsage_TextureBinding) != 0;
    g->alpha_mode = WGPUCompositeAlphaMode_Auto;
    for (size_t i = 0; i < caps.alphaModeCount; i++) {
        if (caps.alphaModes[i] == WGPUCompositeAlphaMode_Opaque) { g->alpha_mode = WGPUCompositeAlphaMode_Opaque; break; }
    }
    wgpuSurfaceCapabilitiesFreeMembers(caps);
}

static bool surface_supports_present_mode(UiGpu *g, WGPUPresentMode mode) {
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(g->surface, g->adapter, &caps) != WGPUStatus_Success) return false;
    bool found = false;
    for (size_t i = 0; i < caps.presentModeCount; i++) {
        if (caps.presentModes[i] == mode) { found = true; break; }
    }
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    return found;
}

// NVIDIA 580 FIFO acquisition stalls after a few swapchain buffers on both Wayland and X11
// (reproduced with vkcube, independently of this host). Prefer a supported non-FIFO mode;
// mailbox avoids tearing, while immediate is the fallback on surfaces that lack mailbox.
static WGPUPresentMode automatic_present_mode(UiGpu *g) {
    if (surface_supports_present_mode(g, WGPUPresentMode_Mailbox)) return WGPUPresentMode_Mailbox;
    if (surface_supports_present_mode(g, WGPUPresentMode_Immediate)) return WGPUPresentMode_Immediate;
    return WGPUPresentMode_Fifo;
}


// Sizes the offscreen target and (windowed) the swapchain to the window in pixels.
// The offscreen target always exists: headless frames and UI_PRESENT_OFFSCREEN windowed
// frames draw into it, and read_pixels/save_png capture it.
static bool configure_targets(UiGpu *g) {
    float fw = roundf((float)g->width_pt * g->scale), fh = roundf((float)g->height_pt * g->scale);
    uint32_t pw = !(fw >= 1.0f) ? 1u : (fw > (float)MAX_IMAGE_DIM ? MAX_IMAGE_DIM : (uint32_t)fw);
    uint32_t ph = !(fh >= 1.0f) ? 1u : (fh > (float)MAX_IMAGE_DIM ? MAX_IMAGE_DIM : (uint32_t)fh);
    if (!g->target_tex || g->px_w != pw || g->px_h != ph) {
        if (g->target_view) wgpuTextureViewRelease(g->target_view);
        if (g->target_tex) wgpuTextureRelease(g->target_tex);
        g->target_view = NULL;
        g->target_tex = NULL;
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
        td.size = (WGPUExtent3D){ pw, ph, 1 };
        td.format = g->view_fmt;
        g->target_tex = wgpuDeviceCreateTexture(g->device, &td);
        g->target_view = g->target_tex ? wgpuTextureCreateView(g->target_tex, NULL) : NULL;
        if (!g->target_view) return false;
        g->px_w = pw;
        g->px_h = ph;
    }
    if (g->headless) return true;
    if (g->surface_ok && g->surf_w == pw && g->surf_h == ph) return true;
    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.device = g->device;
    cfg.format = g->surface_fmt;
    // CopySrc lets the lot 5 proof capture a presented frame from the swapchain texture.
    cfg.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc | (g->sampleable ? WGPUTextureUsage_TextureBinding : 0);
    cfg.width = pw;
    cfg.height = ph;
    cfg.viewFormatCount = g->view_fmt != g->surface_fmt ? 1 : 0;
    cfg.viewFormats = &g->view_fmt;
    cfg.alphaMode = g->alpha_mode;
    WGPUPresentMode selected_mode = automatic_present_mode(g);
    const char *present_mode = getenv("UI_WIN_PRESENT_MODE");
    if (present_mode && present_mode[0] && strcmp(present_mode, "auto") != 0) {
        if (strcmp(present_mode, "fifo") == 0) selected_mode = WGPUPresentMode_Fifo;
        else if (strcmp(present_mode, "fifo-relaxed") == 0) selected_mode = WGPUPresentMode_FifoRelaxed;
        else if (strcmp(present_mode, "mailbox") == 0) selected_mode = WGPUPresentMode_Mailbox;
        else if (strcmp(present_mode, "immediate") == 0) selected_mode = WGPUPresentMode_Immediate;
        else fprintf(stderr, "ui wgpu win: unknown UI_WIN_PRESENT_MODE='%s' (expected auto, fifo, fifo-relaxed, mailbox, immediate); using automatic selection\n", present_mode);
    }
    if (!surface_supports_present_mode(g, selected_mode)) {
        fprintf(stderr, "ui wgpu win: present mode %d is unsupported by this surface; using automatic selection\n", (int)selected_mode);
        selected_mode = automatic_present_mode(g);
    }
    cfg.presentMode = selected_mode;
    wgpuSurfaceConfigure(g->surface, &cfg);
    g->present_mode = selected_mode;
    if (getenv("UI_WIN_PROFILE")) fprintf(stderr, "ui profile: present mode=%d\n", (int)selected_mode);
    g->surf_w = pw;
    g->surf_h = ph;
    g->surface_ok = true;
    g->surface_configured = true;
    return true;
}

static void drop_backdrop(UiGpu *g) {
    if (g->frame_bg_frost) wgpuBindGroupRelease(g->frame_bg_frost);
    g->frame_bg_frost = NULL;
    for (int i = 0; i < 3; i++) {
        if (g->bd_src_bg[i]) wgpuBindGroupRelease(g->bd_src_bg[i]);
        if (g->bd_view[i]) wgpuTextureViewRelease(g->bd_view[i]);
        if (g->bd_tex[i]) wgpuTextureRelease(g->bd_tex[i]);
        g->bd_src_bg[i] = NULL; g->bd_view[i] = NULL; g->bd_tex[i] = NULL;
    }
    g->bd_w = 0; g->bd_h = 0;
}

static WGPURenderPipeline make_backdrop_pso(UiGpu *g, const char *fs) {
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = g->view_fmt;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = g->bd_shader;
    frag.entryPoint = sv(fs);
    frag.targetCount = 1;
    frag.targets = &target;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = g->bd_pl;
    desc.vertex.module = g->bd_shader;
    desc.vertex.entryPoint = sv("full_vs");
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    return wgpuDeviceCreateRenderPipeline(g->device, &desc);
}

static WGPUBindGroup make_texture_bg(UiGpu *g, WGPUTextureView view) {
    WGPUBindGroupEntry e[2];
    memset(e, 0, sizeof(e));
    e[0].binding = 0; e[0].textureView = view;
    e[1].binding = 1; e[1].sampler = g->linear;
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g->image_bgl; d.entryCount = 2; d.entries = e;
    return wgpuDeviceCreateBindGroup(g->device, &d);
}

// The three blur levels for the current pixel size, built on the first frosted frame.
static bool backdrop_ensure(UiGpu *g) {
    if (g->frame_bg_frost && g->bd_w == g->px_w && g->bd_h == g->px_h) return true;
    drop_backdrop(g);
    if (!g->bd_shader) {
        WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
        wgsl.code = (WGPUStringView){ .data = ui_backdrop_wgsl, .length = sizeof(ui_backdrop_wgsl) - 1 };
        WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
        smd.nextInChain = &wgsl.chain;
        g->bd_shader = wgpuDeviceCreateShaderModule(g->device, &smd);
        WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pld.bindGroupLayoutCount = 1; pld.bindGroupLayouts = &g->image_bgl;
        g->bd_pl = wgpuDeviceCreatePipelineLayout(g->device, &pld);
        if (!g->bd_shader || !g->bd_pl) return false;
        g->bd_shrink_pso = make_backdrop_pso(g, "shrink_fs");
        g->bd_down_pso = make_backdrop_pso(g, "down_fs");
        g->bd_up_pso = make_backdrop_pso(g, "up_fs");
    }
    if (!g->bd_shrink_pso || !g->bd_down_pso || !g->bd_up_pso) return false;
    for (int i = 0; i < 3; i++) {
        uint32_t w = g->px_w >> (2 + i), h = g->px_h >> (2 + i);
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
        // At least 2 wide: a 1x1 binding is how the quad shader knows there is no blur.
        td.size = (WGPUExtent3D){ w > 2u ? w : 2u, h > 2u ? h : 2u, 1 };
        td.format = g->view_fmt;
        g->bd_tex[i] = wgpuDeviceCreateTexture(g->device, &td);
        g->bd_view[i] = g->bd_tex[i] ? wgpuTextureCreateView(g->bd_tex[i], NULL) : NULL;
        if (!g->bd_view[i]) return false;
        g->bd_src_bg[i] = make_texture_bg(g, g->bd_view[i]);
        if (!g->bd_src_bg[i]) return false;
    }
    WGPUBindGroupEntry be[11];
    memset(be, 0, sizeof(be));
    WGPUBuffer bufs[6] = { g->uni_buf, g->quad_buf, g->glyph_buf, g->clip_buf, g->stroke_buf, g->image_buf };
    for (uint32_t b = 0; b < 6; b++) {
        be[b].binding = b;
        be[b].buffer = bufs[b];
        be[b].size = wgpuBufferGetSize(bufs[b]);
    }
    be[6].binding = 6; be[6].textureView = g->atlas_view;
    be[7].binding = 7; be[7].sampler = g->nearest;
    be[8].binding = 8; be[8].buffer = g->tri_buf; be[8].size = wgpuBufferGetSize(g->tri_buf);
    be[9].binding = 9; be[9].textureView = g->bd_view[0];
    be[10].binding = 10; be[10].sampler = g->linear;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = g->frame_bgl; bgd.entryCount = 11; bgd.entries = be;
    g->frame_bg_frost = wgpuDeviceCreateBindGroup(g->device, &bgd);
    g->bd_w = g->px_w; g->bd_h = g->px_h;
    return g->frame_bg_frost != NULL;
}

static bool backdrop_pass(WGPUCommandEncoder enc, WGPURenderPipeline pso, WGPUBindGroup src, WGPUTextureView dst) {
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = dst;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) return false;
    wgpuRenderPassEncoderSetPipeline(rp, pso);
    wgpuRenderPassEncoderSetBindGroup(rp, 0, src, 0, NULL);
    wgpuRenderPassEncoderDraw(rp, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    return true;
}

// Blurs what `view` holds (the pre-pass, before any UI) into bd_view[0].
static bool encode_backdrop(UiGpu *g, WGPUCommandEncoder enc, WGPUTextureView view) {
    if (!backdrop_ensure(g)) return false;
    WGPUBindGroup scene = make_texture_bg(g, view);
    if (!scene) return false;
    bool ok = backdrop_pass(enc, g->bd_shrink_pso, scene, g->bd_view[0])
        && backdrop_pass(enc, g->bd_down_pso, g->bd_src_bg[0], g->bd_view[1])
        && backdrop_pass(enc, g->bd_down_pso, g->bd_src_bg[1], g->bd_view[2])
        && backdrop_pass(enc, g->bd_up_pso, g->bd_src_bg[2], g->bd_view[1])
        && backdrop_pass(enc, g->bd_up_pso, g->bd_src_bg[1], g->bd_view[0]);
    wgpuBindGroupRelease(scene);
    return ok;
}

static bool make_pipelines(UiGpu *g) {
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = (WGPUStringView){ .data = ui_shaders_wgsl, .length = sizeof(ui_shaders_wgsl) - 1 };
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    smd.nextInChain = &wgsl.chain;
    g->shader = wgpuDeviceCreateShaderModule(g->device, &smd);
    if (!g->shader) return false;

    // Group 0, every pipeline: uniforms, the six instance and clip buffers, the glyph atlas.
    WGPUBindGroupLayoutEntry fe[11];
    memset(fe, 0, sizeof(fe));
    for (uint32_t b = 0; b < 6; b++) {
        fe[b].binding = b;
        fe[b].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
        fe[b].buffer.type = b == 0 ? WGPUBufferBindingType_Uniform : WGPUBufferBindingType_ReadOnlyStorage;
    }
    fe[6].binding = 6; fe[6].visibility = WGPUShaderStage_Fragment;
    fe[6].texture.sampleType = WGPUTextureSampleType_Float; fe[6].texture.viewDimension = WGPUTextureViewDimension_2D;
    fe[7].binding = 7; fe[7].visibility = WGPUShaderStage_Fragment; fe[7].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor fd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    fe[8] = fe[1]; fe[8].binding = 8;
    fe[9] = fe[6]; fe[9].binding = 9;
    fe[10] = fe[7]; fe[10].binding = 10;
    fd.entryCount = 11; fd.entries = fe;
    g->frame_bgl = wgpuDeviceCreateBindGroupLayout(g->device, &fd);

    // Group 1, images only: the image's texture and a linear sampler.
    WGPUBindGroupLayoutEntry ie[2];
    memset(ie, 0, sizeof(ie));
    ie[0].binding = 0; ie[0].visibility = WGPUShaderStage_Fragment;
    ie[0].texture.sampleType = WGPUTextureSampleType_Float; ie[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    ie[1].binding = 1; ie[1].visibility = WGPUShaderStage_Fragment; ie[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor id = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    id.entryCount = 2; id.entries = ie;
    g->image_bgl = wgpuDeviceCreateBindGroupLayout(g->device, &id);
    if (!g->frame_bgl || !g->image_bgl) return false;

    WGPUBindGroupLayout both[2] = { g->frame_bgl, g->image_bgl };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1; pld.bindGroupLayouts = both;
    g->frame_pl = wgpuDeviceCreatePipelineLayout(g->device, &pld);
    pld.bindGroupLayoutCount = 2;
    g->image_pl = wgpuDeviceCreatePipelineLayout(g->device, &pld);
    if (!g->frame_pl || !g->image_pl) return false;

    WGPUBlendState vib_blend = {
        .color = { .operation = WGPUBlendOperation_Add, .srcFactor = WGPUBlendFactor_Zero, .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha },
        .alpha = { .operation = WGPUBlendOperation_Add, .srcFactor = WGPUBlendFactor_Zero, .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha },
    };
    g->quad_pso = make_pso(g, g->frame_pl, "quad_vs", "quad_fs");
    g->vibrancy_pso = make_pso_with_blend(g, g->frame_pl, "quad_vs", "vibrancy_fs", vib_blend);
    g->glyph_pso = make_pso(g, g->frame_pl, "glyph_vs", "glyph_fs");
    g->tri_pso = make_pso(g, g->frame_pl, "tri_vs", "tri_fs");
    g->stroke_pso = make_pso(g, g->frame_pl, "stroke_vs", "stroke_fs");
    g->image_pso = make_pso(g, g->image_pl, "image_vs", "image_fs");
    return g->tri_pso && g->quad_pso && g->vibrancy_pso && g->glyph_pso && g->stroke_pso && g->image_pso;
}

static bool make_resources(UiGpu *g) {
    g->uni_buf = make_buffer(g, WGPUBufferUsage_Uniform, sizeof(FrameUniforms));
    g->quad_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)MAX_QUADS * sizeof(QuadInst));
    g->glyph_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)MAX_GLYPHS * sizeof(GlyphInst));
    g->clip_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)MAX_CLIPS * sizeof(ClipRect));
    g->tri_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)MAX_TRIS * sizeof(TriInst));
    g->stroke_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)MAX_STROKES * sizeof(StrokeInst));
    g->image_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)MAX_IMAGE_INSTS * sizeof(ImageInst));
    if (!g->tri_buf || !g->uni_buf || !g->quad_buf || !g->glyph_buf || !g->clip_buf || !g->stroke_buf || !g->image_buf) return false;

    WGPUTextureDescriptor ad = WGPU_TEXTURE_DESCRIPTOR_INIT;
    ad.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    ad.size = (WGPUExtent3D){ UI_ATLAS_DIM, UI_ATLAS_DIM, 1 };
    ad.format = WGPUTextureFormat_R8Unorm;
    g->atlas_tex = wgpuDeviceCreateTexture(g->device, &ad);
    g->atlas_view = g->atlas_tex ? wgpuTextureCreateView(g->atlas_tex, NULL) : NULL;

    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.addressModeU = WGPUAddressMode_ClampToEdge;
    sd.addressModeV = WGPUAddressMode_ClampToEdge;
    sd.magFilter = WGPUFilterMode_Nearest; sd.minFilter = WGPUFilterMode_Nearest;
    g->nearest = wgpuDeviceCreateSampler(g->device, &sd);
    sd.magFilter = WGPUFilterMode_Linear; sd.minFilter = WGPUFilterMode_Linear;
    g->linear = wgpuDeviceCreateSampler(g->device, &sd);
    if (!g->atlas_view || !g->nearest || !g->linear) return false;

    WGPUTextureDescriptor nd = WGPU_TEXTURE_DESCRIPTOR_INIT;
    nd.usage = WGPUTextureUsage_TextureBinding;
    nd.size = (WGPUExtent3D){ 1, 1, 1 };
    nd.format = WGPUTextureFormat_RGBA8Unorm;
    g->bd_none_tex = wgpuDeviceCreateTexture(g->device, &nd);
    g->bd_none_view = g->bd_none_tex ? wgpuTextureCreateView(g->bd_none_tex, NULL) : NULL;
    if (!g->bd_none_view) return false;

    WGPUBindGroupEntry be[11];
    memset(be, 0, sizeof(be));
    WGPUBuffer bufs[6] = { g->uni_buf, g->quad_buf, g->glyph_buf, g->clip_buf, g->stroke_buf, g->image_buf };
    for (uint32_t b = 0; b < 6; b++) {
        be[b].binding = b;
        be[b].buffer = bufs[b];
        be[b].size = wgpuBufferGetSize(bufs[b]);
    }
    be[8].binding = 8; be[8].buffer = g->tri_buf; be[8].size = wgpuBufferGetSize(g->tri_buf);
    be[6].binding = 6; be[6].textureView = g->atlas_view;
    be[7].binding = 7; be[7].sampler = g->nearest;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    be[9].binding = 9; be[9].textureView = g->bd_none_view;
    be[10].binding = 10; be[10].sampler = g->linear;
    bgd.layout = g->frame_bgl; bgd.entryCount = 11; bgd.entries = be;
    g->frame_bg = wgpuDeviceCreateBindGroup(g->device, &bgd);

    g->quads = calloc(MAX_QUADS, sizeof(QuadInst));
    g->glyphs = calloc(MAX_GLYPHS, sizeof(GlyphInst));
    g->clips = calloc(MAX_CLIPS, sizeof(ClipRect));
    g->imgs = calloc(MAX_IMAGE_INSTS, sizeof(ImageInst));
    return g->frame_bg && g->quads && g->glyphs && g->clips && g->imgs;
}


UiGpu *ui_gpu_create(const UiWinSurface *surf, uint32_t width_pt, uint32_t height_pt, float scale) {
    UiGpu *g = calloc(1, sizeof(UiGpu));
    if (!g) return NULL;
    g->width_pt = width_pt > 0u ? width_pt : 1u;
    g->height_pt = height_pt > 0u ? height_pt : 1u;
    g->scale = (isfinite(scale) && scale >= 0.25f) ? scale : 1.0f;
    g->headless = !surf || surf->kind == UI_WIN_SURFACE_HEADLESS;
    g->surface_fmt = WGPUTextureFormat_BGRA8UnormSrgb;
    g->view_fmt = WGPUTextureFormat_BGRA8UnormSrgb;
    g->present_mode = WGPUPresentMode_Fifo;
    if (!g->headless && surf->kind == UI_WIN_SURFACE_DCOMP) {
        // wgpu-native exposes no DirectComposition swapchain: refuse so the shell's
        // init_windowed_surface destroys this window and retries with the HWND kind.
        fprintf(stderr, "ui wgpu win: DirectComposition surfaces are unsupported by the wgpu host; refusing create (the shell falls back to HWND)\n");
        free(g);
        return NULL;
    }
    if (!g->headless && !surf->hwnd) {
        fprintf(stderr, "ui wgpu win: HWND surface without an hwnd; refusing create\n");
        free(g);
        return NULL;
    }

    WGPUInstanceDescriptor idesc = WGPU_INSTANCE_DESCRIPTOR_INIT;
    g->instance = wgpuCreateInstance(&idesc);
    if (!g->instance) { free(g); return NULL; }
    if (!g->headless) {
        WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
        WGPUSurfaceSourceWindowsHWND hwnd_src = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
        hwnd_src.hinstance = (void *)GetModuleHandleW(NULL);
        hwnd_src.hwnd = surf->hwnd;
        sd.nextInChain = &hwnd_src.chain;
        g->surface = wgpuInstanceCreateSurface(g->instance, &sd);
        if (!g->surface) {
            fprintf(stderr, "ui wgpu win: no wgpu surface for the HWND\n");
            ui_gpu_destroy(g);
            return NULL;
        }
        g->hwnd = surf->hwnd;
    }

    // Lot 5 runner proof: UI_WIN_CAPTURE_PATH asks the renderer to write one presented
    // windowed frame to a PNG (UI_WIN_CAPTURE_FRAME selects the frame, default 30). The
    // frame is copied from the swapchain texture before present.
    if (!g->headless) {
        const char *cap = getenv("UI_WIN_CAPTURE_PATH");
        if (cap && cap[0]) {
            snprintf(g->capture_path, sizeof(g->capture_path), "%s", cap);
            const char *frame = getenv("UI_WIN_CAPTURE_FRAME");
            g->capture_frame = frame && frame[0] ? (uint32_t)atoi(frame) : 30u;
            if (g->capture_frame == 0u) g->capture_frame = 1u;
        }
    }

    bool prefer_warp = surf ? surf->prefer_warp : false;
    g->adapter = request_adapter(g->instance, g->surface, prefer_warp);
    if (!g->adapter && !prefer_warp) {
        // No hardware adapter: fall back to the WARP software rasterizer so windowed
        // runs and captures still work on GPU-less machines (CI runners).
        g->adapter = request_adapter(g->instance, g->surface, true);
    }
    if (!g->adapter) { ui_gpu_destroy(g); return NULL; }

    WGPUAdapterInfo info;
    memset(&info, 0, sizeof(info));
    if (wgpuAdapterGetInfo(g->adapter, &info) == WGPUStatus_Success) {
        char desc[256];
        size_t dl = info.description.length < sizeof(desc) - 1u ? (size_t)info.description.length : sizeof(desc) - 1u;
        if (info.description.data && dl > 0u) memcpy(desc, info.description.data, dl);
        desc[dl] = 0;
        g->is_warp = strstr(desc, "WARP") != NULL || strstr(desc, "Basic Render") != NULL;
        wgpuAdapterInfoFreeMembers(info);
    }

    g->device = request_device(g->adapter, g->instance);
    if (!g->device) { ui_gpu_destroy(g); return NULL; }
    g->queue = wgpuDeviceGetQueue(g->device);
    if (!g->headless) choose_surface_format(g);
    g->text = ui_text_create(g->scale);
    if (!g->queue || !g->text || !make_pipelines(g) || !make_resources(g) || !configure_targets(g)) {
        fprintf(stderr, "ui wgpu win: could not build the renderer\n");
        ui_gpu_destroy(g);
        return NULL;
    }
    return g;
}


void ui_gpu_destroy(UiGpu *g) {
    if (!g) return;
    // Let every submitted frame finish before its buffers and textures go away.
    if (g->device) wgpuDevicePoll(g->device, true, NULL);
    // The swapchain is the device's and the queue's: unconfigure it before either is released,
    // or wgpu destroys a surface that still points at them.
    if (g->surface && g->surface_configured) wgpuSurfaceUnconfigure(g->surface);
    for (uint32_t i = 0; i < MAX_IMAGES + UI_MAX_EXTERNAL; i++) drop_image(&g->images[i]);
    ui_text_destroy(g->text);
    free(g->tris);
    free(g->quads); free(g->glyphs); free(g->clips); free(g->strokes); free(g->imgs);
    if (g->readback_buf) wgpuBufferRelease(g->readback_buf);
    if (g->target_view) wgpuTextureViewRelease(g->target_view);
    if (g->target_tex) wgpuTextureRelease(g->target_tex);
    drop_backdrop(g);
    if (g->bd_none_view) wgpuTextureViewRelease(g->bd_none_view);
    if (g->bd_none_tex) wgpuTextureRelease(g->bd_none_tex);
    if (g->bd_shrink_pso) wgpuRenderPipelineRelease(g->bd_shrink_pso);
    if (g->bd_down_pso) wgpuRenderPipelineRelease(g->bd_down_pso);
    if (g->bd_up_pso) wgpuRenderPipelineRelease(g->bd_up_pso);
    if (g->bd_shader) wgpuShaderModuleRelease(g->bd_shader);
    if (g->bd_pl) wgpuPipelineLayoutRelease(g->bd_pl);
    if (g->frame_bg) wgpuBindGroupRelease(g->frame_bg);
    if (g->atlas_view) wgpuTextureViewRelease(g->atlas_view);
    if (g->atlas_tex) wgpuTextureRelease(g->atlas_tex);
    if (g->nearest) wgpuSamplerRelease(g->nearest);
    if (g->linear) wgpuSamplerRelease(g->linear);
    if (g->uni_buf) wgpuBufferRelease(g->uni_buf);
    if (g->quad_buf) wgpuBufferRelease(g->quad_buf);
    if (g->glyph_buf) wgpuBufferRelease(g->glyph_buf);
    if (g->clip_buf) wgpuBufferRelease(g->clip_buf);
    if (g->tri_buf) wgpuBufferRelease(g->tri_buf);
    if (g->stroke_buf) wgpuBufferRelease(g->stroke_buf);
    if (g->image_buf) wgpuBufferRelease(g->image_buf);
    if (g->quad_pso) wgpuRenderPipelineRelease(g->quad_pso);
    if (g->vibrancy_pso) wgpuRenderPipelineRelease(g->vibrancy_pso);
    if (g->glyph_pso) wgpuRenderPipelineRelease(g->glyph_pso);
    if (g->stroke_pso) wgpuRenderPipelineRelease(g->stroke_pso);
    if (g->image_pso) wgpuRenderPipelineRelease(g->image_pso);
    if (g->tri_pso) wgpuRenderPipelineRelease(g->tri_pso);
    if (g->frame_pl) wgpuPipelineLayoutRelease(g->frame_pl);
    if (g->image_pl) wgpuPipelineLayoutRelease(g->image_pl);
    if (g->frame_bgl) wgpuBindGroupLayoutRelease(g->frame_bgl);
    if (g->image_bgl) wgpuBindGroupLayoutRelease(g->image_bgl);
    if (g->shader) wgpuShaderModuleRelease(g->shader);
    if (g->surface) wgpuSurfaceRelease(g->surface);
    if (g->queue) wgpuQueueRelease(g->queue);
    if (g->device) wgpuDeviceRelease(g->device);
    if (g->adapter) wgpuAdapterRelease(g->adapter);
    if (g->instance) wgpuInstanceRelease(g->instance);
    free(g);
}


bool ui_gpu_resize(UiGpu *g, uint32_t width_pt, uint32_t height_pt, float scale) {
    if (!g) return false;
    uint32_t next_w = width_pt > 0u ? width_pt : g->width_pt;
    uint32_t next_h = height_pt > 0u ? height_pt : g->height_pt;
    float next_sc = (isfinite(scale) && scale >= 0.25f) ? scale : g->scale;
    bool target_ready = g->target_view != NULL && (g->headless || g->surface_ok);
    if (next_w == g->width_pt && next_h == g->height_pt && next_sc == g->scale && target_ready) return true;
    g->width_pt = next_w;
    g->height_pt = next_h;
    if (next_sc != g->scale) {
        g->scale = next_sc;
        ui_text_set_scale(g->text, next_sc);
    }
    g->surface_ok = false;
    return configure_targets(g);
}

uint64_t ui_gpu_pending_fence(UiGpu *g, uint64_t token) {
    // No exposable fence on the wgpu host in this milestone: nothing pending.
    (void)g; (void)token;
    return 0uLL;
}

void ui_gpu_set_icon_run_prefix(UiGpu *g, uint32_t count) {
    if (g) g->icon_run_prefix = count;
}

// Persistent pre-pass hook, set/cancel on the owner thread (same semantics as
// ui_gpu_pre_next in wgpu_linux.c): while armed, ui_gpu_render loads the target
// instead of clearing it, so the app pass stays visible under the UI. NULL
// disarms. Works headless and windowed.
bool ui_gpu_pre_next(UiGpu *g, UiWinPrePass fn, void *ctx) {
    if (!g) return false;
    g->pre_next = fn;
    g->pre_ctx = fn ? ctx : NULL;
    return true;
}

static void drop_image(Image *im) {
    if (im->group) wgpuBindGroupRelease(im->group);
    if (im->view) wgpuTextureViewRelease(im->view);
    if (im->tex) wgpuTextureRelease(im->tex);
    memset(im, 0, sizeof(*im));
}

// External slots are disjoint from persistent still images, including auto allocation.
static uint32_t image_index(uint32_t id) {
    uint32_t slot = id & ~UI_IMAGE_EXTERNAL;
    if ((id & UI_IMAGE_EXTERNAL) && slot && slot <= UI_MAX_EXTERNAL) return MAX_IMAGES + slot - 1;
    return id && id <= MAX_IMAGES ? id - 1 : UINT32_MAX;
}

uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {
    if (!g || !g->device || !rgba || w == 0 || h == 0 || w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM) return 0;
    if ((uint64_t)w * (uint64_t)h * 4u > len) return 0;
    uint32_t slot;
    if (image == 0) {
        slot = MAX_IMAGES;
        for (uint32_t i = 0; i < MAX_IMAGES; i++) {
            if (!g->images[i].tex) { slot = i; break; }
        }
        if (slot == MAX_IMAGES) return 0;
    } else {
        slot = image_index(image);
        if (slot == UINT32_MAX) return 0;
    }
    // A new texture every upload: the one a submitted frame still reads is never written.
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.size = (WGPUExtent3D){ w, h, 1 };
    td.format = WGPUTextureFormat_RGBA8UnormSrgb;
    Image im = { .tex = wgpuDeviceCreateTexture(g->device, &td) };
    if (!im.tex) return 0;
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = im.tex;
    WGPUTexelCopyBufferLayout lay = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    lay.bytesPerRow = w * 4u;
    lay.rowsPerImage = h;
    WGPUExtent3D ext = { w, h, 1 };
    wgpuQueueWriteTexture(g->queue, &dst, rgba, (size_t)w * h * 4u, &lay, &ext);
    im.view = wgpuTextureCreateView(im.tex, NULL);
    WGPUBindGroupEntry be[2];
    memset(be, 0, sizeof(be));
    be[0].binding = 0; be[0].textureView = im.view;
    be[1].binding = 1; be[1].sampler = g->linear;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = g->image_bgl; bgd.entryCount = 2; bgd.entries = be;
    im.group = im.view ? wgpuDeviceCreateBindGroup(g->device, &bgd) : NULL;
    if (!im.group) { drop_image(&im); return 0; }
    drop_image(&g->images[slot]);
    g->images[slot] = im;
    return image ? image : slot + 1;
}

void ui_gpu_release_image(UiGpu *g, uint32_t image) {
    uint32_t slot = image_index(image);
    if (g && slot != UINT32_MAX) drop_image(&g->images[slot]);
}

// Draws 'count' image instances from 'first', one draw per run of instances naming the same image;
// an instance whose image is not uploaded draws nothing.


// External texture slots (UI_IMAGE_EXTERNAL ids) live past the persistent still images,
// at images[MAX_IMAGES + slot - 1]; image_index maps them the same way for draws.
bool ui_gpu_upload_external_pixels(UiGpu *g, uint32_t slot, const uint8_t *pixels, uint64_t pixels_len, uint32_t w, uint32_t h, uint32_t row_bytes, uint32_t order) {
    if (!g || !g->device || slot == 0u || slot > UI_MAX_EXTERNAL || !pixels
        || w == 0u || h == 0u || w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM) return false;
    uint32_t rb = row_bytes >= w * 4u ? row_bytes : w * 4u;
    if ((uint64_t)rb * (uint64_t)h > pixels_len) return false;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.size = (WGPUExtent3D){ w, h, 1 };
    td.format = (order == PixelOrder_Bgra8) ? WGPUTextureFormat_BGRA8UnormSrgb : WGPUTextureFormat_RGBA8UnormSrgb;
    Image im;
    memset(&im, 0, sizeof(im));
    im.tex = wgpuDeviceCreateTexture(g->device, &td);
    if (!im.tex) return false;
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = im.tex;
    WGPUTexelCopyBufferLayout lay = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    lay.bytesPerRow = rb;
    lay.rowsPerImage = h;
    WGPUExtent3D ext = { w, h, 1 };
    wgpuQueueWriteTexture(g->queue, &dst, pixels, (size_t)rb * h, &lay, &ext);
    im.view = wgpuTextureCreateView(im.tex, NULL);
    WGPUBindGroupEntry be[2];
    memset(be, 0, sizeof(be));
    be[0].binding = 0; be[0].textureView = im.view;
    be[1].binding = 1; be[1].sampler = g->linear;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = g->image_bgl; bgd.entryCount = 2; bgd.entries = be;
    im.group = im.view ? wgpuDeviceCreateBindGroup(g->device, &bgd) : NULL;
    if (!im.group) { drop_image(&im); return false; }
    uint32_t idx = MAX_IMAGES + slot - 1u;
    drop_image(&g->images[idx]);
    g->images[idx] = im;
    return true;
}

bool ui_gpu_clear_external_texture(UiGpu *g, uint32_t slot) {
    if (!g || slot == 0u || slot > UI_MAX_EXTERNAL) return false;
    drop_image(&g->images[MAX_IMAGES + slot - 1u]);
    return true;
}

bool ui_gpu_register_face(UiGpu *g, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight) {
    if (!g) return false;
    return ui_text_register_face(g->text, face, spec, spec_len, weight);
}

UiText *ui_gpu_text(UiGpu *g) {
    return g ? g->text : NULL;
}

// Headless host: no swapchain to hand to DirectComposition.
void *ui_gpu_swapchain(UiGpu *g) {
    (void)g;
    return NULL;
}

uint64_t ui_gpu_swapchain_gen(const UiGpu *g) {
    return g ? g->swapchain_gen : 0uLL;
}

bool ui_gpu_is_warp(const UiGpu *g) {
    return g ? g->is_warp : false;
}

uint64_t ui_gpu_device_removed_count(const UiGpu *g) {
    (void)g;
    return 0uLL;
}

uint64_t ui_gpu_recover_backoff_us(const UiGpu *g) {
    (void)g;
    return 0uLL;
}

bool ui_gpu_recover_device_removed(UiGpu *g) {
    (void)g;
    return false;
}


uint64_t ui_gpu_debug_error_count(const UiGpu *g) {
    (void)g;
    return (uint64_t)atomic_load_explicit(&win_error_count, memory_order_relaxed);
}

static void draw_images(UiGpu *g, WGPURenderPassEncoder rp, uint32_t first, uint32_t count) {
    if (count == 0) return;
    wgpuRenderPassEncoderSetPipeline(rp, g->image_pso);
    wgpuRenderPassEncoderSetBindGroup(rp, 0, g->pass_bg, 0, NULL);
    uint32_t i = first, end = first + count;
    while (i < end) {
        uint32_t img = g->imgs[i].image;
        uint32_t j = i + 1;
        while (j < end && g->imgs[j].image == img) j++;
        uint32_t slot = image_index(img);
        if (slot != UINT32_MAX && g->images[slot].group) {
            wgpuRenderPassEncoderSetBindGroup(rp, 1, g->images[slot].group, 0, NULL);
            wgpuRenderPassEncoderDraw(rp, 6, j - i, 0, i);
        }
        i = j;
    }
}

static void draw(WGPURenderPassEncoder rp, WGPURenderPipeline pso, uint32_t first, uint32_t count) {
    if (count == 0) return;
    wgpuRenderPassEncoderSetPipeline(rp, pso);
    wgpuRenderPassEncoderDraw(rp, 6, count, 0, first);
}

// Coalesces contiguous runs of regular quads vs QUAD_VIBRANCY (kind == 1) hole punches while
// preserving exact painter's order.
static void draw_quads(UiGpu *g, WGPURenderPassEncoder rp, uint32_t first, uint32_t count) {
    if (count == 0) return;
    uint32_t i = first, end = first + count;
    while (i < end) {
        bool is_vib = g->quads[i].kind == 1u;
        uint32_t j = i + 1;
        while (j < end && (g->quads[j].kind == 1u) == is_vib) j++;
        wgpuRenderPassEncoderSetPipeline(rp, is_vib ? g->vibrancy_pso : g->quad_pso);
        wgpuRenderPassEncoderDraw(rp, 6, j - i, 0, i);
        i = j;
    }
}

// Whether strokes[0..sn) can upload directly without partitioning: base before overlay, every clip
// slot valid, no overlay stroke cut off past cap, and non-decreasing draw bands within each layer.
static bool strokes_direct_banded(
    const StrokeInst *strokes, uint32_t sn, uint64_t stroke_count, uint32_t cap, uint32_t fb_cn,
    uint32_t *out_base, uint32_t *out_base_max_band, uint32_t base_mask[UI_BAND_MASK_WORDS],
    uint32_t *out_ov_max_band, uint32_t ov_mask[UI_BAND_MASK_WORDS]
) {
    uint32_t bm[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t om[UI_BAND_MASK_WORDS] = { 0 };
    bool seen_ov = false;
    uint32_t base = 0u, base_max = 0u, ov_max = 0u, prev_b = 0u;
    for (uint32_t i = 0u; i < sn; i++) {
        if (!clip_ok(strokes[i].meta[0], fb_cn)) return false;
        uint32_t b = ui_stroke_band(&strokes[i]);
        if ((strokes[i].meta[2] & UI_STROKE_OVERLAY) != 0u) {
            if (!seen_ov) {
                seen_ov = true;
                prev_b = 0u;
            }
            if (b < prev_b) return false;
            prev_b = b;
            if (b > ov_max) ov_max = b;
            ui_band_mask_set(om, b);
        } else if (seen_ov) {
            return false;
        } else {
            if (b < prev_b) return false;
            prev_b = b;
            if (b > base_max) base_max = b;
            ui_band_mask_set(bm, b);
            base++;
        }
    }
    if (seen_ov && stroke_count > cap) return false;
    memcpy(base_mask, bm, sizeof(bm));
    memcpy(ov_mask, om, sizeof(om));
    *out_base = base;
    *out_base_max_band = base_max;
    *out_ov_max_band = ov_max;
    return true;
}


static uint32_t shape_layer_glyphs(
    UiText *text, const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len, bool overlay,
    GlyphInst *glyphs, uint32_t start,
    ClipRect *clips, uint32_t *cn, uint32_t fb_cn,
    uint32_t max_band, const uint32_t g_mask[UI_BAND_MASK_WORDS],
    uint32_t *g_first, uint32_t *g_count
) {
    if (max_band == 0u) {
        return ui_text_shape(text, runs, run_count, text_bytes, text_len, overlay,
            glyphs, start, MAX_GLYPHS, clips, cn, MAX_CLIPS, fb_cn);
    }
    memset(g_first, 0, (UI_MAX_DRAW_BAND + 1u) * sizeof(uint32_t));
    memset(g_count, 0, (UI_MAX_DRAW_BAND + 1u) * sizeof(uint32_t));
    uint32_t total = 0u;
    for (uint32_t b = ui_band_mask_next(g_mask, 0u); b <= UI_MAX_DRAW_BAND; b = ui_band_mask_next(g_mask, b + 1u)) {
        uint32_t pos = start + total;
        g_first[b] = pos;
        if (pos >= MAX_GLYPHS) break;
        // Windows ui_text_shape_band takes want_band as its 6th argument (ui_win.h),
        // unlike the Linux host which appends it last.
        uint32_t wrote = ui_text_shape_band(text, runs, run_count, text_bytes, text_len, overlay,
            b, glyphs, pos, MAX_GLYPHS, clips, cn, MAX_CLIPS, fb_cn);
        if (wrote > MAX_GLYPHS - pos) wrote = MAX_GLYPHS - pos;
        g_count[b] = wrote;
        total += wrote;
    }
    return total;
}


static void draw_layer(
    UiGpu *g, WGPURenderPassEncoder rp,
    uint32_t q_start, uint32_t q_count,
    uint32_t t_start, uint32_t t_count,
    uint32_t i_start, uint32_t i_count,
    const StrokeInst *s_src, uint32_t s_start, uint32_t s_count,
    uint32_t g_start, uint32_t g_count,
    uint32_t ig_start, uint32_t ig_count,
    uint32_t max_band, const uint32_t mask[UI_BAND_MASK_WORDS],
    const uint32_t g_mask[UI_BAND_MASK_WORDS],
    const uint32_t *g_first, const uint32_t *g_count_by_band,
    const uint32_t *ig_first, const uint32_t *ig_count_by_band
) {
    if (max_band == 0u) {
        draw_quads(g, rp, q_start, q_count);
        if (t_count) {
            wgpuRenderPassEncoderSetPipeline(rp, g->tri_pso);
            wgpuRenderPassEncoderDraw(rp, 3, t_count, 0, t_start);
        }
        draw_images(g, rp, i_start, i_count);
        draw(rp, g->stroke_pso, s_start, s_count);
        // Lowered icon glyphs draw before caller glyphs (icon run prefix contract).
        if (ig_count) draw(rp, g->glyph_pso, ig_start, ig_count);
        if (g_count) draw(rp, g->glyph_pso, g_start, g_count);
        return;
    }
    uint32_t qi = q_start, qe = q_start + q_count;
    uint32_t ti = t_start, te = t_start + t_count;
    uint32_t ii = i_start, ie = i_start + i_count;
    uint32_t si = s_start, se = s_start + s_count;
    for (uint32_t b = ui_band_mask_next(mask, 0u); b <= UI_MAX_DRAW_BAND; b = ui_band_mask_next(mask, b + 1u)) {
        if (qi < qe) {
            uint32_t q_end = ui_quad_band_end(g->quads, qi, qe, b);
            draw_quads(g, rp, qi, q_end - qi);
            qi = q_end;
        }
        if (ti < te) {
            uint32_t t_end = ui_tri_band_end(g->tris, ti, te, b);
            if (t_end > ti) {
                wgpuRenderPassEncoderSetPipeline(rp, g->tri_pso);
                wgpuRenderPassEncoderDraw(rp, 3, t_end - ti, 0, ti);
            }
            ti = t_end;
        }
        if (ii < ie) {
            uint32_t i_end = ui_image_band_end(g->imgs, ii, ie, b);
            draw_images(g, rp, ii, i_end - ii);
            ii = i_end;
        }
        if (si < se) {
            uint32_t s_end = ui_stroke_band_end(s_src, si, se, b);
            draw(rp, g->stroke_pso, si, s_end - si);
            si = s_end;
        }
        if (ui_band_mask_has(g_mask, b)) {
            if (ig_first) draw(rp, g->glyph_pso, ig_first[b], ig_count_by_band[b]);
            if (g_first) draw(rp, g->glyph_pso, g_first[b], g_count_by_band[b]);
        }
    }
}


// The view this frame draws into: the offscreen target (headless or UI_PRESENT_OFFSCREEN),
// or the swapchain's next texture. Retries once after reconfiguring when the swapchain
// reports Outdated or Lost.
static WGPUTextureView acquire(UiGpu *g, WGPUTexture *frame_tex, bool offscreen) {
    *frame_tex = NULL;
    if (offscreen) return g->target_view;
    for (int attempt = 0; attempt < 2; attempt++) {
        WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
        uint64_t acquire_started = now_ns();
        wgpuSurfaceGetCurrentTexture(g->surface, &st);
        if (getenv("UI_WIN_PROFILE")) {
            fprintf(stderr, "ui profile: acquire status=%d elapsed=%llu us\n", (int)st.status,
                (unsigned long long)((now_ns() - acquire_started) / 1000uLL));
        }
        if (st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
            st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
            if (st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) g->surface_ok = false;
            if (!st.texture) { g->acquire_failures++; return NULL; }
            *frame_tex = st.texture;
            WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
            vd.format = g->view_fmt;
            vd.dimension = WGPUTextureViewDimension_2D;
            vd.mipLevelCount = 1;
            vd.arrayLayerCount = 1;
            return wgpuTextureCreateView(st.texture, &vd);
        }
        if (st.texture) wgpuTextureRelease(st.texture);
        g->acquire_failures++;
        if (st.status == WGPUSurfaceGetCurrentTextureStatus_Timeout ||
            st.status == WGPUSurfaceGetCurrentTextureStatus_Outdated ||
            st.status == WGPUSurfaceGetCurrentTextureStatus_Lost) {
            g->surface_ok = false;
            if (attempt == 0 && configure_targets(g)) continue;
        }
        return NULL;
    }
    return NULL;
}

static uint64_t present_elapsed_us(bool presented, uint64_t t0, uint64_t t1) {
    if (!presented) return 0uLL;
    uint64_t us = t1 > t0 ? (t1 - t0) / 1000uLL : 0uLL;
    return us > 0uLL ? us : 1uLL;
}


uint64_t ui_gpu_render(
    UiGpu *g,
    const QuadInst *quads, uint32_t quad_count,
    const TriInst *tris, uint32_t tri_count,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    const StrokeInst *strokes, uint32_t stroke_count,
    const ImageInst *images, uint32_t image_count,
    const ClipRect *clips, uint32_t clip_count,
    float sidebar_w_pt,
    uint64_t flags
) {
    uint64_t profile_start = now_ns();
    if (!g || !g->device || !configure_targets(g)) return 0uLL;
    uint64_t profile_configured = now_ns();
    uint32_t ic_prefix = g->icon_run_prefix;
    g->icon_run_prefix = 0u;
    if (ic_prefix > run_count) ic_prefix = run_count;
    bool offscreen = g->headless || (flags & UI_PRESENT_OFFSCREEN) != 0uLL;
    ui_text_begin_frame(g->text);

    uint32_t base_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t ov_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t base_max_band = 0u, ov_max_band = 0u;
    uint32_t prim_base_mask[UI_BAND_MASK_WORDS], prim_ov_mask[UI_BAND_MASK_WORDS];

    // Quads in two layers, the base window then the modal overlay, behind a sidebar backing where
    // the Mac would show its vibrancy view (band 0).
    uint32_t qn = 0u;
    if (isfinite(sidebar_w_pt) && sidebar_w_pt > 0.0f) {
        QuadInst bg;
        memset(&bg, 0, sizeof(bg));
        bg.rect = (blood_f32x4){ 0.0f, 0.0f, sidebar_w_pt, (float)g->height_pt };
        bg.fill = ui_f16x4(ui_win_srgb_to_lin(24u), ui_win_srgb_to_lin(24u), ui_win_srgb_to_lin(26u), 1.0f);
        g->quads[qn++] = bg;
        ui_band_mask_set(base_mask, 0u);
    }
    // The frame's own clips take slots 0..fb_cn; the clips ui_text_shape appends for TextRuns
    // follow them, so neither overwrites the other.
    uint32_t fb_cn = clips ? (clip_count < MAX_CLIPS ? clip_count : MAX_CLIPS) : 0u;
    if (fb_cn > 0u) memcpy(g->clips, clips, (size_t)fb_cn * sizeof(ClipRect));

    uint32_t part_base_q = 0u, ov_q = 0u, base_q_max = 0u, ov_q_max = 0u;
    uint32_t q_cap = (MAX_QUADS > qn) ? (MAX_QUADS - qn) : 0u;
    ui_partition_quads_banded(quads, quad_count, fb_cn, g->quads + qn, q_cap,
        &part_base_q, &base_q_max, prim_base_mask, &ov_q, &ov_q_max, prim_ov_mask);
    uint32_t base_q = qn + part_base_q;
    qn = base_q + ov_q;
    ui_band_mask_or(base_mask, prim_base_mask);
    ui_band_mask_or(ov_mask, prim_ov_mask);
    if (base_q_max > base_max_band) base_max_band = base_q_max;
    if (ov_q_max > ov_max_band) ov_max_band = ov_q_max;

    uint32_t base_i = 0u, ov_i = 0u, base_i_max = 0u, ov_i_max = 0u;
    ui_partition_images_banded(images, image_count, fb_cn, g->imgs, MAX_IMAGE_INSTS,
        &base_i, &base_i_max, prim_base_mask, &ov_i, &ov_i_max, prim_ov_mask);
    uint32_t in_n = base_i + ov_i;
    ui_band_mask_or(base_mask, prim_base_mask);
    ui_band_mask_or(ov_mask, prim_ov_mask);
    if (base_i_max > base_max_band) base_max_band = base_i_max;
    if (ov_i_max > ov_max_band) ov_max_band = ov_i_max;

    // Partition canvas strokes into base layer and modal overlay (meta[2] & UI_STROKE_OVERLAY).
    // paint_live already emits base strokes before overlay strokes, each naming one of the frame's
    // clips, so when bands are also non-decreasing we upload directly; otherwise fall back to
    // ui_partition_strokes_banded into a lazily allocated split buffer.
    uint32_t sn = strokes ? (stroke_count < MAX_STROKES ? stroke_count : MAX_STROKES) : 0u;
    uint32_t base_s = 0u, ov_s = 0u, base_s_max = 0u, ov_s_max = 0u;
    bool strokes_sorted = true;
    if (sn > 0u) {
        strokes_sorted = strokes_direct_banded(strokes, sn, stroke_count, MAX_STROKES, fb_cn,
            &base_s, &base_s_max, prim_base_mask, &ov_s_max, prim_ov_mask);
        if (strokes_sorted) {
            ov_s = sn - base_s;
            ui_band_mask_or(base_mask, prim_base_mask);
            ui_band_mask_or(ov_mask, prim_ov_mask);
            if (base_s_max > base_max_band) base_max_band = base_s_max;
            if (ov_s_max > ov_max_band) ov_max_band = ov_s_max;
        } else {
            if (!g->strokes) g->strokes = calloc(MAX_STROKES, sizeof(StrokeInst));
            if (g->strokes) {
                ui_partition_strokes_banded(strokes, stroke_count, fb_cn, g->strokes, MAX_STROKES,
                    &base_s, &base_s_max, prim_base_mask, &ov_s, &ov_s_max, prim_ov_mask);
                sn = base_s + ov_s;
                ui_band_mask_or(base_mask, prim_base_mask);
                ui_band_mask_or(ov_mask, prim_ov_mask);
                if (base_s_max > base_max_band) base_max_band = base_s_max;
                if (ov_s_max > ov_max_band) ov_max_band = ov_s_max;
            } else {
                sn = 0u;
                base_s = 0u;
                ov_s = 0u;
            }
        }
    }

    uint32_t tn = 0u, base_t = 0u, ov_t = 0u, base_t_max = 0u, ov_t_max = 0u;
    if (tris && tri_count > 0u) {
        if (tri_count > MAX_TRIS) {
            fprintf(stderr, "ui wgpu win: triangle budget exceeded: %u > %u; extra triangles dropped\n",
                tri_count, (unsigned)MAX_TRIS);
        }
        if (!g->tris) g->tris = calloc(MAX_TRIS, sizeof(TriInst));
        if (!g->tris) return 0uLL;
        ui_partition_tris_banded(tris, tri_count, fb_cn, g->tris, MAX_TRIS,
            &base_t, &base_t_max, prim_base_mask, &ov_t, &ov_t_max, prim_ov_mask);
        tn = base_t + ov_t;
        ui_band_mask_or(base_mask, prim_base_mask);
        ui_band_mask_or(ov_mask, prim_ov_mask);
        if (base_t_max > base_max_band) base_max_band = base_t_max;
        if (ov_t_max > ov_max_band) ov_max_band = ov_t_max;
        if (tn) wgpuQueueWriteBuffer(g->queue, g->tri_buf, 0, g->tris, (size_t)tn * sizeof(TriInst));
    }

    uint32_t base_g_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t ov_g_mask[UI_BAND_MASK_WORDS] = { 0 };
    if (runs && run_count > 0u && text_bytes) {
        for (uint32_t i = 0u; i < run_count; i++) {
            const TextRun *tr = &runs[i];
            uint32_t b = ui_run_band(tr);
            if ((tr->align & UI_RUN_OVERLAY) != 0u) {
                ui_band_mask_set(ov_g_mask, b);
                if (b > ov_max_band) ov_max_band = b;
            } else {
                ui_band_mask_set(base_g_mask, b);
                if (b > base_max_band) base_max_band = b;
            }
        }
        ui_band_mask_or(base_mask, base_g_mask);
        ui_band_mask_or(ov_mask, ov_g_mask);
    }

    // Caller runs shape first (MAX_GLYPHS priority); lowered icon runs (the leading
    // ic_prefix runs) shape after them but still draw before caller glyphs within each
    // layer and draw band (ui_gpu_set_icon_run_prefix contract).
    const TextRun *caller_runs = runs ? (runs + ic_prefix) : NULL;
    uint32_t caller_rn = run_count - ic_prefix;
    uint32_t cn = fb_cn;
    uint32_t base_g_first[UI_MAX_DRAW_BAND + 1u];
    uint32_t base_g_count[UI_MAX_DRAW_BAND + 1u];
    uint32_t ov_g_first[UI_MAX_DRAW_BAND + 1u];
    uint32_t ov_g_count[UI_MAX_DRAW_BAND + 1u];
    uint32_t base_g = shape_layer_glyphs(g->text, caller_runs, caller_rn, text_bytes, text_len, false,
        g->glyphs, 0u, g->clips, &cn, fb_cn, base_max_band, base_g_mask,
        base_max_band ? base_g_first : NULL, base_max_band ? base_g_count : NULL);
    uint32_t ov_g = shape_layer_glyphs(g->text, caller_runs, caller_rn, text_bytes, text_len, true,
        g->glyphs, base_g, g->clips, &cn, fb_cn, ov_max_band, ov_g_mask,
        ov_max_band ? ov_g_first : NULL, ov_max_band ? ov_g_count : NULL);
    uint32_t base_ig_first[UI_MAX_DRAW_BAND + 1u] = { 0 };
    uint32_t base_ig_count[UI_MAX_DRAW_BAND + 1u] = { 0 };
    uint32_t ov_ig_first[UI_MAX_DRAW_BAND + 1u] = { 0 };
    uint32_t ov_ig_count[UI_MAX_DRAW_BAND + 1u] = { 0 };
    uint32_t base_ig = 0u, ov_ig = 0u;
    if (ic_prefix > 0u && runs) {
        base_ig = shape_layer_glyphs(g->text, runs, ic_prefix, text_bytes, text_len, false,
            g->glyphs, base_g + ov_g, g->clips, &cn, fb_cn, base_max_band, base_g_mask,
            base_max_band ? base_ig_first : NULL, base_max_band ? base_ig_count : NULL);
        ov_ig = shape_layer_glyphs(g->text, runs, ic_prefix, text_bytes, text_len, true,
            g->glyphs, base_g + ov_g + base_ig, g->clips, &cn, fb_cn, ov_max_band, ov_g_mask,
            ov_max_band ? ov_ig_first : NULL, ov_max_band ? ov_ig_count : NULL);
    }
    uint32_t gn = base_g + ov_g + base_ig + ov_ig;
    uint32_t upload_cn = cn;
    if (cn < g->prev_clip_count) {
        memset(g->clips + cn, 0, (size_t)(g->prev_clip_count - cn) * sizeof(ClipRect));
        upload_cn = g->prev_clip_count;
    }

    uint64_t t0 = now_ns();
    WGPUTexture frame_tex = NULL;
    WGPUTextureView view = acquire(g, &frame_tex, offscreen);
    if (!view) {
        if (frame_tex) wgpuTextureRelease(frame_tex);
        return 0uLL;
    }

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g->device, NULL);
    if (!enc) {
        if (!offscreen) { wgpuTextureViewRelease(view); wgpuTextureRelease(frame_tex); }
        return 0uLL;
    }
    // Armed pre-pass: the app-owned pass encodes first on the same device/encoder/target, so the
    // UI below composites over it. The view and encoder are borrowed; the hook must not release
    // them, and any pipeline it builds must target g->view_fmt (passed as target_format).
    if (g->pre_next) {
        UiWinPrePass fn = g->pre_next;
        void *ctx = g->pre_ctx;
        fn(ctx, g->device, enc, view, g->px_w, g->px_h, (uint32_t)g->view_fmt);
    }
    uint32_t dy0 = 0u, dy1 = 0u;
    if (ui_text_take_dirty(g->text, &dy0, &dy1)) {
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = g->atlas_tex;
        dst.origin = (WGPUOrigin3D){ 0, dy0, 0 };
        WGPUTexelCopyBufferLayout lay = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        lay.bytesPerRow = UI_ATLAS_DIM;
        lay.rowsPerImage = dy1 - dy0;
        WGPUExtent3D ext = { UI_ATLAS_DIM, dy1 - dy0, 1 };
        wgpuQueueWriteTexture(g->queue, &dst, ui_text_atlas(g->text) + (size_t)dy0 * UI_ATLAS_DIM, (size_t)(dy1 - dy0) * UI_ATLAS_DIM, &lay, &ext);
    }
    FrameUniforms u = { .viewport_pt = { (float)g->width_pt, (float)g->height_pt }, .scale = g->scale, .frame_ix = g->frame_ix++ };
    wgpuQueueWriteBuffer(g->queue, g->uni_buf, 0, &u, sizeof(u));
    if (qn) wgpuQueueWriteBuffer(g->queue, g->quad_buf, 0, g->quads, (size_t)qn * sizeof(QuadInst));
    if (in_n) wgpuQueueWriteBuffer(g->queue, g->image_buf, 0, g->imgs, (size_t)in_n * sizeof(ImageInst));
    if (sn) {
        if (strokes_sorted) {
            wgpuQueueWriteBuffer(g->queue, g->stroke_buf, 0, strokes, (size_t)sn * sizeof(StrokeInst));
        } else {
            wgpuQueueWriteBuffer(g->queue, g->stroke_buf, 0, g->strokes, (size_t)sn * sizeof(StrokeInst));
        }
    }
    if (gn) wgpuQueueWriteBuffer(g->queue, g->glyph_buf, 0, g->glyphs, (size_t)gn * sizeof(GlyphInst));
    if (upload_cn) wgpuQueueWriteBuffer(g->queue, g->clip_buf, 0, g->clips, (size_t)upload_cn * sizeof(ClipRect));
    g->prev_clip_count = cn;

    // Scene frost costs nothing unless this frame draws a flagged quad over a pre-pass on a
    // target that can be sampled.
    bool frosted = false;
    if (g->pre_next && (offscreen || g->sampleable)) {
        for (uint32_t i = 0; i < qn; i++) {
            if ((g->quads[i].flags & UI_QUAD_SCENE_FROST) != 0u) {
                frosted = encode_backdrop(g, enc, view);
                break;
            }
        }
    }

    // The opaque backing the Mac window keeps behind its content (sRGB 22, 22, 24). When a pre-pass
    // is armed the UI pass loads the target instead of clearing it, so the pre-pass content stays
    // visible under the UI; the clear value only applies to the clearing (unarmed) path.
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.loadOp = g->pre_next ? WGPULoadOp_Load : WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = (WGPUColor){ srgb_to_lin(22u), srgb_to_lin(22u), srgb_to_lin(24u), 1.0 };
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) {
        wgpuCommandEncoderRelease(enc);
        if (!offscreen) { wgpuTextureViewRelease(view); wgpuTextureRelease(frame_tex); }
        return 0uLL;
    }
    g->pass_bg = frosted ? g->frame_bg_frost : g->frame_bg;
    wgpuRenderPassEncoderSetBindGroup(rp, 0, g->pass_bg, 0, NULL);
    const StrokeInst *s_src = strokes_sorted ? strokes : g->strokes;
    draw_layer(g, rp, 0u, base_q, 0u, base_t, 0u, base_i, s_src, 0u, base_s,
        0u, base_g, base_g + ov_g, base_ig,
        base_max_band, base_mask, base_g_mask,
        base_max_band ? base_g_first : NULL, base_max_band ? base_g_count : NULL,
        (ic_prefix > 0u && base_max_band) ? base_ig_first : NULL,
        (ic_prefix > 0u && base_max_band) ? base_ig_count : NULL);
    draw_layer(g, rp, base_q, ov_q, base_t, ov_t, base_i, ov_i, s_src, base_s, ov_s,
        base_g, ov_g, base_g + ov_g + base_ig, ov_ig,
        ov_max_band, ov_mask, ov_g_mask,
        ov_max_band ? ov_g_first : NULL, ov_max_band ? ov_g_count : NULL,
        (ic_prefix > 0u && ov_max_band) ? ov_ig_first : NULL,
        (ic_prefix > 0u && ov_max_band) ? ov_ig_count : NULL);
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    if (!cb) {
        if (!offscreen) { wgpuTextureViewRelease(view); wgpuTextureRelease(frame_tex); }
        return 0uLL;
    }
    wgpuQueueSubmit(g->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    // Lot 5 runner proof: capture this frame from the swapchain texture (copied before
    // present) when UI_WIN_CAPTURE_PATH armed it.
    if (!offscreen && g->capture_path[0] != 0 && !g->capture_done && g->frame_ix >= g->capture_frame) {
        uint64_t tight = (uint64_t)g->px_w * 4uLL * (uint64_t)g->px_h;
        uint8_t *px = tight <= (uint64_t)SIZE_MAX ? (uint8_t *)malloc((size_t)tight) : NULL;
        if (px && read_pixels_from(g, frame_tex, px, tight) == tight) {
            g->capture_done = save_png_pixels(g, g->capture_path, px, tight);
            fprintf(stderr, "ui wgpu win: windowed capture %s -> %s\n",
                g->capture_done ? "written" : "FAILED", g->capture_path);
        } else {
            free(px);
            fprintf(stderr, "ui wgpu win: windowed capture readback failed\n");
        }
    }
    bool presented = true;
    if (!offscreen) {
        presented = wgpuSurfacePresent(g->surface) == WGPUStatus_Success;
        if (!presented) g->surface_ok = false;
        else g->presents_ok++;
        wgpuTextureViewRelease(view);
        wgpuTextureRelease(frame_tex);
    }
    uint64_t t1 = now_ns();
    wgpuDevicePoll(g->device, g->headless, NULL);
    if (getenv("UI_WIN_PROFILE")) {
        uint64_t profile_done = now_ns();
        fprintf(stderr, "ui profile: configure=%llu us shape=%llu us acquire_present=%llu us poll=%llu us presented=%d offscreen=%d presents_ok=%llu acquire_failures=%llu\n",
            (unsigned long long)((profile_configured - profile_start) / 1000uLL),
            (unsigned long long)((t0 - profile_configured) / 1000uLL),
            (unsigned long long)((t1 - t0) / 1000uLL),
            (unsigned long long)((profile_done - t1) / 1000uLL),
            (int)presented, (int)offscreen,
            (unsigned long long)g->presents_ok, (unsigned long long)g->acquire_failures);
    }
    return present_elapsed_us(presented, t0, t1);
}

// PNG writing without a PNG library: rows filtered Sub (1), wrapped in single-block fixed-Huffman
// deflate (falling back to stored blocks when incompressible), so the bytes need no external zlib.
static uint32_t crc32_of(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static bool write_chunk(FILE *fp, const char *type, const uint8_t *data, uint32_t len) {
    uint8_t head[8];
    put_be32(head, len);
    memcpy(head + 4, type, 4);
    uint32_t crc = crc32_of(crc32_of(0, head + 4, 4), data, len);
    uint8_t tail[4];
    put_be32(tail, crc);
    return fwrite(head, 1, 8, fp) == 8 && (len == 0 || fwrite(data, 1, len, fp) == len) && fwrite(tail, 1, 4, fp) == 4;
}

typedef struct {
    uint8_t *out;
    size_t   cap;
    size_t   len;
    uint32_t bits;
    uint32_t nbits;
    bool     full;
} PngBitW;

static void png_bw_put(PngBitW *bw, uint32_t val, uint32_t n) {
    if (bw->full) return;
    bw->bits |= val << bw->nbits;
    bw->nbits += n;
    while (bw->nbits >= 8u) {
        if (bw->len >= bw->cap) { bw->full = true; bw->nbits = 0u; bw->bits = 0u; return; }
        bw->out[bw->len++] = (uint8_t)bw->bits;
        bw->bits >>= 8u;
        bw->nbits -= 8u;
    }
}

static void png_bw_huff(PngBitW *bw, uint32_t code, uint32_t n) {
    uint32_t rev = 0u;
    for (uint32_t i = 0u; i < n; i++) rev = (rev << 1u) | ((code >> i) & 1u);
    png_bw_put(bw, rev, n);
}

static void png_bw_sym(PngBitW *bw, uint32_t sym) {
    if (sym <= 143u)      png_bw_huff(bw, 0x30u + sym, 8u);
    else if (sym <= 255u) png_bw_huff(bw, 0x190u + (sym - 144u), 9u);
    else if (sym <= 279u) png_bw_huff(bw, sym - 256u, 7u);
    else                  png_bw_huff(bw, 0xC0u + (sym - 280u), 8u);
}

static uint32_t adler32_of(const uint8_t *p, size_t n) {
    uint32_t a = 1u, b = 0u;
    size_t i = 0u;
    while (i < n) {
        size_t chunk = n - i;
        if (chunk > 5552u) chunk = 5552u;
        for (size_t k = 0u; k < chunk; k++) { a += p[i + k]; b += a; }
        a %= 65521u;
        b %= 65521u;
        i += chunk;
    }
    return (b << 16u) | a;
}

// Single-block RFC 1950/1951 fixed-Huffman LZ77 deflate; keeps zero extra shared-library deps
// (no libz/libpng link entry). Returns 0 if cap is reached or hash allocation fails.
static size_t zlib_deflate_fixed(const uint8_t *src, size_t n, uint8_t *out, size_t cap, uint32_t adler) {
    static const uint16_t lbase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t lext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dbase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t dext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    enum { HASH_BITS = 14, HASH_SIZE = 1 << HASH_BITS, HASH_MASK = HASH_SIZE - 1 };
    if (cap < 10u) return 0u;
    uint32_t *ht = calloc((size_t)HASH_SIZE, sizeof(uint32_t));
    if (!ht) return 0u;
    out[0] = 0x78u;
    out[1] = 0x01u;
    PngBitW bw = { .out = out + 2, .cap = cap - 6u };
    png_bw_put(&bw, 3u, 3u); // BFINAL=1, BTYPE=01 (fixed Huffman)
    size_t i = 0u;
    while (i < n && !bw.full) {
        size_t best_len = 0u, best_dist = 0u;
        if (i + 3u <= n) {
            uint32_t h = ((uint32_t)src[i] << 16u) | ((uint32_t)src[i + 1u] << 8u) | src[i + 2u];
            h = (h * 0x1E35A7BDu) >> (32u - HASH_BITS);
            uint32_t prev1 = ht[h & HASH_MASK];
            ht[h & HASH_MASK] = (uint32_t)(i + 1u); // 1-based so 0 marks empty; n <= 0x7FFFFFFF
            if (prev1 > 0u) {
                size_t p = (size_t)(prev1 - 1u);
                size_t dist = i - p;
                if (dist >= 1u && dist <= 32768u &&
                    src[p] == src[i] && src[p + 1u] == src[i + 1u] && src[p + 2u] == src[i + 2u]) {
                    size_t lim = n - i;
                    if (lim > 258u) lim = 258u;
                    size_t ml = 3u;
                    while (ml < lim && src[p + ml] == src[i + ml]) ml++;
                    best_len = ml;
                    best_dist = dist;
                }
            }
        }
        if (best_len >= 3u) {
            uint32_t li = 0u;
            while (li < 28u && best_len >= (size_t)lbase[li + 1u]) li++;
            png_bw_sym(&bw, 257u + li);
            if (lext[li]) png_bw_put(&bw, (uint32_t)(best_len - lbase[li]), lext[li]);
            uint32_t di = 0u;
            while (di < 29u && best_dist >= (size_t)dbase[di + 1u]) di++;
            png_bw_huff(&bw, di, 5u);
            if (dext[di]) png_bw_put(&bw, (uint32_t)(best_dist - dbase[di]), dext[di]);
            i += best_len;
        } else {
            png_bw_sym(&bw, src[i++]);
        }
    }
    free(ht);
    png_bw_sym(&bw, 256u);
    if (bw.nbits > 0u) png_bw_put(&bw, 0u, 8u - bw.nbits);
    if (bw.full) return 0u;
    size_t total = 2u + bw.len;
    put_be32(out + total, adler);
    return total + 4u;
}

static bool write_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!path || !rgba || w == 0u || h == 0u || (size_t)w > (SIZE_MAX - 1u) / 4u) return false;
    size_t bpr = (size_t)w * 4u;
    size_t row = bpr + 1u;
    if ((size_t)h > SIZE_MAX / row) return false;
    size_t raw_len = row * (size_t)h;
    if (raw_len > 0x7FFFFFFFu) return false;
    size_t blocks = (raw_len + 65534u) / 65535u;
    size_t z_cap = 2u + raw_len + blocks * 5u + 4u;
    if (z_cap > 0x7FFFFFFFu) return false;
    uint8_t *raw = malloc(raw_len);
    uint8_t *z = malloc(z_cap);
    if (!raw || !z) { free(raw); free(z); return false; }
    // PNG Sub filter (1): turns flat UI fills and horizontal gradients into zero runs.
    for (uint32_t y = 0u; y < h; y++) {
        uint8_t *dst = raw + (size_t)y * row;
        const uint8_t *src = rgba + (size_t)y * bpr;
        dst[0] = 1u;
        for (size_t x = 0u; x < bpr; x++) {
            dst[1u + x] = (uint8_t)(src[x] - (x >= 4u ? src[x - 4u] : 0u));
        }
    }
    uint32_t adler = adler32_of(raw, raw_len);
    size_t o = zlib_deflate_fixed(raw, raw_len, z, z_cap, adler);
    if (o == 0u) {
        z[0] = 0x78u;
        z[1] = 0x01u;
        o = 2u;
        size_t left = raw_len, pos = 0u;
        while (left > 0u) {
            uint16_t n = (uint16_t)(left > 65535u ? 65535u : left);
            z[o++] = left <= 65535u ? 1u : 0u;
            uint16_t nn = (uint16_t)~n;
            z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8u);
            z[o++] = (uint8_t)nn; z[o++] = (uint8_t)(nn >> 8u);
            memcpy(z + o, raw + pos, n);
            o += n;
            pos += n;
            left -= n;
        }
        put_be32(z + o, adler);
        o += 4u;
    }
    free(raw);
    FILE *fp = fopen(path, "wb");
    bool ok = fp != NULL;
    if (ok) {
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
        uint8_t ihdr[13];
        put_be32(ihdr, w);
        put_be32(ihdr + 4, h);
        ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
        static const uint8_t srgb_intent[1] = { 0 }; // Perceptual sRGB
        ok = fwrite(sig, 1, 8, fp) == 8 && write_chunk(fp, "IHDR", ihdr, 13) &&
             write_chunk(fp, "sRGB", srgb_intent, 1) &&
             write_chunk(fp, "IDAT", z, (uint32_t)o) && write_chunk(fp, "IEND", NULL, 0);
        ok = fclose(fp) == 0 && ok;
    }
    free(z);
    return ok;
}


// Copies the pixels of src_tex (the offscreen target, or a swapchain texture captured
// before present) into tight BGRA rows. A zero-capacity call is a dimension query.
static uint64_t read_pixels_from(UiGpu *g, WGPUTexture src_tex, uint8_t *dst, uint64_t dst_cap) {
    if (!g || g->px_w == 0u || g->px_h == 0u) return 0uLL;
    if (dst_cap == 0uLL) {
        return ((uint64_t)g->px_w << 32) | (uint64_t)g->px_h;
    }
    if (!src_tex || !dst) return 0uLL;
    uint64_t tight_bpr = (uint64_t)g->px_w * 4uLL;
    if ((uint64_t)g->px_h > UINT64_MAX / tight_bpr) return 0uLL;
    uint64_t tight_total = tight_bpr * (uint64_t)g->px_h;
    if (dst_cap < tight_total || tight_total > (uint64_t)SIZE_MAX) return 0uLL;

    uint32_t bpr = ((g->px_w * 4u + 255u) / 256u) * 256u;
    uint64_t stage_total = (uint64_t)bpr * (uint64_t)g->px_h;
    if (stage_total > (uint64_t)SIZE_MAX) return 0uLL;
    if (!g->readback_buf || g->readback_cap < stage_total) {
        drop_readback_buf(g);
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
        bd.size = stage_total;
        g->readback_buf = wgpuDeviceCreateBuffer(g->device, &bd);
        if (!g->readback_buf) return 0uLL;
        g->readback_cap = stage_total;
    }

    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g->device, NULL);
    if (!enc) { drop_readback_buf(g); return 0uLL; }
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = src_tex;
    WGPUTexelCopyBufferInfo cpy = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    cpy.buffer = g->readback_buf;
    cpy.layout.bytesPerRow = bpr;
    cpy.layout.rowsPerImage = g->px_h;
    WGPUExtent3D ext = { g->px_w, g->px_h, 1 };
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &cpy, &ext);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    if (!cb) { drop_readback_buf(g); return 0uLL; }
    wgpuQueueSubmit(g->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);

    MapWait *mw = calloc(1, sizeof(*mw));
    if (!mw) { drop_readback_buf(g); return 0uLL; }
    atomic_init(&mw->refs, 2u);
    atomic_init(&mw->done, false);
    mw->buf = g->readback_buf;
    WGPUBufferMapCallbackInfo mci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mci.mode = WGPUCallbackMode_AllowSpontaneous;
    mci.callback = on_map;
    mci.userdata1 = mw;
    wgpuBufferMapAsync(g->readback_buf, WGPUMapMode_Read, 0, (size_t)stage_total, mci);
    wgpuDevicePoll(g->device, true, NULL);
    for (int i = 0; i < 64 && !atomic_load_explicit(&mw->done, memory_order_acquire); i++) {
        wgpuInstanceProcessEvents(g->instance);
        if (!atomic_load_explicit(&mw->done, memory_order_acquire)) {
            wgpuDevicePoll(g->device, true, NULL);
        }
    }
    if (!atomic_load_explicit(&mw->done, memory_order_acquire)) {
        // Timed out with map still pending: detach readback_buf into mw so the late callback
        // unmaps (if mapped) and releases it safely without UAF or poisoning future readbacks.
        g->readback_buf = NULL;
        g->readback_cap = 0uLL;
        map_wait_release(mw);
        return 0uLL;
    }
    WGPUMapAsyncStatus map_st = mw->status;
    mw->buf = NULL; // caller retains ownership of g->readback_buf
    map_wait_release(mw);
    if (map_st != WGPUMapAsyncStatus_Success) {
        drop_readback_buf(g);
        return 0uLL;
    }

    const uint8_t *mapped = wgpuBufferGetConstMappedRange(g->readback_buf, 0, (size_t)stage_total);
    if (!mapped) {
        wgpuBufferUnmap(g->readback_buf);
        drop_readback_buf(g);
        return 0uLL;
    }

    bool bgra = g->view_fmt == WGPUTextureFormat_BGRA8UnormSrgb || g->view_fmt == WGPUTextureFormat_BGRA8Unorm;
    if (bgra && (uint64_t)bpr == tight_bpr) {
        memcpy(dst, mapped, (size_t)tight_total);
    } else if (bgra) {
        for (uint32_t y = 0; y < g->px_h; y++) {
            memcpy(dst + (size_t)y * (size_t)tight_bpr, mapped + (size_t)y * bpr, (size_t)tight_bpr);
        }
    } else {
        for (uint32_t y = 0; y < g->px_h; y++) {
            const uint8_t *srow = mapped + (size_t)y * bpr;
            uint8_t *drow = dst + (size_t)y * (size_t)tight_bpr;
            for (uint32_t x = 0; x < g->px_w; x++) {
                const uint8_t *sp = srow + (size_t)x * 4u;
                uint8_t *dp = drow + (size_t)x * 4u;
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = sp[3];
            }
        }
    }
    wgpuBufferUnmap(g->readback_buf);
    return tight_total;
}


// Un-premultiplies tight BGRA rows in linear space and writes them as a straight
// gamma-sRGB RGBA8 PNG. Takes ownership of px (frees it).
static bool save_png_pixels(UiGpu *g, const char *path, uint8_t *px, uint64_t total) {
    // ui_gpu_read_pixels returns tight BGRA linear-premultiplied texels (sRGB-encoded when view_fmt
    // is *_sRGB, or raw linear when unorm). Un-premultiply in linear space and encode to straight
    // gamma-sRGB RGBA8 so translucent pixels are neither darkened nor blown out.
    bool is_srgb = g->view_fmt == WGPUTextureFormat_BGRA8UnormSrgb ||
                   g->view_fmt == WGPUTextureFormat_RGBA8UnormSrgb;
    for (size_t i = 0; i < (size_t)total; i += 4u) {
        uint8_t bl = px[i + 0u];
        uint8_t gr = px[i + 1u];
        uint8_t r  = px[i + 2u];
        uint8_t al = px[i + 3u];
        if (al == 0u) {
            px[i + 0u] = 0u; px[i + 1u] = 0u; px[i + 2u] = 0u; px[i + 3u] = 0u;
        } else if (al == 255u && is_srgb) {
            px[i + 0u] = r; px[i + 1u] = gr; px[i + 2u] = bl; px[i + 3u] = 255u;
        } else {
            float af = (float)al / 255.0f;
            float rl = is_srgb ? srgb_to_lin(r)  : ((float)r  / 255.0f);
            float gl = is_srgb ? srgb_to_lin(gr) : ((float)gr / 255.0f);
            float bll = is_srgb ? srgb_to_lin(bl) : ((float)bl / 255.0f);
            px[i + 0u] = lin_to_srgb_u8(rl / af);
            px[i + 1u] = lin_to_srgb_u8(gl / af);
            px[i + 2u] = lin_to_srgb_u8(bll / af);
            px[i + 3u] = al;
        }
    }
    bool ok = write_png(path, px, g->px_w, g->px_h);
    free(px);
    return ok;
}

uint64_t ui_gpu_read_pixels(UiGpu *g, uint8_t *dst, uint64_t dst_cap) {
    if (!g) return 0uLL;
    if (dst_cap == 0uLL) {
        // Dimension query, valid on windowed swapchains too (Window.pixel_size).
        if (g->px_w == 0u || g->px_h == 0u) return 0uLL;
        return ((uint64_t)g->px_w << 32) | (uint64_t)g->px_h;
    }
    // The pixel copy reads the offscreen target, which UI_PRESENT_OFFSCREEN frames
    // (and every headless frame) draw into.
    return read_pixels_from(g, g->target_tex, dst, dst_cap);
}

bool ui_gpu_save_png(UiGpu *g, const char *path) {
    if (!g || !g->target_tex || !path || g->px_w == 0u || g->px_h == 0u) return false;
    uint64_t tight_bpr = (uint64_t)g->px_w * 4uLL;
    if ((uint64_t)g->px_h > UINT64_MAX / tight_bpr) return false;
    uint64_t total = tight_bpr * (uint64_t)g->px_h;
    if (total > (uint64_t)SIZE_MAX) return false;
    uint8_t *px = malloc((size_t)total);
    if (!px) return false;
    if (read_pixels_from(g, g->target_tex, px, total) != total) {
        free(px);
        return false;
    }
    return save_png_pixels(g, path, px, total);
}
