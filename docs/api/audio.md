# Audio

Procedural audio, 32-voice mixer, WAV decoding, and audio device output.

## Procedural audio and mixer — `audio.blood`

Synthesized sound effects and music with a 32-voice mixer.

### Key types

| Item | Signature |
|---|---|
| `AudioClip` | struct — PCM samples + metadata |
| `AudioVoice` | struct — playing voice state |
| `AudioMixer` | struct — 32-voice mixer state |

### Constants

| Constant | Value | Description |
|---|---|---|
| `AUDIO_SAMPLE_RATE` | 44100 | Hz |
| `AUDIO_MAX_VOICES` | 32 | mixer voices |
| `AUDIO_MAX_VOICES_PER_CLIP` | — | per-clip voice limit |
| `AUDIO_BLOCK_FRAMES` | — | processing block size |
| `AUDIO_BUS_COUNT` | — | number of buses |
| `AUDIO_BUS_MUSIC` | — | music bus index |
| `AUDIO_BUS_EFFECTS` | — | effects bus index |
| `AUDIO_BUS_AMBIENCE` | — | ambience bus index |
| `AUDIO_BUS_INTERFACE` | — | interface bus index |
| `AUDIO_MASTER_RAMP_FRAMES` | — | master fade frames |
| `AUDIO_VOICE_RAMP_FRAMES` | — | per-voice fade frames |
| `AUDIO_RELEASE_FRAMES` | — | release phase frames |
| `AUDIO_LOOP_FADE_FRAMES` | — | loop crossfade frames |
| `AUDIO_DUCK_FACTOR` | — | ducking amount |
| `AUDIO_DUCK_RAMP_SECONDS` | — | ducking ramp time |
| `AUDIO_LIMIT_CEIL` | — | limiter ceiling |
| `AUDIO_LIMIT_KNEE` | — | limiter knee |
| `AUDIO_THROTTLE_MAX` | — | max voices per throttle window |
| `AUDIO_THROTTLE_WINDOW_FRAMES` | — | throttle window size |

### Key functions

| Item | Signature |
|---|---|
| `audio_mixer_new` | `() -> AudioMixer` |
| `audio_play` | `(mut mixer, clip, bus, gain, pan, pitch) -> u64` — returns voice id |
| `audio_stop` | `(mut mixer, voice_id) -> bool` |
| `audio_set_gain` | `(mut mixer, voice_id, gain: f32)` |
| `audio_set_pan` | `(mut mixer, voice_id, pan: f32)` — -1 left .. +1 right |
| `audio_set_pitch` | `(mut mixer, voice_id, pitch: f32)` — 1.0 = original |
| `audio_mix_block` | `(mut mixer, out: [f32]) -> u64` — mix one block |
| `audio_synth_tone` | `(freq: f32, duration: f32, waveform) -> AudioClip` |
| `audio_synth_noise` | `(duration: f32, seed: u32) -> AudioClip` |
| `audio_synth_sweep` | `(f0: f32, f1: f32, duration: f32) -> AudioClip` |

### Adaptive buffer

The audio device (`audio_device.c`) uses an adaptive buffer that adjusts
to the host's consumption rate, preventing underruns and overruns.
Buffer size adapts dynamically based on measured latency.

## WAV decoding — `wav.blood`

| Item | Signature |
|---|---|
| `wav_decode` | `(move bytes: Vec<u8>) -> AudioClip fails { WavError }` — PCM16 WAV |
| `wav_decode_file` | `(path) -> AudioClip needs { std.sys.Fs } fails { WavError }` |

Supported: PCM16 mono/stereo, standard WAV header. Errors: `BadMagic`,
`UnsupportedFormat`, `TruncatedData`, `BadSampleRate`.

## Audio device — `audio_device.c`, `audio_mixer.c`

ALSA output on Linux. The C mixer (`audio_mixer.c`) performs the final
32-voice mix with per-voice gain/pan/pitch, bus routing, ducking, and
limiting. The device (`audio_device.c`) handles ALSA PCM output with an
adaptive buffer.

Deterministic offline rendering is available for tests (no audio device
required).