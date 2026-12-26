# Getting Started with SANG

This guide takes you from an empty directory to a window displaying an
animated 3D model, using SANG as a library.

## Prerequisites

Install the following before starting:

- **Blood** 0.0.23 — see [blood-lang.org](https://blood-lang.org) for
  installation instructions.
- **Clang** (C23 support) for compiling FFI C sources.
- **Vulkan** driver and **wgpu-native** 29.0.1.1
  (libwgpu_native.so).
- **ALSA** development files (libasound2-dev on Debian/Ubuntu).
- **libjpeg, libpng, zlib** development files.

Verify your Blood installation:

```sh
blood --version
# expected: 0.0.23
```

## Step 1: Create your game package

Create a directory for your game:

```sh
mkdir my_game && cd my_game
```

Create package.blood:

```
Package {
    name: "my_game"
    deps: [
        Dep { name: "sang" },
        Dep { name: "math" },
        Dep { name: "ui", allow_ffi: true },
    ]
}
```

## Step 2: Set up the workspace

Create workspace.blood at the root, listing your game and SANG as
members. Adjust paths to point at your SANG checkout:

```
Workspace {
    members: [
        "my_game",
        "../sang/sang",
        "../sang/vendor/math",
        "../sang/vendor/ui",
        "../sang/vendor/abi",
    ]
    default: ["my_game"]
}
```

## Step 3: Write the game loop

Create main.blood in your package. This example opens a window,
loads a rigged GLB model, and animates it with a fixed-timestep loop:

```blood
namespace my_game

use sang
use ui

pub fn main() needs { ui.WindowHost, std.sys.Stdio } {
    let sh = ui.Window.open(960.0f32, 600.0f32, "My Game",
        ui.tokens.Theme.Dark, ui.SurfaceMode.Windowed {})
    defer sh.close()

    // Fixed-timestep clock: 60 Hz simulation, bounded catch-up.
    let clock = sang.fixed_clock(0u64, 4u64)
    let state = sang.EngineState {}

    // Load a rigged GLB scene (multi-primitive, with clips).
    let scene_result = sang.glb_load_rigged_scene_file("assets/model.glb")
    let scene = match scene_result {
        .Ok(s) => s,
        .Err(e) => {
            let _ = print_out("load failed: " + sang.glb_error_message(e) + "\n")
            return
        },
    }

    // Attach the GPU 3D pass to the window device.
    if !sang.gpu_attach(ui.Window.host_handle(sh)) {
        let _ = print_out("gpu attach failed: " + sang.gpu_last_error() + "\n")
        return
    }
    defer sang.gpu_detach()

    let running = true
    while running {
        let now = std.sys.monotonic_ns()
        let (next_clock, advance) = sang.advance_fixed(mut clock, now)
        clock = next_clock

        // Run zero or more fixed simulation steps.
        for _ in 0..advance.steps {
            state = sang.tick(mut state)
        }

        // Submit the animated scene to the GPU 3D pass.
        sang.gpu_begin_frame()
        let cam = sang.iso_camera(math.Vec3.ZERO, 8.0f32, 4.0f32)
        let vp = sang.ortho_view_projection(cam, 960.0f32, 600.0f32)
        sang.gpu_set_view_proj(vp)
        let transform = sang.ModelTransform {}
        let _ = sang.gpu_submit_rigged_scene(scene, transform)

        // Present (3D pass encodes before the UI pass).
        let no_text: Vec<u8> = []
        let _ = ui.Window.flush(mut sh, no_text.view_of(),
            ui.engine.FrameKind.Paint {}, true)
    }
}
```

## Step 4: Build and run

```sh
blood build my_game.main --release -o out/my_game
env -u LD_LIBRARY_PATH ./out/my_game
```

## Next steps

- Read [docs/ARCHITECTURE.md](ARCHITECTURE.md) to understand the engine
  layers and the frame path.
- Read [docs/API.md](API.md) for the full API reference.
- Look at viewer/main.blood in the SANG repository for a complete
  example with input handling, camera controls, and multiple rendering
  paths.
