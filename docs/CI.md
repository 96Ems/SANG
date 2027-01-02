# Continuous integration

Workflow: [.github/workflows/contracts.yml](../.github/workflows/contracts.yml). It runs on pushes and pull requests to main, on Linux (ubuntu-24.04) and Windows (windows-latest), from a clean clone. No secret, permissions: contents: read, every action pinned by SHA, Blood 0.0.30 and wgpu-native 29.0.1.1 downloaded and checked by SHA-256.

| Job | Systems | What it proves |
|---|---|---|
| coverage | Linux | Every workspace member is declared in scripts/ci-packages.tsv, and the vendor/ui classification has no ambiguous file. |
| contracts | Linux, Windows | blood check, lint of the contract packages, the gate test plan, CLI and MCP build, and the MCP first-run/output contract. The gate includes collision-bench and prints the pinned 10 000-step physics checksum. |
| portable-tests | Linux, Windows | scripts/ci_tests.py run portable: the other portable packages, with per-package listed/executed/passed counts. Linux includes the MCP symlink tests; Windows skips them. |
| ui-tests | Linux, Windows | scripts/ci_tests.py run ui: only vendor/ui files that need no real window, GPU or platform shell. Every exclusion prints its source reason. Two recorded upstream fingerprint failures are executed and reported, never counted as passed; any other failure or a stale entry fails the job. |
| software-render | Linux (lavapipe), Windows (WARP) | A Street headless preflight requires an adapter, then scripts/ci_tests.py run software runs editor, sang.host_tests and Street tests. Street is rendered twice at 1280x720 and scripts/software_render_check.py checks size, content and repeatability. |

Not in this workflow: GPU captures on published hardware, bench-tagged timing thresholds, and the Windows symlink tests and their fixture (windows.yml, manual or on the windows branch). The windows.yml viewer build is not a pull-request job.

## Packaging

`scripts/package-game <game>` builds a standalone game archive (see
[packaging](packaging.md)): release build, licenses for every shipped
component, a stamped `engine-version.txt`, a SHA-256 manifest,
reproducible bytes, controls for local paths, the native-library
whitelist and archive safety, manifest verification after extraction,
and an out-of-repository smoke test. The coverage job runs
`python3 scripts/package_game_tests.py` (fast unit controls, no build).
The windows.yml workflow carries a prepared `package-games` job (build,
package, verify, extract, launch/save/resume smoke) that the
orchestrator runs on the Windows runner; it is not part of the
pull-request workflow.

## Package coverage and execution proof

scripts/ci-packages.tsv is the only package test plan. Workflow steps call scripts/ci_tests.py; they do not contain a second list of test targets. The columns are member, status, job and reason:

- test: run by scripts/ci_tests.py in gate, portable, ui or software, on both systems.
- partial: run only the classified host-independent files; a reason is required and ambiguous files fail the job.
- check: no *_tests.blood file; blood check compiles it and the lint list covers the contract packages.
- gpu: tests need a hardware GPU or a capability not provided by the software driver; a reason is required.
- host: tests need a display host; a reason is required.
- bench: a benchmark or timing-only test; a reason is required.

The checker fails when a member is missing, listed twice or unknown, when a test/partial member has no job or test file, when a check member has tests, or when an excluded member has no reason. For each batch, ci_tests.py lists and runs the same targets, attributes Blood JSON choices to members by path, and fails on a missing choice, zero listed or executed test, cached verdict, skip, refusal, omission or non-zero exit, except for the exact entries in scripts/ci-known-failures.tsv. Known failures remain executed but never passed; a known test that passes, disappears or fails differently fails the job. The runner prints listed/executed/passed for every package; a green global total is not a substitute for these checks.

When a PR adds a workspace member, as #36 and #41 do, add its member/status/job/reason line to scripts/ci-packages.tsv in the same PR; coverage fails otherwise.
For a tested member, choose test and a job (gate, portable, ui or software), or partial with a reason; do not add its namespace to contracts.yml because ci_tests.py derives the targets from the TSV.

## Known upstream fingerprint failures

scripts/ci-known-failures.tsv is the only known-failure list. Its entries are:

| File | Exact test | Source assertion | Reason |
|---|---|---|---|
| `vendor/ui/spring_tests.blood` | `ui.spring_tests.spring poses are pinned and allocate nothing` | `pose_hash(1800) == 11_764_270_539_694_249_928` (line 205) | fingerprint recorded with Blood 0.0.23; differs since 0.0.25 |
| `vendor/ui/spring_tests.blood` | `ui.spring_tests.spring token curves are pinned` | `token_curves_hash() == 17_207_085_910_070_258_500` (line 288) | fingerprint recorded with Blood 0.0.23; differs since 0.0.25 |

The whole `spring_tests.blood` file runs. An entry is accepted only when the file, exact test name, source line, complete source assertion and Blood failure detail all match, including the expected fingerprint. Every other test must pass, and any other failure is fatal. A known test that passes, disappears, moves or fails differently makes the job fail so the entry must be removed or deliberately corrected. Known failures count as executed, never as passed, and the log prints `2 known failures (not counted as passed)`.

A bounded 1,800-pose probe found rounding-scale changes between Blood 0.0.23 and 0.0.25 (first at pose 56, 2 ULP; worst absolute delta 4.77e-7; 109 ULP near zero represented only 2.54e-8), consistent with the f32 math notes in Blood 0.0.24, but the exact cause of both hash changes was not isolated. Floating-point fingerprints and replay bits are comparable only at the same compiler version.

## Timing and software-driver limits

The bench tag is skipped by every plan. The timing bounds in sang_physics/bench_tests.blood, sang/nav/grid/navgrid_tests.blood and the reverb test in sang/platform/audio/audio_host_cost_tests.blood therefore stay outside the mandatory jobs. Their functional controls remain in untagged tests: physics body creation, the navgrid accumulated-flow check, and the audio open/clip/place/send/play/pump/meter checks. The pinned solver determinism assertions are unchanged, and a separate test prints the checksum for the CI record.

collision-bench is deliberately different: sang/collision/collision_bench_tests.blood runs in contracts/gate on Linux and Windows. Its frozen XZ and 3D checksums are functional checks; its timing numbers are not portable performance evidence. Other plans skip collision-bench.

software-render builds Street and requires a headless capture before running its test plan. Street exit 2 (headless window refused) or 3 (GPU attach refused) fails the job, so an absent adapter cannot be reported as a successful GPU test. Twenty host/Street tests that could return before their first assertion now assert window opening, GPU attachment, readiness or readback; a static scan of these sources found no silent return before a first assertion. Later Option paths that already follow an assertion are unchanged. Compatibility is recorded from actual lavapipe and WARP runs, not inferred from a green total or static inspection; any incompatible test needs an observed failure and cause before it is excluded. In hosted run [53145116680](https://github.com/96Ems/SANG/actions/runs/53145116680), lavapipe and WARP each passed 307/307 tests across editor, sang.host_tests and Street, and both capture pairs had zero differing bytes. No software-driver incompatibility was observed, so no software test is excluded.

## Table

The table is generated by python3 scripts/check_ci_packages.py --markdown.

| Package | Namespace | Status | Test files | CI job | Reason |
|---|---|---|---:|---|---|
| `sang/proofs` | `sang.proofs` | test | 3 | gate | - |
| `sang/platform/input` | `sang.platform.input` | test | 1 | portable | - |
| `sang/host_tests` | `sang.host_tests` | test | 35 | software | - |
| `sang/core/resources` | `sang.core.resources` | check | 0 | no | - |
| `sang/tools/profiler_gpu` | `sang.tools.profiler_gpu` | gpu | 1 | no | GPU timestamp measurements; without a GPU the test measures nothing. |
| `sang/tools/bench_stats` | `sang.tools.bench_stats` | test | 1 | gate | - |
| `sang/tools/profiler_cpu` | `sang.tools.profiler_cpu` | test | 1 | portable | - |
| `sang/physics/visual` | `sang.physics.visual` | test | 2 | portable | - |
| `sang/nav/grid` | `sang.nav.grid` | test | 1 | gate | - |
| `sang/env/procgen` | `sang.env.procgen` | test | 2 | gate | - |
| `sang/env/particles` | `sang.env.particles` | test | 1 | portable | - |
| `sang/anim/ik` | `sang.anim.ik` | test | 3 | portable | - |
| `sang/assets/audio` | `sang.assets.audio` | test | 1 | portable | - |
| `sang/assets/gltf` | `sang.assets.gltf` | test | 6 | portable | - |
| `sang/assets/textures` | `sang.assets.textures` | test | 1 | portable | - |
| `sang/audio/core` | `sang.audio.core` | test | 2 | portable | - |
| `sang/audio/procedural` | `sang.audio.procedural` | test | 1 | portable | - |
| `sang/audio/spatial` | `sang.audio.spatial` | test | 1 | portable | - |
| `sang/collision` | `sang.collision` | test | 4 | gate | - |
| `sang/core/base` | `sang.core.base` | check | 0 | no | - |
| `sang/core/input` | `sang.core.input` | test | 4 | portable | - |
| `sang/core/io` | `sang.core.io` | test | 1 | portable | - |
| `sang/core/platform_api` | `sang.core.platform_api` | check | 0 | no | - |
| `sang/core/render_api` | `sang.core.render_api` | check | 0 | no | - |
| `sang/core/serialize` | `sang.core.serialize` | test | 1 | portable | - |
| `sang/core/time` | `sang.core.time` | test | 1 | gate | - |
| `sang/core/tasks` | `sang.core.tasks` | test | 1 | portable | - |
| `sang/film` | `sang.film` | test | 1 | portable | - |
| `sang/move/controller` | `sang.move.controller` | test | 1 | gate | - |
| `sang/move/bodies` | `sang.move.bodies` | test | 1 | gate | - |
| `sang/platform/audio` | `sang.platform.audio` | test | 6 | portable | - |
| `sang/platform/gpu` | `sang.platform.gpu` | check | 0 | no | - |
| `sang/platform/window` | `sang.platform.window` | check | 0 | no | - |
| `sang/render` | `sang.render` | test | 9 | portable | - |
| `sang/scene` | `sang.scene` | test | 1 | portable | - |
| `sang/scene/check` | `sang.scene.check` | test | 1 | gate | - |
| `sang/scene/cine` | `sang.scene.cine` | test | 1 | portable | - |
| `sang/scene/cine/check` | `sang.scene.cine.check` | test | 1 | portable | - |
| `sang/scene/ops` | `sang.scene.ops` | test | 1 | gate | - |
| `sang/scene/render` | `sang.scene.render` | gpu | 1 | no | Scene rendering on the GPU (gpu_attach); excluded from portable CI. |
| `sang/scene/runtime` | `sang.scene.runtime` | test | 1 | portable | - |
| `sang_physics` | `sang_physics` | test | 18 | gate | - |
| `sang_physics/queries` | `sang_physics.queries` | test | 2 | gate | - |
| `viewer` | `sang_viewer` | check | 0 | no | - |
| `cli` | `sang_cli` | test | 2 | portable | - |
| `editor` | `sang_editor` | test | 1 | software | - |
| `mcp` | `sang_mcp` | test | 4 | portable | - |
| `examples/minimal` | `minimal` | check | 0 | no | - |
| `examples/physics` | `physics` | check | 0 | no | - |
| `examples/weapon_proof` | `weapon_proof` | check | 0 | no | - |
| `examples/debris_proof` | `debris_proof` | check | 0 | no | - |
| `examples/corpse_proof` | `corpse_proof` | check | 0 | no | - |
| `examples/crowd` | `crowd` | bench | 1 | no | GPU crowd benchmark (--bench); no unit tests; measurements in docs/BENCHMARKS.md. |
| `examples/street` | `street` | test | 3 | software | - |
| `examples/scale` | `scale` | check | 0 | no | - |
| `examples/normal_map` | `normal_map` | test | 1 | portable | - |
| `examples/puddle_normal` | `puddle_normal` | check | 0 | no | - |
| `examples/water` | `water` | check | 0 | no | - |
| `examples/resload` | `resload` | check | 0 | no | - |
| `examples/spatial` | `spatial` | check | 0 | no | - |
| `examples/proofs` | `proofs` | test | 2 | gate | - |
| `examples/move_probe` | `move_probe` | test | 1 | portable | - |
| `examples/physics_queries` | `physics_queries` | test | 1 | portable | - |
| `examples/tasks_probe` | `tasks_probe` | test | 1 | portable | - |
| `examples/grid_sort` | `grid_sort` | test | 1 | portable | - |
| `vendor/abi` | `abi` | test | 5 | portable | - |
| `vendor/image` | `image` | check | 0 | no | - |
| `vendor/math` | `math` | test | 2 | portable | - |
| `vendor/ui` | `ui` | partial | 88 | ui | 23 host-independent files run in the ui job. Every other file is excluded by scripts/ci_tests.py with its exact Window, GPU or platform-shell source line; ambiguous files fail the job. |
| `vendor/ui.authority` | `ui.authority` | test | 1 | portable | - |
| `vendor/ui.doc` | `ui.doc` | test | 1 | portable | - |
| `vendor/ui.handoff` | `ui.handoff` | test | 1 | portable | - |
| `vendor/ui.render_plan` | `ui.render_plan` | test | 1 | portable | - |
| `vendor/ui.tokens` | `ui.tokens` | test | 7 | portable | - |
| `vendor/verify` | `verify` | test | 20 | portable | - |
check_ci_packages: ok, 75 members: bench=1, check=18, gpu=2, host=0, partial=1, test=53
