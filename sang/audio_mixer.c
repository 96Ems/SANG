// SANG audio mixer — implementation (see audio_mixer.h). Faithful port of
// the Blood mixer (sang/audio.blood) on the dedicated audio thread: same ramps,
// same policies (throttling, voice stealing, per-clip ceiling, releases),
// same soft limiter. No allocation or lock in the audio thread.
#include "audio_mixer.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define SANG_PI 3.14159265358979323846f

static float move_toward(float cur, float target, float max_delta) {
    if (max_delta <= 0.0f) { return cur; }
    if (cur < target) { return fminf(target, cur + max_delta); }
    if (cur > target) { return fmaxf(target, cur - max_delta); }
    return cur;
}

float sang_mixer_limit(float x) {
    if (!isfinite(x)) { return 0.0f; }
    float a = fabsf(x);
    if (a <= SANG_LIMIT_KNEE) { return x; }
    float over = a - SANG_LIMIT_KNEE;
    float room = SANG_LIMIT_CEIL - SANG_LIMIT_KNEE;
    float y = SANG_LIMIT_KNEE + over / (1.0f + over / room);
    return x < 0.0f ? -y : y;
}

static float clampf(float x, float lo, float hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

static uint64_t next_u64(uint64_t state, float *unit) {
    uint64_t next = state * 6364136223846793005ULL + 1442695040888963407ULL;
    *unit = (float)(next >> 40) / 16777216.0f;
    return next;
}

void sang_mixer_init(SangMixer *m) {
    memset(m, 0, sizeof(*m));
    atomic_store(&m->master, 0.80f);
    atomic_store(&m->buses[0], 0.80f);
    atomic_store(&m->buses[1], 0.60f);
    atomic_store(&m->buses[2], 0.75f);
    atomic_store(&m->buses[3], 0.65f);
    atomic_store(&m->duck_target, 1.0f);
    m->master_cur = 0.80f;
    m->buses_cur[0] = 0.80f;
    m->buses_cur[1] = 0.60f;
    m->buses_cur[2] = 0.75f;
    m->buses_cur[3] = 0.65f;
    m->duck_cur = 1.0f;
    m->variation_state = 0x9E3779B97F4A7C15ULL;
    m->music = (float *)malloc((size_t)SANG_MUSIC_CAP_FRAMES * 2u * sizeof(float));
    if (m->music == NULL) { m->music = NULL; }
    atomic_store(&m->s_gain, 1.0f);
    m->s_cut_gain = 1.0f;
    m->s_pause_gain = 1.0f;
    m->s_duck_music = 1.0f;
    m->s_duck_ambience = 1.0f;
    m->speech = (float *)malloc((size_t)SANG_SPEECH_CAP_FRAMES * sizeof(float));
}

void sang_mixer_destroy(SangMixer *m) {
    for (uint64_t i = 0; i < m->clip_count && i < SANG_MAX_CLIPS; i++) {
        free(m->clips[i].samples);
        m->clips[i].samples = NULL;
    }
    free(m->music);
    m->music = NULL;
    free(m->speech);
    m->speech = NULL;
}

uint64_t sang_mixer_submit_speech(SangMixer *m, const float *samples, uint64_t frames) {
    if (m->speech == NULL || samples == NULL || frames == 0u) { return 0u; }
    uint64_t head = atomic_load_explicit(&m->s_head, memory_order_relaxed);
    uint64_t tail = atomic_load_explicit(&m->s_tail, memory_order_acquire);
    uint64_t free_frames = SANG_SPEECH_CAP_FRAMES - (head - tail);
    uint64_t n = frames < free_frames ? frames : free_frames;
    for (uint64_t i = 0u; i < n; i++) {
        m->speech[(head + i) % SANG_SPEECH_CAP_FRAMES] = samples[i];
    }
    atomic_store_explicit(&m->s_head, head + n, memory_order_release);
    return n;
}

uint64_t sang_mixer_speech_buffered(SangMixer *m) {
    uint64_t head = atomic_load_explicit(&m->s_head, memory_order_acquire);
    uint64_t tail = atomic_load_explicit(&m->s_tail, memory_order_acquire);
    uint64_t cut = atomic_load_explicit(&m->s_cut, memory_order_acquire);
    uint64_t from = tail > cut ? tail : cut;
    return head > from ? head - from : 0u;
}

void sang_mixer_cut_speech(SangMixer *m) {
    atomic_store_explicit(&m->s_cut, atomic_load_explicit(&m->s_head, memory_order_relaxed), memory_order_release);
}

void sang_mixer_pause_speech(SangMixer *m, int paused) {
    atomic_store(&m->s_paused, paused ? 1 : 0);
}

void sang_mixer_set_speech_gain(SangMixer *m, float gain) {
    atomic_store(&m->s_gain, gain > 0.0f ? (gain < 2.0f ? gain : 2.0f) : 0.0f);
}

// Mixes one block of speech into out (before master and limiter). A pending
// cut fades the old frames, then resumes at the first frame submitted after it,
// so two lines are never heard together.
static void render_speech(SangMixer *m, float *out) {
    uint64_t cut = atomic_load_explicit(&m->s_cut, memory_order_acquire);
    uint64_t head = atomic_load_explicit(&m->s_head, memory_order_acquire);
    uint64_t tail = atomic_load_explicit(&m->s_tail, memory_order_relaxed);
    int paused = atomic_load(&m->s_paused);
    float gain = atomic_load(&m->s_gain);
    float energy = 0.0f;
    for (uint64_t i = 0u; i < SANG_BLOCK && m->speech != NULL; i++) {
        m->s_pause_gain = move_toward(m->s_pause_gain, paused ? 0.0f : 1.0f, 1.0f / (float)SANG_SPEECH_PAUSE_FADE);
        int cutting = tail < cut;
        if (cutting) {
            m->s_cut_gain -= 1.0f / (float)SANG_SPEECH_CUT_FADE;
            if (m->s_cut_gain <= 0.0f || m->s_pause_gain <= 0.0f) {
                tail = cut;
                m->s_cut_gain = 1.0f;
                cutting = 0;
            }
        }
        if (tail >= head || m->s_pause_gain <= 0.0f) {
            m->s_cut_gain = 1.0f;
            continue;
        }
        float s = m->speech[tail % SANG_SPEECH_CAP_FRAMES] * m->s_pause_gain * (cutting ? m->s_cut_gain : 1.0f);
        tail += 1u;
        energy += s * s;
        out[i * 2u] += s * gain;
        out[i * 2u + 1u] += s * gain;
    }
    atomic_store_explicit(&m->s_tail, tail, memory_order_release);
    atomic_store(&m->s_level, (uint64_t)(sqrtf(energy / (float)SANG_BLOCK) * 1000000.0f));
}

uint64_t sang_mixer_set_clip(SangMixer *m, uint64_t id, const float *samples, uint64_t count, int looped) {
    if (m->clips_locked || id >= SANG_MAX_CLIPS || samples == NULL || count == 0u) { return 0u; }
    if (id >= m->clip_count) { m->clip_count = id + 1u; }
    float *copy = (float *)malloc((size_t)count * sizeof(float));
    if (copy == NULL) { return 0u; }
    memcpy(copy, samples, (size_t)count * sizeof(float));
    free(m->clips[id].samples);
    m->clips[id].samples = copy;
    m->clips[id].len = count;
    m->clips[id].looped = looped;
    return 1u;
}

uint64_t sang_mixer_post(SangMixer *m, const SangEvent *ev) {
    uint64_t head = atomic_load_explicit(&m->q_head, memory_order_relaxed);
    uint64_t tail = atomic_load_explicit(&m->q_tail, memory_order_acquire);
    if (head - tail >= SANG_EVENT_QUEUE) {
        atomic_fetch_add(&m->st_event_drops, 1u);
        return 0u;
    }
    m->queue[head % SANG_EVENT_QUEUE] = *ev;
    atomic_store_explicit(&m->q_head, head + 1u, memory_order_release);
    return 1u;
}

uint64_t sang_mixer_submit_music(SangMixer *m, const float *samples, uint64_t frames) {
    if (m->music == NULL || samples == NULL || frames == 0u) { return 0u; }
    uint64_t head = atomic_load_explicit(&m->m_head, memory_order_relaxed);
    uint64_t tail = atomic_load_explicit(&m->m_tail, memory_order_acquire);
    uint64_t free_frames = SANG_MUSIC_CAP_FRAMES - (head - tail);
    uint64_t n = frames < free_frames ? frames : free_frames;
    if (n == 0u) { return 0u; }
    uint64_t cap2 = (uint64_t)SANG_MUSIC_CAP_FRAMES * 2u;
    uint64_t pos = (head * 2u) % cap2;
    uint64_t total = n * 2u;
    uint64_t first = cap2 - pos;
    if (first > total) { first = total; }
    memcpy(&m->music[pos], samples, (size_t)first * sizeof(float));
    if (first < total) {
        memcpy(&m->music[0], &samples[first], (size_t)(total - first) * sizeof(float));
    }
    atomic_store_explicit(&m->m_head, head + n, memory_order_release);
    atomic_fetch_add(&m->st_music_submitted, n);
    return n;
}

uint64_t sang_mixer_music_buffered(SangMixer *m) {
    uint64_t head = atomic_load_explicit(&m->m_head, memory_order_acquire);
    uint64_t tail = atomic_load_explicit(&m->m_tail, memory_order_acquire);
    return head - tail;
}

void sang_mixer_set_volumes(SangMixer *m, float master, float fx, float music, float iface, float amb) {
    atomic_store(&m->master, clampf(master, 0.0f, 1.0f));
    atomic_store(&m->buses[0], clampf(fx, 0.0f, 1.0f));
    atomic_store(&m->buses[1], clampf(music, 0.0f, 1.0f));
    atomic_store(&m->buses[2], clampf(iface, 0.0f, 1.0f));
    atomic_store(&m->buses[3], clampf(amb, 0.0f, 1.0f));
}

void sang_mixer_set_duck(SangMixer *m, int ducked) {
    atomic_store(&m->duck_target, ducked ? SANG_DUCK_FACTOR : 1.0f);
}

// --- voice policy (port of sang/audio.blood) ---

static int throttle_allow(SangMixer *m, uint64_t clip_id) {
    uint64_t key = clip_id + 1u;
    for (uint64_t i = 0; i < SANG_THROTTLE_SLOTS; i++) {
        if (m->throttle[i].key == key) {
            if (m->time_frames >= m->throttle[i].window_start + SANG_THROTTLE_WINDOW) {
                m->throttle[i].window_start = m->time_frames;
                m->throttle[i].count = 1u;
                return 1;
            }
            if (m->throttle[i].count >= SANG_THROTTLE_MAX) { return 0; }
            m->throttle[i].count += 1u;
            return 1;
        }
    }
    uint64_t slot = m->throttle_next % SANG_THROTTLE_SLOTS;
    m->throttle_next += 1u;
    m->throttle[slot].key = key;
    m->throttle[slot].window_start = m->time_frames;
    m->throttle[slot].count = 1u;
    return 1;
}

static void release_voice_fade(SangMixer *m, const SangVoice *v, uint32_t fade_frames) {
    if (!v->active) { return; }
    uint64_t slot = 0u;
    int found = 0;
    for (uint64_t i = 0; i < SANG_MAX_RELEASES; i++) {
        if (!m->releases[i].active) { slot = i; found = 1; break; }
    }
    if (!found) { slot = 0u; }
    SangVoice rv = *v;
    rv.active = 1;
    rv.fade_in_left = 0u;
    rv.fade_in_total = 0u;
    uint32_t fade = fade_frames > 1u ? fade_frames : 1u;
    rv.release_left = fade;
    rv.release_total = fade;
    rv.gain_target = rv.gain;
    rv.pan_target = rv.pan;
    m->releases[slot] = rv;
}

static void clear_loop_mapping(SangMixer *m, uint64_t voice_slot) {
    for (uint64_t c = 0; c < SANG_LOOP_CHANNELS; c++) {
        if (m->loop_slot[c] == voice_slot + 1u) {
            m->loop_slot[c] = 0u;
            m->loop_clip[c] = 0u;
        }
    }
}

// Port of AudioEngine.play_ex. bus forced to EFFECTS like the original.
static uint64_t do_play(SangMixer *m, uint64_t clip_id, float gain, float pan, uint8_t priority, int vary) {
    if (clip_id >= m->clip_count) { atomic_fetch_add(&m->st_plays_refused, 1u); return 0u; }
    if (m->clips[clip_id].samples == NULL || m->clips[clip_id].len == 0u) {
        atomic_fetch_add(&m->st_plays_refused, 1u);
        return 0u;
    }
    if (!throttle_allow(m, clip_id)) { atomic_fetch_add(&m->st_plays_refused, 1u); return 0u; }
    uint64_t same = 0u;
    for (uint64_t ci = 0; ci < SANG_MAX_VOICES; ci++) {
        SangVoice *vc = &m->voices[ci];
        if (vc->active && vc->clip == clip_id && vc->gain_target > 0.0001f) { same += 1u; }
    }
    while (same >= SANG_MAX_VOICES_PER_CLIP) {
        uint64_t old = 0u;
        uint64_t old_frame = 0u;
        int found = 0;
        for (uint64_t oi = 0; oi < SANG_MAX_VOICES; oi++) {
            SangVoice *vo = &m->voices[oi];
            if (vo->active && vo->clip == clip_id && vo->gain_target > 0.0001f) {
                if (!found || vo->started_frame < old_frame) {
                    old = oi; old_frame = vo->started_frame; found = 1;
                }
            }
        }
        if (!found) { break; }
        m->voices[old].gain_target = 0.0f;
        same -= 1u;
    }
    float vgain = clampf(isfinite(gain) ? gain : 0.0f, 0.0f, 4.0f);
    float vpan = clampf(isfinite(pan) ? pan : 0.0f, -1.0f, 1.0f);
    float pitch = 1.0f;
    float mgain = vgain;
    if (vary) {
        float r1, r2;
        m->variation_state = next_u64(m->variation_state, &r1);
        m->variation_state = next_u64(m->variation_state, &r2);
        pitch = 0.975f + r1 * 0.05f;
        mgain = vgain * (0.93f + r2 * 0.14f);
    }
    uint64_t slot = 0u;
    int free_slot = 0;
    uint8_t best_prio = 255u;
    uint64_t best_frame = 0u;
    uint64_t best_slot = 0u;
    for (uint64_t i = 0; i < SANG_MAX_VOICES; i++) {
        SangVoice *v = &m->voices[i];
        if (!v->active) { slot = i; free_slot = 1; break; }
        if (v->priority < best_prio || (v->priority == best_prio && v->started_frame < best_frame)) {
            best_prio = v->priority;
            best_frame = v->started_frame;
            best_slot = i;
        }
    }
    if (!free_slot) {
        if (priority < best_prio) { atomic_fetch_add(&m->st_plays_refused, 1u); return 0u; }
        slot = best_slot;
        release_voice_fade(m, &m->voices[slot], SANG_RELEASE_FRAMES);
        clear_loop_mapping(m, slot);
    }
    SangVoice *v = &m->voices[slot];
    memset(v, 0, sizeof(*v));
    v->active = 1;
    v->clip = clip_id;
    v->cursor = 0.0f;
    v->gain = mgain;
    v->pan = vpan;
    v->gain_target = mgain;
    v->pan_target = vpan;
    v->priority = priority;
    v->bus = SANG_BUS_EFFECTS;
    v->looped = m->clips[clip_id].looped;
    v->started_frame = m->time_frames;
    v->pitch = pitch;
    v->fade_in_left = SANG_PLAY_FADE;
    v->fade_in_total = SANG_PLAY_FADE;
    atomic_fetch_add(&m->st_plays_accepted, 1u);
    return slot + 1u;
}

static void do_play_cut(SangMixer *m, uint64_t clip_id, float gain, float pan, uint8_t priority, uint32_t fade_frames) {
    if (clip_id < m->clip_count) {
        for (uint64_t i = 0; i < SANG_MAX_VOICES; i++) {
            if (m->voices[i].active && m->voices[i].clip == clip_id) {
                release_voice_fade(m, &m->voices[i], fade_frames);
                m->voices[i].active = 0;
                clear_loop_mapping(m, i);
            }
        }
    }
    (void)do_play(m, clip_id, gain, pan, priority, 0);
}

// Port of AudioEngine.start_loop (no throttle or variation).
static uint64_t do_start_loop(SangMixer *m, uint64_t clip_id, float gain, float pan, uint8_t priority, uint8_t bus) {
    if (clip_id >= m->clip_count) { return 0u; }
    if (m->clips[clip_id].samples == NULL || m->clips[clip_id].len == 0u) { return 0u; }
    uint64_t slot = 0u;
    int free_slot = 0;
    uint8_t best_prio = 255u;
    uint64_t best_slot = 0u;
    for (uint64_t i = 0; i < SANG_MAX_VOICES; i++) {
        SangVoice *v = &m->voices[i];
        if (!v->active) { slot = i; free_slot = 1; break; }
        if (v->priority < best_prio) { best_prio = v->priority; best_slot = i; }
    }
    if (!free_slot) {
        if (priority < best_prio) { return 0u; }
        slot = best_slot;
        release_voice_fade(m, &m->voices[slot], SANG_RELEASE_FRAMES);
        clear_loop_mapping(m, slot);
    }
    float g = clampf(gain, 0.0f, 4.0f);
    float p = clampf(pan, -1.0f, 1.0f);
    SangVoice *v = &m->voices[slot];
    memset(v, 0, sizeof(*v));
    v->active = 1;
    v->clip = clip_id;
    v->cursor = 0.0f;
    v->gain = g;
    v->pan = p;
    v->gain_target = g;
    v->pan_target = p;
    v->priority = priority;
    v->bus = bus > 3u ? 3u : bus;
    v->looped = 1;
    v->started_frame = m->time_frames;
    v->pitch = 1.0f;
    v->fade_in_left = SANG_LOOP_FADE;
    v->fade_in_total = SANG_LOOP_FADE;
    return slot + 1u;
}

// Idempotent loop channel: the main thread re-posts the desired state every
// frame; a refusal (pool full of higher priorities) fixes itself on the next post.
// A clip change fades the old voice (crossfade).
static uint64_t do_loop_set(SangMixer *m, uint64_t channel, uint64_t clip_id, float gain, float pan,
                            uint8_t priority, uint8_t bus, int active) {
    uint64_t ch = channel % SANG_LOOP_CHANNELS;
    uint64_t slot = m->loop_slot[ch];
    if (!active) {
        if (slot != 0u) {
            SangVoice *v = &m->voices[slot - 1u];
            if (v->active) {
                v->gain_target = 0.0f;
                if (v->gain <= 0.0001f) {
                    v->active = 0;
                    m->loop_slot[ch] = 0u;
                    m->loop_clip[ch] = 0u;
                }
            } else {
                m->loop_slot[ch] = 0u;
                m->loop_clip[ch] = 0u;
            }
        }
        return 1u;
    }
    if (slot != 0u) {
        SangVoice *v = &m->voices[slot - 1u];
        if (v->active && m->loop_clip[ch] == clip_id) {
            v->gain_target = clampf(gain, 0.0f, 4.0f);
            v->pan_target = clampf(pan, -1.0f, 1.0f);
            return 1u;
        }
        if (v->active) {
            // clip change: fade the old one, new voice on top
            v->gain_target = 0.0f;
        }
        m->loop_slot[ch] = 0u;
        m->loop_clip[ch] = 0u;
    }
    uint64_t h = do_start_loop(m, clip_id, gain, pan, priority, bus);
    if (h != 0u) {
        m->loop_slot[ch] = h;
        m->loop_clip[ch] = clip_id;
        return 1u;
    }
    atomic_fetch_add(&m->st_plays_refused, 1u);
    return 0u;
}

static void do_stop_all(SangMixer *m) {
    for (uint64_t i = 0; i < SANG_MAX_VOICES; i++) {
        if (m->voices[i].active) {
            m->voices[i].gain_target = 0.0f;
            if (m->voices[i].gain <= 0.0001f) {
                m->voices[i].active = 0;
                clear_loop_mapping(m, i);
            }
        }
    }
}

void sang_mixer_process_events(SangMixer *m) {
    uint64_t tail = atomic_load_explicit(&m->q_tail, memory_order_relaxed);
    uint64_t head = atomic_load_explicit(&m->q_head, memory_order_acquire);
    while (tail != head) {
        SangEvent ev = m->queue[tail % SANG_EVENT_QUEUE];
        tail += 1u;
        switch (ev.type) {
            case SANG_EV_PLAY:
                (void)do_play(m, ev.clip, ev.gain, ev.pan, ev.prio, ev.vary);
                break;
            case SANG_EV_PLAY_CUT:
                do_play_cut(m, ev.clip, ev.gain, ev.pan, ev.prio, (uint32_t)ev.a);
                break;
            case SANG_EV_LOOP_SET:
                (void)do_loop_set(m, ev.a, ev.clip, ev.gain, ev.pan, ev.prio, ev.bus, ev.active);
                break;
            case SANG_EV_STOP_ALL:
                do_stop_all(m);
                break;
            default:
                break;
        }
    }
    atomic_store_explicit(&m->q_tail, tail, memory_order_release);
}

// --- rendering of one block (port of AudioEngine.render, n = SANG_BLOCK) ---

void sang_mixer_render_block(SangMixer *m, float *out) {
    const uint64_t n = SANG_BLOCK;
    const float nf = (float)n;
    const float inv_n = 1.0f / nf;
    memset(out, 0, (size_t)(n * 2u) * sizeof(float));

    if (m->time_frames == 0u) {
        // startup: go directly from targets (like Blood set_volumes)
        m->master_cur = atomic_load(&m->master);
        for (int b = 0; b < 4; b++) { m->buses_cur[b] = atomic_load(&m->buses[b]); }
        m->duck_cur = atomic_load(&m->duck_target);
    }

    float bus_start[4];
    float bus_end[4];
    for (int b = 0; b < 4; b++) {
        bus_start[b] = m->buses_cur[b];
        bus_end[b] = move_toward(bus_start[b], atomic_load(&m->buses[b]), nf / SANG_MASTER_RAMP);
    }
    float master_start = m->master_cur;
    float master_end = move_toward(master_start, atomic_load(&m->master), nf / SANG_MASTER_RAMP);
    float duck_start = m->duck_cur;
    float duck_end = move_toward(duck_start, atomic_load(&m->duck_target), nf / SANG_DUCK_RAMP);

    // speech sidechain: music and ambience drop while a line is heard
    int speaking = sang_mixer_speech_buffered(m) > 0u && !atomic_load(&m->s_paused);
    float sm0 = m->s_duck_music;
    float sa0 = m->s_duck_ambience;
    float speech_rate = nf / (speaking ? SANG_SPEECH_DUCK_ATTACK : SANG_SPEECH_DUCK_RELEASE);
    float sm1 = move_toward(sm0, speaking ? SANG_SPEECH_DUCK_MUSIC : 1.0f, speech_rate);
    float sa1 = move_toward(sa0, speaking ? SANG_SPEECH_DUCK_AMBIENCE : 1.0f, speech_rate);

    // voix actives
    for (uint64_t vi = 0; vi < SANG_MAX_VOICES; vi++) {
        SangVoice *v = &m->voices[vi];
        if (!v->active) { continue; }
        if (v->clip >= m->clip_count) { v->active = 0; clear_loop_mapping(m, vi); continue; }
        SangClip *clip = &m->clips[v->clip];
        uint64_t sample_count = clip->len;
        if (sample_count == 0u || clip->samples == NULL) { v->active = 0; clear_loop_mapping(m, vi); continue; }
        if (v->gain_target <= 0.00001f && v->gain <= 0.00001f) { v->active = 0; clear_loop_mapping(m, vi); continue; }
        float new_gain = move_toward(v->gain, v->gain_target, nf / SANG_VOICE_RAMP);
        float new_pan = move_toward(v->pan, v->pan_target, 2.0f * nf / SANG_VOICE_RAMP);
        uint64_t bus_idx = v->bus > 3u ? 3u : v->bus;
        float bg0 = bus_start[bus_idx] * (bus_idx == SANG_BUS_AMBIENCE ? sa0 : 1.0f);
        float bg1 = bus_end[bus_idx] * (bus_idx == SANG_BUS_AMBIENCE ? sa1 : 1.0f);
        float ang0 = (v->pan + 1.0f) * (SANG_PI * 0.25f);
        float ang1 = (new_pan + 1.0f) * (SANG_PI * 0.25f);
        float gl0 = cosf(ang0) * v->gain * bg0;
        float gr0 = sinf(ang0) * v->gain * bg0;
        float gl1 = cosf(ang1) * new_gain * bg1;
        float gr1 = sinf(ang1) * new_gain * bg1;
        float dgl = (gl1 - gl0) * inv_n;
        float dgr = (gr1 - gr0) * inv_n;
        float cursor = v->cursor;
        int ended = 0;
        float nfclip = (float)sample_count;
        float fade_total = (float)v->fade_in_total;
        uint32_t fade = v->fade_in_left;
        const float *samples = clip->samples;
        for (uint64_t i = 0; i < n; i++) {
            if (ended) { break; }
            uint64_t idx0 = (uint64_t)cursor;
            if (idx0 >= sample_count) {
                if (v->looped) { cursor -= nfclip; continue; }
                ended = 1;
                break;
            }
            uint64_t idx1 = (idx0 + 1u < sample_count) ? idx0 + 1u : (v->looped ? 0u : idx0);
            float frac = cursor - (float)idx0;
            float s0 = samples[idx0];
            float s1 = samples[idx1];
            float s = s0 + (s1 - s0) * frac;
            float fi = (float)i;
            float fadev = 1.0f;
            if (fade > 0u) {
                uint32_t rem = fade > (uint32_t)i ? fade - (uint32_t)i : 0u;
                fadev = clampf(1.0f - (float)rem / (fade_total > 1.0f ? fade_total : 1.0f), 0.0f, 1.0f);
            }
            float gl = (gl0 + dgl * fi) * fadev;
            float gr = (gr0 + dgr * fi) * fadev;
            out[i * 2u] += s * gl;
            out[i * 2u + 1u] += s * gr;
            cursor += v->pitch;
            if (cursor >= nfclip && v->looped) { cursor -= nfclip; }
        }
        if (fade > (uint32_t)n) { fade -= (uint32_t)n; } else { fade = 0u; }
        v->gain = new_gain;
        v->pan = new_pan;
        v->fade_in_left = fade;
        if (ended) {
            v->active = 0;
            clear_loop_mapping(m, vi);
        } else if (cursor >= nfclip) {
            if (v->looped) {
                float m2 = cursor - floorf(cursor / nfclip) * nfclip;
                v->cursor = m2 > 0.0f ? m2 : 0.0f;
            } else {
                v->active = 0;
                clear_loop_mapping(m, vi);
            }
        } else {
            v->cursor = cursor;
        }
    }

    // release queues (5 ms fade)
    for (uint64_t ri = 0; ri < SANG_MAX_RELEASES; ri++) {
        SangVoice *v = &m->releases[ri];
        if (!v->active) { continue; }
        if (v->clip >= m->clip_count) { v->active = 0; continue; }
        SangClip *clip = &m->clips[v->clip];
        uint64_t sample_count = clip->len;
        if (sample_count == 0u || clip->samples == NULL || v->release_left == 0u) { v->active = 0; continue; }
        uint64_t bus_idx = v->bus > 3u ? 3u : v->bus;
        float bg0 = bus_start[bus_idx] * (bus_idx == SANG_BUS_AMBIENCE ? sa0 : 1.0f);
        float bg1 = bus_end[bus_idx] * (bus_idx == SANG_BUS_AMBIENCE ? sa1 : 1.0f);
        float ang = (v->pan + 1.0f) * (SANG_PI * 0.25f);
        float gl0 = cosf(ang) * v->gain * bg0;
        float gr0 = sinf(ang) * v->gain * bg0;
        float gl1 = gl0 / (bg0 > 0.00001f ? bg0 : 0.00001f) * bg1;
        float gr1 = gr0 / (bg0 > 0.00001f ? bg0 : 0.00001f) * bg1;
        float dgl = (gl1 - gl0) * inv_n;
        float dgr = (gr1 - gr0) * inv_n;
        float cursor = v->cursor;
        int ended = 0;
        float nfclip = (float)sample_count;
        float total_f = (float)(v->release_total > 1u ? v->release_total : 1u);
        uint32_t rem0 = v->release_left;
        const float *samples = clip->samples;
        for (uint64_t i = 0; i < n; i++) {
            if (ended) { break; }
            uint64_t idx0 = (uint64_t)cursor;
            if (idx0 >= sample_count) {
                if (v->looped) { cursor -= nfclip; continue; }
                ended = 1;
                break;
            }
            uint64_t idx1 = (idx0 + 1u < sample_count) ? idx0 + 1u : (v->looped ? 0u : idx0);
            float frac = cursor - (float)idx0;
            float s0 = samples[idx0];
            float s1 = samples[idx1];
            float s = s0 + (s1 - s0) * frac;
            uint32_t rem = rem0 > (uint32_t)i ? rem0 - (uint32_t)i : 0u;
            float fadev = clampf((float)rem / total_f, 0.0f, 1.0f);
            float fi = (float)i;
            float gl = (gl0 + dgl * fi) * fadev;
            float gr = (gr0 + dgr * fi) * fadev;
            out[i * 2u] += s * gl;
            out[i * 2u + 1u] += s * gr;
            cursor += v->pitch;
            if (cursor >= nfclip && v->looped) { cursor -= nfclip; }
        }
        if (rem0 <= (uint32_t)n) {
            v->active = 0;
        } else {
            v->release_left = rem0 - (uint32_t)n;
        }
        v->cursor = cursor;
    }

    // music: SPSC ring, music bus x ducking smoothed per sample
    {
        float mbuf[SANG_BLOCK * 2u];
        uint64_t tail = atomic_load_explicit(&m->m_tail, memory_order_relaxed);
        uint64_t head = atomic_load_explicit(&m->m_head, memory_order_acquire);
        uint64_t avail = head - tail;
        uint64_t n_avail = avail < n ? avail : n;
        if (n_avail < n) { atomic_fetch_add(&m->st_music_gaps, 1u); }
        if (n_avail > 0u && m->music != NULL) {
            uint64_t cap2 = (uint64_t)SANG_MUSIC_CAP_FRAMES * 2u;
            uint64_t pos = (tail * 2u) % cap2;
            uint64_t total = n_avail * 2u;
            uint64_t first = cap2 - pos;
            if (first > total) { first = total; }
            memcpy(&mbuf[0], &m->music[pos], (size_t)first * sizeof(float));
            if (first < total) {
                memcpy(&mbuf[first], &m->music[0], (size_t)(total - first) * sizeof(float));
            }
            atomic_store_explicit(&m->m_tail, tail + n_avail, memory_order_release);
        }
        float bm0 = bus_start[SANG_BUS_MUSIC];
        float bm1 = bus_end[SANG_BUS_MUSIC];
        for (uint64_t i = 0; i < n_avail; i++) {
            float t = (float)i * inv_n;
            float duck = duck_start + (duck_end - duck_start) * t;
            duck = fminf(duck, sm0 + (sm1 - sm0) * t);
            float bm = bm0 + (bm1 - bm0) * t;
            float mg = duck * bm;
            out[i * 2u] += mbuf[i * 2u] * mg;
            out[i * 2u + 1u] += mbuf[i * 2u + 1u] * mg;
        }
    }

    render_speech(m, out);
    m->s_duck_music = sm1;
    m->s_duck_ambience = sa1;

    // smoothed master + final limiter + peak counter above ceiling
    for (uint64_t i = 0; i < n; i++) {
        float t = (float)i * inv_n;
        float master = master_start + (master_end - master_start) * t;
        float l = out[i * 2u] * master;
        float r = out[i * 2u + 1u] * master;
        if (fabsf(l) > SANG_LIMIT_CEIL) { atomic_fetch_add(&m->st_peaks_over_ceil, 1u); }
        if (fabsf(r) > SANG_LIMIT_CEIL) { atomic_fetch_add(&m->st_peaks_over_ceil, 1u); }
        out[i * 2u] = sang_mixer_limit(l);
        out[i * 2u + 1u] = sang_mixer_limit(r);
    }

    m->master_cur = master_end;
    for (int b = 0; b < 4; b++) { m->buses_cur[b] = bus_end[b]; }
    m->duck_cur = duck_end;
    m->time_frames += n;
    atomic_fetch_add(&m->st_blocks_rendered, 1u);
    uint64_t act = 0u;
    for (uint64_t i = 0; i < SANG_MAX_VOICES; i++) { if (m->voices[i].active) { act += 1u; } }
    atomic_store(&m->st_voices_active, act);
}

