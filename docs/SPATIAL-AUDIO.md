# Spatial audio

Design and state of spatial audio in SANG (2026-12-28). Everything here is
pure engine code in packages `sang.audio.core`, `sang.audio.spatial` and
`sang.audio.procedural`; the game (Directive) plugs in through the public API
described at the end. The FFI host lives in `sang.platform.audio`. Real-time rules: no allocation, no lock, no wait in
the audio thread — the game talks through the SPSC event queue and atomic IO
fields only. Same input gives the same output (deterministic, tested offline).
Linux and Windows share all of this code; only the device backend differs
(audio_device.h contract).

## What exists (survey)
- Mixer AudioMix (audio_mix.blood): fixed size, no allocation, 32 voices,
  4 buses (effects/music/interface/ambience), per-sample smoothed gain/pan/
  bus/master/duck ramps, soft limiter (knee 0.66, ceil 0.82), deterministic.
  Two callers share it: AudioEngine (offline, calling thread) and AudioRt
  (device thread, one C call per 512-frame block).
- Position: XZ listener on AudioEngine; play_at attenuates 1/d^2 up to 28 m
  and pans on the listener right axis. The real-time service takes gain/pan
  computed by the game (AudioHost.play, loop_set).
- Voices: priority stealing, throttle 3/60 ms, 6 voices per clip ceiling,
  5 ms release tails and 40 ms fades — stop and steal without click (tested
  in `audio_tests.blood` in `sang.audio.procedural`). This covers the
  voice-limit-by-priority requirement.
- Buses: per-bus volume smoothed over 50 ms. Automatic ducking already
  exists: audio_engine_set_duck (music to 35 %, 120 ms ramp) and the speech
  sidechain in the real-time path (music 0.42, ambience 0.55, 200 ms attack,
  700 ms release, effects not ducked).
- Reverb: audio_reverb_mono (offline clip-level) plus the shared place
  reverb in the mixer (audio_reverb.blood, see Place reverb below).

## Occlusion (implemented)
- audio_spatial.blood: audio_occlusion() casts rays from the listener toward
  the source against the existing CollisionWorld (raycast); the open factor
  is the fraction of rays that reach the source (a hit with t < 0.98 blocks).
  AudioOccluder keeps one open factor per source and spends a ray budget per
  frame round-robin, so a few rays per frame cover many sources over several
  frames. Main thread only, deterministic, no allocation, fixed size
  (64 sources, explicit refusal when full).
- The mixer applies the open factor per voice as a one-pole lowpass plus a
  gain drop, mapped by AudioOcclTuning (audio_occlusion_gain_ex /
  audio_occlusion_lp_ex) on the open factor smoothed over the tuning
  transition (150 ms by default, no click, retargetable mid-transition).
  Defaults: a simple wall near -7.5 dB in the lows with the highs cut toward
  1.5 kHz, a thick wall or two walls (heavy = 1) near -12 dB.
  audio_occlusion_gain / audio_occlusion_lp are the default-tuning variants
  and audio_engine_set_occl_tuning changes profile and transition. Measured
  per band on broadband noise in `sang.audio.spatial` `audio_spatial_tests.blood`.
- Offline API: AudioEngine.play_at_occluded(clip, x, z, gain, priority, open),
  AudioEngine.play_ex_lp(...) and AudioEngine.set_loop_ex(handle, gain, pan,
  active, open) for continuous sources. Real-time API: AudioHost.play_occluded
  (...) and AudioHost.loop_set_occluded(...) carry the coefficient in a
  dedicated lp field of the event (AudioEvent grows from 32 to 40 bytes,
  static-asserted in C); the existing entry points post lp = 1.0 (open) and a
  poster that leaves it 0 is read as open, so current games are unaffected.

## Bus filter (implemented)
- Each bus carries a lowpass coefficient (0..1, 1 = open), set with
  AudioEngine.set_bus_filter(bus, coef) offline and AudioHost.set_bus_filter(
  bus, coef) in the real-time path (atomic wanted state, read by each block).
  The coefficient steers the per-voice lowpass of every voice on that bus
  (the effective coefficient is the minimum of the voice occlusion coefficient
  and the bus coefficient), smoothed over ~40 ms. Semantics note: the filter
  state is per voice, steered by the bus — audibly a bus filter; an exact
  bus-sum filter would need per-bus accumulation buffers in the mixer
  (see Limits).

## Place reverb (implemented)
- audio_reverb.blood: ONE shared stereo effect for the whole mixer, fed by
  per-bus sends. Voices and music tap their bus signal into a mono send
  scratch, the effect turns it into a stereo return added to the block
  before the master limiter. Spoken voice is never sent (rt_speech writes
  straight to the block).
- Sends: audio_engine_set_bus_send(e, bus, level) offline, AudioHost.set_bus_send(bus,
  level) real-time (atomic wanted state, clamped 0..1 in C), smoothed over
  50 ms like the bus volumes. 0 (default) = dry bus, bit-identical output.
- Places: audio_engine_set_place(e, place) with the AudioPlace enum (Dry,
  Outdoor, Alley, Interior, Hangar) offline; AudioHost.set_place(code)
  real-time (0 dry, 1 outdoor, 2 alley, 3 interior, 4 hangar, clamped in C).
  Discrete presets (wet/feedback/damping/12 line delays); outdoor is almost
  dry, the hangar rings about 3 s.
- Transitions: every parameter (wet, feedback, damping, the 12 delays) is
  smoothed per block toward the target preset over REVERB_FADE_FRAMES = 24000
  frames (0.5 s), so a place change is a continuous fade, retargetable
  mid-fade without click (tested). Waking up from dry snaps the delays to
  the preset while wet ramps from 0.
- Fixed memory, no allocation: REVERB_MEM_FLOATS = 22528 floats (two channels
  of 4 combs x 2048 + 2 allpasses x 512, plus one 4096-frame send scratch).
  Offline the engine owns a Vec filled at audio_engine_new; real-time the C
  host passes its static reverb_mem (SANG_REVERB_FLOATS), zeroed at release,
  never allocated in the callback. No lock, no wait; deterministic.
- Dry is bit-identical: while the place is dry and the tail has died the
  caller skips the effect entirely (on = false) and the send ramps are
  zeroed, so the block output is bit-identical to a mixer without reverb
  (unit test + SHA-256 of the demo WAVs). The tail is cut to exact zero
  below a 1e-7 block peak and every line write is flushed below 1e-20 (no
  denormals); the limiter still bounds the sum (no saturation).
- Cost: measured in `sang/host_tests/audio_host_cost_tests.blood` (`sang.host_tests`
  package) - 32 voices + hangar reverb stays under 10 % of the 10.67 ms block
  deadline (mix_us_worst < 1067 us, no block over deadline).

## Measurement (implemented)
- `sang/platform/audio/audio_host.c` times every block around `sang_audio_rt_block` with the
  monotonic clock (sang_cpu_scope_now_ns, always on): last and worst mix cost
  in microseconds, and a count of blocks that exceeded their deadline
  (512 frames at 48 kHz = 10.67 ms), published as atomics. Exposed as
  AudioHost.mix_us_last(), AudioHost.mix_us_worst() and
  AudioHost.blocks_over_deadline(). voices_active already exists in stats().
  Cost target: at most 10 % of the block deadline on the reference machine —
  watch these counters. The opt-in cpu_scope slot SANG_CPU_SCOPE_AUDIO_MIX
  adds P50/P95/P99 over a retained ring on top of this.

## Demo (implemented)
- examples/spatial: synthetic sounds only (no game asset, no committed audio
  file). Builds a wall from the collision shapes, renders an open take and a
  walled take of the same source, writes out/spatial-open.wav,
  out/spatial-walled.wav, out/spatial-bus.wav and out/spatial-reverb.wav at
  runtime, prints one spatial.result line (levels in millionths, per-band
  wall ratios on broadband noise, tail frames per place preset, worst step
  across mid-fade retargets, determinism flag) and renders the walled take
  twice to prove bit-exact determinism. Run from the repository root:
  ./out/spatial.

## Tests
- `sang.audio.core` `audio_reverb_tests.blood` (8 offline tests): tail length
  per preset with decaying energy and exact final silence; bit-identical
  re-render; fade back to dry bit-identical to always-dry; click-free place
  fades retargeted mid-fade; no denormals and no saturation.
- `sang.platform.audio` `audio_reverb_host_tests.blood` (1 test): real-time
  tail through the C host; the load-sensitive cost test is in
  `sang/host_tests/audio_host_cost_tests.blood` (1 test).
- `sang.audio.spatial` `audio_spatial_tests.blood` (10 tests): mapping bounds
  and monotonicity; walled vs open level with no invalid sample and no
  saturation; click-free wall slam on a loop; bus lowpass muffle and reopen;
  ray occlusion against a wall and tracker determinism (a full tracker
  refuses explicitly); bit-identical re-render and generated WAV header.
- `sang.platform.audio` `audio_spatial_host_tests.blood` (1 test): real-time
  null device play_occluded level difference through the C event path, mix
  cost readback, no deadline overrun, loop_set_occluded post/steer/release.

## Limits (not in this mission)
- Exact bus-sum filter (see Bus filter note above).

## Directive plug-in (later mission — do not modify the game here)
1. Main thread, once per frame: update an AudioOccluder with the level
   CollisionWorld and the listener position, budget a few rays; read each
   audible source open factor with audio_occluder_open().
2. Post sounds with AudioHost.play_occluded / loop_set_occluded (gain from
   play_at-style attenuation times audio_occlusion_gain(open), lowpass
   coefficient audio_occlusion_lp(open)); the mixer smooths every transition.
3. Per zone, call AudioHost.set_bus_filter and AudioHost.set_place(code)
   with AudioHost.set_bus_send(bus, level) for the buses that should feed
   the room (effects/ambience usually, music often less, interface never);
   the spoken voice channel is never sent. Read AudioHost.mix_us_worst() /
   blocks_over_deadline() to watch the 10 % budget.
