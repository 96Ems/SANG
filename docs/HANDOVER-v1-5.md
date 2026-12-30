# Handover V1.5 - GPU contracts and platform packages

Date: 2026-12-30. Branch: v1-packages. Base: develop (V1.4 consolidated, Blood 0.0.26).

## Delivered

- `sang.core.render_api` (`sang/core/render_api/`, `caps: []`, deps
  `sang.core.platform_api` + `math`): pure GPU contracts with no FFI and no
  wgpu. `gpu_host.blood` declares the `GpuHost` `pub service` (107 methods),
  descriptors (`GpuDevice`, `GpuTextureDesc`, `GpuSamplerDesc`,
  `GpuPipelineDesc`), `GpuCommands` (command stream builder), and public
  format/buffer/bind/depth/blend constants. `contracts.blood` holds the 44
  layout structs moved out of `gpu.blood`, `gpu_state.blood`,
  `gpu_graph.blood`, `gpu_effects.blood`, `gpu_geometry.blood`,
  `gpu_hdr.blood`, `gpu_lighting.blood`, `gpu_skin.blood` and
  `gpu_textures.blood` (uniforms, settings, resources, pass state and
  `GpuRenderer`), plus the `GpuBounds` and `GpuPipelineDesc` helper methods
  that belong to those types.
- `sang.platform.gpu` (`sang/platform/gpu/`, `caps: []`, deps
  `sang.core.platform_api`, `sang.core.render_api` and `math`; FFI
  `sang_gpu_*`): `gpu_rhi.c` moved here; `gpu_host.blood` declares extern
  service `GpuHostC` with the same C symbols and layer `GpuHostLive`
  implementing `sang.core.render_api.GpuHost`. `gpu_rhi.c` declares the
  pre-pass hook ABI locally instead of including a header from another
  package.
- `sang.platform.window` (`sang/platform/window/`, `caps: []`, dep `ui`
  with `allow_ffi`; FFI `sang_window_*`): `gpu_window.h`,
  `gpu_window_linux.c`, `gpu_window_win.c`, `gpu_window_none.c` moved here
  and `WINDOW_PREPASS_ABI` (1) exported from `window.blood`.
- `sang`: GPU C sources removed from FFI (gamepad C only; `sang_gpu_*`
  symbol declaration kept for the frame hook export); deps added
  `sang.core.render_api`, `sang.platform.gpu` (`allow_ffi`) and
  `sang.platform.window` (`allow_ffi`). `gpu_attach` references
  `sang.platform.window.WINDOW_PREPASS_ABI` so the window hook object links
  with the renderer. `@export("sang_gpu_frame")` in `gpu_frame.blood` has no
  `needs` and wraps the renderer call in
  `provide { sang.platform.gpu.GpuHostLive }` (the @export contract only
  accepts extern services in needs).
- Consumers: all `provide { ... GpuHost }` sites in tests, examples, viewer,
  CLI and editor use `sang.platform.gpu.GpuHostLive`; packages that use
  contract types or the layer add `sang.core.render_api` and/or
  `sang.platform.gpu`. `gpu_tests` and `gpu_graph_tests` stay in `sang`
  and are adapted (paths under `sang/platform/`, layer provide).
- Windows CI: the workflow copies wgpu-native into
  `sang/platform/gpu/.ci-wgpu` too (alongside `sang/.ci-wgpu`,
  `vendor/ui/.ci-wgpu`).
- Workspace: 53 members. Docs: `docs/PACKAGES.md`, `docs/ARCHITECTURE.md`,
  `README.md`, `skills/sang/SKILL.md`, `docs/api/index.md`,
  `docs/api/gpu-forward.md`, new `docs/api/render-api.md`,
  `docs/CHANGELOG.md`, `vendor/NOTICE.md`, `scripts/verify` lints for the
  three new packages.

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang --timeout 600`: 628 picked, 628
  passed (gpu_tests and gpu_graph_tests green).
- `./scripts/blood test --release minimal`: 3/3; `street`: 8/8;
  `sang_mcp`: 14/14; `sang_editor`: 22/22.
- `./scripts/blood lint sang.core.render_api`, `sang.platform.gpu`,
  `sang.platform.window`: exit 0 (only pre-existing large_copy_struct advice
  for GpuInstance in render_api).
- Viewer builds and renders; headless capture of cyborg-rig idle had
  SHA-256 `1c4248f5176e10eacc160f319dfd895156d0ccd2e5a13ce133d3c8d27b683f84`,
  identical to the stored reference.
- `scripts/check_docs`: ok (all 1511 public items documented, no French text,
  no local paths, links resolve).
- Local verify copy with the pre-existing stale-counter tolerances (not
  committed): all reference boards run; the 19 baseline PNGs in `out/verify`
  match the baseline hashes byte-for-byte.
