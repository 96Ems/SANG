# Changelog

All notable changes to SANG are documented here. The project does
not guarantee backward compatibility before 1.0.

## Unreleased

### Added
- Procedural surfaces (`procgen_surface.blood`): deterministic hashes, a
  triangle batcher bucketed by material that yields a `GlbStaticScene`, and a
  street grid with wall, run and variant queries.
- Speech channel in the real-time audio mixer: one mono 48 kHz stream at a
  time, cut with a short fade, pausable, ducking music and ambience, with a
  measured output level (`AudioHost.submit_speech` and related methods).
- English documentation: README, Getting Started, Architecture,
  Contributing, and API reference reorganized by module.
- Documentation checker (`scripts/check_docs`) verifying that all
  public items are documented and no French text remains.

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