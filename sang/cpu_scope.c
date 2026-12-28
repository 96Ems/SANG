#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
// SANG cpu_scope — see cpu_scope.h. Fixed registry, atomics only: no
// allocation and no lock on the record path, in any thread.
#include <stdatomic.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif
#include "cpu_scope.h"

typedef struct {
    _Atomic uint64_t write;      // total samples recorded; ring position = write % CAP
    _Atomic uint64_t worst;      // worst delta since reset, ns
    _Atomic uint64_t ring[SANG_CPU_SCOPE_CAP];
    char name[SANG_CPU_SCOPE_NAME_CAP];
} ScopeSlot;

static ScopeSlot g_scopes[SANG_CPU_SCOPE_SLOTS];
static _Atomic uint64_t g_enabled = 0;

static uint64_t scope_now_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (uint64_t)(now.QuadPart * 1000000000ull / (uint64_t)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

// Exported for hosts that time their own sections (audio mix cost).
uint64_t sang_cpu_scope_now_ns(void) { return scope_now_ns(); }

static void scope_record(uint64_t slot, uint64_t delta) {
    ScopeSlot *s = &g_scopes[slot];
    uint64_t w = atomic_fetch_add_explicit(&s->write, 1u, memory_order_relaxed);
    atomic_store_explicit(&s->ring[w % SANG_CPU_SCOPE_CAP], delta, memory_order_relaxed);
    uint64_t old = atomic_load_explicit(&s->worst, memory_order_relaxed);
    while (delta > old &&
           !atomic_compare_exchange_weak_explicit(&s->worst, &old, delta,
                                                  memory_order_relaxed, memory_order_relaxed)) {
    }
}

void sang_cpu_scope_enable(uint64_t on) {
    atomic_store_explicit(&g_enabled, on ? 1u : 0u, memory_order_release);
}

uint64_t sang_cpu_scope_enabled(void) {
    return atomic_load_explicit(&g_enabled, memory_order_acquire);
}

uint64_t sang_cpu_scope_begin(uint64_t slot) {
    if (slot >= SANG_CPU_SCOPE_SLOTS) return 0u;
    if (!atomic_load_explicit(&g_enabled, memory_order_acquire)) return 0u;
    return scope_now_ns();
}

void sang_cpu_scope_end(uint64_t slot, uint64_t t0) {
    if (t0 == 0u || slot >= SANG_CPU_SCOPE_SLOTS) return;
    if (!atomic_load_explicit(&g_enabled, memory_order_acquire)) return;
    scope_record(slot, scope_now_ns() - t0);
}

uint64_t sang_cpu_scope_name_set(uint64_t slot, const uint8_t *name, uint64_t len) {
    if (slot >= SANG_CPU_SCOPE_SLOTS || name == 0) return 0u;
    ScopeSlot *s = &g_scopes[slot];
    uint64_t n = len < SANG_CPU_SCOPE_NAME_CAP - 1u ? len : SANG_CPU_SCOPE_NAME_CAP - 1u;
    memcpy(s->name, name, (size_t)n);
    s->name[n] = '\0';
    return 1u;
}

uint64_t sang_cpu_scope_count(uint64_t slot) {
    if (slot >= SANG_CPU_SCOPE_SLOTS) return 0u;
    return atomic_load_explicit(&g_scopes[slot].write, memory_order_acquire);
}

uint64_t sang_cpu_scope_worst(uint64_t slot) {
    if (slot >= SANG_CPU_SCOPE_SLOTS) return 0u;
    return atomic_load_explicit(&g_scopes[slot].worst, memory_order_acquire);
}

uint64_t sang_cpu_scope_read(uint64_t slot, uint64_t first, uint64_t *out, uint64_t cap) {
    if (slot >= SANG_CPU_SCOPE_SLOTS || out == 0) return 0u;
    ScopeSlot *s = &g_scopes[slot];
    uint64_t total = atomic_load_explicit(&s->write, memory_order_acquire);
    uint64_t avail = total < SANG_CPU_SCOPE_CAP ? total : SANG_CPU_SCOPE_CAP;
    if (first >= avail) return 0u;
    uint64_t n = avail - first;
    if (n > cap) n = cap;
    uint64_t start = (total - avail + first) % SANG_CPU_SCOPE_CAP;
    for (uint64_t i = 0; i < n; i++) {
        out[i] = atomic_load_explicit(&s->ring[(start + i) % SANG_CPU_SCOPE_CAP], memory_order_relaxed);
    }
    return n;
}

void sang_cpu_scope_reset(uint64_t slot) {
    if (slot >= SANG_CPU_SCOPE_SLOTS) return;
    ScopeSlot *s = &g_scopes[slot];
    atomic_store_explicit(&s->write, 0u, memory_order_release);
    atomic_store_explicit(&s->worst, 0u, memory_order_release);
}

void sang_cpu_scope_reset_all(void) {
    for (uint64_t i = 0; i < SANG_CPU_SCOPE_SLOTS; i++) sang_cpu_scope_reset(i);
}

void sang_cpu_scope_test_push(uint64_t slot, uint64_t ns) {
    if (slot >= SANG_CPU_SCOPE_SLOTS) return;
    scope_record(slot, ns);
}
