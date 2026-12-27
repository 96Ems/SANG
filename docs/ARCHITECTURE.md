# SANG Architecture

## Overview

SANG is a library package (namespace `sang`, no entry point) in a Blood
workspace. A game consumes it as a dependency and owns the main loop,
the window, and the game state.

## Layers

```
+---------------------------+
|  Game (your code)          |  main loop, game state, input mapping
+---------------------------+
|  SANG library (sang/)      |  simulation, rendering, audio, tools
|  -------------------------|
|  engine, fixed_clock       |  deterministic 60 Hz simulation
|  collision, procgen        |  2D XZ physics, terrain generation
|  camera, ortho_camera,     |  perspective, isometric, orbit cameras
|  orbit_camera, mouse       |  input and picking
|  glb, glb_render,          |  glTF 2.0 loading, animation, skinning
|  glb_texture,              |  textures and materials
|  model_transform           |  instance transforms
|  gpu, gpu_skin, gpu_hdr,   |  GPU 3D pipeline (forward + deferred)
|  gpu_shadow, gpu_pcss,     |  shadows, bloom, environment, post-FX
|  gpu_bloom, gpu_env,       |
|  gpu_post, gpu_fx,         |
|  gpu_tex, gpu_timing,      |
|  gpu_clip                  |
|  audio, wav                |  procedural audio, mixer, WAV decoding
|  debug, interaction,       |  metrics, input aggregation
|  hdr_loop, hdr_math        |  HDR loop helpers
+---------------------------+
|  FFI C sources             |  gpu_renderer.c, audio_host.c,
|  (sang/*.c)                |  audio_alsa.c, ogg_vorbis.c
+---------------------------+
|  Vendored dependencies     |  image, math, ui, abi, verify (vendor/)
+---------------------------+
|  Host platform             |  Linux, Wayland/XCB, Vulkan,
|                            |  wgpu-native, ALSA
+---------------------------+
```

## Path of a frame

1. **Input**: the host delivers raw events. `mouse.blood` derives
   mouse state; the game maps inputs to actions.
2. **Simulation**: `advance_fixed()` converts elapsed time into a
   bounded number of fixed steps. Each step calls the game's tick
   function, which uses `engine.blood` primitives. Simulation is
   deterministic: same seed + same inputs = same final state.
3. **Animation**: the game advances animation clip time and computes
   bone matrices (CPU skinning via `glb.blood`, or GPU skinning via
   `gpu_skin.blood`).
4. **Rendering**: the game calls `gpu_begin_frame()`, sets camera
   uniforms, submits meshes (static, skinned, or rigged scenes), then
   presents. The 3D pass encodes before the UI HUD on the same
   encoder — no CPU readback, no per-frame image upload.
5. **Audio**: the game triggers sounds; `audio.blood` mixes them into
   the output stream: `audio_rt.blood` runs `audio_mix.blood` in the thread
   of the device, one call per block.

## Determinism

The simulation layer (`engine.blood`, `fixed_clock.blood`,
`collision.blood`, `procgen.blood`) is fully deterministic:

- Fixed 60 Hz timestep — no variable delta time in simulation.
- `same_state()` compares state bits for replay verification.
- `procgen.blood` generates terrain from integer seeds.
- Catch-up is bounded; excess time is dropped, never spirals.

Rendering is not bit-deterministic across GPUs, but the simulation
that drives it is.

## C / Blood boundary

C (C23) holds what needs a native handle or a thread boundary, and is
exposed to Blood via FFI:

| C file | Role | FFI symbols |
|---|---|---|
| `gpu_renderer.c` | GPU 3D pipeline (wgpu-native) | `sang_gpu_*` |
| `audio_host.c` | Lock-free rings, clip memory, null mode; hands blocks to the Blood mixer | `sang_audio_*` |
| `audio_alsa.c` | Linux output and its thread, behind `audio_device.h` | none |
| `ogg_vorbis.c` | OGG/Vorbis decoding (libvorbisfile) | `sang_ogg_*` |

The FFI boundary is declared in `sang/package.blood`. The sandbox is
not disabled; C sources are compiled with the workspace's compiler
wrapper (`tools/wgpu-cc`).

All game-facing logic — simulation, cameras, GLB parsing, scene
graph, animation sampling, texture decoding and mipmaps — is pure Blood. C is used only where
direct hardware access (GPU, audio device) requires it.

## Workspace layout

```
workspace.blood          members: sang, viewer, vendor/*
sang/                    the library package
  package.blood          deps: math, ui (allow_ffi)
  *.blood                Blood sources and *_tests.blood
  *.c, *.h               FFI C sources
viewer/                  demo executable (sang_viewer.main)
vendor/                  vendored dependencies
  math/                  math types (Vec3, Mat4, ...)
  ui/                    window, 2D rendering, text
  abi/                   host ABI definitions
  verify/                verification helpers
```
