# Benchmarks

The `crowd` example (`examples/crowd`) doubles as a performance bench for the
SANG GPU path. This document states the method, how to rerun it, and the
honest limits of the numbers it produces.

## What is measured

`examples/crowd` renders a staged crowd through the complete engine path:
HDR deferred shading (G-buffer, PBR lights, ACES or filmic tonemap), a PCF
shadow map, SSAO, pyramid bloom, grading, dithering, FXAA and upscale,
transparent FX sprites, a procedural ground map (water, wear, slab strength),
world-space surface materials (slabs, relief, dirt), an environment map with
skyline and light cards, and scene reflections in puddles, under an isometric
orthographic view.

Two stagings are measured:

- **Default staging** (no arguments): reproducible by anyone. One hero and a
  three-rank crowd of animated cyborgs (`assets/models/cyborg-rig.glb`,
  staggered clip poses), on a slab ground with worn markings, lamp posts,
  crates and wall volumes, under a cold moon and warm/cyan lamps.
- **Mix staging** (`--mix <file>` or repeatable `--model`): any set of rigged
  models read from disk at runtime, each with its count, scale, clip and role
  (enemy, hero, boss), plus skinned or rigid attachments and per-material
  overrides. Production models from Directive are NOT shipped with SANG;
  pass your own with `--model` or `--mix`.

`--bench` runs the matrix N in {20, 60, 120, 250} x {1920x1080, 2560x1440}
(8 cases per staging), headless: no window opens on screen. A single case can
be run with `--bench --enemies N --width W --height H`.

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
- `material <name> <r> <g> <b> <er> <eg> <eb> <metallic> <roughness>` —
  override a material by name after loading (base color, emissive, metallic,
  roughness). Game-specific materials live in the mix file, not in the
  example source; the example only tunes materials of the models shipped
  with SANG.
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

# one case, and effect ablation (cut one effect at a time)
env -u LD_LIBRARY_PATH ./out/crowd --bench --enemies 250 --width 2560 --height 1440
env -u LD_LIBRARY_PATH ./out/crowd --bench --enemies 250 --width 2560 --height 1440 --no-shadow
```

Ablation flags: `--no-shadow --no-ssao --no-bloom --no-fxaa --no-fx
--no-reflect --no-grade --no-dither`.

`scripts/benchmark` writes `out/bench/benchmark.md` (tables) and
`out/bench/benchmark.json` (machine, method, raw per-run numbers). Reports
contain no host names, no user names and no local paths.

Measure only on an idle machine: results are meaningless under load, and the
script refuses to run while a game session is detected.

## Results

Measured on the reference machine (GTX 960, driver 580.196.11, i5-6600K,
Blood 0.0.23, 2026-12-27), 3 runs per case, 300 measured frames after 30
ignored warmup frames. GPU p50 in milliseconds; spread is max minus min over
the 3 runs. Full per-run numbers and per-pass timings: `out/bench/benchmark.md`
and `out/bench/benchmark.json` (not committed).

Default staging (models shipped with SANG):

| Enemies | Resolution | GPU p50 ms mean | spread | GPU fps p50 mean | 60 fps | GPU p95 ms mean | CPU submit p50 ms | Draws | Triangles |
|---|---|---|---|---|---|---|---|---|---|
| 20 | 1920x1080 | 6.80 | 0.01 | 147.0 | yes | 7.88 | 0.40 | 19 | 83444 |
| 20 | 2560x1440 | 13.08 | 0.09 | 76.5 | yes | 13.24 | 0.41 | 19 | 83444 |
| 60 | 1920x1080 | 7.06 | 0.01 | 141.6 | yes | 8.56 | 1.16 | 19 | 241468 |
| 60 | 2560x1440 | 13.28 | 0.07 | 75.3 | yes | 13.60 | 1.06 | 19 | 241468 |
| 120 | 1920x1080 | 7.57 | 0.02 | 132.0 | yes | 9.29 | 2.06 | 21 | 478484 |
| 120 | 2560x1440 | 13.48 | 0.57 | 74.2 | yes | 13.79 | 2.36 | 21 | 478484 |
| 250 | 1920x1080 | 9.25 | 0.08 | 108.1 | yes | 10.34 | 4.31 | 21 | 920924 |
| 250 | 2560x1440 | 14.43 | 0.60 | 69.3 | yes | 14.93 | 4.51 | 21 | 920924 |

Mix staging (production models read from disk, not shipped; hero with full
armor and weapon at 186178 triangles):

| Enemies | Resolution | GPU p50 ms mean | spread | GPU fps p50 mean | 60 fps | GPU p95 ms mean | CPU submit p50 ms | Draws | Triangles |
|---|---|---|---|---|---|---|---|---|---|
| 20 | 1920x1080 | 7.74 | 0.03 | 129.2 | yes | 9.26 | 0.40 | 29 | 370218 |
| 20 | 2560x1440 | 14.28 | 0.08 | 70.0 | yes | 14.38 | 0.40 | 29 | 370218 |
| 60 | 1920x1080 | 9.30 | 0.04 | 107.5 | yes | 10.18 | 0.98 | 29 | 669884 |
| 60 | 2560x1440 | 15.05 | 0.08 | 66.5 | yes | 15.24 | 0.98 | 29 | 669884 |
| 120 | 1920x1080 | 11.06 | 0.34 | 90.4 | yes | 11.71 | 1.92 | 31 | 1112488 |
| 120 | 2560x1440 | 16.31 | 0.04 | 61.3 | yes | 16.60 | 1.95 | 31 | 1112488 |
| 250 | 1920x1080 | 13.87 | 0.03 | 72.1 | yes | 14.27 | 3.96 | 31 | 1896544 |
| 250 | 2560x1440 | 18.68 | 0.02 | 53.5 | no | 19.07 | 4.39 | 31 | 1896544 |

Largest enemy count holding 60 GPU fps: **250** at 1920x1080 and **250** at
2560x1440 on the default staging; **250** at 1920x1080 and **120** at
2560x1440 on the mix staging. The mix staging is fill-rate bound at
2560x1440 on this GPU: 250 enemies drops to 53.5 GPU fps there.

## Per-pass detail

GPU milliseconds, p50 and p95, single runs of 300 measured frames. The fixed
cost at 2560x1440 is visible: 20 enemies already cost 13.10 ms and 250 cost
14.60 ms on the default staging, so about 13 ms do not depend on the crowd.

Default staging:

| Pass | 20@1080 p50/p95 | 20@1440 p50/p95 | 250@1080 p50/p95 | 250@1440 p50/p95 |
|---|---|---|---|---|
| shadow | 0.37 / 0.38 | 0.37 / 0.38 | 1.23 / 1.27 | 1.22 / 1.25 |
| gbuffer | 0.97 / 1.02 | 1.59 / 2.27 | 2.19 / 3.03 | 3.00 / 4.47 |
| ssao | 0.59 / 1.34 | 1.14 / 1.90 | 0.55 / 1.32 | 0.97 / 1.74 |
| lighting | 3.37 / 3.38 | 5.99 / 6.01 | 3.05 / 3.06 | 5.32 / 5.34 |
| reflect | 0.00 / 0.00 | 0.00 / 0.00 | 0.06 / 0.88 | 0.10 / 0.92 |
| fx | 0.01 / 2.02 | 0.01 / 1.80 | 0.01 / 0.01 | 0.01 / 0.01 |
| bloom | 0.60 / 0.61 | 1.06 / 1.83 | 0.60 / 1.37 | 1.06 / 1.07 |
| composite | 0.41 / 0.42 | 0.73 / 1.42 | 0.41 / 0.42 | 0.74 / 1.49 |
| fxaa | 0.46 / 1.22 | 0.83 / 1.54 | 0.45 / 1.14 | 0.80 / 0.82 |
| upscale | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 |
| total | 6.80 / 8.81 | 13.10 / 13.62 | 9.27 / 10.40 | 14.60 / 14.99 |

Mix staging:

| Pass | 20@1080 p50/p95 | 20@1440 p50/p95 | 250@1080 p50/p95 | 250@1440 p50/p95 |
|---|---|---|---|---|
| shadow | 0.68 / 0.71 | 0.69 / 0.71 | 3.10 / 4.46 | 3.09 / 4.36 |
| gbuffer | 1.39 / 3.04 | 2.09 / 3.28 | 4.21 / 5.68 | 4.97 / 6.46 |
| ssao | 0.63 / 1.43 | 1.21 / 2.42 | 0.55 / 1.32 | 0.98 / 1.73 |
| lighting | 3.53 / 3.53 | 6.22 / 6.24 | 3.12 / 3.13 | 5.48 / 5.50 |
| reflect | 0.00 / 0.00 | 0.00 / 0.00 | 0.06 / 0.86 | 0.10 / 1.52 |
| fx | 0.01 / 1.72 | 0.82 / 2.56 | 0.01 / 0.01 | 0.01 / 0.01 |
| bloom | 0.60 / 1.37 | 1.05 / 1.07 | 0.59 / 0.61 | 1.05 / 1.07 |
| composite | 0.41 / 0.42 | 1.04 / 1.90 | 0.41 / 0.43 | 0.74 / 1.42 |
| fxaa | 0.47 / 0.47 | 0.84 / 1.54 | 0.45 / 1.15 | 0.81 / 0.84 |
| upscale | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 |
| total | 7.77 / 10.15 | 14.35 / 17.29 | 13.85 / 14.14 | 18.63 / 19.58 |

## Effect ablation

Default staging, 2560x1440, GPU total p50 in milliseconds, one effect cut at
a time (`--no-<effect>`), 300 measured frames per run:

| Effect cut | N=20 ms | gain | N=250 ms | gain |
|---|---|---|---|---|
| baseline | 13.10 | - | 14.60 | - |
| --no-shadow | 10.79 | 2.31 (18%) | 11.40 | 3.20 (22%) |
| --no-bloom | 11.26 | 1.84 (14%) | 12.76 | 1.83 (13%) |
| --no-ssao | 11.29 | 1.81 (14%) | 12.86 | 1.74 (12%) |
| --no-fxaa | 11.76 | 1.34 (10%) | 13.88 | 0.72 (5%) |
| --no-dither | 12.95 | 0.16 (1%) | 14.38 | 0.21 (1%) |
| --no-grade | 13.02 | 0.08 (1%) | 14.62 | -0.02 (0%) |
| --no-reflect | 13.08 | 0.02 (0%) | 14.50 | 0.10 (1%) |
| --no-fx | 13.11 | 0.00 (0%) | 14.55 | 0.04 (0%) |

Three passes where the most can be gained, by measured ablation gain:

1. **shadow** (2.3-3.2 ms, 18-22%). The gain exceeds the shadow pass
   timestamp because cutting the effect also removes PCF sampling from the
   lighting pass.
2. **bloom** (1.8 ms, 13-14%): the pyramid bloom chain at 2560x1440.
3. **ssao** (1.7-1.8 ms, 12-14%): full-resolution SSAO.

The largest single pass is **lighting** (5.3-6.2 ms at 2560x1440): it is the
core shading and not removable, but it is purely fill-rate bound, so render
scale is the lever there. `reflect`, `fx`, `grade` and `dither` are nearly
free on this staging.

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
- Ablation gains can exceed the per-pass timestamps of the cut pass, because
  cutting an effect also removes its sampling work from other passes (shadow
  PCF taps inside lighting, for instance).
- The default staging uses `cyborg-rig.glb` only: the other models shipped
  with SANG carry warm base-color textures that clash with the night palette
  of this example. This is a staging choice, not an engine limit.
