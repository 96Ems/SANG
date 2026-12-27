# Changelog

All notable changes to SANG are documented here. The project does
not guarantee backward compatibility before 1.0.

## Unreleased

### Added
- Measured rig contact points (rig_points.blood): palm, sole, heel and toe measured on the mesh skinned to a bone (dominant skin joint), returned in the bone local frame for FootContact locals and hand sphere centers; validated on the delivered cyborg rig (pose-independent locals, deterministic, safe on unknown bones).
- GPU headless weapon contact proof (examples/weapon_proof): perspective z-buffer render boards (side and top views, 8 approach columns with and without correction, one column at exactly 0.40 m of tip penetration) and a 60-frame walk-along sequence writing the measured weapon angle curve.
- Visual physics demo and benchmark (`examples/physics`): CPU-only renderer that poses a delivered rig with and without the contact pipeline (PNG pair and a measured penetration report) and times each pipeline phase per character in release (100 characters, engaged and open worlds).
- Visual weapon contact (weapon_contact.blood): capsule vs solids with bounded read-only searches — the weapon raises (barrel up) or retracts along the contact normal, the two-hand grip is kept through the grip offset, elbows stay on their pole side, and the caller-owned smoothed state gives hysteresis and a progressive return. Worst measured residual over 293 engaged seeded scenarios: 0.0 (limit 1 cm).
- Visual limb IK and body contact (body_contact.blood): two-bone IK transposed from the asset-pipeline solver (common hinge axis, bounded reach, deterministic fallbacks), pose writes that update whole subtrees including half nodes, feet planted on the ground with bounded smoothed pelvis drop and slope-limited sole pitch, hands pushed out of solids along the contact normal. Validated against the Python reference (500 cases, max deviation 4e-7) and 5000 seeded random cases.
- Deterministic 3D volumes for visual physics (solids.blood): yaw-oriented boxes with height, ground height queries that never climb roofs, sphere and capsule contacts, sphere sweeps and rays, and an XZ grid broad-phase with reusable scratch buffers.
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
- Occlusion cutout along a ground path (`gpu_fx_set_cutout_path`,
  `gpu_fx_set_cutout_prop`): what hides a lane opens up to a given height, in
  one outline with the disc. The edge is smooth and darkened, no longer
  dithered; `fx_bayer_threshold`, `fx_cutout_threshold`, `fx_cutout_coverage`
  and `fx_cutout_discard` are gone.
- `FxDecal.reveal`: only flagged ground decals show behind fixed scenery, as an
  even tint. Every hidden decal used to be redrawn in grain through anything
  more than 2.5 m in front of it, large characters included.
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