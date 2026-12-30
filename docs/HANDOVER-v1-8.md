# Handover V1.8 - navigation, environment, visual physics and profiling packages

Date: 2026-12-30. Branch: v1-packages. Base: develop (V1.7 consolidated, Blood 0.0.26).

## Delivered

- Seven new packages under `sang/nav/`, `sang/env/`, `sang/anim/`, `sang/physics/` and `sang/tools/` (workspace: 68 members):
  - `sang.nav.grid` (`sang/nav/grid/`, caps [], deps sang.collision + math): navgrid.blood move; 7 tests.
  - `sang.env.procgen` (`sang/env/procgen/`, caps [], deps sang.core.base + sang.assets.gltf + math, test dep sang.render): procgen.blood, procgen_surface.blood; 19 tests (12 terrain + 7 surface grid/batch).
  - `sang.env.particles` (`sang/env/particles/`, caps [], deps sang.render + sang.assets.gltf + math): aura_fx.blood emitters; 8 tests.
  - `sang.anim.ik` (`sang/anim/ik/`, caps [], deps sang.collision + sang.assets.gltf + math, test_caps Fs): body_contact.blood, weapon_contact.blood, rig_points.blood; 23 tests (11 + 7 + 5). BodyRig.node_count is public so corpse.blood can read it across packages.
  - `sang.physics.visual` (`sang/physics/visual/`, caps [], deps sang.collision + sang.anim.ik + sang.assets.gltf + math): debris.blood, corpse.blood; 16 tests (9 + 7). sang_physics untouched.
  - `sang.tools.profiler_cpu` (`sang/tools/profiler_cpu/`, caps [], test_caps Fs, deps sang.core.platform_api + sang.tools.profiler_gpu): cpu_scope.blood API over the CpuScope service + debug.blood DebugState/decimal_1/record_present/refresh_fps/sample_process/sample_gpu; 3 tests (debug). The C registry cpu_scope.c/.h and its 3 cpu_scope tests stay in sang.platform.audio (package tests 10 total: 7 audio + 3 cpu_scope) because the C object is shared with the audio host and the CpuScopeLive layer lives there.
  - `sang.tools.profiler_gpu` (`sang/tools/profiler_gpu/`, caps [], test dep sang.render): gpu_timing_percentile moved out of sang.render.gpu_timing.blood; 3 tests (percentiles + durations). The GPU timestamp query (gpu_timing_set_enabled/info/read/pass_ns, GpuTimingInfo, GpuTimingPassNs, GPU_TIMING_TICKS) stays in sang.render because it owns renderer session/command state.
- `sang.core.platform_api` gains the pure CpuScope service contract (cpu_scope_api.blood). `sang.platform.audio` gains CpuScopeC (extern service over sang_cpu_scope_*), the CpuScopeLive layer and the sang_cpu_scope_* ffi symbol declaration; its C sources are unchanged. The old top-level sang ffi declaration of sang_cpu_scope_* is removed.
- Consumers qualified and given package deps: `sang` (engine DemoState, walk_bot; depends on sang.nav.grid and sang.tools.profiler_cpu until V1.I), viewer (debug metrics + profiler_gpu), examples proofs (nav.grid), physics/weapon_proof/corpse_proof/debris_proof (anim.ik + physics.visual), scale (physics.visual, profiler_cpu, profiler_gpu, platform.audio allow_ffi, core.platform_api), crowd/street/water (profiler_gpu), plus all moved references in tests. `gpu_timing_percentile` changed from sang.render to sang.tools.profiler_gpu everywhere.
- Docs: docs/PACKAGES.md, docs/ARCHITECTURE.md (68 members, layout, CpuScope), README.md, skills/sang/SKILL.md, docs/api/index.md, docs/api/simulation.md, docs/api/cpu-scope.md, docs/api/corpse.md, docs/api/physics.md, docs/api/gpu-effects.md, docs/api/reference.md, docs/CHANGELOG.md; scripts/verify lints all seven new packages.

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang --timeout 600`: 628 picked, 628 passed (all moved tests included; aggregate unchanged).
- `./scripts/blood test --release sang_cli`: 3/3; `street`: 8/8; `sang_editor`: 22/22; `sang_mcp`: 14/14.
- `scripts/check_docs`: OK (1527 public items documented, English, no local paths, links resolve).
- New package lints: exit 0 (advice only; no errors).
- Changed examples built: corpse_proof, debris_proof, physics, proofs, scale, weapon_proof, crowd, water (all ok).
- Full local verify (verify-v18.sh copy of scripts/verify with the same pre-existing stale-counter tolerances as V1.7 and the native viewer regex token tolerance): RC=0. Tests 628, CLI/street/editor/MCP tests, all lints, verify-scenes (21 broken scenes, reversible fix, frozen street == CLI byte-identical 0/230400 pixels, cine check/render deterministic sheet), R1/R2/R2b/R3A/R4A/R4B/R5 and HDR/PCSS/timestamps/self-test keys/bloom passed; 19/19 reference PNGs in out/verify match verify-hashes.txt byte-for-byte.
- Workspace package graph has no cycles; all 628 tests under sang/ remain accounted for.
