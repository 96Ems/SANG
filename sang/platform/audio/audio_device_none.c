// SANG audio — systems without an output yet: opening the device fails, and
// null mode keeps working.
#include "audio_device.h"

int sang_audio_device_open(uint64_t latency_us) {
    (void)latency_us;
    return 0;
}

int sang_audio_device_start(void) { return 0; }

void sang_audio_device_close(void) {}

// No output on this system: a reopen always fails.
int sang_audio_device_reopen(uint64_t latency_us) {
    (void)latency_us;
    return 0;
}
