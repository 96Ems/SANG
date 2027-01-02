# Examples

Small programs and proofs built on SANG. Build or test each
package from the repository root with `./scripts/blood ... --release`.

`./scripts/package-game courier` and `./scripts/package-game waves_cli`
build each game in release, stage it with its licenses, help text, a stamped
`engine-version.txt` and a SHA-256 manifest, write a reproducible archive
(`out/courier-linux-*.tar.gz`, `out/waves_cli-linux-*.tar.gz`; `zip` on
Windows), verify the manifest after extraction and smoke-test the extracted
game outside the repository, without the SDK, checkout or a GPU. Game
descriptions live in `scripts/games/`; see
[Packaging a standalone game](../docs/packaging.md). `scripts/package-courier`
remains as a thin alias for `package-game courier`.

Run `./scripts/benchmark-courier ./courier/proofs` to list 30 public tasks.
Return a JSON object mapping each task ID to **additional** moves, for example
`{"1":"EEEN"}`. Replay the given prefix first; deadlines include that prefix.
Collect means hold the parcel, deliver means win, and `[x,z]` means finish
within 0.4 m on each axis with the parcel. Append `--answers answers.json`
to grade. Missing tasks count as failures. The time reported is grading time,
not agent time. Record agent version, cost, elapsed time and human interventions
separately. These are movement tasks, not a game-development benchmark.

| Example | What it shows |
|---|---|
| [`minimal`](minimal/) | Deterministic fixed-timestep simulation, fixed clock and isometric camera projection. |
| [`crowd`](crowd/) | Staged battle scene through the full GPU path (HDR, shadows, bloom, FX, materials) and a GPU timestamp benchmark. |
| [`street`](street/) | A small night street slice: asynchronous loading, materialization, pose blending, instances, lights, wet ground, fog, rain, shadows, bloom and view culling; plus `cine.scene`, a 24 s format 2 cinematic with shots, actors, lights, sound, subtitles and events. |
| [`water`](water/) | Opt-in stylized water zones: depth color, refraction, foam, two-scale waves, swell, river current, sun trail and neon night; includes a 1440p GPU A/B benchmark. |
| [`normal_map`](normal_map/) | Armoured-door normal-map proof: reproducible Blood orthographic bake of a 51,234-triangle door into a 1024px map, 9 HDR captures and a comparison board; legacy grid proof with `--grid` (docs/api/normal-maps.md). |
| [`puddle_normal`](puddle_normal/) | Wet ground with a normal map: puddle mask stays flat and coherent over the perturbed normal shading; capture board for the deferred wet-surface fix. |
| [`resload`](resload/) | Asynchronous GLB loading with one kept worker and a per-frame send budget, compared with synchronous loading. |
| [`scale`](scale/) | Instance and character count scaling with P50/P95/P99 frame timings. |
| [`spatial`](spatial/) | Spatial audio occlusion, bus filters and reverb with synthetic sounds. |
| [`physics`](physics/) | Visual limb IK, body contact and weapon contact on a rigged character. |
| [`physics_queries`](physics_queries/) | Parity of `sang_physics.queries` against `sang.collision`: 1 000 seeded cases (ray, sweep, overlap, heightfield) and fixed edge cases; human and `--json` report, exit codes 0/4/2/1. |
| [`tasks_probe`](tasks_probe/) | Deterministic parallel tasks (`sang.core.tasks`): 1 000 000-element kernel sum and map, sequential vs 1/2/4 workers, bit/hash parity, p50/p95 ns and machine load; human and `--json` report, `--deterministic`, exit codes 0/4/2/1. |
| [`weapon_proof`](weapon_proof/) | Weapon contact board and orthographic depth occlusion proof. |
| [`debris_proof`](debris_proof/) | Rigid box debris falling and settling against a wall and a step. |
| [`corpse_proof`](corpse_proof/) | Death slide, wall alignment, ground height and tilt. |
| Courier (`proofs --courier`) | Replay a list of moves from (0,0). Collect at (3,-1), deliver to (9,0) within 12 turns. `N` decreases Z, `E` increases X; each move is one metre unless blocked. Try `proofs --courier E E E N`, read JSON, then append moves. Omit moves to restart. |
| [`proofs`](proofs/) | Game proofs: bot crossing, deterministic replay with per-step fingerprints, crash delivered with its minimized replay, blocked level with the shortest replay showing the wall; human and --json report. `proofs --districts 1000` runs the district gate: typed rejection causes, plan diversity, tick percentiles, JSON, exit 4 when the gate fails. |
| [`waves`](waves/) | Second command game on `sang.game`: defend a base against three waves (grunt model, brute variant) with fire/wait/restart commands; victory, defeat, restart with never-reused ids, deterministic replay, first divergence and minimization; complete origin-checked crash replay; versioned save/load commands S and L (mid-run save reloads and continues identically, version 1 payloads migrate; a load recovered from the backup copy is signaled by `recovered=backup` on the machine line plus a localized human line on stderr); human report, exit codes 0/4/2. Buildable program: [`waves_cli`](waves_cli/) — `./scripts/blood build waves_cli.main --release -o out/waves_cli`; human texts (help, settings warnings) go to stderr through english/french text tables (`--lang en|fr`, saved to the per-user settings file, `--help`), machine lines stay byte-identical in both languages; pad words `pad<slot>:<spec>` (spec = `up`, `none` or buttons joined by `+`) drive the same deterministic ticks through the simulated gamepad source, no hardware; at launch it removes orphaned atomic-write staging files (regular files whose pid is dead — any age once /proc proves it, else older than 300 s) from the game and crash folders. |
| [`move_probe`](move_probe/) | Movement controller probe: scripted capsule course (stairs, platform, ramp, wall, bypass, jump, rest) with proof chain, zero-penetration check, deterministic repetition; human and --json report, exit codes 0/4/2/1. |
| [`loco_proof`](loco_proof/) | Real-chain locomotion captures on cyborg-rig.glb: animation graph -> pose -> phase-driven support-foot lock (sang.anim.ik.foot_lock_solve) and weighted arm IK -> joint palette -> software render -> PNG, with per-frame witnesses (slide, sole gap, knee, bones, hash); stairs up/down, slope, walk-run fade board, lift, door, crate. |
| [`grid_sort`](grid_sort/) | Dense grid counting sort proof: 30 000 seeded points sorted into a dense XZ grid, 2 000 seeded radius/nearest cases against a naive reference (0 deviations), two identical runs (same hash), rebuild/query timings over several passes; human report, `--json`, exit codes 0/4/2/1. |

## tasks_probe

`examples/tasks_probe` is a headless proof of the deterministic parallel task
package `sang.core.tasks` (docs/api/tasks.md). It builds a deterministic
1 000 000-element input, maps a trigonometric kernel with `par_map` and sums
it with `par_reduce` (chunked ordered reduction) against the sequential
`reduce_seq` reference under 1, 2 and 4 workers. It checks `par_map` output
bit parity and hash equality, `par_reduce` sum bits across worker counts and
repeats, and reports p50/p95 ns over `--repeats` with the machine load
average.

```sh
./scripts/blood build tasks_probe.main --release -o out/tasks_probe
env -u LD_LIBRARY_PATH ./out/tasks_probe --json
env -u LD_LIBRARY_PATH ./out/tasks_probe --deterministic --json
./scripts/blood test --release tasks_probe --show-output
```

Flags: `--n N` (default 1 000 000), `--chunk C` (default 8192),
`--repeats R` (default 5), `--json`, `--deterministic`, `--help`. Exit
codes: 0 all checks pass, 4 a parity check failed, 2 usage error, 1 task
error.

Sample release run on the 4-core reference machine while other builds were
running (load average reported in the report: 8.18-8.24), default 1 000 000
elements, chunk 8192 (123 tickets), 5 repetitions: sum bits `1225387356`
identical for sequential, 1, 2 and 4 workers; `par_map` bit-equal and hash
`5370125282957598641` equal to sequential; p50/p95 sequential
25.65/28.68 ms, 1 worker 24.21/28.84 ms, 2 workers 20.98/25.23 ms, 4 workers
12.78/15.45 ms (another run under the same load gave 4 workers
17.23/20.03 ms, so timings move with machine load). The `--deterministic`
run has `tasks_width: 1` and the same bits and hash. Two runs give the same
non-timing fields. The example prints the load average and states its limits:
no speedup promise on small inputs (an 8 192-element run was slower than
sequential: 258 us for 4 workers vs 160 us sequential), and chunked float
sums are ordered by chunk, not a naive left fold.

## water

`examples/water` is a headless proof of the opt-in screen-space water pass.
It renders a relief basin, a three-quarter river with advected current streaks,
a large directional-swell expanse and a neon night variant. The 16-frame river
GIF is 640x360 and 661,592 bytes:

![Stylized water example](../docs/images/water.gif)

```sh
./scripts/blood build water.main --release -o out/water
env -u LD_LIBRARY_PATH ./out/water --out out/water-captures
env -u LD_LIBRARY_PATH ./out/water --bench
```

`--bench` uses 8 warmup plus 40 measured frames per state at 2560x1440 on the
same expanse scene. Final reference GTX 960 GPU total: p50 3.789 / 5.940 ms and
p95 4.214 / 6.837 ms (water disabled / enabled), with 3 / 5 draws. The no-water
capture is byte-identical with the pass disabled or its call removed; see
[docs/api/water.md](../docs/api/water.md) for the hash, memory budget and limits.

## street

The street layout is stored in [`street/street.scene`](street/street.scene)
(materials, wet ground and puddles, shapes, environment cards, models,
instances, groups, prefab, lights, halos, camera, exceptions). The example
loads it at startup; only animation (actors, flicker, rain, flames, impacts)
stays in `street_scene.blood`, on the shared `sang.scene.render.scene_render_*` path.
Check/render it with the CLI:

```sh
./scripts/blood build sang_cli.main --release -o out/sang
./out/sang scene check examples/street/street.scene
./out/sang scene render examples/street/street.scene --out out/street-scene.png
```

Benchmark (headless, deterministic camera path; `--bench-seconds 2` for a short run):

```sh
env -u LD_LIBRARY_PATH ./out/street --bench out/street-bench.json
```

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
flicker through the same `sang.scene.render.scene_render_*` functions as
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

## One District, 1,000 Worlds (headless preview)

Build `./scripts/blood build --release proofs.main --offline -o out/proofs`
and run `./out/proofs --district 42`. The bot enters from the west and
walks to the intersection of the two secondary streets. JSON includes the
decimal seed as a string, row-major target cell, tick count and one
`WALK_INPUT_*` word per tick. `reached` requires a bit-identical final
position when the inputs are replayed without pathfinding.

Run `./scripts/blood test --release proofs --offline` to exercise seeds
0 through 999 (36 layouts). This is a flat traversal proof, not a rendered city.
