// SANG 3D — systems whose window has no pre-pass hook yet: attaching fails, and
// everything that needs no GPU keeps working.
#include "gpu_window.h"

uint64_t sang_window_pre_pass(uint64_t host, SangPrePassFn fn) {
	(void)host;
	(void)fn;
	return 0u;
}
