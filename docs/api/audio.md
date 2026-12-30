# Audio

Procedural audio, 32-voice mixer, shared place reverb, spatial occlusion,
real-time audio device, and WAV/Ogg decoding.

Since V1.4 the audio code is split into pure packages `sang.audio.core`
(`sang/audio/core/`), `sang.audio.procedural` (`sang/audio/procedural/`) and
`sang.audio.spatial` (`sang/audio/spatial/`); the host contracts `AudioHost`
and `OggHost` live in the pure package `sang.core.platform_api`
(`sang/core/platform_api/`), and the FFI implementation lives in
`sang.platform.audio` (`sang/platform/audio/`: C files, layers
`AudioHostLive` and `OggHostLive`). No `sang.audio.*` package depends on
`sang.platform.audio`.

## Procedural audio — package `sang.audio.procedural` (`procedural.blood`)

Pure CPU package (`sang/audio/procedural/`, `caps: []`, deps `sang.audio.core`
and `sang.assets.audio`): `AudioWave`, `AudioTone`, `audio_render_tone`,
`audio_mix_into`, `audio_reverb_mono`, `audio_loop_wrap`, `audio_wav_bytes`
and `audio_write_wav`. The deterministic noise helper `mix_random` lives in
`sang.audio.core`.

## Mixer, offline engine and real-time side — package `sang.audio.core` (`audio.blood`, `audio_mix.blood`, `audio_rt.blood`, `audio_reverb.blood`)

Package `sang.audio.core` (`sang/audio/core/`, `caps: []`, deps
`sang.assets.audio` and `sang.core.platform_api`). One mixer, `AudioMix`
(`audio_mix.blood`): fixed size, no allocation. Two callers:

- `AudioEngine` (`audio.blood`, table below) mixes in the calling thread via
  `AudioEngine.render`: dumps (`--audio-dump`) and tests, deterministic,
  without device;
- `AudioRt` (`audio_rt.blood`) mixes in the audio thread. The main thread
  posts events (play, play_cut, channel loops, stop_all) into a lock-free SPSC
  queue and submits music into an SPSC ring with headroom (6 s capacity). For
  each block of 512 frames, `audio_host.c` makes ONE call into Blood, which
  handles the events, mixes voices, music and speech, and applies
  bus/duck/master/limiter.

`sang.platform.audio` keeps the C side under `sang/platform/audio/`: the
rings and their atomics, the memory of the clips (`audio_host.c`, portable)
and the device with its thread (`audio_alsa.c`, `audio_device_wasapi.c`).
`audio_device.h` is the line between the two: another system brings one file
that opens an output, pulls blocks and reports what it wrote.

Without a device, `AudioHost.open()` returns 0: silent mute.
Requested ALSA latency 25 ms (env `SANG_AUDIO_LATENCY_US`, 5000..60000);
shot latency = event handling (<= 1 block, ~1 ms measured) + ALSA buffer
(26.7 ms max measured) + PipeWire quantum (1024 = 21.3 ms).

| Item | Signature / contract |
|---|---|
| constants | `AUDIO_SAMPLE_RATE = 48000`, `AUDIO_BLOCK_FRAMES = 512`, `AUDIO_MAX_VOICES = 32`, buses `AUDIO_BUS_EFFECTS/MUSIC/INTERFACE/AMBIENCE`, `AUDIO_THROTTLE_WINDOW_FRAMES = 2880` (60 ms) and `AUDIO_THROTTLE_MAX = 3`, `AUDIO_MAX_VOICES_PER_CLIP = 6` (simultaneous voice ceiling per clip), `AUDIO_DUCK_FACTOR = 0.35` |
| `AudioWave` | enum Copy: `Sine Square Saw Triangle Noise` |
| `AudioTone` | struct Copy: `wave, freq_start, freq_end, duration, volume, attack, decay, fm_ratio, fm_index, noise_mix, lowpass, drive, seed` |
| `audio_render_tone(tone) -> Vec<f32>` | mono 48 kHz synthesis: smoothed oscillators (square/saw/triangle in bounded harmonic series, no sample jump), FM, deterministic noise, 1-pole lowpass, C1 attack envelope (smoothstep) + decay, max 5 ms edge fade, soft drive; start and end exactly at zero; never NaN/infinite |
| `audio_mix_into(mut dst, src, offset_frames, gain)` | additive mixing of one buffer into another |
| `audio_reverb_mono(samples, wet, feedback, delay_ms) -> Vec<f32>` | short deterministic reverb (two combs) |
| `audio_loop_wrap(samples, fade_frames) -> Vec<f32>` | click-free loop by end->start crossfade |
| `audio_limit(x) -> f32` | soft limiter: transparent below 0.66, asymptote < 0.82 (sample peak < -1.7 dBFS, true peak < -1 dBTP), NaN -> 0 |
| `mix_random(state) -> (u64, f32)` | deterministic noise: next state and value in [0, 1) (`sang.audio.core`) |
| `AudioClip` | `{ samples: Vec<f32>, looped: bool }` |
| `AudioEngine` | `mix: AudioMix` (32 voices, master, 4 buses, ducking, throttling, per-clip voice ceiling, variation) + clips + XZ listener; `audio_engine_new()`, `time_frames()` |
| `AudioEngine.add_clip(move clip) -> u64` | stable identifier 0..n-1; `clip_count()` |
| `audio_engine_set_volumes(mut e, master, effects, music, interface, ambience)` | volumes bounded 0..1; applied directly at startup, then smoothed over 50 ms by `render` |
| `audio_engine_set_duck(mut e, ducked)` | music target 35% (120 ms ramp); `audio_engine_duck_active(e)` |
| `audio_engine_set_listener(mut e, x, z, right_x, right_z)` | position and right axis for `play_at` |
| `AudioEngine.play_ex(clip, gain, pan, priority, vary) -> u64` | picks a free voice otherwise steals the lowest priority (refused if too low), throttling <= 3/60 ms, `AUDIO_MAX_VOICES_PER_CLIP` simultaneous voice ceiling per clip (oldest fades out over 40 ms), variation +/-2.5% pitch / +/-7% gain; voice handle+1 or 0 |
| `AudioEngine.play(...)` / `play_at(clip, x, z, gain, priority)` | standard varied variant / spatialized (1-d/28 squared attenuation, projected panning) |
| `AudioEngine.play_at_ex(clip, x, z, gain, priority, vary)` | spatialized with controllable variation: `vary=false` plays the take identically (pitch 1.0, fixed gain) |
| `AudioEngine.play_cut(clip, gain, pan, priority, fade_frames)` | burst: replays the clip without variation, cutting the tail of any active voice on the same clip by a linear `fade_frames` fade (15 ms = 720 at 48 kHz) |
| `AudioEngine.start_loop(...)` / `set_loop(handle, gain, pan, active)` / `stop_all()` | ambience/engine loops without throttling, 10 ms entry fade, stop by 40 ms gain ramp; `active_voices()`, `voice_at(handle)` |
| `AudioEngine.render(mut e, frames, music: [f32]) -> Vec<f32>` | interleaved stereo block (frames x 2): voices (voice x gain x bus), external music x bus x duck, master, final limiter; all gain/pan/bus/master/duck ramps are per-sample smoothed, stolen/stopped voices in 5 ms release tail; `music` same format, empty allowed |
| `audio_wav_bytes(left, right) -> Vec<u8>` | stereo 48 kHz PCM16 WAV encoder; `audio_write_wav(path, left, right)` writes the file (`needs { std.sys.Fs }`) |
| `AudioHost` | `pub service` in `sang.core.platform_api`, implemented by layer `sang.platform.audio.AudioHostLive` over extern service `AudioHostC` (`sang_audio_*` symbols in `sang/platform/audio/package.blood`): real-time service of the dedicated audio thread — functions detailed in the contract below |

**`AudioHost` service (real-time)**: `open()` opens ALSA `default` and
initializes the mixer without starting the thread (0 if no device);
`start()` locks the clips and launches the mixing thread (to call after
upload); `open_null()` deterministic "null" mode without device or thread
(for tests); `close()`/`opened()`; `set_clip(id, samples, looped)` uploads
a mono clip (copy, refused after `start`); `play(clip, gain, pan, prio,
vary)` posts a one-shot (effects bus); `play_cut(..., fade)` burst with
tail cut; `loop_set(channel, clip, gain, pan, prio, bus, active)` channel
loop 0..7, idempotent (reposted every frame, a refusal repairs at the next
post, clip change = crossfade); `stop_all()`; `set_volumes(master, fx,
music, iface, amb)` and `set_duck(ducked)` atomic gauge targets smoothed
by the audio thread; `submit_music(samples)` submits interleaved stereo
frames to the music ring (returns accepted frames); `music_buffered()`
frames ahead; `submit_speech(samples)` queues mono 48 kHz frames on the
speech channel (returns accepted frames; 4 s ring) and `speech_buffered()`
counts the frames still to be heard since the last cut; `cut_speech()` fades
the pending speech out in 50 ms and frames submitted after it start once the
fade is over, so two lines are never heard together; `pause_speech(paused)`
holds the line where it is (30 ms fade); `set_speech_gain(gain)` sets the
speech level (0..2, before master and limiter); `speech_level()` returns the
RMS of the speech in the last mixed block, in millionths, for meters and
waveforms. While speech is heard, the music drops to 0.42 and the ambience
bus to 0.55 (200 ms attack, 700 ms release); effects are not ducked.
`stop_all()` also cuts the speech. `time_frames()` mixer clock; `stats(mut out)` 16 counters
`[opened, frames_written, xruns, event_drops, music_buffered, music_gaps,
peaks_over_ceil, plays_accepted, plays_refused, voices_active,
plug_delay_max, time_frames, music_submitted, blocks_rendered, mode,
clip_count]`; `pump(blocks)` mixes N synchronous blocks in null mode;
`dump_enable(cap)` records the pumped blocks, `dump_frames()` and
`dump_read(mut out)` read them back (interleaved stereo floats).

**Adaptive buffer**: `buffer_ms()` returns the current buffer latency in
ms. The level rises one notch (+10 ms, max +20 ms above the
`SANG_AUDIO_LATENCY_US` base, 25 ms default) after two misses (`xruns`)
within a 10 s window, and falls one notch after two minutes without a
miss. The rise is re-negotiated at xrun time (empty buffer: no added
cut); the descent goes through a 40 ms outgoing/incoming fade around the
re-negotiation (no click). The state machine is `AudioAdapt` (`miss(now_ms)`,
`tick(now_ms)`, `latency_us()`), pure Blood, tested without a device.

**Real-time contract**: 512-entry SPSC event queue and 6 s SPSC music
ring, lock-free (acquire/release atomics); lost event -> `event_drops`,
block without music -> `music_gaps`, pre-limiter sample above 0.82 ->
`peaks_over_ceil`. The audio thread never allocates: stack blocks,
pre-allocated clips and rings (`std.perf.heap_allocs()` checked by a test).
Voice policies: throttling 3/60 ms, 6 voices/clip ceiling, priority
stealing, 5 ms releases, 24/480-frame fades, +/-2.5%/+7% variation.
Tests: `sang.audio.procedural` (`audio_tests.blood`, 9 tests: synthesis,
offline engine mixer and WAV bytes), `sang.audio.core` (`audio_rt_tests.blood`
3 pure real-time tests, `audio_reverb_tests.blood` 8 offline reverb tests) and
`sang.platform.audio` (`audio_rt_host_tests.blood`: null mode through the C
host, sample-by-sample comparison with the engine). **Deterministic**: each clip depends only on its parameters
and seed; the mixer does not use the simulation RNG.

**Device loss and reopen**: if the output device is unplugged or fails
durably, the device thread detects it (-ENODEV/-EBADFD, a streak of 32
failed blocks, or a refused latency renegotiation), reports it through
`sang_audio_host_device_lost` — an atomic store only, no allocation, no
lock, no blocking in the real-time callback — and exits instead of
spinning. The main thread calls `AudioHost.maintain(now_ms)` once per
frame (monotonic milliseconds): it reopens the output through the system
hook `sang_audio_device_reopen` (declared in `audio_device.h`, implemented per
system — ALSA today, a WASAPI backend can implement the same contract),
at most one attempt per 250 ms, the first one backoff after the loss,
until the device comes back. `AudioHost.device_lost()` reports the loss,
`reopen_attempts()` / `reopen_ok()` count the attempts. In null mode
`notify_device_lost(now_ms)` simulates the loss and
`test_fail_reopen(1)` forces a failed reopen (test hooks). Test:
`audio_rt_host_tests.blood` ("simulated device loss").

## WAV PCM16 decoding — package `sang.assets.audio` (`wav.blood`)

Pure package `sang.assets.audio` (folder `sang/assets/audio/`, namespace
`sang.assets.audio`, `caps: []`, dep `sang.core.platform_api` contract only,
no FFI): `AudioClip` and `AUDIO_SAMPLE_RATE` live here too (file
`audio_clip.blood`).

| API | Contract |
|---|---|
| `wav_decode(bytes) -> AudioClip` | decodes a RIFF PCM16 mono or stereo 48 kHz WAV into a mono clip (stereo mixed (L+R)/2); typed `WavError` errors: truncated header or chunk, invalid magic/form, inconsistent RIFF size, missing fmt/data, non-PCM format, channels other than 1/2, frequency other than 48000, depth other than 16, unaligned or empty data — never silent mute |
| `wav_load_file(path) -> AudioClip` | reads the file (`needs { std.sys.Fs }`) then decodes; explicit `Io` error if the file is absent |
| `wav_error_message(err) -> str` / `wav_error_code(err) -> u32` | readable message / stable code (`WAV_ERR_*`) for logs and tests |

Tests: `wav_tests.blood` (mono, stereo, truncated, non-PCM format, empty,


## Ogg Vorbis streaming decoding — package `sang.assets.audio` (`ogg.blood`) + package `sang.platform.audio` (`ogg_vorbis.c`)

`OggHost` is the decoder contract declared in `sang.core.platform_api`;
`sang.platform.audio` provides extern service `OggHostC` (`sang_ogg_*`
symbols) and layer `OggHostLive` over `ogg_vorbis.c` (vendored
libogg/libvorbis under `sang/platform/audio/vendor/`). The `ogg_*` functions
live in `sang.assets.audio` (`ogg.blood`, pure package, dep on the contract
only).

On-the-fly decoding of OGG Vorbis files (system libvorbisfile, linked via
`package.blood`) to interleaved stereo f32 48 kHz stream. The C handle
copies the bytes at open (the source buffer can be freed after the call);
decoding is incremental in blocks on the calling thread and loops
automatically at end of stream — assets are prepared with a baked loop
fade (see `audio_loop_wrap`), the seam is continuous by construction.

| Item | Signature / contract |
|---|---|
| `OggError` | typed errors: `Io { message }`, `Format`, `UnsupportedRate { rate }`, `UnsupportedChannels { count }`, `Empty`, `Decode { code }`; `ogg_error_code` / `ogg_error_message` |
| `OggHost` | `pub service` in `sang.core.platform_api`, implemented by layer `sang.platform.audio.OggHostLive` over extern service `OggHostC` (`sang_ogg_*` symbols): `open(data, err)`, `decode(handle, out, max_frames)`, `total_frames`, `channels`, `loops`, `error`, `close` |
| `OggStream` | `{ total_frames, channels }` + private handle; `ogg_stream_none()` neutral value |
| `ogg_open(bytes)` | opens a stream from bytes; 48000 Hz required, 1 or 2 channels (mono duplicated L=R); typed errors, never silent mute |
| `ogg_stream_decode(mut s, max_frames)` | decodes up to `max_frames` frames (2 floats per frame), loops at end of stream; returns an interleaved stereo `Vec<f32>` |
| `ogg_stream_loops(s)` / `ogg_stream_close(mut s)` | loop counter / idempotent C handle close |
| `ogg_load_file(path)` | reads the file (`needs { std.sys.Fs }`) then opens the stream; explicit `Io` error if absent |
| `ogg_decode_all(bytes)` | decodes the entire stream (without looping) then closes: tests and seam verification |

Contract: no decoding in the real-time audio thread (called by the main
thread, music pump); no disk reads during decoding. Tests:
`ogg_tests.blood` in `sang.platform.audio` (fixtures `assets/ogg/`, typed
errors, determinism, looping, sample-level seam).


Error codes: `OGG_ERR_FORMAT`=1, `OGG_ERR_RATE`=2, `OGG_ERR_CHANNELS`=3,
`OGG_ERR_EMPTY`=4, `OGG_ERR_DECODE`=5, `OGG_ERR_MEMORY`=6, `OGG_ERR_IO`=7.

## Spatial audio — occlusion, bus filter, place reverb, mix cost (sang.audio.spatial, sang.audio.core, sang.platform.audio)

Design and plug-in guide: docs/SPATIAL-AUDIO.md. Tests:
`sang.audio.spatial` (`audio_spatial_tests.blood`, 10 tests),
`sang.audio.core` (`audio_reverb_tests.blood`, 8 offline tests),
`sang.platform.audio` (`audio_spatial_host_tests.blood`,
`audio_reverb_host_tests.blood`, 2 host tests; the load-sensitive reverb
cost test is in `sang/host_tests/audio_host_cost_tests.blood`).

| API | Contract |
|---|---|
| audio_occlusion(world, lx, lz, sx, sz, rays) -> f32 | open factor (1 = clear, 0 = walled): fraction of rays segments from the listener toward the source that reach it against the CollisionWorld (a hit with t < 0.98 blocks); deterministic, main thread |
| AudioOccluder + audio_occluder_add/move/update/open | fixed-size (64 sources) per-source tracker; update spends a ray budget round-robin so a few rays per frame cover many sources over several frames; open returns 1 before any ray; a full tracker returns AUDIO_OCCL_CAP, never silent |
| AudioOcclTuning | @repr(C) Copy struct: wall_gain 0.42, wall_lp 0.20, heavy_gain 0.25, heavy_lp 0.09, transition_frames 7200 (150 ms); set with audio_engine_set_occl_tuning |
| audio_occlusion_gain_ex(open, heavy, tuning) / audio_occlusion_lp_ex(open, heavy, tuning) | mapping with exact endpoints (open 1 gives exactly 1.0, open 0 gives the wall floor); heavy 0..1 blends the simple wall to the thick or double wall; clamped and finite for any input |
| audio_occlusion_gain(open) / audio_occlusion_lp(open) | default-tuning variants (heavy = 0); floors AUDIO_OCCL_GAIN_MIN = 0.42 / AUDIO_OCCL_LP_MIN = 0.20 |
| AudioEngine.play_at_occluded(clip, x, z, gain, priority, open) / play_at_occluded_ex(clip, x, z, gain, priority, open, heavy) | spatialized play (1/d^2 up to 28 m, pan on the listener right axis); the mixer maps the open factor smoothed over the tuning transition (no click) |
| AudioEngine.play_ex_lp(clip, gain, pan, priority, vary, lp) | play with a direct lowpass coefficient (1 = open) |
| AudioEngine.set_loop_ex(handle, gain, pan, active, open) / set_loop_occl(handle, gain, pan, active, open, heavy) | loop steering with occlusion on the smoothed open factor; release stays click-free |
| audio_engine_set_occl_tuning(e, tuning) | caller tuning of the occlusion mapping and transition |
| AudioEngine.set_bus_filter(bus, coef) | per-bus lowpass coefficient (1 = open), smoothed ~40 ms; caps the per-voice lowpass of every voice on the bus |
| AudioHost.play_occluded(clip, gain, pan, prio, vary, lp) | real-time post through the SPSC event queue; dedicated lp field on the event (AudioEvent 32 -> 40 bytes, static-asserted in C); existing posters send lp = 1.0 and a 0 is read as open |
| AudioHost.loop_set_occluded(channel, clip, gain, pan, prio, bus, active, lp) | real-time loop steering with occlusion |
| AudioHost.set_bus_filter(bus, coef) | atomic wanted per-bus coefficient, read by each block, clamped in C |
| audio_engine_set_place(e, place) / AudioHost.set_place(code) | shared place reverb target: AudioPlace enum (Dry/Outdoor/Alley/Interior/Hangar) offline, code 0..4 real-time (clamped in C); parameters fade over 0.5 s, retargetable mid-fade; dry + silent tail = effect bypassed, output bit-identical |
| audio_engine_set_bus_send(e, bus, level) / AudioHost.set_bus_send(bus, level) | per-bus send into the shared reverb, 0..1 clamped, smoothed 50 ms; 0 (default) = dry bus; speech is never sent |
| REVERB_MEM_FLOATS = 22528 | fixed reverb memory (delay lines + one-block send scratch) owned by the engine offline (Vec at audio_engine_new) and by the C host real-time (static, zeroed at release); no allocation, lock or wait in the audio thread |
| AudioHost.mix_us_last() / mix_us_worst() / blocks_over_deadline() | mix cost of the last block / worst since open, in microseconds; blocks over the 10.67 ms deadline (512 frames at 48 kHz); measured in audio_host.c around every block, atomics only |

