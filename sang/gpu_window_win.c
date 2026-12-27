// SANG 3D — Windows window: the pre-pass hook of vendor/ui/win (wgpu_win.c).
#include <stddef.h>
#include "gpu_window.h"

extern uint64_t blood_linux_pre_next(uint64_t host, SangPrePassFn fn, void *ctx);

uint64_t sang_window_pre_pass(uint64_t host, SangPrePassFn fn) {
	return blood_linux_pre_next(host, fn, NULL);
}
