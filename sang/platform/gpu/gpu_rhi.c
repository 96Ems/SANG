// GPU execution layer (wgpu-native) for the renderer written in Blood.
//
// This file knows nothing about rendering: no pass, material, light or shader
// lives here. It does three things, and gpu_host.blood declares all of them:
//
//   1. Host arrays. Blood has no global state, so what must survive between two
//      calls (settings, submitted instances, model data) sits in numbered byte
//      arrays. Blood defines the layout of every item.
//   2. GPU objects behind u32 handles. A handle belongs to the scope that was
//      current at its creation, and a scope is released as a whole.
//   3. Execution of a command stream: one flat u32 list per frame, built in Blood.
//
// Each frame the window host calls the pre-pass hook, which calls the Blood
// export sang_gpu_frame. Without the WebGPU headers the arrays still work and
// every creation returns 0, which the renderer reports as a GPU init error.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

// LoadLibraryA/FreeLibrary on Windows, declared here like the pre-pass ABI
// above: C packages cannot include headers outside their directory.
#ifdef _WIN32
typedef void *HMODULE;
extern HMODULE LoadLibraryA(const char *name);
extern int FreeLibrary(HMODULE module);
#endif
// Window pre-pass hook contract (gpu_window.h in sang.platform.window). C
// packages cannot include headers outside their directory, so the ABI is
// declared here: the platform links both C objects together.
typedef void (*SangPrePassFn)(void *ctx, void *device, void *encoder, void *target_view,
                              uint32_t width, uint32_t height, uint32_t target_format);
extern uint64_t sang_window_pre_pass(uint64_t host, SangPrePassFn fn);

#if defined(__has_include)
#  if __has_include(<webgpu/webgpu.h>) && __has_include(<webgpu/wgpu.h>)
#    define SANG_GPU_HAS_WGPU 1
#    include <webgpu/webgpu.h>
#    include <webgpu/wgpu.h>
#  endif
#endif
#ifndef SANG_GPU_HAS_WGPU
#  define SANG_GPU_HAS_WGPU 0
#endif

// ---- window host -------------------------------------------------------------

// Blood export (gpu_frame.blood). The two slices are host arrays 1 and 2.
extern void sang_gpu_frame(uint32_t width, uint32_t height, uint32_t target_format,
                           const void *instances, size_t instance_count,
                           const void *palettes, size_t palette_count);

// ---- host arrays -------------------------------------------------------------

#define ARRAY_INSTANCES 1u
#define ARRAY_PALETTES 2u
#define ARRAY_RESERVED 64u

typedef struct {
	uint8_t *data;
	uint64_t count, capacity; // in items
	uint64_t item;            // bytes per item, fixed by the first push
	int used;
} HostArray;

static HostArray *g_arrays;
static uint32_t g_array_count;

static HostArray *array_at(uint32_t id) {
	if (id >= g_array_count) {
		if (id >= ARRAY_RESERVED) return NULL;
		g_arrays = (HostArray *)calloc(ARRAY_RESERVED, sizeof(HostArray));
		if (!g_arrays) abort();
		g_array_count = ARRAY_RESERVED;
	}
	return &g_arrays[id];
}

// Returns the id of an empty array, or 0 when memory runs out.
uint32_t sang_gpu_array_new(void) {
	(void)array_at(0u);
	for (uint32_t i = ARRAY_RESERVED; i < g_array_count; i++) {
		if (!g_arrays[i].used) {
			g_arrays[i].used = 1;
			return i;
		}
	}
	const uint32_t id = g_array_count, count = id * 2u;
	HostArray *next = (HostArray *)realloc(g_arrays, count * sizeof(HostArray));
	if (!next) return 0u;
	memset(next + id, 0, (count - id) * sizeof(HostArray));
	g_arrays = next;
	g_array_count = count;
	g_arrays[id].used = 1;
	return id;
}

// Gives the memory back. A reserved id stays valid and becomes empty.
void sang_gpu_array_free(uint32_t id) {
	HostArray *a = array_at(id);
	if (!a) return;
	free(a->data);
	memset(a, 0, sizeof(*a));
}

// Host arrays in use (allocated by array_new, not yet freed): the leak counter.
uint64_t sang_gpu_array_live(void) {
	uint64_t live = 0u;
	for (uint32_t i = ARRAY_RESERVED; i < g_array_count; i++) live += g_arrays[i].used ? 1u : 0u;
	return live;
}

void sang_gpu_array_clear(uint32_t id) {
	HostArray *a = array_at(id);
	if (a) a->count = 0u;
}

uint64_t sang_gpu_array_count(uint32_t id) {
	const HostArray *a = array_at(id);
	return a ? a->count : 0u;
}

uint64_t sang_gpu_array_push(uint32_t id, uint64_t item, const void *src, size_t count) {
	HostArray *a = array_at(id);
	if (!a || item == 0u || (a->item != 0u && a->item != item)) return 0u;
	if (count == 0u) return 1u;
	if (a->count + count > a->capacity) {
		uint64_t capacity = a->capacity ? a->capacity : (count < 16u ? 16u : count);
		while (capacity < a->count + count) capacity *= 2u;
		uint8_t *next = (uint8_t *)realloc(a->data, (size_t)(capacity * item));
		if (!next) return 0u;
		a->data = next;
		a->capacity = capacity;
	}
	a->item = item;
	memcpy(a->data + a->count * item, src, count * (size_t)item);
	a->count += count;
	return 1u;
}

// Replaces the whole content.
uint64_t sang_gpu_array_set(uint32_t id, uint64_t item, const void *src, size_t count) {
	sang_gpu_array_clear(id);
	return sang_gpu_array_push(id, item, src, count);
}

// Copies items out and returns how many; leaves the rest of `out` untouched.
uint64_t sang_gpu_array_read(uint32_t id, uint64_t item, uint64_t first, void *out, size_t count) {
	const HostArray *a = array_at(id);
	if (!a || a->item != item || first >= a->count) return 0u;
	if (count > a->count - first) count = (size_t)(a->count - first);
	memcpy(out, a->data + first * item, count * (size_t)item);
	return count;
}

// Overwrites existing items and returns how many were in range.
uint64_t sang_gpu_array_write(uint32_t id, uint64_t item, uint64_t first, const void *src, size_t count) {
	HostArray *a = array_at(id);
	if (!a || a->item != item || first >= a->count) return 0u;
	if (count > a->count - first) count = (size_t)(a->count - first);
	memcpy(a->data + first * item, src, count * (size_t)item);
	return count;
}

// Seconds, to measure an operation from end to end.
double sang_gpu_clock(void) {
	struct timespec t;
	return timespec_get(&t, TIME_UTC) ? (double)t.tv_sec + (double)t.tv_nsec / 1e9 : 0.0;
}

// ---- descriptors shared with gpu_host.blood ----------------------------------

typedef struct {
	uint32_t epoch;          // changes with the device; 0 without one
	uint32_t rg11b10;        // RG11B10Ufloat can be a render target
	uint32_t timestamps;     // timestamps can be written between passes
	float timestamp_period;  // nanoseconds per tick
	uint32_t target_bgra;    // the target stores blue first
	uint32_t texture_compression_bc; // BC1-7 texture formats are available
} DeviceInfo;

typedef struct { uint32_t width, height, layers, levels, format, usage; } TextureDesc;

typedef struct { uint32_t mag, min, mip, wrap_u, wrap_v, wrap_w, compare, base_level_only; } SamplerDesc;

typedef struct {
	uint32_t layout, shader;
	uint32_t cull_back;
	uint32_t depth;           // 0 none, 1 less + write, 2 greater, 3 less-equal, read only
	uint32_t target_count;
	uint32_t formats[4];
	uint32_t blends[4];       // 4 bits each: color src, color dst, alpha src, alpha dst
	uint32_t write_masks[4];  // 0 or 1
	uint32_t vertex_stride;
	uint32_t attribute_count;
	uint32_t attribute_formats[4];
	uint32_t attribute_offsets[4];
} PipelineDesc;

#if SANG_GPU_HAS_WGPU

// ---- objects -----------------------------------------------------------------

enum { K_FREE, K_BUFFER, K_TEXTURE, K_VIEW, K_SAMPLER, K_SHADER, K_BIND_LAYOUT, K_PIPELINE_LAYOUT,
       K_RENDER_PIPELINE, K_COMPUTE_PIPELINE, K_BIND_GROUP, K_QUERY_SET };

#define TARGET_INDEX 1u         // the view given by the window host, never released here
#define SCOPE_RETIRED 0xFFFFFFFFu

typedef struct { void *object; uint32_t kind, scope; uint64_t bytes; } Object;

// Bytes of the live buffers and textures, from their descriptors (see add_sized).

static struct {
	WGPUDevice device;
	WGPUQueue queue;
	WGPUCommandEncoder encoder; // valid only inside the hook
	DeviceInfo info;
	uint32_t epochs;
	Object *objects;
	uint32_t object_count, object_capacity;
	uint32_t scope;
	int retired;
	uint64_t host;
	uint64_t live_bytes;
} g;

static void release_object(Object *o) {
	switch (o->kind) {
		case K_BUFFER: g.live_bytes -= o->bytes; wgpuBufferRelease((WGPUBuffer)o->object); break;
		case K_TEXTURE: g.live_bytes -= o->bytes; wgpuTextureRelease((WGPUTexture)o->object); break;
		case K_VIEW: wgpuTextureViewRelease((WGPUTextureView)o->object); break;
		case K_SAMPLER: wgpuSamplerRelease((WGPUSampler)o->object); break;
		case K_SHADER: wgpuShaderModuleRelease((WGPUShaderModule)o->object); break;
		case K_BIND_LAYOUT: wgpuBindGroupLayoutRelease((WGPUBindGroupLayout)o->object); break;
		case K_PIPELINE_LAYOUT: wgpuPipelineLayoutRelease((WGPUPipelineLayout)o->object); break;
		case K_RENDER_PIPELINE: wgpuRenderPipelineRelease((WGPURenderPipeline)o->object); break;
		case K_COMPUTE_PIPELINE: wgpuComputePipelineRelease((WGPUComputePipeline)o->object); break;
		case K_BIND_GROUP: wgpuBindGroupRelease((WGPUBindGroup)o->object); break;
		case K_QUERY_SET: wgpuQuerySetRelease((WGPUQuerySet)o->object); break;
		default: break;
	}
	memset(o, 0, sizeof(*o));
}

static uint32_t add_object(uint32_t kind, void *object);

// Stores a buffer or texture with its size in bytes, counted in g.live_bytes until released.
static uint32_t add_sized(uint32_t kind, void *object, uint64_t bytes) {
	const uint32_t handle = add_object(kind, object);
	if (handle) {
		g.objects[handle & 0xFFFFFFu].bytes = bytes; // the handle carries the kind in its top byte
		g.live_bytes += bytes;
	}
	return handle;
}

static uint32_t add_object(uint32_t kind, void *object) {
	if (!object) return 0u;
	uint32_t i = TARGET_INDEX + 1u;
	while (i < g.object_count && g.objects[i].kind != K_FREE) i++;
	if (i >= g.object_capacity) {
		const uint32_t capacity = g.object_capacity ? g.object_capacity * 2u : 512u;
		Object *next = (Object *)realloc(g.objects, capacity * sizeof(Object));
		if (!next) {
			Object lost = { object, kind, 0u };
			release_object(&lost);
			return 0u;
		}
		memset(next + g.object_capacity, 0, (capacity - g.object_capacity) * sizeof(Object));
		g.objects = next;
		g.object_capacity = capacity;
	}
	if (i >= g.object_count) g.object_count = i + 1u;
	g.objects[i] = (Object){ object, kind, g.scope };
	return kind << 24u | i;
}

static void *get(uint32_t kind, uint32_t handle) {
	const uint32_t i = handle & 0xFFFFFFu;
	return handle >> 24u == kind && i < g.object_count && g.objects[i].kind == kind ? g.objects[i].object : NULL;
}

// Releases what the scope holds, then attributes the next objects to it. The
// command stream of the frame may still name an object of the old content, so
// objects stay alive until the stream has been executed.
void sang_gpu_scope(uint32_t scope) {
	for (uint32_t i = TARGET_INDEX + 1u; i < g.object_count; i++) {
		if (g.objects[i].kind == K_FREE || g.objects[i].scope != scope) continue;
		g.objects[i].scope = SCOPE_RETIRED;
		g.retired = 1;
	}
	g.scope = scope;
}

static void release_retired(void) {
	if (!g.retired) return;
	g.retired = 0;
	for (uint32_t i = TARGET_INDEX + 1u; i < g.object_count; i++) {
		if (g.objects[i].kind != K_FREE && g.objects[i].scope == SCOPE_RETIRED) release_object(&g.objects[i]);
	}
}

// Native GPU objects alive (buffers, textures, views, pipelines...): the leak
// counter of the device side. The target view slot is not an object of a scope.
uint64_t sang_gpu_object_live(void) {
	uint64_t live = 0u;
	for (uint32_t i = TARGET_INDEX + 1u; i < g.object_count; i++) live += g.objects[i].kind != K_FREE ? 1u : 0u;
	return live;
}

void sang_gpu_release_all(void) {
	for (uint32_t i = TARGET_INDEX + 1u; i < g.object_count; i++) release_object(&g.objects[i]);
	if (g.object_count > TARGET_INDEX) g.object_count = TARGET_INDEX + 1u;
	g.retired = 0;
}

void sang_gpu_device_info(DeviceInfo *out) {
	*out = g.info;
}

static void set_device(WGPUDevice device) {
	if (g.device == device) return;
	sang_gpu_release_all();
	if (g.queue) wgpuQueueRelease(g.queue);
	g.device = device;
	g.queue = device ? wgpuDeviceGetQueue(device) : NULL;
	memset(&g.info, 0, sizeof(g.info));
	if (!device || !g.queue) return;
	g.info.epoch = ++g.epochs;
	g.info.rg11b10 = wgpuDeviceHasFeature(device, WGPUFeatureName_RG11B10UfloatRenderable) ? 1u : 0u;
	g.info.texture_compression_bc = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionBC) ? 1u : 0u;
	if (wgpuDeviceHasFeature(device, WGPUFeatureName_TimestampQuery) &&
	    wgpuDeviceHasFeature(device, (WGPUFeatureName)WGPUNativeFeature_TimestampQueryInsideEncoders)) {
		const float period = wgpuQueueGetTimestampPeriod(g.queue);
		if (period > 0.0f) {
			g.info.timestamps = 1u;
			g.info.timestamp_period = period;
		}
	}
}

// ---- creation ----------------------------------------------------------------

// Small codes come from gpu_host.blood; the target format goes through as is,
// with bit 31 set.
static WGPUTextureFormat format_of(uint32_t code) {
	static const WGPUTextureFormat formats[] = {
		WGPUTextureFormat_Undefined, WGPUTextureFormat_RGBA8Unorm, WGPUTextureFormat_RGBA8UnormSrgb,
		WGPUTextureFormat_RGBA16Float, WGPUTextureFormat_RGBA32Float, WGPUTextureFormat_RGB10A2Unorm,
		WGPUTextureFormat_RG11B10Ufloat, WGPUTextureFormat_Depth32Float, WGPUTextureFormat_R8Unorm,
		WGPUTextureFormat_BC3RGBAUnorm, WGPUTextureFormat_RG16Float,
	};
	if (code & 0x80000000u) return (WGPUTextureFormat)(code & 0x7FFFFFFFu);
	return code < sizeof(formats) / sizeof(formats[0]) ? formats[code] : WGPUTextureFormat_Undefined;
}

static WGPUStringView text(const uint8_t *data, size_t size) {
	return (WGPUStringView){ .data = (const char *)data, .length = size };
}

// wgpu-native returns a handle for an object it rejected, and reports the rejection
// only through the device: the uncaptured-error callback, which an error scope
// takes over. Every creation below therefore runs in two scopes, validation (outer)
// and out of memory (inner). A rejected object is released and the creation gives
// 0, which the renderer reports as a GPU error. The rejection text goes to stderr in
// the format of the device's uncaptured errors (ui_wgpu.c on_error), and is kept for
// sang_gpu_rejection_to.
typedef struct { int done, failed; WGPUErrorType type; uint32_t len; char text[384]; } ScopeOutcome;
enum { SCOPE_VALIDATION = 0, SCOPE_MEMORY = 1, SCOPE_COUNT = 2 };
// WGPUErrorFilter_Internal is declared in wgpu.h but refused by wgpu-native 29.0.1.1
// ("invalid error filter" panic): internal errors reach the uncaptured-error channel.
static ScopeOutcome scope_out[SCOPE_COUNT]; // static: a late callback must not reach a dead stack frame
static char rejection_text[512];
static uint32_t rejection_len;

static void on_scope_pop(WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message, void *u1, void *u2) {
	(void)u2;
	ScopeOutcome *o = (ScopeOutcome *)u1;
	o->done = 1;
	o->type = type;
	o->failed = status != WGPUPopErrorScopeStatus_Success || type != WGPUErrorType_NoError;
	o->len = 0u;
	if (message.data && message.length) {
		o->len = (uint32_t)(message.length < sizeof(o->text) - 1u ? message.length : sizeof(o->text) - 1u);
		memcpy(o->text, message.data, o->len);
	}
	o->text[o->len] = 0;
}

static void scope_push(void) {
	if (!g.device) return;
	wgpuDevicePushErrorScope(g.device, WGPUErrorFilter_Validation);
	wgpuDevicePushErrorScope(g.device, WGPUErrorFilter_OutOfMemory);
}

// Pops one scope. The callback runs on the calling thread during a non-blocking
// poll; nothing here waits for the GPU.
static void scope_pop(int slot) {
	ScopeOutcome *o = &scope_out[slot];
	o->done = 0;
	o->failed = 0;
	WGPUPopErrorScopeCallbackInfo info = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
	info.mode = WGPUCallbackMode_AllowProcessEvents;
	info.callback = on_scope_pop;
	info.userdata1 = o;
	wgpuDevicePopErrorScope(g.device, info);
	for (int spins = 0; !o->done && spins < 1000; spins++) wgpuDevicePoll(g.device, 0, NULL);
}

// Ends the scopes opened by scope_push: true when the device rejected the object
// (or never said). Prints each rejection, keeps the first text.
static int scope_rejected(void) {
	if (!g.device) return 0;
	rejection_len = 0u;
	scope_pop(SCOPE_MEMORY);
	scope_pop(SCOPE_VALIDATION);
	int rejected = 0;
	for (int s = SCOPE_VALIDATION; s < SCOPE_COUNT; s++) {
		const ScopeOutcome *o = &scope_out[s];
		if (!o->done) {
			static const char unknown[] = "scope outcome unknown";
			fprintf(stderr, "ui wgpu error: %s\n", unknown);
			if (!rejection_len) { memcpy(rejection_text, unknown, sizeof(unknown) - 1u); rejection_len = sizeof(unknown) - 1u; }
			rejected = 1;
		} else if (o->failed) {
			fprintf(stderr, "ui wgpu error (%d): %.*s\n", (int)o->type, (int)o->len, o->text);
			if (!rejection_len || s == SCOPE_VALIDATION) {
				memcpy(rejection_text, o->text, o->len);
				rejection_len = o->len;
			}
			rejected = 1;
		}
	}
	return rejected;
}

// Adds a creation made after scope_push, or releases it when the device rejected it.
// Nonzero bytes are accounted only when the creation is accepted.
static uint32_t add_checked_sized(uint32_t kind, void *object, uint64_t bytes) {
	if (scope_rejected()) {
		if (object) {
			Object rejected = { object, kind, 0u };
			release_object(&rejected);
		}
		return 0u;
	}
	return bytes ? add_sized(kind, object, bytes) : add_object(kind, object);
}

static uint32_t add_checked(uint32_t kind, void *object) {
	return add_checked_sized(kind, object, 0u);
}

// A request refused before any device call (a limit this code checks itself): the
// same kind of text, on the same channel, as a device rejection.
static void reject_local(const char *what) {
	const size_t n = strlen(what) < sizeof(rejection_text) ? strlen(what) : sizeof(rejection_text);
	memcpy(rejection_text, what, n);
	rejection_len = (uint32_t)n;
	fprintf(stderr, "ui wgpu error (argument): %.*s\n", (int)n, what);
}

// Copies the text of the last rejected creation into host array id (one byte per
// item). 0 when the last checked creation was accepted.
uint64_t sang_gpu_rejection_to(uint32_t id) {
	if (!rejection_len) return 0u;
	return sang_gpu_array_set(id, 1u, rejection_text, rejection_len);
}

uint32_t sang_gpu_buffer(uint32_t usage, uint64_t size) {
	static const WGPUBufferUsage bits[] = {
		WGPUBufferUsage_Uniform, WGPUBufferUsage_Storage, WGPUBufferUsage_Vertex, WGPUBufferUsage_Index,
		WGPUBufferUsage_CopySrc, WGPUBufferUsage_QueryResolve,
	};
	if (!g.device || size == 0u) return 0u;
	WGPUBufferDescriptor d = WGPU_BUFFER_DESCRIPTOR_INIT;
	d.size = size;
	d.usage = WGPUBufferUsage_CopyDst;
	for (uint32_t i = 0u; i < sizeof(bits) / sizeof(bits[0]); i++) if (usage >> i & 1u) d.usage |= bits[i];
	scope_push();
	return add_checked_sized(K_BUFFER, wgpuDeviceCreateBuffer(g.device, &d), size);
}

// Bytes of one texel of a format the renderer creates.
static uint64_t texel_bytes(WGPUTextureFormat format) {
	switch (format) {
		case WGPUTextureFormat_R8Unorm: return 1u;
		case WGPUTextureFormat_RG16Float: return 4u;
		case WGPUTextureFormat_RGBA16Float: return 8u;
		case WGPUTextureFormat_RGBA32Float: return 16u;
		default: return 4u; // RGBA8 (linear and sRGB), RGB10A2, RG11B10F, Depth32F
	}
}

static int is_bc3(WGPUTextureFormat format) {
	return format == WGPUTextureFormat_BC3RGBAUnorm;
}

// BC3 stores 16 bytes per 4x4 block, including padded edge blocks.
static uint64_t bc3_level_bytes(uint32_t width, uint32_t height) {
	const uint64_t blocks_x = ((uint64_t)width + 3u) / 4u;
	const uint64_t blocks_y = ((uint64_t)height + 3u) / 4u;
	return blocks_x * blocks_y * 16u;
}

// Bytes of a texture with its whole mip chain (every level down to 1x1).
static uint64_t texture_bytes(const TextureDesc *in) {
	const WGPUTextureFormat format = format_of(in->format);
	const uint64_t bpp = texel_bytes(format);
	uint64_t total = 0u;
	for (uint32_t level = 0u; level < in->levels; level++) {
		const uint64_t w = (in->width >> level) ? (in->width >> level) : 1u;
		const uint64_t h = (in->height >> level) ? (in->height >> level) : 1u;
		total += is_bc3(format) ? bc3_level_bytes((uint32_t)w, (uint32_t)h) : w * h * bpp;
	}
	return total * (in->layers ? in->layers : 1u);
}

uint32_t sang_gpu_texture(const TextureDesc *in) {
	static const WGPUTextureUsage bits[] = {
		WGPUTextureUsage_RenderAttachment, WGPUTextureUsage_TextureBinding,
		WGPUTextureUsage_CopyDst, WGPUTextureUsage_CopySrc,
	};
	if (!g.device) return 0u;
	WGPUTextureDescriptor d = WGPU_TEXTURE_DESCRIPTOR_INIT;
	d.usage = 0;
	for (uint32_t i = 0u; i < sizeof(bits) / sizeof(bits[0]); i++) if (in->usage >> i & 1u) d.usage |= bits[i];
	d.size = (WGPUExtent3D){ in->width, in->height, in->layers };
	d.mipLevelCount = in->levels;
	d.format = format_of(in->format);
	scope_push();
	return add_checked_sized(K_TEXTURE, wgpuDeviceCreateTexture(g.device, &d), texture_bytes(in));
}

// The whole texture.
uint32_t sang_gpu_view(uint32_t texture) {
	WGPUTexture t = (WGPUTexture)get(K_TEXTURE, texture);
	if (!t) return 0u;
	scope_push();
	return add_checked(K_VIEW, wgpuTextureCreateView(t, NULL));
}

// One level of one layer.
uint32_t sang_gpu_level_view(uint32_t texture, uint32_t layer, uint32_t level) {
	WGPUTexture t = (WGPUTexture)get(K_TEXTURE, texture);
	if (!t) return 0u;
	WGPUTextureViewDescriptor d = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	d.dimension = WGPUTextureViewDimension_2D;
	d.baseMipLevel = level;
	d.mipLevelCount = 1u;
	d.baseArrayLayer = layer;
	d.arrayLayerCount = 1u;
	scope_push();
	return add_checked(K_VIEW, wgpuTextureCreateView(t, &d));
}

uint32_t sang_gpu_sampler(const SamplerDesc *in) {
	static const WGPUAddressMode wraps[] = {
		WGPUAddressMode_ClampToEdge, WGPUAddressMode_Repeat, WGPUAddressMode_MirrorRepeat,
	};
	if (!g.device || in->wrap_u > 2u || in->wrap_v > 2u || in->wrap_w > 2u) return 0u;
	WGPUSamplerDescriptor d = WGPU_SAMPLER_DESCRIPTOR_INIT;
	d.magFilter = in->mag ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
	d.minFilter = in->min ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
	d.mipmapFilter = in->mip ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
	d.addressModeU = wraps[in->wrap_u];
	d.addressModeV = wraps[in->wrap_v];
	d.addressModeW = wraps[in->wrap_w];
	d.lodMinClamp = 0.0f;
	d.lodMaxClamp = in->base_level_only ? 0.0f : 1000.0f;
	d.maxAnisotropy = 1u;
	if (in->compare) d.compare = WGPUCompareFunction_LessEqual;
	scope_push();
	return add_checked(K_SAMPLER, wgpuDeviceCreateSampler(g.device, &d));
}

uint32_t sang_gpu_shader(const uint8_t *source, size_t size) {
	if (!g.device) return 0u;
	WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
	wgsl.code = text(source, size);
	WGPUShaderModuleDescriptor d = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
	d.nextInChain = &wgsl.chain;
	scope_push();
	return add_checked(K_SHADER, wgpuDeviceCreateShaderModule(g.device, &d));
}

#define MAX_BINDINGS 24u

// Entry i describes binding i: kind in the low byte, stages above it
// (1 vertex, 2 fragment, 4 compute).
uint32_t sang_gpu_bind_layout(const uint32_t *entries, size_t count) {
	if (!g.device || count > MAX_BINDINGS) return 0u;
	WGPUBindGroupLayoutEntry e[MAX_BINDINGS];
	memset(e, 0, sizeof(e));
	for (uint32_t i = 0u; i < count; i++) {
		const uint32_t stages = entries[i] >> 8u;
		e[i].binding = i;
		if (stages & 1u) e[i].visibility |= WGPUShaderStage_Vertex;
		if (stages & 2u) e[i].visibility |= WGPUShaderStage_Fragment;
		if (stages & 4u) e[i].visibility |= WGPUShaderStage_Compute;
		e[i].texture.viewDimension = WGPUTextureViewDimension_Undefined;
		switch (entries[i] & 0xFFu) {
			case 1u: e[i].buffer.type = WGPUBufferBindingType_Uniform; break;
			case 2u: e[i].buffer.type = WGPUBufferBindingType_ReadOnlyStorage; break;
			case 3u: e[i].buffer.type = WGPUBufferBindingType_Storage; break;
			case 4u: e[i].sampler.type = WGPUSamplerBindingType_Filtering; break;
			case 5u: e[i].sampler.type = WGPUSamplerBindingType_NonFiltering; break;
			case 6u: e[i].sampler.type = WGPUSamplerBindingType_Comparison; break;
			case 7u: e[i].texture.sampleType = WGPUTextureSampleType_Float; e[i].texture.viewDimension = WGPUTextureViewDimension_2D; break;
			case 8u: e[i].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat; e[i].texture.viewDimension = WGPUTextureViewDimension_2D; break;
			case 9u: e[i].texture.sampleType = WGPUTextureSampleType_Depth; e[i].texture.viewDimension = WGPUTextureViewDimension_2D; break;
			case 10u:
				e[i].texture.sampleType = WGPUTextureSampleType_Float;
				e[i].texture.viewDimension = WGPUTextureViewDimension_2DArray;
				break;
			default: return 0u;
		}
	}
	WGPUBindGroupLayoutDescriptor d = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
	d.entryCount = count;
	d.entries = e;
	scope_push();
	return add_checked(K_BIND_LAYOUT, wgpuDeviceCreateBindGroupLayout(g.device, &d));
}

uint32_t sang_gpu_pipeline_layout(const uint32_t *layouts, size_t count) {
	WGPUBindGroupLayout l[4];
	if (!g.device) return 0u;
	if (count > 4u) {
		reject_local("pipeline layout: more than 4 bind group layouts (the default device limit)");
		return 0u;
	}
	for (uint32_t i = 0u; i < count; i++) {
		l[i] = (WGPUBindGroupLayout)get(K_BIND_LAYOUT, layouts[i]);
		if (!l[i]) return 0u;
	}
	WGPUPipelineLayoutDescriptor d = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
	d.bindGroupLayoutCount = count;
	d.bindGroupLayouts = count ? l : NULL;
	scope_push();
	return add_checked(K_PIPELINE_LAYOUT, wgpuDeviceCreatePipelineLayout(g.device, &d));
}

// Handle i goes to binding i. A buffer is bound whole.
uint32_t sang_gpu_bind_group(uint32_t layout, const uint32_t *handles, size_t count) {
	WGPUBindGroupLayout l = (WGPUBindGroupLayout)get(K_BIND_LAYOUT, layout);
	if (!g.device || !l || count > MAX_BINDINGS) return 0u;
	WGPUBindGroupEntry e[MAX_BINDINGS];
	for (uint32_t i = 0u; i < count; i++) {
		e[i] = (WGPUBindGroupEntry)WGPU_BIND_GROUP_ENTRY_INIT;
		e[i].binding = i;
		e[i].buffer = (WGPUBuffer)get(K_BUFFER, handles[i]);
		e[i].textureView = (WGPUTextureView)get(K_VIEW, handles[i]);
		e[i].sampler = (WGPUSampler)get(K_SAMPLER, handles[i]);
		if (!e[i].buffer && !e[i].textureView && !e[i].sampler) return 0u;
		if (e[i].buffer) e[i].size = wgpuBufferGetSize(e[i].buffer);
	}
	WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
	d.layout = l;
	d.entryCount = count;
	d.entries = e;
	scope_push();
	return add_checked(K_BIND_GROUP, wgpuDeviceCreateBindGroup(g.device, &d));
}

static WGPUBlendFactor blend_factor(uint32_t code) {
	static const WGPUBlendFactor factors[] = {
		WGPUBlendFactor_Zero, WGPUBlendFactor_One, WGPUBlendFactor_SrcAlpha,
		WGPUBlendFactor_OneMinusSrcAlpha, WGPUBlendFactor_DstAlpha,
	};
	code &= 15u;
	return code < sizeof(factors) / sizeof(factors[0]) ? factors[code] : WGPUBlendFactor_One;
}

// An empty fragment entry point makes a depth-only pipeline.
uint32_t sang_gpu_render_pipeline(const PipelineDesc *in, const uint8_t *vs, size_t vs_size,
                                  const uint8_t *fs, size_t fs_size) {
	static const WGPUVertexFormat vertex_formats[] = {
		WGPUVertexFormat_Uint32, WGPUVertexFormat_Float32, WGPUVertexFormat_Float32x2, WGPUVertexFormat_Float32x3,
	};
	WGPUPipelineLayout layout = (WGPUPipelineLayout)get(K_PIPELINE_LAYOUT, in->layout);
	WGPUShaderModule shader = (WGPUShaderModule)get(K_SHADER, in->shader);
	if (!g.device || !layout || !shader || in->target_count > 4u || in->attribute_count > 4u) return 0u;
	WGPUVertexAttribute attributes[4];
	memset(attributes, 0, sizeof(attributes));
	for (uint32_t i = 0u; i < in->attribute_count; i++) {
		attributes[i].format = vertex_formats[in->attribute_formats[i] & 3u];
		attributes[i].offset = in->attribute_offsets[i];
		attributes[i].shaderLocation = i;
	}
	WGPUVertexBufferLayout vertices;
	memset(&vertices, 0, sizeof(vertices));
	vertices.arrayStride = in->vertex_stride;
	vertices.stepMode = WGPUVertexStepMode_Vertex;
	vertices.attributeCount = in->attribute_count;
	vertices.attributes = attributes;
	WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
	depth.format = WGPUTextureFormat_Depth32Float;
	depth.depthWriteEnabled = in->depth == 1u ? WGPUOptionalBool_True : WGPUOptionalBool_False;
	depth.depthCompare = in->depth == 1u ? WGPUCompareFunction_Less : (in->depth == 2u ? WGPUCompareFunction_Greater : WGPUCompareFunction_LessEqual);
	WGPUBlendState blends[4];
	WGPUColorTargetState targets[4];
	for (uint32_t i = 0u; i < in->target_count; i++) {
		const uint32_t b = in->blends[i];
		blends[i].color = (WGPUBlendComponent){ WGPUBlendOperation_Add, blend_factor(b), blend_factor(b >> 4u) };
		blends[i].alpha = (WGPUBlendComponent){ WGPUBlendOperation_Add, blend_factor(b >> 8u), blend_factor(b >> 12u) };
		targets[i] = (WGPUColorTargetState)WGPU_COLOR_TARGET_STATE_INIT;
		targets[i].format = format_of(in->formats[i]);
		targets[i].blend = b ? &blends[i] : NULL;
		targets[i].writeMask = in->write_masks[i] ? WGPUColorWriteMask_All : WGPUColorWriteMask_None;
	}
	WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
	fragment.module = shader;
	fragment.entryPoint = text(fs, fs_size);
	fragment.targetCount = in->target_count;
	fragment.targets = targets;
	WGPURenderPipelineDescriptor d = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
	d.layout = layout;
	d.vertex.module = shader;
	d.vertex.entryPoint = text(vs, vs_size);
	d.vertex.bufferCount = in->attribute_count ? 1u : 0u;
	d.vertex.buffers = in->attribute_count ? &vertices : NULL;
	d.primitive.topology = WGPUPrimitiveTopology_TriangleList;
	d.primitive.cullMode = in->cull_back ? WGPUCullMode_Back : WGPUCullMode_None;
	d.depthStencil = in->depth ? &depth : NULL;
	d.multisample.count = 1u;
	d.multisample.mask = 0xFFFFFFFFu;
	d.fragment = fs_size ? &fragment : NULL;
	scope_push();
	return add_checked(K_RENDER_PIPELINE, wgpuDeviceCreateRenderPipeline(g.device, &d));
}

uint32_t sang_gpu_compute_pipeline(uint32_t layout, uint32_t shader, const uint8_t *entry, size_t entry_size) {
	WGPUPipelineLayout l = (WGPUPipelineLayout)get(K_PIPELINE_LAYOUT, layout);
	WGPUShaderModule m = (WGPUShaderModule)get(K_SHADER, shader);
	if (!g.device || !l || !m) return 0u;
	WGPUComputePipelineDescriptor d = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
	d.layout = l;
	d.compute.module = m;
	d.compute.entryPoint = text(entry, entry_size);
	scope_push();
	return add_checked(K_COMPUTE_PIPELINE, wgpuDeviceCreateComputePipeline(g.device, &d));
}

uint32_t sang_gpu_timestamps(uint32_t count) {
	if (!g.device || !g.info.timestamps) return 0u;
	WGPUQuerySetDescriptor d = WGPU_QUERY_SET_DESCRIPTOR_INIT;
	d.type = WGPUQueryType_Timestamp;
	d.count = count;
	scope_push();
	return add_checked(K_QUERY_SET, wgpuDeviceCreateQuerySet(g.device, &d));
}

// ---- uploads -----------------------------------------------------------------

void sang_gpu_write(uint32_t buffer, uint64_t offset, uint64_t item, const void *src, size_t count) {
	WGPUBuffer b = (WGPUBuffer)get(K_BUFFER, buffer);
	if (b && g.queue && count > 0u) wgpuQueueWriteBuffer(g.queue, b, offset, src, count * (size_t)item);
}

// Whole host array to the start of a buffer, without a copy through Blood.
void sang_gpu_write_array(uint32_t buffer, uint32_t array) {
	const HostArray *a = array_at(array);
	if (a) sang_gpu_write(buffer, 0u, a->item, a->data, (size_t)a->count);
}

// Writes the first `layers` layers of a level, tightly packed one after the other.
// BC3 copies use physical block extents (rounded up to whole 4x4 blocks) and
// block-row byte counts. Nothing is written when `size` does not cover them all.
static void write_texture(WGPUTexture t, uint32_t level, uint32_t width, uint32_t height, uint32_t layers,
                          const uint8_t *rgba, uint64_t size) {
	// Inside the texture, so the sizes below cannot wrap.
	if (!t || !g.queue || width > wgpuTextureGetWidth(t) || height > wgpuTextureGetHeight(t)) return;
	uint64_t bytes_per_row = (uint64_t)width * 4u;
	uint64_t rows = height;
	uint64_t layer_bytes = (uint64_t)width * height * 4u;
	WGPUExtent3D extent = { width, height, layers };
	if (is_bc3(wgpuTextureGetFormat(t))) {
		// WebGPU validates compressed copies against the physical extent,
		// rounded up to whole blocks, including 2x2 and 1x1 mip levels.
		bytes_per_row = (((uint64_t)width + 3u) / 4u) * 16u;
		rows = ((uint64_t)height + 3u) / 4u;
		layer_bytes = bytes_per_row * rows;
		extent.width = ((width + 3u) / 4u) * 4u;
		extent.height = ((height + 3u) / 4u) * 4u;
	}
	const uint64_t bytes = layer_bytes * layers;
	if (bytes == 0u || size < bytes) return;
	WGPUTexelCopyTextureInfo to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
	to.texture = t;
	to.mipLevel = level;
	WGPUTexelCopyBufferLayout from = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
	from.bytesPerRow = (uint32_t)bytes_per_row;
	from.rowsPerImage = (uint32_t)rows;
	wgpuQueueWriteTexture(g.queue, &to, rgba, (size_t)bytes, &from, &extent);
}

void sang_gpu_write_texture(uint32_t texture, uint32_t level, uint32_t width, uint32_t height,
                            const uint8_t *rgba, size_t size) {
	write_texture((WGPUTexture)get(K_TEXTURE, texture), level, width, height, 1u, rgba, size);
}

// Every layer of the texture, from a host array. Bytes after them are ignored: a
// mip chain is uploaded from one array, level by level.
void sang_gpu_write_texture_array(uint32_t texture, uint32_t level, uint32_t width, uint32_t height,
                                  uint32_t array, uint64_t offset) {
	const HostArray *a = array_at(array);
	WGPUTexture t = (WGPUTexture)get(K_TEXTURE, texture);
	if (t && a && a->item == 1u && offset <= a->count) {
		write_texture(t, level, width, height, wgpuTextureGetDepthOrArrayLayers(t), a->data + offset, a->count - offset);
	}
}

// ---- command stream ----------------------------------------------------------

enum { C_BEGIN_RENDER = 1, C_END_RENDER, C_PIPELINE, C_BIND, C_VERTICES, C_INDICES, C_DRAW, C_DRAW_INDEXED,
       C_TIMESTAMP, C_RESOLVE, C_COMPUTE };

static float word_float(uint32_t w) {
	float f;
	memcpy(&f, &w, 4u);
	return f;
}

// Size of a command in words, 0 when it is unknown or cut short.
static size_t command_size(const uint32_t *c, size_t left) {
	static const uint8_t sizes[] = { 0, 0, 1, 2, 3, 2, 2, 4, 5, 3, 4, 5 };
	size_t n = c[0] < sizeof(sizes) ? sizes[c[0]] : 0u;
	if (c[0] == C_BEGIN_RENDER && left >= 4u && c[1] <= 4u) n = 4u + 6u * (size_t)c[1];
	return n <= left ? n : 0u;
}

static WGPURenderPassEncoder begin_render(WGPUCommandEncoder encoder, const uint32_t *c) {
	WGPURenderPassColorAttachment colors[4];
	const uint32_t count = c[1];
	for (uint32_t i = 0u; i < count; i++) {
		const uint32_t *a = c + 4u + 6u * i;
		colors[i] = (WGPURenderPassColorAttachment)WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
		colors[i].view = (WGPUTextureView)get(K_VIEW, a[0]);
		if (!colors[i].view) return NULL;
		colors[i].loadOp = a[1] ? WGPULoadOp_Clear : WGPULoadOp_Load;
		colors[i].storeOp = WGPUStoreOp_Store;
		colors[i].clearValue = (WGPUColor){ word_float(a[2]), word_float(a[3]), word_float(a[4]), word_float(a[5]) };
	}
	WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
	depth.view = (WGPUTextureView)get(K_VIEW, c[2]);
	if (c[2] && !depth.view) return NULL;
	depth.depthLoadOp = c[3] ? WGPULoadOp_Load : WGPULoadOp_Clear;
	depth.depthStoreOp = WGPUStoreOp_Store;
	depth.depthClearValue = 1.0f;
	depth.depthReadOnly = WGPU_FALSE;
	WGPURenderPassDescriptor d = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
	d.colorAttachmentCount = count;
	d.colorAttachments = count ? colors : NULL;
	d.depthStencilAttachment = depth.view ? &depth : NULL;
	return wgpuCommandEncoderBeginRenderPass(encoder, &d);
}

static void run_compute(WGPUCommandEncoder encoder, const uint32_t *c) {
	WGPUComputePipeline pipeline = (WGPUComputePipeline)get(K_COMPUTE_PIPELINE, c[1]);
	WGPUBindGroup group = (WGPUBindGroup)get(K_BIND_GROUP, c[2]);
	if (!pipeline || !group) return;
	WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(encoder, NULL);
	if (!pass) return;
	wgpuComputePassEncoderSetPipeline(pass, pipeline);
	wgpuComputePassEncoderSetBindGroup(pass, 0u, group, 0u, NULL);
	wgpuComputePassEncoderDispatchWorkgroups(pass, c[3], c[4], 1u);
	wgpuComputePassEncoderEnd(pass);
	wgpuComputePassEncoderRelease(pass);
}

// Set when a pass asks for more colour targets than the pipelines carry; read
// back by sang_gpu_stream_error so the caller reports it, not a generic failure.
static uint32_t stream_error = 0u;
#define STREAM_ERR_PASS_TARGETS 1u

// Returns 0 when a command is malformed or names an object that does not exist.
static int execute(WGPUCommandEncoder encoder, const uint32_t *words, size_t count) {
	WGPURenderPassEncoder pass = NULL;
	int ok = 1;
	for (size_t at = 0u, size; ok && at < count; at += size) {
		const uint32_t *c = words + at;
		size = command_size(c, count - at);
		void *object = NULL;
		if (size == 0u && c[0] == C_BEGIN_RENDER && count - at >= 2u && c[1] > 4u) stream_error = STREAM_ERR_PASS_TARGETS;
		if (size == 0u || (c[0] >= C_END_RENDER && c[0] <= C_DRAW_INDEXED && !pass)) {
			ok = 0;
			break;
		}
		switch (c[0]) {
			case C_BEGIN_RENDER:
				// Passes do not nest.
				ok = !pass && (pass = begin_render(encoder, c)) != NULL;
				break;
			case C_END_RENDER:
				wgpuRenderPassEncoderEnd(pass);
				wgpuRenderPassEncoderRelease(pass);
				pass = NULL;
				break;
			case C_PIPELINE:
				ok = (object = get(K_RENDER_PIPELINE, c[1])) != NULL;
				if (ok) wgpuRenderPassEncoderSetPipeline(pass, (WGPURenderPipeline)object);
				break;
			case C_BIND:
				ok = (object = get(K_BIND_GROUP, c[2])) != NULL;
				if (ok) wgpuRenderPassEncoderSetBindGroup(pass, c[1], (WGPUBindGroup)object, 0u, NULL);
				break;
			case C_VERTICES:
				ok = (object = get(K_BUFFER, c[1])) != NULL;
				if (ok) wgpuRenderPassEncoderSetVertexBuffer(pass, 0u, (WGPUBuffer)object, 0u, WGPU_WHOLE_SIZE);
				break;
			case C_INDICES:
				ok = (object = get(K_BUFFER, c[1])) != NULL;
				if (ok) wgpuRenderPassEncoderSetIndexBuffer(pass, (WGPUBuffer)object, WGPUIndexFormat_Uint32, 0u, WGPU_WHOLE_SIZE);
				break;
			case C_DRAW:
				wgpuRenderPassEncoderDraw(pass, c[1], c[2], 0u, c[3]);
				break;
			case C_DRAW_INDEXED:
				wgpuRenderPassEncoderDrawIndexed(pass, c[1], c[2], c[3], 0, c[4]);
				break;
			case C_TIMESTAMP:
				object = get(K_QUERY_SET, c[1]);
				if (object) wgpuCommandEncoderWriteTimestamp(encoder, (WGPUQuerySet)object, c[2]);
				break;
			case C_RESOLVE: {
				void *to = get(K_BUFFER, c[3]);
				object = get(K_QUERY_SET, c[1]);
				if (object && to) wgpuCommandEncoderResolveQuerySet(encoder, (WGPUQuerySet)object, 0u, c[2], (WGPUBuffer)to, 0u);
				break;
			}
			case C_COMPUTE:
				run_compute(encoder, c);
				break;
			default:
				ok = 0;
				break;
		}
	}
	if (pass) {
		wgpuRenderPassEncoderEnd(pass);
		wgpuRenderPassEncoderRelease(pass);
	}
	return ok;
}

static int submit(WGPUCommandEncoder encoder) {
	WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, NULL);
	wgpuCommandEncoderRelease(encoder);
	if (!commands) return 0;
	wgpuQueueSubmit(g.queue, 1u, &commands);
	wgpuCommandBufferRelease(commands);
	return 1;
}

// Records into the frame of the window host. Only inside sang_gpu_frame.
uint32_t sang_gpu_record(const uint32_t *words, size_t count) {
	stream_error = 0u;
	return g.encoder && execute(g.encoder, words, count) ? 1u : 0u;
}

// 1 when the last record or run was refused for a pass with too many targets.
uint32_t sang_gpu_stream_error(void) {
	return stream_error;
}

// Bytes of the buffers and textures alive on the device.
uint64_t sang_gpu_live_bytes(void) {
	return g.live_bytes;
}

// Runs a stream on its own, before the frame being recorded.
uint32_t sang_gpu_run(const uint32_t *words, size_t count) {
	stream_error = 0u;
	WGPUCommandEncoder encoder = g.device && g.queue ? wgpuDeviceCreateCommandEncoder(g.device, NULL) : NULL;
	if (!encoder) return 0u;
	const int ok = execute(encoder, words, count);
	const int submitted = submit(encoder);
	if (!g.encoder) release_retired();
	return submitted && ok ? 1u : 0u;
}

// ---- readback ----------------------------------------------------------------

typedef struct { int done; WGPUMapAsyncStatus status; } MapResult;

static void on_mapped(WGPUMapAsyncStatus status, WGPUStringView message, void *result, void *unused) {
	(void)message;
	(void)unused;
	((MapResult *)result)->status = status;
	((MapResult *)result)->done = 1;
}

static WGPUBuffer readback_buffer(uint64_t size) {
	WGPUBufferDescriptor d = WGPU_BUFFER_DESCRIPTOR_INIT;
	d.size = size;
	d.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
	scope_push();
	WGPUBuffer b = wgpuDeviceCreateBuffer(g.device, &d);
	if (scope_rejected()) {
		if (b) wgpuBufferRelease(b);
		return NULL;
	}
	return b;
}

// Submits the copy, waits for it and maps the buffer. Consumes the encoder.
static const uint8_t *submit_and_map(WGPUCommandEncoder encoder, WGPUBuffer buffer, uint64_t size) {
	if (!submit(encoder)) return NULL;
	MapResult *result = (MapResult *)calloc(1u, sizeof(*result));
	if (!result) return NULL;
	WGPUBufferMapCallbackInfo callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
	callback.mode = WGPUCallbackMode_AllowSpontaneous;
	callback.callback = on_mapped;
	callback.userdata1 = result;
	wgpuBufferMapAsync(buffer, WGPUMapMode_Read, 0u, (size_t)size, callback);
	for (int i = 0; i < 64 && !result->done; i++) wgpuDevicePoll(g.device, 1u, NULL);
	// A lost device may never answer: the callback then still owns the result.
	if (!result->done) return NULL;
	const int ok = result->status == WGPUMapAsyncStatus_Success;
	free(result);
	return ok ? (const uint8_t *)wgpuBufferGetConstMappedRange(buffer, 0u, (size_t)size) : NULL;
}

uint32_t sang_gpu_read(uint32_t buffer, uint64_t item, void *out, size_t count) {
	WGPUBuffer from = (WGPUBuffer)get(K_BUFFER, buffer);
	const uint64_t size = item * count;
	if (!g.device || !from || size == 0u || size > wgpuBufferGetSize(from)) return 0u;
	WGPUBuffer to = readback_buffer(size);
	WGPUCommandEncoder encoder = to ? wgpuDeviceCreateCommandEncoder(g.device, NULL) : NULL;
	const uint8_t *mapped = NULL;
	if (encoder) {
		wgpuCommandEncoderCopyBufferToBuffer(encoder, from, 0u, to, 0u, size);
		mapped = submit_and_map(encoder, to, size);
	}
	if (mapped) {
		memcpy(out, mapped, (size_t)size);
		wgpuBufferUnmap(to);
	}
	if (to) wgpuBufferRelease(to);
	return mapped ? 1u : 0u;
}

// Tightly packed rows of one layer / level.
uint32_t sang_gpu_read_texture_layer(uint32_t texture, uint32_t x, uint32_t y, uint32_t layer, uint32_t level,
                                     uint32_t width, uint32_t height, uint8_t *out, size_t size) {
	WGPUTexture from = (WGPUTexture)get(K_TEXTURE, texture);
	if (!g.device || !from || width == 0u || height == 0u) return 0u;
	const size_t row = size / height;
	const uint32_t stride = ((uint32_t)row + 255u) & ~255u;
	const uint64_t total = (uint64_t)stride * height;
	WGPUBuffer to = readback_buffer(total);
	WGPUCommandEncoder encoder = to ? wgpuDeviceCreateCommandEncoder(g.device, NULL) : NULL;
	const uint8_t *mapped = NULL;
	if (encoder) {
		WGPUTexelCopyTextureInfo source = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
		source.texture = from;
		source.mipLevel = level;
		source.origin = (WGPUOrigin3D){ x, y, layer };
		WGPUTexelCopyBufferInfo target = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
		target.buffer = to;
		target.layout.bytesPerRow = stride;
		target.layout.rowsPerImage = height;
		const WGPUExtent3D extent = { width, height, 1u };
		wgpuCommandEncoderCopyTextureToBuffer(encoder, &source, &target, &extent);
		mapped = submit_and_map(encoder, to, total);
	}
	if (mapped) {
		for (uint32_t line = 0u; line < height; line++) memcpy(out + line * row, mapped + (uint64_t)line * stride, row);
		wgpuBufferUnmap(to);
	}
	if (to) wgpuBufferRelease(to);
	return mapped ? 1u : 0u;
}

// Tightly packed rows of the first level, first layer.
uint32_t sang_gpu_read_texture(uint32_t texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                               uint8_t *out, size_t size) {
	return sang_gpu_read_texture_layer(texture, x, y, 0u, 0u, width, height, out, size);
}

// ---- hook --------------------------------------------------------------------

static void pre_pass(void *ctx, void *device, void *encoder, void *target_view,
                     uint32_t width, uint32_t height, uint32_t target_format) {
	(void)ctx;
	if (!device || !encoder || !target_view || width == 0u || height == 0u) return;
	set_device((WGPUDevice)device);
	if (!g.queue) return;
	if (g.object_capacity == 0u) {
		g.objects = (Object *)calloc(512u, sizeof(Object));
		if (!g.objects) return;
		g.object_capacity = 512u;
	}
	if (g.object_count <= TARGET_INDEX) g.object_count = TARGET_INDEX + 1u;
	g.objects[TARGET_INDEX] = (Object){ target_view, K_VIEW, 0u };
	g.info.target_bgra = target_format == (uint32_t)WGPUTextureFormat_BGRA8Unorm ||
	                     target_format == (uint32_t)WGPUTextureFormat_BGRA8UnormSrgb;
	g.encoder = (WGPUCommandEncoder)encoder;
	const HostArray *instances = array_at(ARRAY_INSTANCES), *palettes = array_at(ARRAY_PALETTES);
	sang_gpu_frame(width, height, target_format | 0x80000000u,
	               instances->data, (size_t)instances->count, palettes->data, (size_t)palettes->count);
	g.encoder = NULL;
	memset(&g.objects[TARGET_INDEX], 0, sizeof(Object));
	release_retired();
}

// D3D12 compiles shaders through dxcompiler.dll and dxil.dll. Without them
// wgpu-hal falls back to FXC, which compiles every pipeline without an error
// yet renders incomplete frames (Windows probe: 93.9% of the pixels differ
// from the DXC render, exit code 0, no error on any channel). Answer 0 so the
// attach is refused early instead of announcing a broken frame as a success.
// Other backends do not need DXC and always answer 1.
uint64_t sang_gpu_dxc_ready(void) {
#ifdef _WIN32
	static const char *dlls[] = { "dxcompiler.dll", "dxil.dll" };
	for (uint32_t i = 0u; i < 2u; i++) {
		HMODULE h = LoadLibraryA(dlls[i]);
		if (!h) {
			char msg[160];
			snprintf(msg, sizeof(msg), "%s missing: D3D12 would fall back to FXC and render incomplete frames without an error", dlls[i]);
			reject_local(msg);
			return 0u;
		}
		FreeLibrary(h);
	}
#endif
	return 1u;
}

uint64_t sang_gpu_attach(uint64_t host) {
	if (!sang_window_pre_pass(host, pre_pass)) return 0u;
	g.host = host;
	return 1u;
}

uint64_t sang_gpu_attached(void) {
	return g.host != 0u ? 1u : 0u;
}

void sang_gpu_detach(void) {
	if (g.host != 0u) (void)sang_window_pre_pass(g.host, NULL);
	g.host = 0u;
	sang_gpu_release_all();
	set_device(NULL);
}

#else // no WebGPU headers: arrays only

static uint64_t g_host;

uint64_t sang_gpu_dxc_ready(void) { return 1u; }
uint64_t sang_gpu_attach(uint64_t host) {
	if (!sang_window_pre_pass(host, NULL)) return 0u;
	g_host = host;
	return 1u;
}
uint64_t sang_gpu_attached(void) { return g_host != 0u ? 1u : 0u; }
void sang_gpu_detach(void) { g_host = 0u; }
void sang_gpu_scope(uint32_t scope) { (void)scope; }
uint64_t sang_gpu_object_live(void) { return 0u; }
void sang_gpu_release_all(void) {}
void sang_gpu_device_info(DeviceInfo *out) { memset(out, 0, sizeof(*out)); }
uint32_t sang_gpu_buffer(uint32_t usage, uint64_t size) { (void)usage; (void)size; return 0u; }
uint32_t sang_gpu_texture(const TextureDesc *in) { (void)in; return 0u; }
uint32_t sang_gpu_view(uint32_t texture) { (void)texture; return 0u; }
uint32_t sang_gpu_level_view(uint32_t texture, uint32_t layer, uint32_t level) { (void)texture; (void)layer; (void)level; return 0u; }
uint32_t sang_gpu_sampler(const SamplerDesc *in) { (void)in; return 0u; }
uint32_t sang_gpu_shader(const uint8_t *source, size_t size) { (void)source; (void)size; return 0u; }
uint64_t sang_gpu_rejection_to(uint32_t id) { (void)id; return 0u; }
uint32_t sang_gpu_bind_layout(const uint32_t *entries, size_t count) { (void)entries; (void)count; return 0u; }
uint32_t sang_gpu_pipeline_layout(const uint32_t *layouts, size_t count) { (void)layouts; (void)count; return 0u; }
uint32_t sang_gpu_bind_group(uint32_t layout, const uint32_t *handles, size_t count) { (void)layout; (void)handles; (void)count; return 0u; }
uint32_t sang_gpu_render_pipeline(const PipelineDesc *in, const uint8_t *vs, size_t vs_size, const uint8_t *fs, size_t fs_size) {
	(void)in; (void)vs; (void)vs_size; (void)fs; (void)fs_size;
	return 0u;
}
uint32_t sang_gpu_compute_pipeline(uint32_t layout, uint32_t shader, const uint8_t *entry, size_t entry_size) {
	(void)layout; (void)shader; (void)entry; (void)entry_size;
	return 0u;
}
uint32_t sang_gpu_timestamps(uint32_t count) { (void)count; return 0u; }
void sang_gpu_write(uint32_t buffer, uint64_t offset, uint64_t item, const void *src, size_t count) {
	(void)buffer; (void)offset; (void)item; (void)src; (void)count;
}
void sang_gpu_write_array(uint32_t buffer, uint32_t array) { (void)buffer; (void)array; }
void sang_gpu_write_texture(uint32_t texture, uint32_t level, uint32_t width, uint32_t height, const uint8_t *rgba, size_t size) {
	(void)texture; (void)level; (void)width; (void)height; (void)rgba; (void)size;
}
void sang_gpu_write_texture_array(uint32_t texture, uint32_t level, uint32_t width, uint32_t height, uint32_t array, uint64_t offset) {
	(void)texture; (void)level; (void)width; (void)height; (void)array; (void)offset;
}
uint32_t sang_gpu_record(const uint32_t *words, size_t count) { (void)words; (void)count; return 0u; }
uint32_t sang_gpu_run(const uint32_t *words, size_t count) { (void)words; (void)count; return 0u; }
uint32_t sang_gpu_read(uint32_t buffer, uint64_t item, void *out, size_t count) { (void)buffer; (void)item; (void)out; (void)count; return 0u; }
uint32_t sang_gpu_read_texture(uint32_t texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint8_t *out, size_t size) {
	(void)texture; (void)x; (void)y; (void)width; (void)height; (void)out; (void)size;
	return 0u;
}
uint32_t sang_gpu_read_texture_layer(uint32_t texture, uint32_t x, uint32_t y, uint32_t layer, uint32_t level, uint32_t width, uint32_t height, uint8_t *out, size_t size) {
	(void)texture; (void)x; (void)y; (void)layer; (void)level; (void)width; (void)height; (void)out; (void)size;
	return 0u;
}

#endif
