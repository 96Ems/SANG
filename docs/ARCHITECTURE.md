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
|  FFI C sources             |  gpu_rhi.c, audio_host.c,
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
| `gpu_rhi.c` | Execution layer over wgpu-native: creates objects from descriptors, replays command buffers | `sang_gpu_*` |
| `gpu_window_linux.c` | Pre-pass hook of the Linux window, behind `gpu_window.h` | none |
| `audio_host.c` | Lock-free rings, clip memory, null mode; hands blocks to the Blood mixer | `sang_audio_*` |
| `audio_alsa.c` | Linux output and its thread, behind `audio_device.h` | none |
| `ogg_vorbis.c` | OGG/Vorbis decoding (libvorbisfile) | `sang_ogg_*` |

The FFI boundary is declared in `sang/package.blood`. The sandbox is
not disabled; C sources are compiled with the workspace's compiler
wrapper (`tools/wgpu-cc`).

All game-facing logic — simulation, cameras, GLB parsing, scene
graph, animation sampling, texture decoding and mipmaps — is pure Blood, and
so is the whole renderer. C is used only where direct hardware access (GPU,
audio device) requires it.

## Renderer

Blood owns the frame: which passes run, with which pipelines, what is culled,
sorted, batched and uploaded, and every shader. `gpu_rhi.c` holds no shader and
takes no rendering decision; it is the only file that names wgpu-native.

| File | Role |
|---|---|
| `gpu_host.blood` | The FFI service: descriptors, format and state codes, command buffer |
| `gpu_graph.blood` | State of a frame, creation helpers, lifetime scopes, pipeline builders |
| `gpu_frame.blood` | Entry point of the hook, order of the passes, prewarm, offscreen capture |
| `gpu_geometry.blood` | Static and skinned geometry, culling, batching, shadow map, cutout |
| `gpu_textures.blood` | Texture objects and their bind groups |
| `gpu_lighting.blood` | G-buffer, deferred lighting, environment, reflections, light volume |
| `gpu_effects.blood` | Post-processing, bloom, transparent effects, render scale, timestamps |
| `gpu_models.blood`, `gpu_state.blood`, `gpu_values.blood` | Uploaded models, settings and counters, input checks |
| `gpu_wgsl_*.blood` | Shaders |

Three rules keep the boundary cheap:

- **Commands are grouped.** A pass is recorded in Blood as `u32` words
  (`GpuCommands`) and replayed by one `run` call, whatever the number of draws.
- **Bulk data does not cross twice.** Meshes, instances and palettes are handed
  over as slices; per-frame arrays are uploaded in one write each.
- **Objects belong to scopes.** Every GPU object is created in a numbered scope,
  and releasing a scope releases what it holds. Losing the device releases all.

A backend other than wgpu-native replaces `gpu_rhi.c`; if it does not read WGSL,
it also has to translate the shaders.

## Porting to another system

Only Linux is built and tested. What depends on the system is behind two
headers, so that a port adds files instead of changing the engine:

| Interface | Linux | Without an implementation |
|---|---|---|
| `gpu_window.h`: run a function before the interface is drawn, on the device, encoder and target of the window | `gpu_window_linux.c` | `gpu_window_none.c`: `gpu_attach` fails with `GPU_ERR_NO_HOST` |
| `audio_device.h`: open, start and close a 48 kHz stereo output that pulls blocks from its own thread | `audio_alsa.c` | `audio_device_none.c`: `AudioHost.open` fails, null mode works |

A port adds its section to `sang/package.blood` with `gpu_rhi.c`,
`audio_host.c`, `ogg_vorbis.c` and one file per interface. The larger part of
the work is in the window host of `vendor/ui`: it presents with Metal on macOS
and Direct3D 12 on Windows, and has to offer a WebGPU device for the 3D pass.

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
