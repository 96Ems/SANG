# Handover V1.6 - pure render package

Date: 2026-12-30. Branch: v1-packages. Base: develop (V1.5 consolidated, Blood 0.0.26).

## Delivered

- `sang.render` (`sang/render/`, namespace `sang.render`, `caps: []`,
  deps `sang.core.render_api`, `sang.assets.gltf`, `sang.assets.textures`,
  `math`, `ui`; no FFI and no dependency on `sang.platform.gpu`): the pure
  renderer extracted from the monolith:
  - all remaining `gpu*.blood` and `hdr_*.blood` sources (GPU pipeline,
    graph/frame, HDR, lighting, shadows/PCSS, environment, bloom, post,
    effects, FX, textures, water/mirror/planar, timing, clip, surface,
    values, WGSL shader chunks, `hdr_math`, `hdr_loop`);
  - cameras and instance transform moved with the renderer: `camera.blood`,
    `ortho_camera.blood`, `orbit_camera.blood`, `model_transform.blood`;
  - pure tests moved with the package (31): `hdr_math_tests` (12),
    `hdr_loop_tests` (9), `camera_tests` (2), `ortho_camera_tests` (5),
    `model_transform_tests` (3). Host GPU tests (`gpu_*_tests`, 138 tests)
    and `orbit_camera_tests` (8, uses `sang.pick_xz`) stay in `sang`.
- Top-level `sang` (`sang/platform_bridge.blood`): keeps the historical
  public attach wrappers `gpu_attach` / `gpu_detach` / `gpu_attached` and
  the `@export("sang_gpu_frame")` hook (needs-free, wraps the
  `sang.render.gpu_render_window` call in
  `provide { sang.platform.gpu.GpuHostLive }`). `gpu_attach` references
  `sang.platform.window.WINDOW_PREPASS_ABI` so the window hook C object links;
  `sang/render/gpu.blood` no longer references `sang.platform.*`.
- Pure helpers made public in `sang.render` for the host tests kept in `sang`:
  `gpu_id`, `gpu_id_slot`, `gpu_next_generation`,
  `gpu_model_material_none`, `gpu_skin_vertex_none`, `gpu_read_instances`,
  `gpu_read_palettes`, `gpu_scene`, `mat4_cols`, `GPU_ERR_BAD_ARG`.
- Consumers: all references to moved symbols are qualified
  `sang.render.*`; packages that use them add `Dep { name: "sang.render" }`
  (`sang`, viewer, CLI, editor, the rendering examples; minimal and physics
  use the camera projection helpers from the pure render package). The GPU
  host layer stays `sang.platform.gpu.GpuHostLive`.
- Workspace: 54 members. Docs: `docs/PACKAGES.md`, `docs/ARCHITECTURE.md`,
  `README.md`, `skills/sang/SKILL.md`, `docs/api/index.md`,
  `docs/api/render-api.md`, new `docs/api/render.md`, `docs/CHANGELOG.md`;
  `scripts/verify` lints `sang.render`.

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang --timeout 600`: 628 picked, 628
  passed (31 in `sang.render`, host GPU tests still green).
- `./scripts/blood test --release sang.render`: 31/31.
- `./scripts/blood test --release minimal`: 3/3.
- Viewer builds; headless cyborg-rig idle capture SHA-256
  `1c4248f5176e10eacc160f319dfd895156d0ccd2e5a13ce133d3c8d27b683f84`
  identical to the stored reference.
- `./scripts/blood lint sang.render`: exit 0 (advice only).
- `scripts/check_docs`: ok (1521 public items documented, no French text, no
  local paths, links resolve).
- Local verify copy with the pre-existing stale-counter tolerances (not
  committed): reference boards run; the 19 baseline PNGs in `out/verify`
  match the baseline hashes byte-for-byte.
