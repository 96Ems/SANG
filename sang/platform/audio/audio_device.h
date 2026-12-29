// SANG audio — the line between the portable host (audio_host.c) and the
// output of one system (audio_alsa.c). A new system brings one file that
// implements the device functions below; nothing else of the audio changes.
// A durable loss (unplugged device) is reported by the device thread through
// sang_audio_host_device_lost, which only stores an atomic and returns; the
// main thread then reopens the output through sang_audio_device_reopen,
// driven by sang_audio_maintain in the host, backoff-gated — never inside
// the real-time callback.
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
// Implemented by the system, called by the MAIN thread only after a durable
// loss (it may block and allocate: it is not the real-time callback). Joins
// the dead thread, closes the old handle, opens and negotiates a new one and
// restarts the device thread. Returns 1 when the thread runs again, 0 when the
// device is still gone (the host retries later, backoff-gated). On failure it
// leaves nothing to clean up.
int sang_audio_device_reopen(uint64_t latency_us);

// Implemented by the host, for the device thread only. Neither allocates nor
// locks.
//
// Fills `out` with SANG_AUDIO_BLOCK interleaved stereo frames.
void sang_audio_host_block(float *out);
// Reports a write: frames taken, whether the device ran dry (counted `misses`
// times), and the frames still queued. Returns the latency to negotiate before
// the next block in microseconds, 0 to change nothing.
uint64_t sang_audio_host_written(uint64_t now_ms, uint64_t frames, uint64_t misses, uint64_t queued);
// Reports a durable device loss (unplug, persistent write errors). Atomic
// store only: neither allocates nor locks nor blocks. After this call the
// device thread must stop touching the device and return; the main thread
// reopens through sang_audio_device_reopen (see sang_audio_maintain).
uint64_t sang_audio_host_device_lost(uint64_t now_ms);

#endif
