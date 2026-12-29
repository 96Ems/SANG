# Examples

Small programs and proofs built on the `sang` library. Build or test each
package from the repository root with `./scripts/blood ... --release`.

| Example | What it shows |
|---|---|
| [`minimal`](minimal/) | Deterministic fixed-timestep simulation, fixed clock and isometric camera projection. |
| [`crowd`](crowd/) | Staged battle scene through the full GPU path (HDR, shadows, bloom, FX, materials) and a GPU timestamp benchmark. |
| [`street`](street/) | A small night street slice: asynchronous loading, materialization, pose blending, instances, lights, wet ground, fog, rain, shadows, bloom and view culling. |
| [`resload`](resload/) | Asynchronous GLB loading with one kept worker and a per-frame send budget, compared with synchronous loading. |
| [`scale`](scale/) | Instance and character count scaling with P50/P95/P99 frame timings. |
| [`spatial`](spatial/) | Spatial audio occlusion, bus filters and reverb with synthetic sounds. |
| [`physics`](physics/) | Visual limb IK, body contact and weapon contact on a rigged character. |
| [`weapon_proof`](weapon_proof/) | Weapon contact board and orthographic depth occlusion proof. |
| [`debris_proof`](debris_proof/) | Rigid box debris falling and settling against a wall and a step. |
| [`corpse_proof`](corpse_proof/) | Death slide, wall alignment, ground height and tilt. |
| [`proofs`](proofs/) | Game proofs: bot crossing, deterministic replay with per-step fingerprints, crash delivered with its minimized replay, blocked level with the shortest replay showing the wall; human and --json report. |
| [`move_probe`](move_probe/) | Movement controller probe: scripted capsule course (stairs, platform, ramp, wall, bypass, jump, rest) with proof chain, zero-penetration check, deterministic repetition; human and --json report, exit codes 0/4/2/1. |

## street

The street layout is stored in [`street/street.scene`](street/street.scene)
(materials, wet ground and puddles, shapes, environment cards, models,
instances, groups, prefab, lights, halos, camera, exceptions). The example
loads it at startup; only animation (actors, flicker, rain, flames, impacts)
stays in `street_scene.blood`, on the shared `sang.scene_render_*` path.
Check/render it with the CLI:

```sh
./scripts/blood build sang_cli.main --release -o out/sang
./out/sang scene check examples/street/street.scene
./out/sang scene render examples/street/street.scene --out out/street-scene.png
```
 — night street slice

![Night street scene rendered by SANG](../docs/images/street.jpg)

`examples/street/street_scene.blood` builds a short stretch of wet city street
at night from the public SANG API only:

- asynchronous loading of eleven GLB models through the resource worker
  (with a `--sync` flag using the synchronous twin), then explicit
  `gpu_model_materialize` calls before the first draw;
- a wet ground, lamp post, two neon signs and street props declared as
  `material`/`ground`/`shape` blocks in the scene (world-space surface
  materials, ground map with slabs and soft puddles, reflections), with rain
  rings;
- two animated characters driven by a fixed 60 Hz tick and a fixed seed:
  idle, walk and attack loops, with pose crossfades through
  `glb_rigged_scene_pose_blend_clips`;
- two directional lights, a warm lamp spot with a ground pool, two local
  neon lights, a shop-sign spot and a flickering brazier light, a directional
  shadow map, light distance/height fog, HDR bloom, SSAO, grading, FXAA and
  additive rain streaks, ground impact rings and halo sprites;
- two far instances of the street's own models that are submitted every frame
  and removed by the view culler.

Commands:

```sh
./scripts/blood build street.main --release -o out/street
env -u LD_LIBRARY_PATH ./out/street
env -u LD_LIBRARY_PATH ./out/street --headless out/street.png --width 1280 --height 720
env -u LD_LIBRARY_PATH ./out/street --headless out/street.png --width 1280 --height 720 --sync
env -u LD_LIBRARY_PATH ./out/street --headless out/street-frozen.png --frozen --sync --width 1280 --height 720
env -u LD_LIBRARY_PATH ./out/street --timings --width 2560 --height 1440
./scripts/blood test --release street --show-output
```

Reference measurement (GTX 960, 2560x1440, 120 frames, `--timings`, p50 per
pass): total 11.63 ms; shadow 0.53, G-buffer 1.79, SSAO 1.03, lighting 5.37,
reflections 0.27, FX 0.04, bloom 1.08, composite 0.73, FXAA 0.78, upscale
0.00 ms.

`--frozen` renders the static scene without actors, rain, flames, impacts or
flicker through the same `sang.scene_render_*` functions as
`sang scene render`; both PNGs are byte-identical at the same camera and size
(measured difference: 0 pixels, max channel delta 0).

The test package checks the deterministic fixed-step state, the ground map,
lights and FX inputs, the framing of every key element, and a real rendered
256x144 frame: counters at three fixed ticks, image sanity, a minimum
contrast in every key element's screen region, pose changes for both
characters, and unload/reload memory and image stability. It skips cleanly
when no GPU window can be opened, and its thresholds leave room for software
rasterizer rounding.

The test models live in `assets/models/`; see
[`assets/models/README.md`](../assets/models/README.md) for sources, licenses
and SHA-256 hashes.

- normal_map : armoured-door normal-map proof, reproducible Blood bake and 9 HDR captures; legacy grid proof with --grid (see docs/api/normal-maps.md).
