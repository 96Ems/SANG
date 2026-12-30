# Handover V1.4 - audio packages and platform contracts

Date: 2026-12-30. Branch: v1-packages. Base: develop (V1.3 consolidated, Blood 0.0.26).

## Delivered

- `sang.core.platform_api` (`sang/core/platform_api/`, `caps: []`, no deps):
  `AudioHost` and `OggHost` declared as `pub service` contracts with the
  exact method signatures of the former extern services.
- `sang.audio.core` (`sang/audio/core/`, `caps: []`, deps `sang.assets.audio`
  and `sang.core.platform_api`): `audio.blood` (offline `AudioEngine`),
  `audio_mix.blood` (`mix_random` public), `audio_rt.blood` (pure real-time
  side; the four `@export` attributes moved to the platform wrappers) and
  `audio_reverb.blood`. Tests: `audio_rt_tests.blood` (3 pure real-time
  tests) and `audio_reverb_tests.blood` (8 offline reverb tests), 11 total.
- `sang.audio.procedural` (`sang/audio/procedural/`, `caps: []`, deps
  `sang.assets.audio` and `sang.audio.core`): `procedural.blood` (`AudioWave`,
  `AudioTone`, `audio_render_tone`, `audio_mix_into`, `audio_reverb_mono`,
  `audio_loop_wrap`, `audio_wav_bytes`, `audio_write_wav`). Tests:
  `audio_tests.blood` (9).
- `sang.audio.spatial` (`sang/audio/spatial/`, `caps: []`, deps
  `sang.audio.core` and `sang.collision`): `audio_spatial.blood` and 10 pure
  spatial tests (`audio_spatial_tests.blood`).
- `sang.platform.audio` (`sang/platform/audio/`, `caps: []`, `test_caps: [.Fs]`,
  deps `sang.core.platform_api` and `sang.audio.core`, test dep
  `sang.assets.audio`): FFI block `sang_audio_*`/`sang_ogg_*` with
  `audio_host.c`, `audio_alsa.c`, `audio_device_wasapi.c`,
  `audio_device_none.c`, `audio_device.h`, `ogg_vorbis.c` and the vendored
  libogg/libvorbis under `sang/platform/audio/vendor/`; `cpu_scope.c/.h`
  moved here temporarily because `audio_host.c` and `audio_alsa.c` include it
  (V1.8 profiler extraction will relocate it). Blood side: `audio_host.blood`
  (`AudioHostC` extern service + `AudioHostLive` layer), `ogg_host.blood`
  (`OggHostC` + `OggHostLive`), `rt_exports.blood` (thin `@export` wrappers
  calling `sang.audio.core.sang_audio_rt_*`). Tests:
  `audio_rt_host_tests.blood` (2), `audio_reverb_host_tests.blood` (1),
  `audio_spatial_host_tests.blood` (1), `ogg_tests.blood` (3), 7 total. The
  load-sensitive reverb cost test stays in the top-level `sang` package
  (`sang/audio_host_cost_tests.blood`, 1 test) so the consolidation retry can
  select it by name.
- `sang.assets.audio`: keeps `wav.blood`, `ogg.blood` (calls qualified
  `sang.core.platform_api.OggHost`), `audio_clip.blood` and 11 WAV tests;
  loses its FFI block and caps (now `caps: []`), depends on
  `sang.core.platform_api` only.
- Integration: this branch also merges `editor-ergonomie` (already published on
  public `main` as `a2ad37c`: `sang_mcp` package and editor ergonomics) so the
  V1.4 publication fast-forwards; conflicts in `docs/ARCHITECTURE.md` and
  `skills/sang/SKILL.md` were resolved keeping both sides.
- Consumers: top-level `sang` removes audio C sources and `sang_audio_*`
  symbols, keeps `sang.assets.audio` (without `allow_ffi`) and adds
  `Dep { name: "sang.platform.audio", allow_ffi: true }` (linked for the
  `CpuScope` audio-slot test and existing binaries); `cpu_scope_tests` provides
  `sang.platform.audio.AudioHostLive`. `examples/spatial` drops stale
  `caps`/`allow_ffi` on `sang.assets.audio` and adds direct deps
  `sang.audio.core`, `sang.audio.procedural` and `sang.audio.spatial`.
- Workspace: 49 V1 members plus `sang_mcp` from the merged editor-ergonomie
  branch (50 total). `docs/PACKAGES.md` repaired and updated with the new
  packages; `docs/ARCHITECTURE.md`, `README.md`, `skills/sang/SKILL.md`,
  `docs/api/audio.md`, `docs/api/index.md`, `docs/api/reference.md`,
  `docs/SPATIAL-AUDIO.md`, `docs/api/cpu-scope.md`, `docs/CHANGELOG.md`,
  `vendor/NOTICE.md` and the vendored source README updated.

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang.core.platform_api`: 0 tests (contracts only).
- `./scripts/blood test --release sang.audio.core`: 11/11.
- `./scripts/blood test --release sang.audio.procedural`: 9/9.
- `./scripts/blood test --release sang.audio.spatial`: 10/10.
- `./scripts/blood test --release sang.platform.audio`: 7/7.
- `./scripts/blood test --release sang.assets.audio`: 11/11.
- `./scripts/blood test --release sang --timeout 600`: 628 picked. The
  pre-existing reverb real-time cost test (threshold 1067 us) can fail under
  parallel load; it passed alone three times and on retry the full run
  reported 628 passed / 0 failed. All other tests passed on every run.
- `./scripts/blood test --release minimal`: 3/3. `spatial.main` builds and
  runs, printing the same spatial.result line and writing the same WAVs as
  the V1.3 baseline (`da3ef28`): spatial-open.wav
  `9c60769dcbcab43db7b9741e2ef737adf1d5762762f6048c21e34c1d1be77137`,
  spatial-walled.wav
  `e9693977e013a340610d1f0c1b05a33efb79b4a81d17778bfa9b74eac4725bd7`,
  spatial-bus.wav
  `6ccd1e18b6713e84b61b7b690888573f0d3ce3e0d5a6a99d7a9040ce7ba1ca7d`,
  spatial-reverb.wav
  `daf5160f51c817350ba2d569233778075d307e24f6b30b48f43a0d340cdae992`.
- `scripts/check_docs`: ok (1423 public items documented, no French text,
  no local paths, links resolve).
- `scripts/verify` with the local stale-counter tolerances (not committed,
  `verify-local` copy): check, all listed lints, street tests, verify-scenes,
  viewer, cyborg, depth, srgb, skin, legacy, lineup and native boards pass.
  The 19 baseline PNGs in `out/verify` are byte-identical to the baseline
  hashes. The copy then stops on the pre-existing stale `bytes_static` +16
  expectations (hdr board: 806248 measured vs 806232 expected), and after
  those tolerances the later R4a shadow block stops on its pre-existing
  `bytes_frame` formula (4064+240 expected vs 4464 measured = 4224 + 240);
  no V1.4 change touches rendering. No committed assets, no personal paths.
