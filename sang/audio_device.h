// SANG audio — the line between the portable host (audio_host.c) and the
// output of one system (audio_alsa.c). A new system brings one file that
// implements the first two functions; nothing else of the audio changes.
#ifndef SANG_AUDIO_DEVICE_H
#define SANG_AUDIO_DEVICE_H

#include <stdint.h>

#define SANG_AUDIO_RATE 48000u
#define SANG_AUDIO_BLOCK 512u

// Implemented by the system. Open prepares a 48 kHz float stereo output; start
// begins to pull blocks from a thread of the device; close joins that thread.
// Open and start return 0 on failure and leave nothing to clean up.
int sang_audio_device_open(uint64_t latency_us);
int sang_audio_device_start(void);
void sang_audio_device_close(void);

// Implemented by the host, for the device thread only. Neither allocates nor
// locks.
//
// Fills `out` with SANG_AUDIO_BLOCK interleaved stereo frames.
void sang_audio_host_block(float *out);
// Reports a write: frames taken, whether the device ran dry (counted `misses`
// times), and the frames still queued. Returns the latency to negotiate before
// the next block in microseconds, 0 to change nothing.
uint64_t sang_audio_host_written(uint64_t now_ms, uint64_t frames, uint64_t misses, uint64_t queued);

#endif
