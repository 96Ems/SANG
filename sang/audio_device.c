// SANG audio device backend (package sang, FFI C) — ALSA "default" output,
// dedicated audio thread that MIXES itself (audio_mixer.c): the main thread only
// posts events (lock-free SPSC queue) and submits the
// music (SPSC ring). No allocation or lock in the audio thread.
// Silent open (returns 0) if no device: the game continues
// without error. "null" mode with no device or thread for
// deterministic tests (sang_audio_open_null + sang_audio_pump + WAV dump).
#define _POSIX_C_SOURCE 200809L
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <time.h>
#include "audio_mixer.h"

#define SANG_AUDIO_LATENCY_US 25000u
#define SANG_AUDIO_WAV_PATH_MAX 1024u
#define SANG_STATS_CAP 16u

// Adaptive buffer: level steps up (base + 10 ms, max base + 20 ms)
// after two xruns in a 10 s window, and steps back down after
// two minutes without xrun. Step-up is re-negotiated at xrun time (the
// buffer is empty then: no added gap); step-down goes through a
// fade out/in around the re-negotiation (no click).
#define SANG_ADAPT_WINDOW_MS 10000u
#define SANG_ADAPT_CLEAN_MS 120000u
#define SANG_ADAPT_STEP_US 10000u
#define SANG_ADAPT_MAX_LEVEL 2u
#define SANG_FADE_FRAMES 1920u

typedef struct {
    _Atomic uint64_t level;
    uint64_t base_us;
    uint64_t window_start_ms;
    uint64_t window_xruns;
    uint64_t last_xrun_ms;
} SangAdapt;

static uint64_t sang_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void sang_adapt_init(SangAdapt *a, uint64_t base_us) {
    atomic_init(&a->level, 0u);
    a->base_us = base_us;
    a->window_start_ms = 0u;
    a->window_xruns = 0u;
    a->last_xrun_ms = 0u;
}

static uint64_t sang_adapt_latency_us(const SangAdapt *a) {
    uint64_t us = a->base_us + atomic_load(&a->level) * SANG_ADAPT_STEP_US;
    if (us > 60000u) { us = 60000u; }
    return us;
}

// Returns 1 if level steps up (two xruns in the 10 s window).
static int sang_adapt_on_xrun(SangAdapt *a, uint64_t now_ms) {
    if (now_ms - a->window_start_ms > SANG_ADAPT_WINDOW_MS) {
        a->window_start_ms = now_ms;
        a->window_xruns = 0u;
    }
    a->window_xruns += 1u;
    a->last_xrun_ms = now_ms;
    uint64_t lvl = atomic_load(&a->level);
    if (a->window_xruns >= 2u && lvl < SANG_ADAPT_MAX_LEVEL) {
        atomic_store(&a->level, lvl + 1u);
        a->window_start_ms = now_ms;
        a->window_xruns = 0u;
        return 1;
    }
    return 0;
}

// Returns 1 if level steps down (two minutes without xrun).
static int sang_adapt_tick(SangAdapt *a, uint64_t now_ms) {
    uint64_t lvl = atomic_load(&a->level);
    if (lvl > 0u && now_ms - a->last_xrun_ms >= SANG_ADAPT_CLEAN_MS) {
        atomic_store(&a->level, lvl - 1u);
        a->last_xrun_ms = now_ms;
        a->window_start_ms = now_ms;
        a->window_xruns = 0u;
        return 1;
    }
    return 0;
}

// Re-negotiates device latency (drop + set_params). Only call when
// buffer is empty (xrun) or during a fade (step-down).
static int sang_reconfigure(snd_pcm_t *pcm, uint64_t latency_us) {
    if (snd_pcm_drop(pcm) < 0) { return -1; }
    return snd_pcm_set_params(pcm, SND_PCM_FORMAT_FLOAT_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                              2u, SANG_RATE, 1, (unsigned)latency_us);
}

typedef struct {
    SangMixer mixer;
    snd_pcm_t *pcm;
    pthread_t thread;
    _Atomic int running;
    int thread_started;
    int null_mode;
    int opened;
    SangAdapt adapt;
    int fade_dir;      // fil audio : 0 aucun, -1 fondu sortant, +1 fondu entrant
    float fade_gain;
    int fade_done;
    // null mode dump (interleaved mixed output)
    float *dump;
    uint64_t dump_frames;
    uint64_t dump_cap;
} SangAudioDevice;

static SangAudioDevice g_audio = {0};

static void *sang_audio_thread_main(void *arg) {
    (void)arg;
    float block[SANG_BLOCK * 2u];
    while (atomic_load_explicit(&g_audio.running, memory_order_acquire)) {
        sang_mixer_process_events(&g_audio.mixer);
        sang_mixer_render_block(&g_audio.mixer, block);
        // Buffer fade-down/fade-up (audio thread only).
        if (g_audio.fade_dir != 0) {
            float step = (float)SANG_BLOCK / (float)SANG_FADE_FRAMES;
            for (uint64_t i = 0u; i < SANG_BLOCK * 2u; i++) { block[i] *= g_audio.fade_gain; }
            if (g_audio.fade_dir < 0) {
                g_audio.fade_gain -= step;
                if (g_audio.fade_gain <= 0.0f) {
                    g_audio.fade_gain = 0.0f;
                    g_audio.fade_dir = 0;
                    g_audio.fade_done = 1;
                }
            } else {
                g_audio.fade_gain += step;
                if (g_audio.fade_gain >= 1.0f) {
                    g_audio.fade_gain = 1.0f;
                    g_audio.fade_dir = 0;
                }
            }
        }
        snd_pcm_t *pcm = g_audio.pcm;
        if (pcm == NULL) { continue; }
        snd_pcm_sframes_t wr = snd_pcm_writei(pcm, block, SANG_BLOCK);
        int xrun_iter = 0;
        if (wr < 0) {
            if (wr == -EPIPE || wr == -ESTRPIPE) {
                atomic_fetch_add(&g_audio.mixer.st_xruns, 1u);
                xrun_iter = 1;
            }
            int rec = snd_pcm_recover(pcm, (int)wr, 1);
            if (rec >= 0) {
                wr = snd_pcm_writei(pcm, block, SANG_BLOCK);
            } else {
                atomic_fetch_add(&g_audio.mixer.st_xruns, 1u);
                xrun_iter = 1;
                wr = -1;
            }
        }
        if (wr > 0) {
            atomic_fetch_add(&g_audio.mixer.st_frames_written, (uint64_t)wr);
            snd_pcm_sframes_t d = 0;
            if (snd_pcm_delay(pcm, &d) == 0 && d > 0) {
                uint64_t dm = atomic_load(&g_audio.mixer.st_plug_delay_max);
                while ((uint64_t)d > dm) {
                    if (atomic_compare_exchange_weak(&g_audio.mixer.st_plug_delay_max, &dm, (uint64_t)d)) { break; }
                }
            }
        } else {
            atomic_fetch_add(&g_audio.mixer.st_xruns, 1u);
            xrun_iter = 1;
        }
        uint64_t now = sang_now_ms();
        if (xrun_iter && sang_adapt_on_xrun(&g_audio.adapt, now)) {
            // Level step-up: the xrun just emptied the buffer, the
            // re-negotiation adds no audible gap.
            (void)sang_reconfigure(pcm, sang_adapt_latency_us(&g_audio.adapt));
            wr = snd_pcm_writei(pcm, block, SANG_BLOCK);
            if (wr > 0) {
                atomic_fetch_add(&g_audio.mixer.st_frames_written, (uint64_t)wr);
            }
        }
        if (g_audio.fade_dir == 0 && !g_audio.fade_done && sang_adapt_tick(&g_audio.adapt, now)) {
            // Level step-down: fade out; the re-negotiation will
            // happen when the fade is done (fade_done).
            g_audio.fade_dir = -1;
            g_audio.fade_gain = 1.0f;
        }
        if (g_audio.fade_done) {
            g_audio.fade_done = 0;
            (void)sang_reconfigure(pcm, sang_adapt_latency_us(&g_audio.adapt));
            g_audio.fade_dir = 1;
            g_audio.fade_gain = 0.0f;
        }
    }
    return NULL;
}

static unsigned sang_latency_us(void) {
    const char *e = getenv("SANG_AUDIO_LATENCY_US");
    if (e != NULL) {
        long v = atol(e);
        if (v >= 5000 && v <= 60000) { return (unsigned)v; }
    }
    return SANG_AUDIO_LATENCY_US;
}

uint64_t sang_audio_open(void) {
    if (g_audio.opened) { return 1u; }
    sang_mixer_init(&g_audio.mixer);
    sang_adapt_init(&g_audio.adapt, sang_latency_us());
    g_audio.fade_dir = 0;
    g_audio.fade_gain = 1.0f;
    g_audio.fade_done = 0;
    snd_pcm_t *pcm = NULL;
    int rc = snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
    if (rc < 0 || pcm == NULL) {
        sang_mixer_destroy(&g_audio.mixer);
        return 0u;
    }
    rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_FLOAT_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                            2u, SANG_RATE, 1, sang_latency_us());
    if (rc < 0) {
        snd_pcm_close(pcm);
        sang_mixer_destroy(&g_audio.mixer);
        return 0u;
    }
    (void)snd_pcm_prepare(pcm);
    g_audio.pcm = pcm;
    g_audio.null_mode = 0;
    g_audio.opened = 1;
    atomic_store(&g_audio.running, 0);
    return 1u;
}

uint64_t sang_audio_start(void) {
    if (!g_audio.opened || g_audio.null_mode || g_audio.thread_started) { return 0u; }
    g_audio.mixer.clips_locked = 1;
    atomic_store_explicit(&g_audio.running, 1, memory_order_release);
    if (pthread_create(&g_audio.thread, NULL, sang_audio_thread_main, NULL) != 0) {
        atomic_store(&g_audio.running, 0);
        return 0u;
    }
    g_audio.thread_started = 1;
    return 1u;
}

uint64_t sang_audio_open_null(void) {
    if (g_audio.opened) { return 1u; }
    sang_mixer_init(&g_audio.mixer);
    sang_adapt_init(&g_audio.adapt, sang_latency_us());
    g_audio.null_mode = 1;
    g_audio.opened = 1;
    return 1u;
}

uint64_t sang_audio_close(void) {
    int had = g_audio.opened ? 1 : 0;
    if (g_audio.thread_started) {
        atomic_store_explicit(&g_audio.running, 0, memory_order_release);
        pthread_join(g_audio.thread, NULL);
        g_audio.thread_started = 0;
    }
    if (g_audio.pcm != NULL) {
        snd_pcm_drop(g_audio.pcm);
        snd_pcm_close(g_audio.pcm);
        g_audio.pcm = NULL;
    }
    if (g_audio.opened) {
        sang_mixer_destroy(&g_audio.mixer);
    }
    free(g_audio.dump);
    g_audio.dump = NULL;
    g_audio.dump_frames = 0u;
    g_audio.dump_cap = 0u;
    g_audio.opened = 0;
    g_audio.null_mode = 0;
    return had ? 1u : 0u;
}

uint64_t sang_audio_opened(void) {
    return g_audio.opened ? 1u : 0u;
}

// Null mode: pumps N mix blocks synchronously and deterministically.
uint64_t sang_audio_pump(uint64_t blocks) {
    if (!g_audio.opened || !g_audio.null_mode) { return 0u; }
    g_audio.mixer.clips_locked = 1;
    float block[SANG_BLOCK * 2u];
    for (uint64_t b = 0; b < blocks; b++) {
        sang_mixer_process_events(&g_audio.mixer);
        sang_mixer_render_block(&g_audio.mixer, block);
        atomic_fetch_add(&g_audio.mixer.st_frames_written, SANG_BLOCK);
        if (g_audio.dump_cap > 0u) {
            if (g_audio.dump_frames + SANG_BLOCK > g_audio.dump_cap) {
                uint64_t ncap = g_audio.dump_cap * 2u;
                float *nd = (float *)realloc(g_audio.dump, (size_t)ncap * 2u * sizeof(float));
                if (nd == NULL) { break; }
                g_audio.dump = nd;
                g_audio.dump_cap = ncap;
            }
            memcpy(&g_audio.dump[g_audio.dump_frames * 2u], block, (size_t)SANG_BLOCK * 2u * sizeof(float));
            g_audio.dump_frames += SANG_BLOCK;
        }
    }
    return blocks;
}

// Enables null mode dump (initial capacity in frames).
uint64_t sang_audio_dump_enable(uint64_t cap_frames) {
    if (!g_audio.opened || !g_audio.null_mode) { return 0u; }
    free(g_audio.dump);
    g_audio.dump = NULL;
    g_audio.dump_frames = 0u;
    g_audio.dump_cap = cap_frames > 0u ? cap_frames : 48000u;
    g_audio.dump = (float *)malloc((size_t)g_audio.dump_cap * 2u * sizeof(float));
    if (g_audio.dump == NULL) { g_audio.dump_cap = 0u; return 0u; }
    return 1u;
}

uint64_t sang_audio_set_clip(uint64_t id, const float *samples, uint64_t count, uint64_t looped) {
    if (!g_audio.opened) { return 0u; }
    return sang_mixer_set_clip(&g_audio.mixer, id, samples, count, looped ? 1 : 0);
}

uint64_t sang_audio_play(uint64_t clip, float gain, float pan, uint64_t prio, uint64_t vary) {
    if (!g_audio.opened) { return 0u; }
    SangEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SANG_EV_PLAY;
    ev.clip = clip;
    ev.gain = gain;
    ev.pan = pan;
    ev.prio = (uint8_t)(prio > 255u ? 255u : prio);
    ev.vary = vary ? 1u : 0u;
    return sang_mixer_post(&g_audio.mixer, &ev);
}

uint64_t sang_audio_play_cut(uint64_t clip, float gain, float pan, uint64_t prio, uint64_t fade) {
    if (!g_audio.opened) { return 0u; }
    SangEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SANG_EV_PLAY_CUT;
    ev.clip = clip;
    ev.gain = gain;
    ev.pan = pan;
    ev.prio = (uint8_t)(prio > 255u ? 255u : prio);
    ev.a = fade;
    return sang_mixer_post(&g_audio.mixer, &ev);
}

uint64_t sang_audio_loop_set(uint64_t channel, uint64_t clip, float gain, float pan,
                             uint64_t prio, uint64_t bus, uint64_t active) {
    if (!g_audio.opened) { return 0u; }
    SangEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SANG_EV_LOOP_SET;
    ev.a = channel;
    ev.clip = clip;
    ev.gain = gain;
    ev.pan = pan;
    ev.prio = (uint8_t)(prio > 255u ? 255u : prio);
    ev.bus = (uint8_t)(bus > 3u ? 3u : bus);
    ev.active = active ? 1u : 0u;
    return sang_mixer_post(&g_audio.mixer, &ev);
}

uint64_t sang_audio_stop_all(void) {
    if (!g_audio.opened) { return 0u; }
    SangEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SANG_EV_STOP_ALL;
    sang_mixer_cut_speech(&g_audio.mixer);
    return sang_mixer_post(&g_audio.mixer, &ev);
}

uint64_t sang_audio_submit_speech(const float *samples, uint64_t count) {
    if (!g_audio.opened || samples == NULL) { return 0u; }
    return sang_mixer_submit_speech(&g_audio.mixer, samples, count);
}

uint64_t sang_audio_speech_buffered(void) {
    if (!g_audio.opened) { return 0u; }
    return sang_mixer_speech_buffered(&g_audio.mixer);
}

uint64_t sang_audio_cut_speech(void) {
    if (!g_audio.opened) { return 0u; }
    sang_mixer_cut_speech(&g_audio.mixer);
    return 1u;
}

uint64_t sang_audio_pause_speech(uint64_t paused) {
    if (!g_audio.opened) { return 0u; }
    sang_mixer_pause_speech(&g_audio.mixer, paused ? 1 : 0);
    return 1u;
}

uint64_t sang_audio_set_speech_gain(float gain) {
    if (!g_audio.opened) { return 0u; }
    sang_mixer_set_speech_gain(&g_audio.mixer, gain);
    return 1u;
}

uint64_t sang_audio_speech_level(void) {
    if (!g_audio.opened) { return 0u; }
    return atomic_load(&g_audio.mixer.s_level);
}

uint64_t sang_audio_set_volumes(float master, float fx, float music, float iface, float amb) {
    if (!g_audio.opened) { return 0u; }
    sang_mixer_set_volumes(&g_audio.mixer, master, fx, music, iface, amb);
    return 1u;
}

uint64_t sang_audio_set_duck(uint64_t ducked) {
    if (!g_audio.opened) { return 0u; }
    sang_mixer_set_duck(&g_audio.mixer, ducked ? 1 : 0);
    return 1u;
}

uint64_t sang_audio_submit_music(const float *samples, uint64_t count) {
    if (!g_audio.opened || samples == NULL) { return 0u; }
    return sang_mixer_submit_music(&g_audio.mixer, samples, count / 2u);
}

uint64_t sang_audio_music_buffered(void) {
    if (!g_audio.opened) { return 0u; }
    return sang_mixer_music_buffered(&g_audio.mixer);
}

uint64_t sang_audio_time_frames(void) {
    if (!g_audio.opened) { return 0u; }
    return g_audio.mixer.time_frames;
}

// Current buffer latency in ms (adaptation level), for metrics.
uint64_t sang_audio_buffer_ms(void) {
    if (!g_audio.opened) { return 0u; }
    return sang_adapt_latency_us(&g_audio.adapt) / 1000u;
}

// Test hook: drives the adaptation state machine without a device.
// op 0 = init(base_us), 1 = xrun(now_ms), 2 = tick(now_ms), 3 = latence_us.
// Returns the current latency in µs.
static SangAdapt g_adapt_probe;
uint64_t sang_audio_adapt_probe(uint64_t op, uint64_t arg) {
    switch (op) {
        case 0u: sang_adapt_init(&g_adapt_probe, arg); break;
        case 1u: (void)sang_adapt_on_xrun(&g_adapt_probe, arg); break;
        case 2u: (void)sang_adapt_tick(&g_adapt_probe, arg); break;
        case 3u: break;
        default: return 0u;
    }
    return sang_adapt_latency_us(&g_adapt_probe);
}

// out[0]=opened, [1]=frames_written, [2]=xruns, [3]=event_drops,
// [4]=music_buffered, [5]=music_gaps, [6]=peaks_over_ceil, [7]=plays_accepted,
// [8]=plays_refused, [9]=voices_active, [10]=plug_delay_max, [11]=time_frames,
// [12]=music_submitted, [13]=blocks_rendered, [14]=mode(0=ALSA,1=null),
// [15]=clip_count.
uint64_t sang_audio_stats(uint64_t *out, uint64_t cap) {
    if (out == NULL || cap < SANG_STATS_CAP) { return 0u; }
    SangMixer *m = &g_audio.mixer;
    out[0] = g_audio.opened ? 1u : 0u;
    out[1] = atomic_load(&m->st_frames_written);
    out[2] = atomic_load(&m->st_xruns);
    out[3] = atomic_load(&m->st_event_drops);
    out[4] = g_audio.opened ? sang_mixer_music_buffered(m) : 0u;
    out[5] = atomic_load(&m->st_music_gaps);
    out[6] = atomic_load(&m->st_peaks_over_ceil);
    out[7] = atomic_load(&m->st_plays_accepted);
    out[8] = atomic_load(&m->st_plays_refused);
    out[9] = atomic_load(&m->st_voices_active);
    out[10] = atomic_load(&m->st_plug_delay_max);
    out[11] = m->time_frames;
    out[12] = atomic_load(&m->st_music_submitted);
    out[13] = atomic_load(&m->st_blocks_rendered);
    out[14] = g_audio.null_mode ? 1u : 0u;
    out[15] = m->clip_count;
    return 1u;
}

static void sang_audio_write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void sang_audio_write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static uint64_t sang_write_wav_interleaved(const char *path, const float *inter, uint64_t frames) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) { return 0u; }
    uint32_t data_bytes = (uint32_t)(frames * 4u);
    uint8_t h[44];
    memcpy(h + 0, "RIFF", 4);
    sang_audio_write_u32_le(h + 4, 36u + data_bytes);
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    sang_audio_write_u32_le(h + 16, 16u);
    sang_audio_write_u16_le(h + 20, 1u);
    sang_audio_write_u16_le(h + 22, 2u);
    sang_audio_write_u32_le(h + 24, SANG_RATE);
    sang_audio_write_u32_le(h + 28, SANG_RATE * 4u);
    sang_audio_write_u16_le(h + 32, 4u);
    sang_audio_write_u16_le(h + 34, 16u);
    memcpy(h + 36, "data", 4);
    sang_audio_write_u32_le(h + 40, data_bytes);
    if (fwrite(h, 1, 44, f) != 44u) { fclose(f); return 0u; }
    uint8_t chunk[4096];
    uint64_t i = 0u;
    while (i < frames) {
        uint64_t n = frames - i;
        if (n > 1024u) { n = 1024u; }
        for (uint64_t k = 0; k < n; k++) {
            float lf = inter[(i + k) * 2u];
            float rf = inter[(i + k) * 2u + 1u];
            if (!isfinite(lf)) { lf = 0.0f; }
            if (!isfinite(rf)) { rf = 0.0f; }
            if (lf > 1.0f) { lf = 1.0f; }
            if (lf < -1.0f) { lf = -1.0f; }
            if (rf > 1.0f) { rf = 1.0f; }
            if (rf < -1.0f) { rf = -1.0f; }
            int32_t li = (int32_t)(lf * 32767.0f);
            int32_t ri = (int32_t)(rf * 32767.0f);
            sang_audio_write_u16_le(chunk + k * 4u, (uint16_t)(li & 0xFFFF));
            sang_audio_write_u16_le(chunk + k * 4u + 2u, (uint16_t)(ri & 0xFFFF));
        }
        if (fwrite(chunk, 4, (size_t)n, f) != (size_t)n) { fclose(f); return 0u; }
        i += n;
    }
    if (fclose(f) != 0) { return 0u; }
    return 1u;
}

// Null mode dump (mixed output) to stereo PCM16 WAV.
uint64_t sang_audio_dump_wav(const uint8_t *path, uint64_t path_len) {
    if (!g_audio.opened || !g_audio.null_mode || path == NULL || path_len == 0u || path_len >= SANG_AUDIO_WAV_PATH_MAX) { return 0u; }
    char buf[SANG_AUDIO_WAV_PATH_MAX];
    memcpy(buf, path, (size_t)path_len);
    buf[path_len] = '\0';
    return sang_write_wav_interleaved(buf, g_audio.dump, g_audio.dump_frames);
}

// Writes a stereo PCM16 WAV without opening any device (headless dump).
uint64_t sang_audio_write_wav(const uint8_t *path, uint64_t path_len,
                              const float *left, uint64_t left_len,
                              const float *right, uint64_t right_len) {
    if (path == NULL || path_len == 0u || path_len >= SANG_AUDIO_WAV_PATH_MAX) { return 0u; }
    if (left == NULL || right == NULL) { return 0u; }
    uint64_t frames = left_len < right_len ? left_len : right_len;
    if (frames > 0x1FFFFFFFu) { return 0u; }
    char path_buf[SANG_AUDIO_WAV_PATH_MAX];
    memcpy(path_buf, path, (size_t)path_len);
    path_buf[path_len] = '\0';
    float *inter = (float *)malloc((size_t)frames * 2u * sizeof(float));
    if (inter == NULL) { return 0u; }
    for (uint64_t i = 0; i < frames; i++) {
        inter[i * 2u] = left[i];
        inter[i * 2u + 1u] = right[i];
    }
    uint64_t ok = sang_write_wav_interleaved(path_buf, inter, frames);
    free(inter);
    return ok;
}

