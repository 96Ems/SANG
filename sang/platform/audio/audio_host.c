// SANG audio — portable host of the real-time mixer (package sang.platform.audio, FFI C).
//
// The mixer is Blood (audio_rt.blood). This file only holds what a thread
// boundary needs: the lock-free rings and their atomics, the memory of the
// clips, and one block after another handed to `sang_audio_rt_block`. The game
// thread produces (events, music, speech, volumes); the consumer is the device
// thread (audio_alsa.c), or `sang_audio_pump` in null mode, without device nor
// thread, for deterministic tests. The consumer never allocates nor locks.
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "audio_device.h"
#include "cpu_scope.h"

#define SANG_MAX_CLIPS 128u
#define SANG_EVENT_QUEUE 512u
#define SANG_MUSIC_FRAMES (6u * SANG_AUDIO_RATE)
#define SANG_SPEECH_FRAMES (4u * SANG_AUDIO_RATE)
#define SANG_LATENCY_US 25000u
#define SANG_STATS_CAP 16u
#define SANG_REOPEN_BACKOFF_MS 250u

/* Fixed reverb memory handed to Blood each block: delay lines (two channels of
   4 combs x 2048 + 2 allpasses x 512 floats) plus one block of send scratch.
   Owned here, zeroed by sang_audio_release, never allocated in the callback. */
#define SANG_REVERB_FLOATS 22528u

enum { SANG_EV_PLAY = 1, SANG_EV_PLAY_CUT = 2, SANG_EV_LOOP_SET = 3, SANG_EV_STOP_ALL = 4 };

// Mirrors of AudioEvent, AudioClipRef and AudioRtIo (audio_rt.blood).
typedef struct {
    uint64_t clip, arg;
    float gain, pan;
    float lp; // occlusion lowpass coefficient, 1 = open; 0 (unset) reads as open
    uint32_t kind;
    uint8_t priority, bus, vary, active;
} SangEvent;
static_assert(sizeof(SangEvent) == 40u);

typedef struct { uint64_t offset, len, looped; } SangClipRef;

typedef struct {
    uint64_t events_head, events_tail, music_head, music_tail, speech_head, speech_tail, speech_cut;
    float master, buses[4], speech_gain;
    uint32_t ducked, speech_paused;
    uint64_t speech_level, time_frames, voices_active, music_gaps, peaks_over_ceil;
    uint64_t plays_accepted, plays_refused, blocks_rendered;
    float bus_lp[4]; // wanted per-bus lowpass coefficients (1 = open)
    float bus_send[4]; // wanted per-bus send levels into the shared reverb
    uint32_t place; // wanted place of the shared reverb (0 = dry)
    uint32_t pad; // explicit padding: the mirror layout stays obvious
} SangAudioIo;
static_assert(sizeof(SangAudioIo) == 192u);

// audio_rt.blood. The state is opaque: Blood gives its size and fills it.
extern uint64_t sang_audio_rt_size(void);
extern void sang_audio_rt_init(void *rt, uint64_t latency_us);
extern void sang_audio_rt_block(void *rt, SangAudioIo *io, const SangEvent *events, size_t events_len,
                                const float *music, size_t music_len, const float *speech, size_t speech_len,
                                const float *bank, size_t bank_len, const SangClipRef *clips, size_t clips_len,
                                float *mem, size_t mem_len,
                                float *out, size_t out_len);
extern uint64_t sang_audio_rt_feedback(void *rt, uint64_t now_ms, uint32_t missed);

static struct {
    int opened, null_mode, started;
    void *rt;                       // consumer only once started
    // Clips, one after the other. Frozen when the consumer starts.
    float *bank;
    uint64_t bank_len, bank_cap;
    SangClipRef clips[SANG_MAX_CLIPS];
    uint64_t clip_count;
    // Rings: the producer moves the heads, the consumer the tails.
    SangEvent events[SANG_EVENT_QUEUE];
    float *music;                   // interleaved stereo
    float *speech;                  // mono
    _Atomic uint64_t events_head, events_tail, music_head, music_tail, speech_head, speech_tail;
    _Atomic uint64_t speech_cut;
    // Wanted state, read by each block.
    _Atomic float master, buses[4], speech_gain, bus_lp[4], bus_send[4];
    _Atomic uint32_t ducked, speech_paused, place;
    // Fixed reverb memory (delay lines + send scratch), consumer only. Zeroed
    // by sang_audio_release and static init; never allocated in the callback.
    float reverb_mem[SANG_REVERB_FLOATS];
    // Published by the consumer.
    _Atomic uint64_t speech_level, time_frames, voices_active, music_gaps, peaks_over_ceil;
    _Atomic uint64_t plays_accepted, plays_refused, blocks_rendered;
    _Atomic uint64_t frames_written, misses, queued_max, latency_us;
    // Mix cost measured on every block (ns) and deadline overruns.
    _Atomic uint64_t mix_ns_last, mix_ns_worst, blocks_over;
    // Device loss and reopen: published by the device thread, driven by maintain.
    _Atomic uint64_t device_lost_ms, last_reopen_ms, reopen_attempts, reopen_ok, null_reopen_fail;
    // Published by the producer.
    _Atomic uint64_t event_drops, music_submitted;
    // Recording of the null mode, interleaved.
    float *dump;
    uint64_t dump_frames, dump_cap;
} g_audio;

// ---------------------------------------------------------------------------
// Consumer
// ---------------------------------------------------------------------------

void sang_audio_host_block(float *out) {
    SangAudioIo io = {
        .events_head = atomic_load_explicit(&g_audio.events_head, memory_order_acquire),
        .events_tail = atomic_load_explicit(&g_audio.events_tail, memory_order_relaxed),
        .music_head = atomic_load_explicit(&g_audio.music_head, memory_order_acquire),
        .music_tail = atomic_load_explicit(&g_audio.music_tail, memory_order_relaxed),
        // The cut is read before the head: it never points past it.
        .speech_cut = atomic_load_explicit(&g_audio.speech_cut, memory_order_acquire),
        .speech_head = atomic_load_explicit(&g_audio.speech_head, memory_order_acquire),
        .speech_tail = atomic_load_explicit(&g_audio.speech_tail, memory_order_relaxed),
        .master = atomic_load(&g_audio.master),
        .speech_gain = atomic_load(&g_audio.speech_gain),
        .ducked = atomic_load(&g_audio.ducked),
        .speech_paused = atomic_load(&g_audio.speech_paused),
    };
    for (int b = 0; b < 4; b++) { io.buses[b] = atomic_load(&g_audio.buses[b]); }
    for (int b = 0; b < 4; b++) { io.bus_lp[b] = atomic_load(&g_audio.bus_lp[b]); }
    for (int b = 0; b < 4; b++) { io.bus_send[b] = atomic_load(&g_audio.bus_send[b]); }
    io.place = atomic_load(&g_audio.place);

    uint64_t scope_t0 = sang_cpu_scope_begin(SANG_CPU_SCOPE_AUDIO_MIX);
    uint64_t mix_t0 = sang_cpu_scope_now_ns();
    sang_audio_rt_block(g_audio.rt, &io, g_audio.events, SANG_EVENT_QUEUE,
                        g_audio.music, SANG_MUSIC_FRAMES * 2u, g_audio.speech, SANG_SPEECH_FRAMES,
                        g_audio.bank, g_audio.bank_len, g_audio.clips, g_audio.clip_count,
                        g_audio.reverb_mem, SANG_REVERB_FLOATS,
                        out, SANG_AUDIO_BLOCK * 2u);
    sang_cpu_scope_end(SANG_CPU_SCOPE_AUDIO_MIX, scope_t0);
    uint64_t mix_dt = sang_cpu_scope_now_ns() - mix_t0;
    atomic_store_explicit(&g_audio.mix_ns_last, mix_dt, memory_order_relaxed);
    uint64_t worst = atomic_load_explicit(&g_audio.mix_ns_worst, memory_order_relaxed);
    while (mix_dt > worst &&
           !atomic_compare_exchange_weak_explicit(&g_audio.mix_ns_worst, &worst, mix_dt,
                                                  memory_order_relaxed, memory_order_relaxed)) {}
    if (mix_dt > (uint64_t)SANG_AUDIO_BLOCK * 1000000000ull / SANG_AUDIO_RATE) {
        atomic_fetch_add_explicit(&g_audio.blocks_over, 1u, memory_order_relaxed);
    }

    atomic_store_explicit(&g_audio.events_tail, io.events_tail, memory_order_release);
    atomic_store_explicit(&g_audio.music_tail, io.music_tail, memory_order_release);
    atomic_store_explicit(&g_audio.speech_tail, io.speech_tail, memory_order_release);
    atomic_store(&g_audio.speech_level, io.speech_level);
    atomic_store(&g_audio.time_frames, io.time_frames);
    atomic_store(&g_audio.voices_active, io.voices_active);
    atomic_store(&g_audio.music_gaps, io.music_gaps);
    atomic_store(&g_audio.peaks_over_ceil, io.peaks_over_ceil);
    atomic_store(&g_audio.plays_accepted, io.plays_accepted);
    atomic_store(&g_audio.plays_refused, io.plays_refused);
    atomic_store(&g_audio.blocks_rendered, io.blocks_rendered);
}

uint64_t sang_audio_host_written(uint64_t now_ms, uint64_t frames, uint64_t misses, uint64_t queued) {
    atomic_fetch_add(&g_audio.frames_written, frames);
    atomic_fetch_add(&g_audio.misses, misses);
    if (queued > atomic_load(&g_audio.queued_max)) { atomic_store(&g_audio.queued_max, queued); }
    uint64_t latency_us = sang_audio_rt_feedback(g_audio.rt, now_ms, misses > 0u ? 1u : 0u);
    if (latency_us != 0u) { atomic_store(&g_audio.latency_us, latency_us); }
    return latency_us;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

static void sang_audio_release(void) {
    free(g_audio.rt);
    free(g_audio.bank);
    free(g_audio.music);
    free(g_audio.speech);
    free(g_audio.dump);
    memset(&g_audio, 0, sizeof(g_audio));
}

static uint64_t sang_audio_latency_us(void) {
    const char *e = getenv("SANG_AUDIO_LATENCY_US");
    long v = e != NULL ? atol(e) : 0;
    return v >= 5000 && v <= 60000 ? (uint64_t)v : SANG_LATENCY_US;
}

static int sang_audio_prepare(void) {
    g_audio.rt = calloc(1u, (size_t)sang_audio_rt_size());
    g_audio.music = (float *)calloc(SANG_MUSIC_FRAMES * 2u, sizeof(float));
    g_audio.speech = (float *)calloc(SANG_SPEECH_FRAMES, sizeof(float));
    if (g_audio.rt == NULL || g_audio.music == NULL || g_audio.speech == NULL) {
        sang_audio_release();
        return 0;
    }
    uint64_t latency_us = sang_audio_latency_us();
    sang_audio_rt_init(g_audio.rt, latency_us);
    atomic_store(&g_audio.latency_us, latency_us);
    atomic_store(&g_audio.master, 0.80f);
    atomic_store(&g_audio.buses[0], 0.80f);
    atomic_store(&g_audio.buses[1], 0.60f);
    atomic_store(&g_audio.buses[2], 0.75f);
    atomic_store(&g_audio.buses[3], 0.65f);
    for (int b = 0; b < 4; b++) { atomic_store(&g_audio.bus_lp[b], 1.0f); }
    atomic_store(&g_audio.speech_gain, 1.0f);
    return 1;
}

uint64_t sang_audio_open(void) {
    if (g_audio.opened) { return 1u; }
    if (!sang_audio_prepare()) { return 0u; }
    if (!sang_audio_device_open(atomic_load(&g_audio.latency_us))) {
        sang_audio_release();
        return 0u;
    }
    g_audio.opened = 1;
    return 1u;
}

uint64_t sang_audio_open_null(void) {
    if (g_audio.opened) { return 1u; }
    if (!sang_audio_prepare()) { return 0u; }
    g_audio.null_mode = 1;
    g_audio.opened = 1;
    return 1u;
}

uint64_t sang_audio_start(void) {
    if (!g_audio.opened || g_audio.null_mode || g_audio.started) { return 0u; }
    g_audio.started = 1; // before the thread exists: the clips are frozen
    if (!sang_audio_device_start()) { g_audio.started = 0; }
    return (uint64_t)g_audio.started;
}

uint64_t sang_audio_close(void) {
    if (!g_audio.opened) { return 0u; }
    if (!g_audio.null_mode) { sang_audio_device_close(); }
    sang_audio_release();
    return 1u;
}

uint64_t sang_audio_opened(void) { return g_audio.opened ? 1u : 0u; }

// ---------------------------------------------------------------------------
// Device loss and reopen
// ---------------------------------------------------------------------------
// The device thread reports a durable loss through sang_audio_host_device_lost
// (atomic store only) and exits; the main thread calls sang_audio_maintain once
// per frame, which reopens the output through the system hook
// sang_audio_device_reopen, at most one attempt per SANG_REOPEN_BACKOFF_MS.
// Neither path allocates, locks or blocks in the real-time callback.

// Device thread side (and tests): record a durable loss. No allocation, no
// lock, no blocking.
uint64_t sang_audio_host_device_lost(uint64_t now_ms) {
    atomic_store(&g_audio.device_lost_ms, now_ms != 0u ? now_ms : 1u);
    return 1u;
}

uint64_t sang_audio_device_lost(void) { return atomic_load(&g_audio.device_lost_ms) != 0u ? 1u : 0u; }

uint64_t sang_audio_reopen_attempts(void) { return atomic_load(&g_audio.reopen_attempts); }

uint64_t sang_audio_reopen_ok(void) { return atomic_load(&g_audio.reopen_ok); }

// Test hook, null mode only: 1 makes the simulated reopen fail, 0 (default)
// lets it succeed.
uint64_t sang_audio_test_fail_reopen(uint64_t fail) {
    atomic_store(&g_audio.null_reopen_fail, fail != 0u ? 1u : 0u);
    return 1u;
}

// Main-thread heartbeat, to call once per frame with a monotonic milliseconds
// clock. When a durable loss was reported, tries to reopen the output — first
// attempt one backoff after the loss, then at most one attempt per backoff —
// so a dead device never spins. Returns 1 when the device is back.
uint64_t sang_audio_maintain(uint64_t now_ms) {
    if (!g_audio.opened) { return 0u; }
    uint64_t lost_ms = atomic_load(&g_audio.device_lost_ms);
    if (lost_ms == 0u) { return 0u; }
    uint64_t last = atomic_load(&g_audio.last_reopen_ms);
    uint64_t base = lost_ms > last ? lost_ms : last;
    if (now_ms < base || now_ms - base < SANG_REOPEN_BACKOFF_MS) { return 0u; }
    atomic_store(&g_audio.last_reopen_ms, now_ms);
    atomic_fetch_add(&g_audio.reopen_attempts, 1u);
    int ok = 0;
    if (g_audio.null_mode) {
        ok = atomic_load(&g_audio.null_reopen_fail) == 0u ? 1 : 0;
    } else {
        ok = sang_audio_device_reopen(atomic_load(&g_audio.latency_us));
    }
    if (ok) {
        atomic_store(&g_audio.device_lost_ms, 0u);
        atomic_fetch_add(&g_audio.reopen_ok, 1u);
        return 1u;
    }
    return 0u;
}

// Null mode: mixes N blocks now, in the calling thread.
uint64_t sang_audio_pump(uint64_t blocks) {
    if (!g_audio.opened || !g_audio.null_mode) { return 0u; }
    g_audio.started = 1;
    float block[SANG_AUDIO_BLOCK * 2u];
    for (uint64_t b = 0; b < blocks; b++) {
        sang_audio_host_block(block);
        atomic_fetch_add(&g_audio.frames_written, SANG_AUDIO_BLOCK);
        if (g_audio.dump_cap == 0u) { continue; }
        if (g_audio.dump_frames + SANG_AUDIO_BLOCK > g_audio.dump_cap) {
            uint64_t cap = g_audio.dump_cap * 2u + SANG_AUDIO_BLOCK;
            float *grown = (float *)realloc(g_audio.dump, (size_t)cap * 2u * sizeof(float));
            if (grown == NULL) { return b + 1u; }
            g_audio.dump = grown;
            g_audio.dump_cap = cap;
        }
        memcpy(&g_audio.dump[g_audio.dump_frames * 2u], block, sizeof(block));
        g_audio.dump_frames += SANG_AUDIO_BLOCK;
    }
    return blocks;
}

// Null mode: starts a new recording of the pumped blocks.
uint64_t sang_audio_dump_enable(uint64_t cap_frames) {
    if (!g_audio.opened || !g_audio.null_mode) { return 0u; }
    free(g_audio.dump);
    g_audio.dump_frames = 0u;
    g_audio.dump_cap = cap_frames > 0u ? cap_frames : SANG_AUDIO_RATE;
    g_audio.dump = (float *)malloc((size_t)g_audio.dump_cap * 2u * sizeof(float));
    if (g_audio.dump == NULL) { g_audio.dump_cap = 0u; return 0u; }
    return 1u;
}

uint64_t sang_audio_dump_frames(void) { return g_audio.dump_frames; }

// Copies the recording (interleaved stereo), as much as fits. Returns frames.
uint64_t sang_audio_dump_read(float *out, uint64_t len) {
    uint64_t frames = len / 2u < g_audio.dump_frames ? len / 2u : g_audio.dump_frames;
    if (out == NULL || frames == 0u) { return 0u; }
    memcpy(out, g_audio.dump, (size_t)frames * 2u * sizeof(float));
    return frames;
}

// ---------------------------------------------------------------------------
// Producer
// ---------------------------------------------------------------------------

// Copies a clip, before the start only. Setting an id again replaces it.
uint64_t sang_audio_set_clip(uint64_t id, const float *samples, uint64_t count, uint64_t looped) {
    if (!g_audio.opened || g_audio.started || id >= SANG_MAX_CLIPS || samples == NULL || count == 0u) { return 0u; }
    if (g_audio.bank_len + count > g_audio.bank_cap) {
        uint64_t cap = g_audio.bank_cap * 2u > g_audio.bank_len + count ? g_audio.bank_cap * 2u : g_audio.bank_len + count;
        float *grown = (float *)realloc(g_audio.bank, (size_t)cap * sizeof(float));
        if (grown == NULL) { return 0u; }
        g_audio.bank = grown;
        g_audio.bank_cap = cap;
    }
    memcpy(&g_audio.bank[g_audio.bank_len], samples, (size_t)count * sizeof(float));
    g_audio.clips[id] = (SangClipRef){ .offset = g_audio.bank_len, .len = count, .looped = looped ? 1u : 0u };
    g_audio.bank_len += count;
    if (id >= g_audio.clip_count) { g_audio.clip_count = id + 1u; }
    return 1u;
}

static uint64_t sang_audio_post(SangEvent ev) {
    if (!g_audio.opened) { return 0u; }
    uint64_t head = atomic_load_explicit(&g_audio.events_head, memory_order_relaxed);
    if (head - atomic_load_explicit(&g_audio.events_tail, memory_order_acquire) >= SANG_EVENT_QUEUE) {
        atomic_fetch_add(&g_audio.event_drops, 1u);
        return 0u;
    }
    g_audio.events[head % SANG_EVENT_QUEUE] = ev;
    atomic_store_explicit(&g_audio.events_head, head + 1u, memory_order_release);
    return 1u;
}

static uint8_t sang_audio_byte(uint64_t v) { return (uint8_t)(v > 255u ? 255u : v); }

uint64_t sang_audio_play(uint64_t clip, float gain, float pan, uint64_t prio, uint64_t vary) {
    return sang_audio_post((SangEvent){ .kind = SANG_EV_PLAY, .clip = clip, .gain = gain, .pan = pan, .lp = 1.0f,
                                        .priority = sang_audio_byte(prio), .vary = vary ? 1u : 0u });
}

uint64_t sang_audio_play_occluded(uint64_t clip, float gain, float pan, uint64_t prio, uint64_t vary, float lp) {
    return sang_audio_post((SangEvent){ .kind = SANG_EV_PLAY, .clip = clip, .gain = gain, .pan = pan, .lp = lp,
                                        .priority = sang_audio_byte(prio), .vary = vary ? 1u : 0u });
}

uint64_t sang_audio_play_cut(uint64_t clip, float gain, float pan, uint64_t prio, uint64_t fade) {
    return sang_audio_post((SangEvent){ .kind = SANG_EV_PLAY_CUT, .clip = clip, .gain = gain, .pan = pan, .lp = 1.0f,
                                        .priority = sang_audio_byte(prio), .arg = fade });
}

uint64_t sang_audio_loop_set(uint64_t channel, uint64_t clip, float gain, float pan,
                             uint64_t prio, uint64_t bus, uint64_t active) {
    return sang_audio_post((SangEvent){ .kind = SANG_EV_LOOP_SET, .clip = clip, .gain = gain, .pan = pan, .lp = 1.0f,
                                        .priority = sang_audio_byte(prio), .arg = channel,
                                        .bus = sang_audio_byte(bus), .active = active ? 1u : 0u });
}

uint64_t sang_audio_loop_set_occluded(uint64_t channel, uint64_t clip, float gain, float pan,
                                      uint64_t prio, uint64_t bus, uint64_t active, float lp) {
    return sang_audio_post((SangEvent){ .kind = SANG_EV_LOOP_SET, .clip = clip, .gain = gain, .pan = pan, .lp = lp,
                                        .priority = sang_audio_byte(prio), .arg = channel,
                                        .bus = sang_audio_byte(bus), .active = active ? 1u : 0u });
}

// Per-bus lowpass coefficient (1 = open), read by each block.
uint64_t sang_audio_set_bus_filter(uint64_t bus, float coef) {
    if (bus > 3u || coef != coef) { return 0u; }
    float c = coef < 0.0f ? 0.0f : (coef > 1.0f ? 1.0f : coef);
    atomic_store(&g_audio.bus_lp[bus], c);
    return sang_audio_opened();
}

// Wanted place of the shared reverb (0 = dry), read by each block. Atomic
// store only: no allocation, no lock, no blocking in the real-time path.
uint64_t sang_audio_set_place(uint64_t place) {
    atomic_store(&g_audio.place, (uint32_t)(place > 4u ? 4u : place));
    return sang_audio_opened();
}

// Wanted per-bus send level into the shared reverb, read by each block.
uint64_t sang_audio_set_bus_send(uint64_t bus, float send) {
    if (bus > 3u || send != send) { return 0u; }
    float s = send < 0.0f ? 0.0f : (send > 1.0f ? 1.0f : send);
    atomic_store(&g_audio.bus_send[bus], s);
    return sang_audio_opened();
}

// Mix cost of the last block and worst since open, in microseconds.
uint64_t sang_audio_mix_us_last(void) { return atomic_load(&g_audio.mix_ns_last) / 1000u; }

uint64_t sang_audio_mix_us_worst(void) { return atomic_load(&g_audio.mix_ns_worst) / 1000u; }

// Blocks whose mix exceeded the buffer deadline (512 frames at 48 kHz).
uint64_t sang_audio_blocks_over_deadline(void) { return atomic_load(&g_audio.blocks_over); }

// Appends to a ring what fits and returns it. `width` floats per frame.
static uint64_t sang_audio_push(float *ring, uint64_t cap, uint64_t width, _Atomic uint64_t *head_at,
                                _Atomic uint64_t *tail_at, const float *samples, uint64_t frames) {
    if (!g_audio.opened || samples == NULL) { return 0u; }
    uint64_t head = atomic_load_explicit(head_at, memory_order_relaxed);
    uint64_t room = cap - (head - atomic_load_explicit(tail_at, memory_order_acquire));
    uint64_t n = frames < room ? frames : room;
    uint64_t pos = head % cap;
    uint64_t first = cap - pos < n ? cap - pos : n;
    memcpy(&ring[pos * width], samples, (size_t)(first * width) * sizeof(float));
    memcpy(ring, &samples[first * width], (size_t)((n - first) * width) * sizeof(float));
    atomic_store_explicit(head_at, head + n, memory_order_release);
    return n;
}

uint64_t sang_audio_submit_music(const float *samples, uint64_t count) {
    uint64_t n = sang_audio_push(g_audio.music, SANG_MUSIC_FRAMES, 2u, &g_audio.music_head, &g_audio.music_tail,
                                 samples, count / 2u);
    atomic_fetch_add(&g_audio.music_submitted, n);
    return n;
}

uint64_t sang_audio_submit_speech(const float *samples, uint64_t count) {
    return sang_audio_push(g_audio.speech, SANG_SPEECH_FRAMES, 1u, &g_audio.speech_head, &g_audio.speech_tail,
                           samples, count);
}

uint64_t sang_audio_music_buffered(void) {
    // The tail first: the head can only be further when it is read.
    uint64_t tail = atomic_load_explicit(&g_audio.music_tail, memory_order_acquire);
    return atomic_load_explicit(&g_audio.music_head, memory_order_acquire) - tail;
}

uint64_t sang_audio_speech_buffered(void) {
    uint64_t tail = atomic_load_explicit(&g_audio.speech_tail, memory_order_acquire);
    uint64_t cut = atomic_load_explicit(&g_audio.speech_cut, memory_order_acquire);
    uint64_t head = atomic_load_explicit(&g_audio.speech_head, memory_order_acquire);
    uint64_t from = tail > cut ? tail : cut;
    return head > from ? head - from : 0u;
}

uint64_t sang_audio_cut_speech(void) {
    if (!g_audio.opened) { return 0u; }
    atomic_store_explicit(&g_audio.speech_cut, atomic_load_explicit(&g_audio.speech_head, memory_order_relaxed),
                          memory_order_release);
    return 1u;
}

uint64_t sang_audio_stop_all(void) {
    (void)sang_audio_cut_speech();
    return sang_audio_post((SangEvent){ .kind = SANG_EV_STOP_ALL, .lp = 1.0f });
}

uint64_t sang_audio_pause_speech(uint64_t paused) {
    atomic_store(&g_audio.speech_paused, paused ? 1u : 0u);
    return sang_audio_opened();
}

// Volumes and gains are bounded by the mixer.
uint64_t sang_audio_set_speech_gain(float gain) {
    atomic_store(&g_audio.speech_gain, gain);
    return sang_audio_opened();
}

uint64_t sang_audio_set_volumes(float master, float fx, float music, float iface, float amb) {
    atomic_store(&g_audio.master, master);
    atomic_store(&g_audio.buses[0], fx);
    atomic_store(&g_audio.buses[1], music);
    atomic_store(&g_audio.buses[2], iface);
    atomic_store(&g_audio.buses[3], amb);
    return sang_audio_opened();
}

uint64_t sang_audio_set_duck(uint64_t ducked) {
    atomic_store(&g_audio.ducked, ducked ? 1u : 0u);
    return sang_audio_opened();
}

// ---------------------------------------------------------------------------
// Readback
// ---------------------------------------------------------------------------

uint64_t sang_audio_speech_level(void) { return atomic_load(&g_audio.speech_level); }

uint64_t sang_audio_time_frames(void) { return atomic_load(&g_audio.time_frames); }

uint64_t sang_audio_buffer_ms(void) { return atomic_load(&g_audio.latency_us) / 1000u; }

// out[0]=opened, [1]=frames_written, [2]=misses, [3]=event_drops,
// [4]=music_buffered, [5]=music_gaps, [6]=peaks_over_ceil, [7]=plays_accepted,
// [8]=plays_refused, [9]=voices_active, [10]=queued_max, [11]=time_frames,
// [12]=music_submitted, [13]=blocks_rendered, [14]=mode(0=device,1=null),
// [15]=clip_count.
uint64_t sang_audio_stats(uint64_t *out, uint64_t cap) {
    if (out == NULL || cap < SANG_STATS_CAP) { return 0u; }
    out[0] = sang_audio_opened();
    out[1] = atomic_load(&g_audio.frames_written);
    out[2] = atomic_load(&g_audio.misses);
    out[3] = atomic_load(&g_audio.event_drops);
    out[4] = sang_audio_music_buffered();
    out[5] = atomic_load(&g_audio.music_gaps);
    out[6] = atomic_load(&g_audio.peaks_over_ceil);
    out[7] = atomic_load(&g_audio.plays_accepted);
    out[8] = atomic_load(&g_audio.plays_refused);
    out[9] = atomic_load(&g_audio.voices_active);
    out[10] = atomic_load(&g_audio.queued_max);
    out[11] = atomic_load(&g_audio.time_frames);
    out[12] = atomic_load(&g_audio.music_submitted);
    out[13] = atomic_load(&g_audio.blocks_rendered);
    out[14] = g_audio.null_mode ? 1u : 0u;
    out[15] = g_audio.clip_count;
    return 1u;
}
