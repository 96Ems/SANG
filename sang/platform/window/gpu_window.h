// SANG 3D — the line between the execution layer (gpu_rhi.c) and the window of
// one system. A new system brings one file that implements this function;
// nothing else of the renderer changes.
#ifndef SANG_GPU_WINDOW_H
#define SANG_GPU_WINDOW_H

#include <stdint.h>

// Called once per presented frame, before the interface is drawn. The device,
// the encoder and the target view are those of the window, borrowed for the
// call.
typedef void (*SangPrePassFn)(void *ctx, void *device, void *encoder, void *target_view,
                              uint32_t width, uint32_t height, uint32_t target_format);

// Arms `fn` on a window, or disarms it when `fn` is NULL. Returns 0 when the
// window cannot host a 3D pass: gpu_attach then fails with GPU_ERR_NO_HOST.
uint64_t sang_window_pre_pass(uint64_t host, SangPrePassFn fn);

#endif
