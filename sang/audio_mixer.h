// SANG audio mixer (package sang, C FFI) — real-time mixer living in the
// dedicated audio thread: voices, per-channel loops, music ring, gain staging
// (bus/duck/master/limiter) and statistics. The main thread only
// posts events in a lock-free SPSC queue and submits
// music blocks in an SPSC ring; no mutex, no allocation in
// the audio thread. The "null" mode (no device nor thread) allows deterministic
// tests driven by sang_audio_pump.
#ifndef SANG_AUDIO_MIXER_H
#define SANG_AUDIO_MIXER_H

#include <stdint.h>
#include <stdatomic.h>

#define SANG_RATE 48000u
#define SANG_BLOCK 512u
#define SANG_MAX_VOICES 32u
#define SANG_MAX_RELEASES 6u
#define SANG_MAX_CLIPS 128u
#define SANG_THROTTLE_SLOTS 64u
#define SANG_LOOP_CHANNELS 8u
#define SANG_EVENT_QUEUE 512u
#define SANG_MUSIC_CAP_FRAMES (6u * 48000u)

#define SANG_LIMIT_KNEE 0.66f
#define SANG_LIMIT_CEIL 0.82f
#define SANG_THROTTLE_WINDOW 2880u
#define SANG_THROTTLE_MAX 3u
#define SANG_MAX_VOICES_PER_CLIP 6u
#define SANG_RELEASE_FRAMES 240u
#define SANG_LOOP_FADE 480u
#define SANG_PLAY_FADE 24u
#define SANG_VOICE_RAMP 1920.0f
#define SANG_MASTER_RAMP 2400.0f
#define SANG_DUCK_RAMP (0.12f * 48000.0f)
#define SANG_DUCK_FACTOR 0.35f

// Speech channel: one mono stream (at most one voice at a time by
// construction), cut with a short fade, pausable, ducking music and ambience.
#define SANG_SPEECH_CAP_FRAMES (4u * 48000u)
#define SANG_SPEECH_CUT_FADE 2400u
#define SANG_SPEECH_PAUSE_FADE 1440u
#define SANG_SPEECH_DUCK_MUSIC 0.42f
#define SANG_SPEECH_DUCK_AMBIENCE 0.55f
#define SANG_SPEECH_DUCK_ATTACK (0.20f * 48000.0f)
#define SANG_SPEECH_DUCK_RELEASE (0.70f * 48000.0f)

#define SANG_BUS_EFFECTS 0u
#define SANG_BUS_MUSIC 1u
#define SANG_BUS_INTERFACE 2u
#define SANG_BUS_AMBIENCE 3u

enum {
    SANG_EV_PLAY = 1,
    SANG_EV_PLAY_CUT = 2,
    SANG_EV_LOOP_SET = 3,
    SANG_EV_STOP_ALL = 4,
};

typedef struct {
    uint64_t clip;
    float gain;
    float pan;
    uint64_t a;      // fade_frames (PLAY_CUT) or channel (LOOP_SET)
    uint64_t b;      // bus (LOOP_SET) or extended prio
    uint32_t type;
    uint8_t prio;
    uint8_t bus;
    uint8_t vary;
    uint8_t active;
} SangEvent;

typedef struct {
    float *samples;
    uint64_t len;
    int looped;
} SangClip;

typedef struct {
    int active;
    uint64_t clip;
    float cursor;
    float gain, pan, gain_target, pan_target;
    uint8_t priority, bus;
    int looped;
    uint64_t started_frame;
    float pitch;
    uint32_t fade_in_left, fade_in_total;
    uint32_t release_left, release_total;
} SangVoice;

typedef struct {
    uint64_t key;
    uint64_t window_start;
    uint32_t count;
} SangThrottle;

typedef struct {
    SangClip clips[SANG_MAX_CLIPS];
    uint64_t clip_count;
    int clips_locked;          // 1 once the thread starts: no more uploads
    SangVoice voices[SANG_MAX_VOICES];
    SangVoice releases[SANG_MAX_RELEASES];
    SangThrottle throttle[SANG_THROTTLE_SLOTS];
    uint64_t throttle_next;
    uint64_t loop_slot[SANG_LOOP_CHANNELS];   // voice slot + 1, 0 = none
    uint64_t loop_clip[SANG_LOOP_CHANNELS];
    // gain staging targets (atomics, written by the main thread)
    _Atomic float master;
    _Atomic float buses[4];
    _Atomic float duck_target;
    // current smoothed values (audio thread only)
    float master_cur;
    float buses_cur[4];
    float duck_cur;
    uint64_t time_frames;
    uint64_t variation_state;
    // SPSC event queue: head written by producer, tail by consumer
    SangEvent queue[SANG_EVENT_QUEUE];
    _Atomic uint64_t q_head;
    _Atomic uint64_t q_tail;
    // SPSC music ring (interleaved stereo, in frames)
    float *music;
    _Atomic uint64_t m_head;
    _Atomic uint64_t m_tail;
    // SPSC speech ring (mono): frames before s_cut are faded out and dropped
    float *speech;
    _Atomic uint64_t s_head;
    _Atomic uint64_t s_tail;
    _Atomic uint64_t s_cut;
    _Atomic int s_paused;
    _Atomic float s_gain;
    _Atomic uint64_t s_level;  // RMS of the last block, in millionths
    float s_cut_gain, s_pause_gain;             // audio thread only
    float s_duck_music, s_duck_ambience;        // audio thread only
    // statistiques atomiques
    _Atomic uint64_t st_frames_written;
    _Atomic uint64_t st_xruns;
    _Atomic uint64_t st_event_drops;
    _Atomic uint64_t st_music_gaps;
    _Atomic uint64_t st_peaks_over_ceil;
    _Atomic uint64_t st_plays_accepted;
    _Atomic uint64_t st_plays_refused;
    _Atomic uint64_t st_plug_delay_max;
    _Atomic uint64_t st_music_submitted;
    _Atomic uint64_t st_blocks_rendered;
    _Atomic uint64_t st_voices_active;
} SangMixer;

void sang_mixer_init(SangMixer *m);
void sang_mixer_destroy(SangMixer *m);

// Clip upload (main thread, before sang_audio_start): copies samples.
uint64_t sang_mixer_set_clip(SangMixer *m, uint64_t id, const float *samples, uint64_t count, int looped);

// Producer (main thread): posts an event, 1 if posted, 0 if queue full.
uint64_t sang_mixer_post(SangMixer *m, const SangEvent *ev);
// Producer: submits interleaved stereo music frames, returns the accepted count.
uint64_t sang_mixer_submit_music(SangMixer *m, const float *samples, uint64_t frames);
uint64_t sang_mixer_music_buffered(SangMixer *m);

// Producer: speech channel. Submit returns the accepted mono frames; buffered
// counts the frames still to be heard since the last cut.
uint64_t sang_mixer_submit_speech(SangMixer *m, const float *samples, uint64_t frames);
uint64_t sang_mixer_speech_buffered(SangMixer *m);
void sang_mixer_cut_speech(SangMixer *m);
void sang_mixer_pause_speech(SangMixer *m, int paused);
void sang_mixer_set_speech_gain(SangMixer *m, float gain);

// Consumer (audio thread or pump):
void sang_mixer_process_events(SangMixer *m);
void sang_mixer_render_block(SangMixer *m, float *out /* SANG_BLOCK * 2 */);

// Gain staging (main thread, atomics):
void sang_mixer_set_volumes(SangMixer *m, float master, float fx, float music, float iface, float amb);
void sang_mixer_set_duck(SangMixer *m, int ducked);

float sang_mixer_limit(float x);

#endif

