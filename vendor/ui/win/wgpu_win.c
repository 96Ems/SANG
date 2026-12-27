// Owned wgpu-native (D3D12) GPU host for ui on Windows (pkg/ui/win/wgpu_win.c).
//
// Milestone lot 4 (branch windows): headless offscreen target plus the generic
// app pre-pass hook (blood_linux_pre_next, armed by sang/gpu_renderer.c in
// sang_gpu_attach), so the sang GPU module renders its 3D pass through the
// D3D12 backend of wgpu-native exactly like the Linux host
// (vendor/ui/linux/wgpu_linux.c) does through Vulkan. While a pre-pass is
// armed the UI pass loads the target instead of clearing it, so the app pass
// stays visible under the UI.
//
// Not yet implemented (lot 5), and failing loudly rather than silently:
// - windowed surfaces (UI_WIN_SURFACE_HWND / UI_WIN_SURFACE_DCOMP): create
//   returns NULL with a stderr message, so opening a window is refused;
// - UI primitive drawing (quads, tris, glyphs, strokes, images): a frame that
//   submits any primitive is refused with a stderr message and no submit, so
//   a capture can never silently miss its UI.
//
// The device request mirrors wgpu_linux.c: same conditional features
// (TimestampQuery + TimestampQueryInsideEncoders, RG11B10UfloatRenderable for
// the sang HDR target), same BGRA8UnormSrgb offscreen target, same 256-byte
// row-pitch readback, and the same bundled PNG encoder (copied verbatim from
// wgpu_linux.c below) so Linux and Windows captures are byte-comparable.
#include "ui_win.h"

#include <windows.h>

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>

// Same cap as wgpu_linux.c (MAX_IMAGE_DIM).
#define WIN_WGPU_MAX_IMAGE_DIM 16384u

struct UiGpu {
    UiWinPrePass      pre_next;
    void             *pre_ctx;
    WGPUInstance      instance;
    WGPUAdapter       adapter;
    WGPUDevice        device;
    WGPUQueue         queue;
    WGPUTexture       target_tex;
    WGPUTextureView   target_view;
    WGPUBuffer        readback_buf;
    uint64_t          readback_cap;
    UiText           *text;
    uint32_t          width_pt;
    uint32_t          height_pt;
    float             scale;
    uint32_t          px_w;
    uint32_t          px_h;
    WGPUTextureFormat view_fmt;
    bool              headless;
    bool              is_warp;
    uint32_t          icon_run_prefix;
    uint64_t          swapchain_gen;
};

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

static void log_line(const char *msg) {
    fputs(msg, stderr);
    fputc(10, stderr);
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
static WGPUAdapter request_adapter(WGPUInstance instance, bool force_fallback) {
    WGPURequestAdapterOptions aopts = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    aopts.backendType = WGPUBackendType_D3D12;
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
    WGPUFeatureName features[3];
    size_t feature_count = 0;
    if (wgpuAdapterHasFeature(adapter, WGPUFeatureName_TimestampQuery) &&
        wgpuAdapterHasFeature(adapter, (WGPUFeatureName)WGPUNativeFeature_TimestampQueryInsideEncoders)) {
        features[feature_count++] = WGPUFeatureName_TimestampQuery;
        features[feature_count++] = (WGPUFeatureName)WGPUNativeFeature_TimestampQueryInsideEncoders;
    }
    if (wgpuAdapterHasFeature(adapter, WGPUFeatureName_RG11B10UfloatRenderable)) {
        features[feature_count++] = WGPUFeatureName_RG11B10UfloatRenderable;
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

// Sizes the offscreen target to the window in pixels (headless only in this
// milestone). Same descriptor as wgpu_linux.c.
static bool configure_targets(UiGpu *g) {
    float fw = roundf((float)g->width_pt * g->scale), fh = roundf((float)g->height_pt * g->scale);
    uint32_t pw = !(fw >= 1.0f) ? 1u : (fw > (float)WIN_WGPU_MAX_IMAGE_DIM ? WIN_WGPU_MAX_IMAGE_DIM : (uint32_t)fw);
    uint32_t ph = !(fh >= 1.0f) ? 1u : (fh > (float)WIN_WGPU_MAX_IMAGE_DIM ? WIN_WGPU_MAX_IMAGE_DIM : (uint32_t)fh);
    if (g->target_tex && g->px_w == pw && g->px_h == ph) return true;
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
    g->px_w = pw;
    g->px_h = ph;
    return g->target_view != NULL;
}

UiGpu *ui_gpu_create(const UiWinSurface *surf, uint32_t width_pt, uint32_t height_pt, float scale) {
    if (!surf || surf->kind != UI_WIN_SURFACE_HEADLESS) {
        fprintf(stderr, "ui wgpu win: windowed surfaces (HWND/DirectComposition) are not implemented yet (lot 5); refusing create (kind=%d)", surf ? (int)surf->kind : -1);
        fputc(10, stderr);
        return NULL;
    }
    UiGpu *g = calloc(1, sizeof(UiGpu));
    if (!g) return NULL;
    g->width_pt = width_pt > 0 ? width_pt : 1u;
    g->height_pt = height_pt > 0 ? height_pt : 1u;
    g->scale = (isfinite(scale) && scale >= 0.25f) ? scale : 1.0f;
    g->headless = true;
    g->view_fmt = WGPUTextureFormat_BGRA8UnormSrgb;

    WGPUInstanceDescriptor idesc = WGPU_INSTANCE_DESCRIPTOR_INIT;
    g->instance = wgpuCreateInstance(&idesc);
    if (!g->instance) { free(g); return NULL; }

    g->adapter = request_adapter(g->instance, surf->prefer_warp);
    if (!g->adapter && !surf->prefer_warp) {
        // No hardware adapter: fall back to the WARP software rasterizer so
        // headless captures still work on GPU-less machines (CI runners).
        g->adapter = request_adapter(g->instance, true);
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
    g->text = ui_text_create(g->scale);
    if (!g->queue || !g->text || !configure_targets(g)) {
        log_line("ui wgpu win: incomplete device setup (queue, text or offscreen target missing)");
        ui_gpu_destroy(g);
        return NULL;
    }
    return g;
}

void ui_gpu_destroy(UiGpu *g) {
    if (!g) return;
    // Let every submitted frame finish before its resources go away.
    if (g->device) wgpuDevicePoll(g->device, true, NULL);
    ui_text_destroy(g->text);
    if (g->readback_buf) wgpuBufferRelease(g->readback_buf);
    if (g->target_view) wgpuTextureViewRelease(g->target_view);
    if (g->target_tex) wgpuTextureRelease(g->target_tex);
    if (g->queue) wgpuQueueRelease(g->queue);
    if (g->device) wgpuDeviceRelease(g->device);
    if (g->adapter) wgpuAdapterRelease(g->adapter);
    if (g->instance) wgpuInstanceRelease(g->instance);
    free(g);
}

bool ui_gpu_resize(UiGpu *g, uint32_t width_pt, uint32_t height_pt, float scale) {
    if (!g) return false;
    uint32_t next_w = width_pt > 0 ? width_pt : g->width_pt;
    uint32_t next_h = height_pt > 0 ? height_pt : g->height_pt;
    float next_sc = (isfinite(scale) && scale >= 0.25f) ? scale : g->scale;
    if (next_w == g->width_pt && next_h == g->height_pt && next_sc == g->scale && g->target_view) return true;
    g->width_pt = next_w;
    g->height_pt = next_h;
    if (next_sc != g->scale) {
        g->scale = next_sc;
        ui_text_set_scale(g->text, next_sc);
    }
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
// disarms. Headless only in this milestone.
bool ui_gpu_pre_next(UiGpu *g, UiWinPrePass fn, void *ctx) {
    if (!g) return false;
    g->pre_next = fn;
    g->pre_ctx = fn ? ctx : NULL;
    return true;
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
    uint64_t t0 = now_ns();
    (void)quads; (void)tris; (void)runs; (void)text_bytes; (void)text_len;
    (void)strokes; (void)images; (void)clips; (void)clip_count; (void)flags;
    if (!g || !g->device || !configure_targets(g)) return 0uLL;
    ui_text_begin_frame(g->text);
    // UI primitive drawing lands in lot 5. Refuse loudly instead of submitting
    // a frame that would silently miss its UI.
    bool has_primitives = quad_count > 0u || tri_count > 0u || run_count > 0u
        || stroke_count > 0u || image_count > 0u
        || (isfinite(sidebar_w_pt) && sidebar_w_pt > 0.0f);
    if (has_primitives) {
        fprintf(stderr, "ui wgpu win: UI primitive drawing is not implemented yet (lot 5); refusing frame (quads=%u tris=%u runs=%u strokes=%u images=%u sidebar_pt=%f)",
            quad_count, tri_count, run_count, stroke_count, image_count, (double)sidebar_w_pt);
        fputc(10, stderr);
        return 0uLL;
    }
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g->device, NULL);
    if (!enc) return 0uLL;
    // Armed app pre-pass (e.g. the sang 3D scene): encodes first on the same
    // device/encoder/target view, all borrowed for the call only, on the
    // presenting thread. Any pipeline the hook builds must target view_fmt
    // (passed as target_format). Same contract as wgpu_linux.c.
    if (g->pre_next) {
        UiWinPrePass fn = g->pre_next;
        void *ctx = g->pre_ctx;
        fn(ctx, g->device, enc, g->target_view, g->px_w, g->px_h, (uint32_t)g->view_fmt);
    }
    // The UI pass loads the target while a pre-pass is armed (the app pass
    // stays visible under the UI) and clears to the theme background otherwise.
    // No primitives are drawn in this milestone, so the pass only loads/clears.
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = g->target_view;
    ca.loadOp = g->pre_next ? WGPULoadOp_Load : WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = (WGPUColor){ srgb_to_lin(22), srgb_to_lin(22), srgb_to_lin(24), 1.0 };
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1u;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) { wgpuCommandEncoderRelease(enc); return 0uLL; }
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    if (!cb) return 0uLL;
    wgpuQueueSubmit(g->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    uint64_t t1 = now_ns();
    wgpuDevicePoll(g->device, true, NULL);
    return (t1 - t0) / 1000uLL;
}

bool ui_gpu_register_face(UiGpu *g, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight) {
    if (!g) return false;
    return ui_text_register_face(g->text, face, spec, spec_len, weight);
}

UiText *ui_gpu_text(UiGpu *g) {
    return g ? g->text : NULL;
}

// Image upload lands with UI primitive drawing (lot 5): without pipelines an
// uploaded image could not be drawn anyway. Warn once, fail honestly.
uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {
    static bool warned = false;
    (void)g; (void)image; (void)rgba; (void)len; (void)w; (void)h;
    if (!warned) { warned = true; log_line("ui wgpu win: ui_gpu_upload_image is not implemented yet (lot 5)"); }
    return 0u;
}

void ui_gpu_release_image(UiGpu *g, uint32_t image) {
    (void)g; (void)image;
}

bool ui_gpu_upload_external_pixels(UiGpu *g, uint32_t slot, const uint8_t *pixels, uint64_t pixels_len, uint32_t w, uint32_t h, uint32_t row_bytes, uint32_t order) {
    static bool warned = false;
    (void)g; (void)slot; (void)pixels; (void)pixels_len; (void)w; (void)h; (void)row_bytes; (void)order;
    if (!warned) { warned = true; log_line("ui wgpu win: ui_gpu_upload_external_pixels is not implemented yet (lot 5)"); }
    return false;
}

bool ui_gpu_clear_external_texture(UiGpu *g, uint32_t slot) {
    static bool warned = false;
    (void)g; (void)slot;
    if (!warned) { warned = true; log_line("ui wgpu win: ui_gpu_clear_external_texture is not implemented yet (lot 5)"); }
    return false;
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
    // wgpu reports uncaptured errors through on_error (stderr) instead of an
    // info queue; there is no counter to drain in this milestone.
    (void)g;
    return 0uLL;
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
uint64_t ui_gpu_read_pixels(UiGpu *g, uint8_t *dst, uint64_t dst_cap) {
    // A zero-capacity call is a dimension query, not a readback. Only the
    // actual pixel copy is restricted to the offscreen target (headless only
    // in this milestone).
    if (!g || g->px_w == 0 || g->px_h == 0) return 0uLL;
    if (dst_cap == 0uLL) {
        return ((uint64_t)g->px_w << 32) | (uint64_t)g->px_h;
    }
    if (!g->headless || !g->target_tex || !dst) return 0uLL;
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
    src.texture = g->target_tex;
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
        // Timed out with map still pending: detach readback_buf into mw so the
        // late callback unmaps (if mapped) and releases it safely without UAF
        // or poisoning future readbacks.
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

bool ui_gpu_save_png(UiGpu *g, const char *path) {
    if (!g || !g->headless || !g->target_tex || !path || g->px_w == 0 || g->px_h == 0) return false;
    uint64_t tight_bpr = (uint64_t)g->px_w * 4uLL;
    if ((uint64_t)g->px_h > UINT64_MAX / tight_bpr) return false;
    uint64_t total = tight_bpr * (uint64_t)g->px_h;
    if (total > (uint64_t)SIZE_MAX) return false;
    uint8_t *px = malloc((size_t)total);
    if (!px) return false;
    if (ui_gpu_read_pixels(g, px, total) != total) {
        free(px);
        return false;
    }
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
