// SANG audio — Linux output (ALSA "default"). Opens the device and runs the
// thread that writes the blocks mixed by the host; see audio_device.h.
#define _POSIX_C_SOURCE 200809L
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include "audio_device.h"
#include "cpu_scope.h"

// Consecutive failed blocks before the device is declared durably lost.
#define SANG_ALSA_MAX_FAILS 32u

static struct {
    snd_pcm_t *pcm;
    pthread_t thread;
    _Atomic int running;
    int started;
} g_alsa;

static int sang_alsa_negotiate(snd_pcm_t *pcm, uint64_t latency_us) {
    return snd_pcm_set_params(pcm, SND_PCM_FORMAT_FLOAT_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                              2u, SANG_AUDIO_RATE, 1, (unsigned)latency_us);
}

static uint64_t sang_alsa_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void *sang_alsa_thread(void *arg) {
    (void)arg;
    snd_pcm_t *pcm = g_alsa.pcm;
    float block[SANG_AUDIO_BLOCK * 2u];
    uint64_t fails = 0u;
    while (atomic_load_explicit(&g_alsa.running, memory_order_acquire)) {
        sang_audio_host_block(block);
        uint64_t misses = 0u;
        uint64_t write_t0 = sang_cpu_scope_begin(SANG_CPU_SCOPE_AUDIO_WRITE);
        snd_pcm_sframes_t wrote = snd_pcm_writei(pcm, block, SANG_AUDIO_BLOCK);
        sang_cpu_scope_end(SANG_CPU_SCOPE_AUDIO_WRITE, write_t0);
        if (wrote < 0) {
            misses += (wrote == -EPIPE || wrote == -ESTRPIPE) ? 1u : 0u;
            if (snd_pcm_recover(pcm, (int)wrote, 1) >= 0) {
                wrote = snd_pcm_writei(pcm, block, SANG_AUDIO_BLOCK);
            } else {
                misses += 1u;
            }
        }
        if (wrote <= 0) { misses += 1u; }
        // Durable loss: unplugged device (-ENODEV/-EBADFD) or a long streak of
        // failed blocks. The thread reports it and stops — no spin, no blocking,
        // no allocation in this real-time loop; the main thread reopens the
        // device through sang_audio_device_reopen (see audio_device.h).
        if (wrote < 0) {
            int err = (int)wrote;
            fails += 1u;
            if (err == -ENODEV || err == -EBADFD || fails >= SANG_ALSA_MAX_FAILS) {
                sang_audio_host_device_lost(sang_alsa_now_ms());
                break;
            }
        } else {
            fails = 0u;
        }
        snd_pcm_sframes_t queued = 0;
        if (wrote <= 0 || snd_pcm_delay(pcm, &queued) != 0 || queued < 0) { queued = 0; }

        uint64_t latency_us = sang_audio_host_written(sang_alsa_now_ms(), wrote > 0 ? (uint64_t)wrote : 0u,
                                                      misses, (uint64_t)queued);
        if (latency_us != 0u && snd_pcm_drop(pcm) >= 0) {
            if (sang_alsa_negotiate(pcm, latency_us) < 0) {
                // The device refused the new latency: durable loss.
                sang_audio_host_device_lost(sang_alsa_now_ms());
                break;
            }
            // After a miss the drop lost this block: play it again.
            if (misses > 0u) {
                wrote = snd_pcm_writei(pcm, block, SANG_AUDIO_BLOCK);
                if (wrote > 0) { (void)sang_audio_host_written(sang_alsa_now_ms(), (uint64_t)wrote, 0u, 0u); }
            }
        }
    }
    return NULL;
}

int sang_audio_device_open(uint64_t latency_us) {
    snd_pcm_t *pcm = NULL;
    if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0 || pcm == NULL) { return 0; }
    if (sang_alsa_negotiate(pcm, latency_us) < 0) {
        snd_pcm_close(pcm);
        return 0;
    }
    (void)snd_pcm_prepare(pcm);
    g_alsa.pcm = pcm;
    return 1;
}

int sang_audio_device_start(void) {
    if (g_alsa.pcm == NULL || g_alsa.started) { return 0; }
    atomic_store_explicit(&g_alsa.running, 1, memory_order_release);
    if (pthread_create(&g_alsa.thread, NULL, sang_alsa_thread, NULL) != 0) {
        atomic_store(&g_alsa.running, 0);
        return 0;
    }
    g_alsa.started = 1;
    return 1;
}

void sang_audio_device_close(void) {
    if (g_alsa.started) {
        atomic_store_explicit(&g_alsa.running, 0, memory_order_release);
        pthread_join(g_alsa.thread, NULL);
        g_alsa.started = 0;
    }
    if (g_alsa.pcm != NULL) {
        snd_pcm_drop(g_alsa.pcm);
        snd_pcm_close(g_alsa.pcm);
        g_alsa.pcm = NULL;
    }
}

// Main thread only, after a durable loss reported by the device thread: join
// it, close the dead handle, open and negotiate a new one, restart the thread.
// Returns 1 when the device thread runs again, 0 when the device is still
// gone (the host retries later, backoff-gated). May block and allocate: it is
// not the real-time callback.
int sang_audio_device_reopen(uint64_t latency_us) {
    if (g_alsa.started) {
        atomic_store_explicit(&g_alsa.running, 0, memory_order_release);
        pthread_join(g_alsa.thread, NULL);
        g_alsa.started = 0;
    }
    if (g_alsa.pcm != NULL) {
        snd_pcm_close(g_alsa.pcm);
        g_alsa.pcm = NULL;
    }
    if (!sang_audio_device_open(latency_us)) { return 0; }
    return sang_audio_device_start();
}
