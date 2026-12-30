# Handover V1.9 - core resources package and minimal witness

Date: 2026-12-30. Branch: v1-packages. Base: develop (V1.8 consolidated, Blood 0.0.26).

## Delivered

- New package `sang.core.resources` (`sang/core/resources/`, namespace `sang.core.resources`, caps [], deps `sang.core.render_api`, `sang.render`, `math`): `resources.blood` and `reload.blood` moved from top-level `sang`; `rl_fingerprint` is public so tests in the host package can call it. Documented gap: the registry still uploads GLB models/textures through `GpuHost` and `sang.render` staged APIs, so this "core" package keeps a render dependency until a generic GPU-free resource layer exists.
- New program package `sang.host_tests` (`sang/host_tests/`, caps Fs/Process/Stdio/Clock/Scheduler/Env): hosts the 15 resource/reload tests (7 resources + 8 reload) that provide `GpuHostLive`. Its stub `main` anchors `sang.scene.render.GPU_HOOK_ABI` and `sang.platform.window.WINDOW_PREPASS_ABI` so the test binaries link the C hook/window objects on Linux and Windows CI.
- Demo `EngineState`, `Input`, `apply_input`, `tick`, `toggle_pause`, `same_state` moved from deleted `sang/engine.blood` into the pure witness package `minimal` (`examples/minimal/`, caps [], deps `sang.core.time` + `sang.tools.profiler_cpu`, no UI/GPU/audio/render). `examples/minimal/minimal.blood` now contains the engine + minimal tests (3 tests: fixed timestep simulation, fixed clock, and the original isometric camera test using test_deps `sang.render`/`math`; regular package deps stay pure `sang.core.time` + `sang.tools.profiler_cpu`). `minimal` is a workspace member; `sang`, `viewer` and `replay` depend on `minimal`; `sang/engine_tests.blood` stays in `sang` and verifies `minimal.EngineState`.
- `sang.scene.render` now owns `scene_models_request` and `scene_models_gpu_id` (moved from deleted `sang/scene_runtime_bridge.blood`) over `sang.core.resources` and adds the `sang.core.resources` dependency; `sang/package.blood` drops obsolete `sang.scene`/`sang.scene.runtime` deps and adds `minimal`. `examples/resload` and `examples/street` add `sang.core.resources`.
- No new packages created for `sang.core.memory/log/config/events/plugin`: no real consumer exists yet (target rule).
- Docs: `docs/PACKAGES.md`, `docs/ARCHITECTURE.md` (71 members, layout, resources/tests), `README.md`, `skills/sang/SKILL.md`, `docs/api/simulation.md`, `docs/api/game-proofs.md`, `docs/api/scene.md`, `docs/api/reference.md`, `docs/resources.md`, `docs/CHANGELOG.md`, `docs/HANDOVER-v1-9.md`; `scripts/verify` lints `sang.core.resources`/`sang.host_tests` and tests `minimal`.

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang --timeout 600`: 628 picked, 628 passed (host_tests included in the recursive selection; aggregate tests under `sang/` unchanged).
- `./scripts/blood test --release minimal --timeout 300`: ok (10 picked: 3 minimal tests including the camera test, plus dependency tests selected by the runner).
- `./scripts/blood test --release sang.host_tests --timeout 300`: 15/15 passed.
- `scripts/check_docs`: OK (1523 public items documented, English, no local paths, links resolve).
- Lints of `sang.core.resources`, `sang.host_tests` and changed packages: exit 0 (advice only).
- Full local verify (verify-v19.sh copy of `scripts/verify` with the pre-existing stale-counter/regex tolerances): RC=0; 19/19 reference PNGs match `verify-hashes.txt`.
- Windows CI: branch `V1.9-windows` runs the full headless suite, viewer build, WARP captures and ZIP packaging.

## Notes for V1.I

- Remaining monolith: `sang/glb_gpu.blood`, `glb_render.blood`, `mesh.blood`, `input_host.blood`, `mouse_host.blood`, `platform_bridge.blood`, gamepad C sources (`gamepad_*.c`) and GPU/glb/tex host tests. `gamepad_*` C FFI is the only FFI left in `sang`.
- `sang/engine_tests.blood` still lives under `sang/` and references `minimal`; `examples/minimal` is now a real pure witness with no render/UI/GPU/audio dependency in its package manifest.
- Possible V1.I splits: move gamepad C FFI to `sang.platform.input` (new platform package) and remaining host adapters/tests into dedicated test/host packages; keep `sang` as compatibility umbrella or thin re-export per ROADMAP decision.
