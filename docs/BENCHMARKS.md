# Benchmarks

The crowd example (examples/crowd) doubles as a performance bench for the
SANG GPU path. This document states the method, how to rerun it, and the
honest limits of the numbers it produces.

## Repeatable locally and portable: what is proven where

Three kinds of result, kept apart on purpose:

- **Portable, proven by CI on Linux and Windows.** The physics checksum: after
  10 000 fixed steps of `sv_mixed_world()`, `World.checksum()` must equal the
  pinned value `SV_DET_CHECKSUM = 7414689684369113900` in
  [`sang_physics/solver_tests.blood`](../sang_physics/solver_tests.blood) (test
  "solver: determinism — 10000 steps bit-identical, pinned value, stable under
  unrelated changes"). The constant is unchanged. A green `contracts` job on
  `ubuntu-24.04` and on `windows-latest` for the same commit shows that both
  systems produce that value; the test compares bits, not rounded floats. Run
  links: see the "Portability evidence" list below.
- **Repeatable on one driver, not portable.** The `software-render` job renders
  Street twice on lavapipe (Linux) and twice on WARP (Windows) and checks that
  each pair is identical. That shows the driver repeats itself in one run. It is
  not a GPU result and does not compare the two systems.
- **Repeatable locally only.** Everything measured on the GTX 960 reference
  machine: the crowd and Street benchmarks above (frame times, p50/p95, GPU
  passes), and the byte-exact PNG hashes of `scripts/reference-hashes`. These need a GPU,
  a stable driver, and a quiet machine. The `bench`-tagged physics, navgrid and
  reverb thresholds are not in the mandatory CI plans. `collision-bench` is the
  exception: it runs in `contracts` on Linux and Windows and checks its frozen XZ
  and 3D results there; its timing numbers are still not portable performance
  evidence.

Not measured anywhere yet: GPU frame times and captures on published hardware
other than the reference machine, and Windows GPU speed.

### Portability evidence

- Linux and Windows, physics checksum and the other portable tests: [run 53145116680](https://github.com/96Ems/SANG/actions/runs/53145116680) on commit da9c2e2 (all jobs green). Both contracts logs print `physics determinism: checksum 7414689684369113900 after 10000 steps (pinned 7414689684369113900)`. Gate executed 367/367 on 13 packages on both systems; portable executed 944/944 on Ubuntu and 942/942 on Windows, with the two symlink tests left to windows.yml; software executed 307/307 on 3 packages on both systems. Counts are copied from this run's logs, not frozen workspace totals.
- UI in the same run: 225/225 executed and 223 passed on both systems, with exactly 2 known failures not counted as passed; both logs print `2 known failures (not counted as passed)`.
- Repeatable on one driver: Street rendered twice on [lavapipe](https://github.com/96Ems/SANG/actions/runs/53145116680/job/164571467012) and [WARP](https://github.com/96Ems/SANG/actions/runs/53145116680/job/164571467076) in the same run, with zero differing bytes. Lavapipe reported 156109 colours and dominant_share 0.0142; WARP reported 168282 colours and dominant_share 0.0069. These are driver-specific repeats, not cross-driver equality.

## What is measured

examples/crowd renders a staged crowd through the complete engine path:
HDR deferred shading (G-buffer, PBR lights, ACES or filmic tonemap), a PCF
shadow map, SSAO, pyramid bloom, grading, dithering, FXAA and upscale,
transparent FX sprites, a procedural ground map (water, wear, slab strength),
world-space surface materials (slabs, relief, dirt), an environment map with
skyline and light cards, and scene reflections in puddles, under an isometric
orthographic view.

Two stagings are measured:

- **Default staging** (no arguments): reproducible by anyone. One hero and an
  irregular deterministic crowd of animated cyborgs
  (assets/models/cyborg-rig.glb, staggered clip poses). Placement draws
  candidates with a density that decays with distance, rejects any candidate
  closer than a minimum distance derived from the mean model extent (capped
  by what the crowd density allows), joins a few small groups around anchors
  and leaves two gap sectors, so no ring pattern appears. Slab ground with
  worn markings, lamp posts, crates and wall volumes, under a cold moon and
  warm/cyan lamps.
- **Mix staging** (--mix <file> or repeatable --model): any set of rigged
  models read from disk at runtime, each with its count, scale, clip and role
  (enemy, hero, boss), plus skinned or rigid attachments and per-material
  overrides. Production models are NOT shipped with SANG; pass your own with
  --model or --mix.

--bench runs the matrix N in {20, 60, 120, 250} x {1920x1080, 2560x1440}
(8 cases per staging), headless: no window opens on screen. A single case can
be run with --bench --enemies N --width W --height H.

Per case:
- 30 warmup frames are rendered and ignored (default; --warmup overrides).
- Then 300 frames are measured (default; --bench-frames overrides).
- GPU time per pass comes from real GPU timestamps (shadow, gbuffer, ssao,
  lighting, reflect, fx, bloom, composite, fxaa, upscale, total), read back
  synchronously after each present; p50 and p95 use nearest-rank over the
  measured samples.
- CPU time is wall clock around frame preparation + submission, and around
  the present call.
- Counts: draw calls, instances submitted vs drawn, triangles actually
  submitted (post-cull indices / 3), shadow draws and shadow triangles,
  bytes per frame, active post flags.

Each case reports a status: ok, no_gpu_timestamps (adapter without
timestamp support), no_gpu_samples, or failed. An engine limit is printed
as such; no number is invented and no limit is worked around silently.

## Mix file format

One directive per line; a line starting with # is ignored.

- model <path>[:count[:scale[:clip[:role[:yaw0]]]]] — a model group.
  role is enemy (default), hero or boss. Repeatable.
- attach <path> — a skinned piece bound to the hero by bone name.
- attach <path>@<bone>[:tx,ty,tz,rx] — a rigid piece attached to a bone of
  the hero, with a local offset and an X rotation.
- hide <node> — drop the primitives of a node from the hero (worn under
  armor, for instance).
- material <name> <r> <g> <b> <er> <eg> <eb> <metallic> <roughness> —
  override a material by name after loading (base color, emissive, metallic,
  roughness). Game-specific materials live in the mix file, not in the
  example source; the example only tunes materials of the models shipped
  with SANG.
- set yaw <radians> — hero facing; a negative value keeps the automatic
  three-quarter view.
- set zoom <factor> — view zoom; higher is closer.
- set bright <factor> — light and environment scale for this staging.

Paths are read at runtime and never written into reports.

## Study flags

Four flags measure engine cost drivers without touching the engine:

- --lights <n> — cap active lights to the first n (0 = all). Rig order is
  moon (shadow caster), rim, then point lamps, so small caps keep the key
  light; the hero blade light is skipped once the cap is reached.
- --shadow-size <n> — shadow map size (default 2048).
- --render-scale <f> — 3D render scale (0.5..3.0, default 1.0); the engine
  upscale pass brings the image back to the target size.
- --shadow-pcss — PCSS soft shadows (4x4 blocker search plus 8-tap disk)
  instead of the default 9-tap PCF.

Measured on the default staging, 2560x1440, 250 enemies, single runs of 300
measured frames, GPU p50 ms:

| Variant | lighting | shadow | total |
|---|---|---|---|
| lights 1 | 4.02 | 1.21 | 11.29 |
| lights 2 | 4.31 | 1.22 | 11.56 |
| lights 4 | 4.63 | 1.22 | 11.87 |
| lights 8 | 5.33 | 1.22 | 12.56 |
| lights full (11) | 5.32 | 1.21 | 12.57 |
| shadow 1024 | 5.28 | 1.00 | 12.29 |
| shadow 2048 (default) | 5.32 | 1.21 | 12.57 |
| shadow 4096 | 5.38 | 2.00 | 13.39 |
| render scale 1.0 (default) | 5.32 | 1.21 | 12.57 |
| render scale 0.75 | 3.03 | 1.22 | 8.40 |
| render scale 0.5 | 1.35 | 1.22 | 5.03 |
| PCF (default) | 5.32 | 1.21 | 12.57 |
| PCSS | 7.17 | 1.22 | 14.43 |
| PCSS + lights 4 | 6.48 | 1.22 | 13.72 |

Reading: the lighting pass has a fixed cost near 3.8 ms plus about 0.19 ms
per active light at 2560x1440; PCSS costs about 1.85 ms more than PCF;
halving the shadow map saves only about 0.3 ms; render scale is the big
lever because lighting is fill-rate bound (0.75 saves about 4.2 ms total).

## How to rerun

```sh
./scripts/blood build crowd.main --release -o out/crowd
./scripts/benchmark              # build, then one run of both stagings
./scripts/benchmark 3            # three runs, reports dispersion
./scripts/benchmark 3 my-mix.txt # also bench your own mix file

# one case, effect ablation and study flags
env -u LD_LIBRARY_PATH ./out/crowd --bench --enemies 250 --width 2560 --height 1440
env -u LD_LIBRARY_PATH ./out/crowd --bench --enemies 250 --width 2560 --height 1440 --no-shadow
env -u LD_LIBRARY_PATH ./out/crowd --bench --enemies 250 --width 2560 --height 1440 --lights 4
env -u LD_LIBRARY_PATH ./out/crowd --bench --enemies 250 --width 2560 --height 1440 --render-scale 0.75
env -u LD_LIBRARY_PATH ./out/crowd --bench --enemies 250 --width 2560 --height 1440 --shadow-pcss
```

Ablation flags: --no-shadow --no-ssao --no-bloom --no-fxaa --no-fx
--no-reflect --no-grade --no-dither.

scripts/benchmark writes out/bench/benchmark.md (tables) and
out/bench/benchmark.json (machine, method, raw per-run numbers). Reports
contain no host names, no user names and no local paths.

Measure only on an idle machine: results are meaningless under load, and the
script refuses to run while a game session is detected.

## Results

Measured on the reference machine (GTX 960, driver 580.196.11, i5-6600K,
Blood 0.0.23 at measurement time; the workspace toolchain is now 0.0.26, 2026-12-27) with the Blood renderer (PR 1), 6 runs per case
(two batches of 3), 300 measured frames after 30 ignored warmup frames.
GPU p50 in milliseconds; spread is max minus min over the runs, relative to
the mean. Full per-run numbers: out/bench/benchmark.md and
out/bench/benchmark.json (not committed).

Default staging (models shipped with SANG):

| Enemies | Resolution | GPU p50 ms mean | spread | GPU fps p50 mean | 60 fps | GPU p95 ms mean | CPU submit p50 ms | CPU submit p95 ms | Draws | Triangles |
|---|---|---|---|---|---|---|---|---|---|---|
| 20 | 1920x1080 | 6.77 | 0.002 | 147.6 | yes | 8.01 | 0.36 | 0.42 | 19 | 79494 |
| 20 | 2560x1440 | 11.97 | 0.110 | 83.7 | yes | 13.55 | 0.35 | 0.40 | 19 | 79494 |
| 60 | 1920x1080 | 7.03 | 0.005 | 142.3 | yes | 8.48 | 0.96 | 1.15 | 19 | 237518 |
| 60 | 2560x1440 | 12.32 | 0.112 | 81.3 | yes | 13.49 | 0.96 | 1.17 | 19 | 237518 |
| 120 | 1920x1080 | 7.35 | 0.003 | 136.0 | yes | 8.84 | 1.87 | 2.75 | 21 | 391584 |
| 120 | 2560x1440 | 12.13 | 0.062 | 82.5 | yes | 13.54 | 1.90 | 2.73 | 21 | 391584 |
| 250 | 1920x1080 | 7.97 | 0.002 | 125.5 | yes | 9.46 | 3.80 | 4.82 | 21 | 585174 |
| 250 | 2560x1440 | 12.67 | 0.055 | 79.0 | yes | 14.05 | 3.84 | 4.61 | 21 | 585174 |

Mix staging (production models read from disk, not shipped; hero with full armor and weapon at 186178 triangles):

| Enemies | Resolution | GPU p50 ms mean | spread | GPU fps p50 mean | 60 fps | GPU p95 ms mean | CPU submit p50 ms | CPU submit p95 ms | Draws | Triangles |
|---|---|---|---|---|---|---|---|---|---|---|
| 20 | 1920x1080 | 7.70 | 0.001 | 129.9 | yes | 8.94 | 0.37 | 0.42 | 29 | 362064 |
| 20 | 2560x1440 | 12.78 | 0.005 | 78.2 | yes | 14.27 | 0.37 | 0.42 | 29 | 362064 |
| 60 | 1920x1080 | 8.70 | 0.076 | 115.1 | yes | 10.08 | 0.95 | 1.21 | 29 | 652734 |
| 60 | 2560x1440 | 14.11 | 0.103 | 71.0 | yes | 15.56 | 0.93 | 1.38 | 29 | 652734 |
| 120 | 1920x1080 | 9.70 | 0.064 | 103.1 | yes | 11.21 | 1.79 | 2.43 | 31 | 927376 |
| 120 | 2560x1440 | 14.61 | 0.039 | 68.5 | yes | 16.04 | 1.79 | 2.51 | 31 | 927376 |
| 250 | 1920x1080 | 11.23 | 0.017 | 89.1 | yes | 12.71 | 3.71 | 5.02 | 31 | 1254004 |
| 250 | 2560x1440 | 16.52 | 0.074 | 60.6 | edge | 17.38 | 3.80 | 5.71 | 31 | 1254004 |

Largest enemy count holding 60 GPU fps on every run: **250** at 1920x1080 and
**250** at 2560x1440 on the default staging; **250** at 1920x1080 on the mix
staging. At 2560x1440 the mix staging holds 60 fps up to **120** enemies
reliably; 250 enemies sits at the edge (mean 60.6 GPU fps but the slowest run
drops below 60), so it is marked edge, not yes.

## Renderer before/after: C to Blood

The same bench was run on the previous C renderer (commit ef9b3f3, before
PR 1 moved the renderer to Blood) and on the Blood renderer, 6 runs per case
each, same scenes and resolutions. GPU p50 and CPU frame-preparation
(submit) p50/p95 in milliseconds, means over the runs:

| Scene | N | Resolution | GPU old | GPU new | delta | CPU p50 old | CPU p50 new | delta | CPU p95 old | CPU p95 new | delta |
|---|---|---|---|---|---|---|---|---|---|---|---|
| default | 20 | 1920x1080 | 6.78 | 6.77 | -0.1% | 0.38 | 0.36 | -6.2% | 0.48 | 0.42 | -12.2% |
| default | 20 | 2560x1440 | 11.69 | 11.97 | +2.4% | 0.38 | 0.35 | -7.1% | 0.47 | 0.40 | -13.1% |
| default | 60 | 1920x1080 | 7.04 | 7.03 | -0.2% | 1.06 | 0.96 | -9.2% | 1.56 | 1.15 | -26.3% |
| default | 60 | 2560x1440 | 11.95 | 12.32 | +3.1% | 1.06 | 0.96 | -9.4% | 2.01 | 1.17 | -42.1% |
| default | 120 | 1920x1080 | 7.55 | 7.35 | -2.5% | 2.06 | 1.87 | -9.3% | 3.11 | 2.75 | -11.8% |
| default | 120 | 2560x1440 | 12.62 | 12.13 | -3.9% | 2.09 | 1.90 | -9.0% | 3.43 | 2.73 | -20.5% |
| default | 250 | 1920x1080 | 8.51 | 7.97 | -6.3% | 4.21 | 3.80 | -9.7% | 6.00 | 4.82 | -19.6% |
| default | 250 | 2560x1440 | 13.46 | 12.67 | -5.9% | 4.37 | 3.84 | -12.2% | 6.03 | 4.61 | -23.5% |
| mix | 20 | 1920x1080 | 7.71 | 7.70 | -0.2% | 0.40 | 0.37 | -7.8% | 0.61 | 0.42 | -31.0% |
| mix | 20 | 2560x1440 | 13.16 | 12.78 | -2.9% | 0.40 | 0.37 | -6.7% | 0.70 | 0.42 | -40.4% |
| mix | 60 | 1920x1080 | 8.62 | 8.70 | +0.9% | 1.02 | 0.95 | -7.1% | 1.74 | 1.21 | -30.6% |
| mix | 60 | 2560x1440 | 14.02 | 14.11 | +0.6% | 1.03 | 0.93 | -9.5% | 1.98 | 1.38 | -30.3% |
| mix | 120 | 1920x1080 | 10.13 | 9.70 | -4.2% | 1.99 | 1.79 | -9.9% | 3.22 | 2.43 | -24.5% |
| mix | 120 | 2560x1440 | 15.55 | 14.61 | -6.0% | 1.95 | 1.79 | -8.2% | 2.89 | 2.51 | -13.4% |
| mix | 250 | 1920x1080 | 12.77 | 11.23 | -12.0% | 4.03 | 3.71 | -8.0% | 6.01 | 5.02 | -16.4% |
| mix | 250 | 2560x1440 | 18.07 | 16.52 | -8.6% | 4.09 | 3.80 | -7.1% | 5.87 | 5.71 | -2.8% |

Honest reading: GPU frame time is at parity at low crowd counts and improves
with load (up to -12% on the mix staging at 250 enemies, 1920x1080). CPU
frame preparation improves on the median by 6-12% depending on the case,
and on the p95 tail by 3-42%. A claim that CPU preparation was halved is
NOT confirmed on the median; it holds only on the p95 tail of some mid-size
cases. Both engines were measured on the same shared machine within the same
hour, so the comparison is fair but the absolute numbers carry the load
noise described below.

## Per-pass detail

GPU milliseconds, p50 and p95, single runs of 300 measured frames (noise
between runs reaches about 0.6 ms on this shared machine). The fixed cost
at 2560x1440 is visible: 20 enemies already cost most of the frame, so
most milliseconds do not depend on the crowd count.

Default staging:

| Pass | 20@1080 p50/p95 | 20@1440 p50/p95 | 250@1080 p50/p95 | 250@1440 p50/p95 |
|---|---|---|---|---|
| shadow | 0.37 / 0.38 | 0.37 / 0.38 | 1.22 / 1.25 | 1.22 / 1.25 |
| gbuffer | 0.96 / 0.99 | 1.64 / 2.32 | 1.65 / 2.37 | 2.35 / 3.05 |
| ssao | 0.59 / 1.26 | 1.13 / 1.81 | 0.55 / 0.56 | 0.97 / 1.65 |
| lighting | 3.37 / 3.38 | 5.96 / 5.98 | 3.03 / 3.04 | 5.32 / 5.34 |
| reflect | 0.00 / 0.00 | 0.00 / 0.00 | 0.06 / 0.80 | 0.10 / 0.85 |
| fx | 0.01 / 0.75 | 0.01 / 0.76 | 0.01 / 0.01 | 0.01 / 0.01 |
| bloom | 0.60 / 0.61 | 1.05 / 1.07 | 0.59 / 0.61 | 1.05 / 1.07 |
| composite | 0.41 / 0.42 | 0.73 / 1.41 | 0.41 / 0.42 | 0.73 / 1.41 |
| fxaa | 0.46 / 0.46 | 0.82 / 1.52 | 0.44 / 1.14 | 0.79 / 1.47 |
| upscale | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 |
| total | 6.77 / 7.53 | 11.74 / 13.15 | 7.96 / 9.41 | 12.55 / 13.99 |

Mix staging:

| Pass | 20@1080 p50/p95 | 20@1440 p50/p95 | 250@1080 p50/p95 | 250@1440 p50/p95 |
|---|---|---|---|---|
| shadow | 0.69 / 0.72 | 0.68 / 0.71 | 3.01 / 3.73 | 2.99 / 3.73 |
| gbuffer | 1.37 / 2.06 | 2.06 / 2.78 | 2.95 / 3.70 | 3.63 / 4.38 |
| ssao | 0.63 / 1.31 | 1.18 / 1.86 | 0.55 / 1.23 | 0.97 / 1.71 |
| lighting | 3.51 / 3.52 | 6.19 / 6.20 | 3.13 / 3.14 | 5.51 / 5.52 |
| reflect | 0.00 / 0.00 | 0.00 / 0.00 | 0.06 / 0.81 | 0.10 / 0.85 |
| fx | 0.01 / 0.76 | 0.01 / 0.77 | 0.01 / 0.01 | 0.01 / 0.01 |
| bloom | 0.60 / 0.62 | 1.05 / 1.07 | 0.60 / 0.61 | 1.05 / 1.08 |
| composite | 0.41 / 0.42 | 0.73 / 1.41 | 0.41 / 0.42 | 0.73 / 1.42 |
| fxaa | 0.47 / 0.47 | 0.84 / 1.54 | 0.45 / 1.14 | 0.81 / 1.57 |
| upscale | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 |
| total | 7.69 / 9.08 | 12.77 / 14.21 | 11.22 / 12.68 | 17.10 / 17.33 |

## Effect ablation

Default staging, 2560x1440, GPU total p50 in milliseconds, one effect cut at
a time (--no-<effect>), single runs of 300 measured frames:

| Effect cut | N=20 ms | gain | N=250 ms | gain |
|---|---|---|---|---|
| baseline | 11.74 | - | 12.55 | - |
| --no-shadow | 10.08 | 1.66 (14%) | 9.92 | 2.63 (21%) |
| --no-bloom | 10.59 | 1.15 (10%) | 11.43 | 1.12 (9%) |
| --no-ssao | 10.55 | 1.19 (10%) | 11.57 | 0.98 (8%) |
| --no-fxaa | 11.01 | 0.73 (6%) | 11.85 | 0.70 (6%) |
| --no-dither | 11.54 | 0.20 (2%) | 12.37 | 0.18 (1%) |
| --no-grade | 11.70 | 0.04 (0%) | 12.49 | 0.05 (0%) |
| --no-reflect | 11.78 | -0.03 (-0%) | 13.14 | -0.59 (-5%) |
| --no-fx | 11.75 | -0.00 (-0%) | 12.55 | -0.01 (-0%) |

Three passes where the most can be gained, by measured ablation gain:

1. **shadow** (about 1.7-2.6 ms). The gain exceeds the shadow pass timestamp
   because cutting the effect also removes PCF sampling from the lighting
   pass.
2. **bloom** (about 1.1-1.2 ms): the pyramid bloom chain at 2560x1440.
3. **ssao** (about 1.0-1.2 ms): full-resolution SSAO. FXAA is close behind
   (about 0.7 ms).

The largest single pass is **lighting** (5.3-6.2 ms at 2560x1440): it is the
core shading and not removable, but it is purely fill-rate bound, so render
scale is the lever there (see Study flags). reflect, fx, grade and dither
are within noise on this staging (single runs, about 0.6 ms noise).

## Honest limits

- GPU timestamps measure the rendered 3D passes. They are NOT displayed frames
  per second: the headless bench presents to an offscreen surface and reads
  timestamps back synchronously, which perturbs pacing. Treat the numbers as
  relative costs per pass, not as an FPS promise. FPS figures in reports
  derive from GPU frame times (1000 / ms), never from presented frames.
- CPU submission time includes per-instance CPU pose evaluation (clip sampling
  and palette composition happen on the CPU in this example), so it grows with
  the crowd count and is not pure driver overhead.
- Dispersion: 6 runs per case were kept (a first batch of 3 was rerun because
  several cases exceeded 5% spread). After the rerun, 8 of 16 cases still
  exceed 5% spread (up to 11%), mostly at 2560x1440, because other agents
  share the machine (load average 1.6-4.9 and GPU utilization 8-77% were
  recorded during the measurement windows). Treat differences below about
  10% as noise on this machine; read the before/after table with that in mind.
- Per-pass, ablation and study tables are single runs of 300 frames; observed
  run-to-run noise reaches about 0.6 ms, which is why small gains (reflect,
  grade, dither, fx) are reported as within noise.
- Engine budgets: 256 instances per model per frame and 16384 palette matrices
  per frame. A case that exceeds them is reported with a note and measured
  with the instances the engine accepted; nothing is truncated silently.
- One shadow map (2048) sized to the crowd; one reference machine (GTX 960,
  i5-6600K, Blood 0.0.23 at measurement time). Numbers are not portable to other GPUs.
- Ablation gains can exceed the per-pass timestamps of the cut pass, because
  cutting an effect also removes its sampling work from other passes (shadow
  PCF taps inside lighting, for instance).
- The default staging uses cyborg-rig.glb only: the other models shipped
  with SANG carry warm base-color textures that clash with the night palette
  of this example. This is a staging choice, not an engine limit.
- The mix staging at 250 enemies and 2560x1440 is an edge case: mean 60.6 GPU
  fps over 6 runs but the slowest run drops below 60, so it is not counted
  as holding 60 fps.

## Camera-path benchmark on Street (`street --bench`)

`examples/street --bench <out.json>` runs a deterministic 90 s camera path
(cold pass, then hot pass) and writes a JSON report. Statistics are computed by
`sang.tools.bench_stats` (see `docs/api/bench-stats.md`). A before/after verdict
comes from several executions per side, alternated A B A B, through
`scripts/bench_compare.py`; one execution never gives a verdict. The report separates
simulated, rendered and presented frames, names its CPU phases, and sets
`null` for anything not measured. Since the phase-table change the run carries six 15 s segments (day, dry, interior and exterior), declared in the report; night frames keep the historical rendering path.

## Measured upper bounds and refusals (point 18, dense static scene)

Measured on the reference machine (GTX 960, i5-6600K, driver 580.196.11) at
1920x1080 with `examples/static_dense --bench --scene <file>` on a generated
5018-instance scene (24 building occluders, about 1000 props, 4000 tiny cans,
fixed orthographic camera). Method: 6 alternated A B B A pairs per comparison,
median of the per-run hot-pass p50, machine load logged before and after each
series; a series is rejected when the A-against-A spread exceeds the gap to
prove. Counts (draws, triangles) are load-independent and were relied on first.

Upper bounds (instance removal, so above what a real technique can save):

| Technique | Bound on GPU frame p50 | Bound on CPU frame p50 |
|---|---|---|
| LOD, small props removed (cans, about 2 px) | 8.3 % | 18.3 % |
| LOD, everything under 24 px removed | 22.9 % | 29.0 % |
| LOD, all props removed | 41.2 % | 45.0 % |
| Perfect occlusion, camera pass only (shadows kept) | 22.9 % | 26.8 % |

Measured refusals (under the 5 % of frame time rule, so not implemented):

- **More instancing / multi-draw indirect.** Cost per extra draw call, measured
  by comparing 1 model entry x 256 instances against 256 model entries x 1
  instance at identical positions (byte-identical captures): 0.0023 ms CPU and
  0.0006 ms GPU per draw. The dense scene issues 54 draw calls, so removing all
  draw overhead would save at most about 0.12 ms CPU (about 1.3 % of the
  9.4 ms CPU frame p50) and 0.03 ms GPU (about 0.4 %). The existing
  one-draw-per-model instancing already captures the gain.
- **HLOD.** Its own gain is fewer draw calls for distant groups; at the
  measured per-draw cost that stays under 5 % of frame time. Its geometry
  saving is already counted in the LOD bound above.
- **Occlusion culling (measured, not implemented).** With LOD active and
  shadows off on the same scene, the perfect-occlusion bound (only the 1206
  offline-visible instances drawn) saves 8.04 % GPU frame p50 (A-spread 0.18 %)
  and 11.08 % CPU frame p50 (spread 5.27 %), but that visible set still changes
  3.13 % of the pixels, so it over-removes. The conservative version was
  measured the same way: occluders are the inner boxes of the 24 large
  buildings (bounding box inset by 30 % on x and z) and an object is removed
  only when its whole bounding box lies behind an occluder inner box (depth
  order plus screen-rect containment, occluders sorted front-to-back with
  early-out, computed offline into a reduced scene). It removes 969 of the
  4994 non-occluder instances (7.97 % of the triangles) and saves only 1.15 %
  GPU frame p50 (0.04 ms) and 2.48 % CPU frame p50 (inside the 6.88 %
  A-spread, so not proven), while still changing 6534 pixels (0.32 %). The
  per-frame test costs 0.26 ms CPU with precomputed screen data and 0.40 ms
  with full reprojection for 4994 objects x 24 occluders (clang -O2, median of
  300 iterations on the real scene boxes), so the net is negative. Under the
  5 % rule: measured refusal.

The LOD bound justifies the selection core in `sang.render` (lod.blood);
the per-instance submission integration is measured in the next section. The occlusion bound was
measured with an offline CPU z-buffer over projected bounding boxes, which
over-estimates the gain (occluder boxes are larger than the real geometry);
a delivered occlusion culler must prove that zero visible object is removed.

## LOD submission integration, measured (point 18, follow-up)

The screen-size LOD integration (the `lod` property on scene model blocks,
`--lod` on `examples/static_dense`, option off by default) was measured on the
same generated 5018-instance scene at 1920x1080 with the same method as above
(6 alternated A B B A pairs per series, hot-pass p50 medians, load logged
before and after; a series stands when its gap exceeds its A-arm spread).
Every image difference below is measured byte by byte on the decoded pixels
with `scripts/image_diff.py`, never with `magick compare -metric AE`, which
underestimates strongly on this machine (it reported 4.2 % where the byte-exact
diff measures 58.0 %).

Draw-nothing thresholds, one per model block (`lod = [[T, ""]]`, shadows on,
default camera). On this scene the projected heights are fixed (orthographic
camera, 24.5 px/m): cans about 1.7 px, ac units 18.8 px, braziers 22.0 px,
carts 27.4 px, dumpsters 37.3 px, so 8, 12 and 16 px remove exactly the same
set (the cans) - identical triangle counts and identical pixel diffs prove it:

| Threshold | GPU frame p50 gap | CPU frame p50 gap | triangles | pixels changed |
|---|---|---|---|---|
| 8 px | -6.2 % (A-spread 12.0 %) | -9.9 % (spread 22.5 %) | -25.3 % | 1.12 % (23151 px) |
| 12 px | -6.3 % (spread 11.9 %) | -9.3 % (spread 34.9 %) | -25.3 % | 1.12 % (23151 px) |
| 16 px | -6.1 % (spread 3.4 %) | -10.8 % (spread 6.4 %) | -25.3 % | 1.12 % (23151 px) |
| 24 px (next size band also crosses) | -14.2 % (spread 0.5 %) | -16.6 % (spread 4.0 %) | -47.2 % | 8.19 % (169883 px) |

The 8-16 px band is the invisible-threshold case: the removed cans are about
2 px tall and 1.12 % of the pixels change (their own footprints and shadows).
The 16 px series is the clean one (gap above spread); the 8 and 12 px series
agree within their noise. At 24 px the removal grows and becomes visible
(8.19 % of the pixels). Choose each threshold where the visual difference
stays under a few pixels (see `docs/SCENES.md`); `sang.scene.check` warns
(`lod_bounds_differ`) when a level box differs from the base by more than 10 %
on an axis.

Bound with visible replacement, named as such: declaring substitute models on
the 40 model blocks (towers become shops below 400 px and draw nothing below
80 px, and so on) measures:

| Config | GPU frame p50 gap | CPU frame p50 gap | triangles | draws | pixels changed |
|---|---|---|---|---|---|
| substitutes, shadows on | -40.8 % (spread 4.1 %) | -39.7 % (spread 9.1 %) | -74.2 % | 0 % | 58.02 % (1203060 px) |
| substitutes, shadows off | -39.2 % (spread 0.2 %) | -38.8 % (spread 1.1 %) | -81.6 % | -29.6 % | 58.09 % (1204607 px) |

These -40 % figures are an upper bound with visible replacement, not an
invisible optimization: 58 % of the pixels change (captures inspected: towers
become low shops, most props disappear, the layout and the lit windows stay
coherent). With shadows off, 16 model batches empty out (54 -> 38 draws); with
shadows on the draw count is unchanged because the skip rule keeps shadow
casters inside the shadow volume, emissive instances and light-attached ones
(`scene_lod_skip_ok`).

Cost of the choice itself (every model block declares `[[0.01, ""]]`, so no
level ever triggers; two series): the capture is byte-identical (0 differing
pixels), triangles and draws are unchanged, and the GPU frame p50 is identical
(-0.0 % and -0.04 %, spreads 0.5 % and 4.0 %). The CPU decor submission rises
by about +0.13 ms per frame for 5018 instances (+57.7 % and +60.3 % on a
0.22 ms base, about 1.4 % of the 9.1 ms CPU frame p50; the frame-level CPU gap,
+1.4 % and +2.7 %, stays inside the A-spreads). That is the per-instance choice
plus the hysteresis-state sync: under the 5 % rule, but the main CPU cost of
the option, and it grew when the state became tied to the instance identity.

Pixel changes of the substitute scene by camera (byte-exact): default
(half_height 22 m) 58.02 %; zoomed out (half_height 44 m) 14.90 % (308880 px);
zoomed in (half_height 11 m) 0.0755 % (1566 px) - zooming in keeps full detail
where no threshold is crossed. The figures previously written here (4.2 %,
1.0 %, 0.002 %) came from `magick compare -metric AE` and were
underestimates; the byte-exact numbers above replace them. With the option off,
the capture of a scene that declares levels is byte-identical to the same
scene without the declarations (0 differing pixels, re-verified on this branch).

Not measured: the gain with real simplified models (fewer triangles per level
at the same silhouette). The substitutes used here are other full-detail models
of the scene, so their triangle saving overstates what a real simplified level
would save; only the draw-nothing rows above measure a real removal. No
simplified GLB was generated for this measurement.

## Street 90 s phase run (point 18)

@@examples/street --bench <out.json> --width 1920 --height 1080@@ now runs the
90 s camera path through six 15 s phases (night+rain outside, day+rain,
day+dry, night+dry, day+dry inside, night+rain inside; @@street_phase_at@@,
pure of tick, so same seed gives the same state sequence, pinned by
@@street_bench_tests@@). The report declares the phase table and an
@@engine_allocated@@ object: bytes of engine-held GPU buffers and textures
from host descriptors (@@gpu_engine_allocated_bytes@@, render targets
included), distinct from driver VRAM.

Measured on the reference machine (GTX 960, i5-6600K) at 1920x1080, one run
(cold pass then hot pass, 5400 ticks each, load logged before and after;
load average 4.2 -> 2.8 with other agents present):

| Metric | cold | hot |
|---|---|---|
| simulated / rendered / presented | 5400 / 5400 / 5400 | 5400 / 5400 / 5400 |
| CPU frame p50 / p95 / p99 (ms) | 6.40 / 8.05 / 8.52 | 6.40 / 8.11 / 8.82 |
| GPU frame p50 / p95 / p99 (ms) | 5.72 / 7.21 / 7.81 | 5.70 / 7.35 / 7.91 |
| CPU frame max (ms) | 76.8 (first-frame spike) | 31.4 |
| draws p50 / p95 | 25 / 30 | 25 / 30 |
| triangles p50 / p95 | 17648 / 34272 | 17648 / 34272 |
| engine_allocated after load / pass end (bytes) | 15416096 / 118351268 | 15416096 / 118351268 |

Every present was accepted in both passes. @@engine_allocated@@ is identical
at cold end and hot end (no growth across passes); the jump from after_load
to cold end is the render targets created on the first frames (gbuffer,
shadow map, post chain at 1920x1080). The cold CPU max is the first-frame
spike (pipeline creation). Per-segment GPU p50 ranges from 3.6 ms (day, dry,
interior) to 6.5 ms (exterior segments) - the camera pan position also
varies per segment, so segment differences are not attributed to the phase
flags alone. These numbers are machine-specific: the point 18 target
(1080p native p95 <= 16.7 ms) is defined for an RTX 4060 and its measures
remain open on their own ticket.
