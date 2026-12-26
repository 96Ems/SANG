// SANG audio mixer (package sang, FFI C) — mixeur temps réel qui vit dans le
// fil audio dédié : voix, boucles par canal, anneau musique, jaugeage
// (bus/duck/master/limiteur) et statistiques. Le fil principal ne fait que
// poster des événements dans une file SPSC sans verrou et soumettre des
// blocs de musique dans un anneau SPSC ; aucun mutex, aucune allocation dans
// le fil audio. Le mode « null » (sans périphérique ni fil) permet des tests
// déterministes pilotés par sang_audio_pump.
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
    uint64_t a;      // fade_frames (PLAY_CUT) ou canal (LOOP_SET)
    uint64_t b;      // bus (LOOP_SET) ou prio étendu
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
    int clips_locked;          // 1 une fois le fil démarré : plus d'upload
    SangVoice voices[SANG_MAX_VOICES];
    SangVoice releases[SANG_MAX_RELEASES];
    SangThrottle throttle[SANG_THROTTLE_SLOTS];
    uint64_t throttle_next;
    uint64_t loop_slot[SANG_LOOP_CHANNELS];   // voice slot + 1, 0 = aucun
    uint64_t loop_clip[SANG_LOOP_CHANNELS];
    // cibles de jaugeage (atomiques, écrites par le fil principal)
    _Atomic float master;
    _Atomic float buses[4];
    _Atomic float duck_target;
    // valeurs courantes lissées (fil audio uniquement)
    float master_cur;
    float buses_cur[4];
    float duck_cur;
    uint64_t time_frames;
    uint64_t variation_state;
    // file d'événements SPSC : tête écrite par le producteur, queue par le consumer
    SangEvent queue[SANG_EVENT_QUEUE];
    _Atomic uint64_t q_head;
    _Atomic uint64_t q_tail;
    // anneau musique SPSC (stéréo entrelacé, en frames)
    float *music;
    _Atomic uint64_t m_head;
    _Atomic uint64_t m_tail;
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

// Upload de clip (fil principal, avant sang_audio_start) : copie les samples.
uint64_t sang_mixer_set_clip(SangMixer *m, uint64_t id, const float *samples, uint64_t count, int looped);

// Producteur (fil principal) : poste un événement, 1 si posté, 0 si file pleine.
uint64_t sang_mixer_post(SangMixer *m, const SangEvent *ev);
// Producteur : soumet des frames musique stéréo entrelacées, retourne le nombre accepté.
uint64_t sang_mixer_submit_music(SangMixer *m, const float *samples, uint64_t frames);
uint64_t sang_mixer_music_buffered(SangMixer *m);

// Consommateur (fil audio ou pump) :
void sang_mixer_process_events(SangMixer *m);
void sang_mixer_render_block(SangMixer *m, float *out /* SANG_BLOCK * 2 */);

// Jaugeage (fil principal, atomiques) :
void sang_mixer_set_volumes(SangMixer *m, float master, float fx, float music, float iface, float amb);
void sang_mixer_set_duck(SangMixer *m, int ducked);

float sang_mixer_limit(float x);

#endif

