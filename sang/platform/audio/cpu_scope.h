#ifndef SANG_CPU_SCOPE_H
#define SANG_CPU_SCOPE_H

// SANG cpu_scope — per-system CPU measurement, shared by every thread.
// Small named scopes over a fixed registry: no allocation and no lock on the
// record path, globally disable-able. The main thread, the audio device
// thread and future workers record into the same registry through atomics.
// Blood side: sang/tools/profiler_cpu/cpu_scope.blood (extern service CpuScope).

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Registry geometry. Slots 0..7 are engine main-thread systems, 8..31 game
// systems, 32..47 the audio device thread, 48..63 workers; atomics make any
// assignment safe, the ranges only avoid cache-line contention.
#define SANG_CPU_SCOPE_SLOTS 64u
#define SANG_CPU_SCOPE_CAP 2048u         // samples kept per slot (ring)
#define SANG_CPU_SCOPE_NAME_CAP 32u      // bytes, including the NUL

// Engine-reserved slots.
#define SANG_CPU_SCOPE_SUBMIT 0u         // main thread: instance submission
#define SANG_CPU_SCOPE_PRESENT 1u        // main thread: flush / present
#define SANG_CPU_SCOPE_POSE 2u           // main thread: pose evaluation
#define SANG_CPU_SCOPE_AUDIO_MIX 32u     // audio thread: one mixed block
#define SANG_CPU_SCOPE_AUDIO_WRITE 33u   // audio thread: device write

// Global on/off. When off, begin returns 0 without reading the clock and end
// is a no-op: the cost is one atomic load and one branch per call.
void sang_cpu_scope_enable(uint64_t on);
uint64_t sang_cpu_scope_enabled(void);

// Begin returns a start timestamp in nanoseconds (CLOCK_MONOTONIC), or 0 when
// scopes are disabled or the slot is invalid. Pass it to end.
uint64_t sang_cpu_scope_now_ns(void);
uint64_t sang_cpu_scope_begin(uint64_t slot);
void sang_cpu_scope_end(uint64_t slot, uint64_t t0);

// Registration (init time only): copies the name into the slot.
uint64_t sang_cpu_scope_name_set(uint64_t slot, const uint8_t *name, uint64_t len);

// Readback (main thread, on demand — never per frame).
uint64_t sang_cpu_scope_count(uint64_t slot);  // total recorded since reset
uint64_t sang_cpu_scope_worst(uint64_t slot);  // worst delta since reset, ns
// Ring samples, oldest first; returns how many were copied.
uint64_t sang_cpu_scope_read(uint64_t slot, uint64_t first, uint64_t *out, uint64_t cap);
void sang_cpu_scope_reset(uint64_t slot);
void sang_cpu_scope_reset_all(void);

// Test hook: push a synthetic sample (deterministic stats tests).
void sang_cpu_scope_test_push(uint64_t slot, uint64_t ns);

#ifdef __cplusplus
}
#endif

#endif
