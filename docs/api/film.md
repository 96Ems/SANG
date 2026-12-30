# Filming and capture (package `sang.film`)

Package `sang.film` (workspace member `sang/film/`, namespace `sang.film`,
`caps: [.Fs]`, deps `sang.assets.audio` + `sang.audio.procedural`, no FFI, no
GPU, no audio device). Generic, game-agnostic filming tools: a capture plan,
stable frame numbering, a JSON manifest, offline stereo audio collection
written as a 48 kHz 16-bit stereo WAV, and a session API that a game drives
one fixed step at a time. 11 tests: `blood test --release sang.film`.

## Plan and validation

- `FilmPlan { out_dir, width, height, fps, frames, first_frame, note }`:
  output directory, frame size, frames per second, number of frames, index of
  the first frame and an optional note.
- `film_plan_validate(plan) -> Option<FilmError>` refuses, in order: empty
  `out_dir` (`.EmptyOutDir`), zero width (`.BadWidth`), zero height
  (`.BadHeight`), zero fps (`.BadFps`), an fps that does not divide 48000
  (`.AudioRateNotDivisible`), zero frames (`.NoFrames`) and more than
  `FILM_MAX_FRAMES` (1000000) frames (`.TooManyFrames`).
- `film_audio_frames_per_frame(fps) -> Option<u64>` is `48000 / fps`, or
  `Option.None` when 48000 is not divisible by `fps`. One captured frame
  carries exactly `2 * film_audio_frames_per_frame(fps)` interleaved stereo
  floats (left, right pairs); at 60 fps that is 1600 floats per frame.

## Frame numbering and files

- `film_frame_name(index)` returns `f_00000.png`: 5-digit zero-padded
  numbering (`FILM_FRAME_DIGITS = 5`), identical in the API, the CLI and
  ffmpeg (`-i f_%05d.png`).
- `film_frame_path(dir, index)`, `film_audio_path(dir)` (`audio.wav`,
  `FILM_AUDIO_FILE`) and `film_manifest_path(dir)` (`film.json`,
  `FILM_MANIFEST_FILE`) build the output paths.

## Manifest

`FilmManifest { schema_version, width, height, fps, images, duration,
first_frame, last_frame, audio_sample_rate, audio_channels, audio_frames,
audio_file, note }`, serialized by `film_manifest_json(m)` with
`schema_version = 1` (`FILM_SCHEMA_VERSION`). `duration` is `images / fps`
seconds, `last_frame` is `first_frame + images - 1` and `audio_frames` is the
number of stereo sample frames written. `film_json_str(text)` escapes a
string for JSON.

## Session API — contract for a consuming game

```blood
let plan = sang.film.FilmPlan {
    out_dir: "out/film", width: 2560, height: 1440, fps: 60,
    frames: 600, first_frame: 0, note: "trailer",
}
let s = sang.film.film_session_begin(plan)
// per fixed simulation step, after the game rendered the frame:
s = sang.film.film_session_capture(mut s, move png_bytes, audio_block)
let m = sang.film.film_session_finish(mut s)
```

- `film_session_begin(plan)` validates the plan, creates `out_dir`
  (`make_dir_all`) and starts numbering at `first_frame`.
- `film_session_capture(mut s, move png, audio)` writes `f_XXXXX.png` for
  `next_index`, de-interleaves the audio block into the session and advances.
  It fails with `.AlreadyFinished` after `finish`, `.TooManyCaptures` past
  `frames` captures and `.BadAudioBlock` when the block length is not
  `2 * frames_per_frame`.
- `film_session_finish(mut s)` writes the 48 kHz 16-bit stereo `audio.wav`
  (through `sang.audio.procedural.audio_wav_bytes`) and `film.json`, then
  returns the manifest. It fails with `.NoCapturedFrames` when nothing was
  captured and `.AlreadyFinished` on a second call.
- The package never renders and never opens an audio device: the game
  provides the PNG bytes (its own headless capture path) and the audio
  blocks (its own offline mix, silence included). `sang cine record` (see
  `docs/CLI.md`) is the reference consumer; a game such as Directive drives
  the same API from its fixed-step loop.

All three session functions declare `needs { std.sys.Fs }` and
`fails { FilmError, std.sys.IoError }`.

## Errors

`FilmError` has 11 variants with stable codes from `film_error_code`:
1 `EmptyOutDir`, 2 `BadWidth`, 3 `BadHeight`, 4 `BadFps`,
5 `AudioRateNotDivisible`, 6 `NoFrames`, 7 `TooManyFrames`,
8 `TooManyCaptures`, 9 `BadAudioBlock`, 10 `NoCapturedFrames`,
11 `AlreadyFinished`. `film_error_message` gives the human text.

## Limits

- WAV output is 48 kHz 16-bit stereo only (`AUDIO_SAMPLE_RATE`,
  `FILM_AUDIO_CHANNELS = 2`); other rates or channel counts need resampling
  outside the package.
- Audio is collected in memory for the whole shoot and written at `finish`
  (no incremental WAV streaming yet).
- Video encoding (ffmpeg) stays external, as everywhere in SANG.
- `film_plan_validate` refuses zero width/height; the 64 px minimum is
  enforced by the CLI, not by the package.
