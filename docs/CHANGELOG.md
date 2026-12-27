# Changelog

All notable changes to SANG are documented here. The project does
not guarantee backward compatibility before 1.0.

## Unreleased

### Added
- `examples/crowd`: procedural ground map (water, wear, slab joints),
  world-space surface materials, environment map with skyline and light
  cards, puddle reflections, lamp-post light rig, three-rank deterministic
  placement, and effect ablation flags (`--no-shadow` to `--no-dither`).
  Game-specific materials moved out of the example source into mix files
  (`material` directive); the example now tunes only shipped models.
- `examples/crowd`: staged crowd example that doubles as a GPU benchmark
  (multi-model stagings via `--model` / `--mix`, skinned and rigid attachments,
  headless PNG capture, `--bench` matrix with real GPU timestamps).
- `sang/glb_dress.blood`: bone-name dressing API for rigged characters
  (`glb_find_node`, `glb_dress_joint_map`, `glb_dress_palette`,
  `glb_dress_piece_palette`, `glb_dress_without_node`, `glb_dress_set_material`).
- `scripts/benchmark`: release build and repeated bench runs, writing Markdown
  and JSON reports under `out/bench/`.
- Documentation: `docs/BENCHMARKS.md` (method and limits) and
  `docs/api/glb-dress.md`.
- View culling of uploaded models for the camera and the shadow map
  (`gpu_cull_set_enabled`, `gpu_cull_stats`).
- Uploaded models draw single-sided triangles with back-face culling, without
  any fragment discard; the cutout only applies to the instances it touches.
- G-buffer reduced from 24 to 12 bytes per pixel, and light terms shared by all
  the lights computed once per pixel. The deferred lights are now a uniform buffer.
- GPU timings split into ten passes (`GpuTimingPassNs`).
- Environment map with a skyline and light cards, world-space materials with
  puddles on static models, reflections of the scene in water, and a tone curve
  with a soft toe (`gpu_surface.blood`, `hdr_filmic_fit`).
- Procedural surfaces (`procgen_surface.blood`): deterministic hashes, a
  triangle batcher bucketed by material that yields a `GlbStaticScene`, and a
  street grid with wall, run and variant queries. `proc_batch_split` cuts a batch
  into tiles culled on their own, highest surfaces first.
- Models can be left out of the shadow map (`gpu_model_set_shadow`); up to 320
  models at once.
- Speech channel in the real-time audio mixer: one mono 48 kHz stream at a
  time, cut with a short fade, pausable, ducking music and ambience, with a
  measured output level (`AudioHost.submit_speech` and related methods).
- English documentation: README, Getting Started, Architecture,
  Contributing, and API reference reorganized by module.
- Documentation checker (`scripts/check_docs`) verifying that all
  public items are documented and no French text remains.
- Crowd example and GPU benchmark (`examples/crowd/`, `scripts/benchmark`): N animated
  cyborgs with staggered poses in one instanced draw on the full HDR deferred path
  (shadow map, pyramid bloom, SSAO, FXAA, grading, dithering, isometric camera), with
  windowed, headless PNG and `--bench` matrix modes reporting per-pass GPU timestamps,
  CPU submit times, draw calls and submitted triangles; method and limits in
  `docs/BENCHMARKS.md`.

## 0.1.0

Initial public version of the SANG library, extracted from the
Directive project's engine spike.

### Added
- Deterministic fixed-timestep simulation (60 Hz) with replay
  verification.
- Reusable fixed clock independent of UI timers.
- Perspective, isometric orthographic, and dynamic orbit cameras.
- glTF 2.0 loader with skeletal animation (CPU and GPU skinning).
- GPU 3D rendering pipeline: forward path with depth buffer and
  hardware clipping, deferred HDR path with G-buffer, PBR lighting,
  shadow maps (PCF/PCSS), bloom, environment lighting, post-processing
  (SSAO, FXAA, grading), and transparent effects.
- Native mouse input with screen-to-XZ picking.
- Procedural audio with 32-voice mixer and ALSA output.
- 2D collisions on the XZ plane and procedural terrain generation.
- Demo viewer with headless PNG capture.

### Platform
- Linux x86-64, Wayland/XCB, Vulkan (wgpu-native 29.0.1.1).