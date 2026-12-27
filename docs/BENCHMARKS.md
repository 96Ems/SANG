# Benchmarks

The `crowd` example (`examples/crowd`) doubles as a performance bench for the
SANG GPU path. This document states the method, how to rerun it, and the
honest limits of the numbers it produces.

## What is measured

`examples/crowd` renders a staged crowd through the complete engine path:
HDR deferred shading (G-buffer, PBR lights, ACES tonemap), a PCF shadow map,
SSAO, pyramid bloom, grading, dithering, FXAA and upscale, transparent FX
sprites, under an isometric orthographic view.

Two stagings are measured:

- **Default staging** (no arguments): reproducible by anyone. One hero and a
  spiral crowd of animated cyborgs (`assets/models/cyborg-rig.glb`, staggered
  clip poses), on a dark wet ground with procedural volumes, neon strips,
  ten lights and light fog.
- **Mix staging** (`--mix <file>` or repeatable `--model`): any set of rigged
  models read from disk at runtime, each with its count, scale, clip and role
  (enemy, hero, boss), plus skinned or rigid attachments. Production models
  from Directive are NOT shipped with SANG; pass your own with `--model` or
  `--mix`.

`--bench` runs the matrix N in {20, 60, 120, 250} x {1920x1080, 2560x1440}
(8 cases per staging), headless: no window opens on screen.

Per case:
- 30 warmup frames are rendered and ignored (default; `--warmup` overrides).
- Then 300 frames are measured (default; `--bench-frames` overrides).
- GPU time per pass comes from real GPU timestamps (shadow, gbuffer, ssao,
  lighting, reflect, fx, bloom, composite, fxaa, upscale, total), read back
  synchronously after each present; p50 and p95 use nearest-rank over the
  measured samples.
- CPU time is wall clock around frame preparation + submission, and around
  the present call.
- Counts: draw calls, instances submitted vs drawn, triangles actually
  submitted (post-cull indices / 3), shadow draws and shadow triangles,
  bytes per frame, active post flags.

Each case reports a status: `ok`, `no_gpu_timestamps` (adapter without
timestamp support), `no_gpu_samples`, or `failed`. An engine limit is printed
as such; no number is invented and no limit is worked around silently.

## Mix file format

One directive per line; a line starting with `#` is ignored.

- `model <path>[:count[:scale[:clip[:role[:yaw0]]]]]` — a model group.
  `role` is `enemy` (default), `hero` or `boss`. Repeatable.
- `attach <path>` — a skinned piece bound to the hero by bone name.
- `attach <path>@<bone>[:tx,ty,tz,rx]` — a rigid piece attached to a bone of
  the hero, with a local offset and an X rotation.
- `hide <node>` — drop the primitives of a node from the hero (worn under
  armor, for instance).
- `set yaw <radians>` — hero facing; a negative value keeps the automatic
  three-quarter view.
- `set zoom <factor>` — view zoom; higher is closer.
- `set bright <factor>` — light and environment scale for this staging.

Paths are read at runtime and never written into reports.

## How to rerun

```sh
./scripts/blood build crowd.main --release -o out/crowd
./scripts/benchmark              # build, then one run of both stagings
./scripts/benchmark 3            # three runs, reports dispersion
./scripts/benchmark 3 my-mix.txt # also bench your own mix file
```

`scripts/benchmark` writes `out/bench/benchmark.md` (tables) and
`out/bench/benchmark.json` (machine, method, raw per-run numbers). Reports
contain no host names, no user names and no local paths.

Measure only on an idle machine: results are meaningless under load, and the
script refuses to run while a game session is detected.

## Results

Measured on the reference machine (GTX 960, driver 580.196.11, i5-6600K,
Blood 0.0.23, base commit 21d9e58, 2026-12-27), 3 runs per case, 300 measured
frames after 30 ignored warmup frames. GPU p50 in milliseconds; spread is
max minus min over the 3 runs. Full per-run numbers and per-pass timings:
`out/bench/benchmark.md` and `out/bench/benchmark.json` (not committed).

Default staging (models shipped with SANG):

| Enemies | Resolution | GPU p50 ms mean | spread | GPU fps p50 mean | 60 fps | GPU p95 ms mean | CPU submit p50 ms | Draws | Triangles |
|---|---|---|---|---|---|---|---|---|---|
| 20 | 1920x1080 | 7.25 | 0.01 | 137.9 | yes | 8.67 | 0.39 | 19 | 83408 |
| 20 | 2560x1440 | 13.61 | 0.08 | 73.5 | yes | 13.71 | 0.37 | 19 | 83408 |
| 60 | 1920x1080 | 7.90 | 0.63 | 126.8 | yes | 9.11 | 1.01 | 19 | 241408 |
| 60 | 2560x1440 | 14.06 | 0.06 | 71.1 | yes | 14.16 | 1.08 | 19 | 241408 |
| 120 | 1920x1080 | 8.90 | 0.03 | 112.3 | yes | 9.69 | 2.10 | 19 | 478408 |
| 120 | 2560x1440 | 14.35 | 0.77 | 69.7 | yes | 14.70 | 2.13 | 19 | 478408 |
| 250 | 1920x1080 | 10.06 | 0.01 | 99.4 | yes | 10.83 | 4.33 | 19 | 968208 |
| 250 | 2560x1440 | 15.74 | 0.02 | 63.5 | yes | 16.05 | 4.41 | 19 | 968208 |

Mix staging (production models read from disk, not shipped; hero with full
armor and weapon at 186178 triangles):

| Enemies | Resolution | GPU p50 ms mean | spread | GPU fps p50 mean | 60 fps | GPU p95 ms mean | CPU submit p50 ms | Draws | Triangles |
|---|---|---|---|---|---|---|---|---|---|
| 20 | 1920x1080 | 8.71 | 0.02 | 114.8 | yes | 9.51 | 0.40 | 29 | 370188 |
| 20 | 2560x1440 | 14.49 | 0.02 | 69.0 | yes | 14.60 | 0.41 | 29 | 370188 |
| 60 | 1920x1080 | 9.78 | 0.02 | 102.3 | yes | 10.56 | 1.07 | 29 | 669834 |
| 60 | 2560x1440 | 15.49 | 0.05 | 64.6 | yes | 15.73 | 1.16 | 29 | 669834 |
| 120 | 1920x1080 | 11.30 | 0.01 | 88.5 | yes | 12.13 | 1.98 | 29 | 1118882 |
| 120 | 2560x1440 | 17.02 | 0.02 | 58.8 | no | 17.44 | 2.01 | 29 | 1118882 |
| 250 | 1920x1080 | 14.15 | 0.18 | 70.7 | yes | 14.94 | 4.08 | 29 | 1968342 |
| 250 | 2560x1440 | 19.76 | 0.01 | 50.6 | no | 20.60 | 4.36 | 29 | 1968342 |

Largest enemy count holding 60 GPU fps: **250** at 1920x1080 and **250** at
2560x1440 on the default staging; **250** at 1920x1080 and **60** at
2560x1440 on the mix staging. The mix staging is fill-rate bound at
2560x1440 on this GPU: 120 enemies already drops below 60 GPU fps there.


## Honest limits

- GPU timestamps measure the rendered 3D passes. They are NOT displayed frames
  per second: the headless bench presents to an offscreen surface and reads
  timestamps back synchronously, which perturbs pacing. Treat the numbers as
  relative costs per pass, not as an FPS promise. FPS figures in reports
  derive from GPU frame times (1000 / ms), never from presented frames.
- CPU submission time includes per-instance CPU pose evaluation (clip sampling
  and palette composition happen on the CPU in this example), so it grows with
  the crowd count and is not pure driver overhead.
- Engine budgets: 256 instances per model per frame and 16384 palette matrices
  per frame. A case that exceeds them is reported with a note and measured
  with the instances the engine accepted; nothing is truncated silently.
- One shadow map (2048) sized to the crowd; one reference machine (GTX 960,
  i5-6600K, Blood 0.0.23). Numbers are not portable to other GPUs.
- The default staging uses `cyborg-rig.glb` only: the other models shipped
  with SANG carry warm base-color textures that clash with the night palette
  of this example. This is a staging choice, not an engine limit.
