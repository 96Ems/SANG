# Getting Started with SANG

This guide takes you from an empty directory to running code that uses
SANG's simulation, clock, and camera APIs.

## Prerequisites

- **Blood** 0.0.26 — see [blood-lang.org](https://blood-lang.org)
- **Clang** 19 or later (C23, `#embed`) for FFI C sources
- **Vulkan** driver and **wgpu-native** 29.0.1.1
- **ALSA** development files
- **libvorbis** development files

Verify your Blood installation:

```sh
blood --version
# expected: 0.0.26
```

## Step 1: Create your game package

```sh
mkdir my_game && cd my_game
```

Create `package.blood`:

```
Package {
    name: "my_game"
    deps: [
        Dep { name: "minimal" },
        Dep { name: "sang.core.time" },
        Dep { name: "sang.render" },
        Dep { name: "math" },
    ]
}
```

## Step 2: Set up the workspace

Create `workspace.blood` at the root:

```
Workspace {
    members: [
        "my_game",
        "../sang/examples/minimal",
        "../sang/sang/core/time",
        "../sang/sang/render",
        "../sang/sang/core/render_api",
        "../sang/sang/assets/textures",
        "../sang/sang/assets/gltf",
        "../sang/sang/tools/profiler_cpu",
        "../sang/sang/tools/profiler_gpu",
        "../sang/sang/platform/gpu",
        "../sang/vendor/image",
        "../sang/vendor/math",
        "../sang/vendor/ui",
        "../sang/vendor/abi",
    ]
    default: ["my_game"]
}
```

## Step 3: Write your first simulation

Create `main.blood`. This example demonstrates deterministic
fixed-timestep simulation — the foundation of every SANG game:

```blood
namespace my_game

fn simulate(steps: u64) -> minimal.EngineState {
    let state = minimal.EngineState {}
    let state = minimal.apply_input(mut state, .Right)
    for _ in 0..steps { state = minimal.tick(mut state) }
    let state = minimal.apply_input(mut state, .Up)
    for _ in 0..steps { state = minimal.tick(mut state) }
    state
}

test "my_game: simulation is deterministic" {
    let a = simulate(30u64)
    let b = simulate(30u64)
    assert minimal.same_state(a, b)
    assert a.tick == 60u64
}

test "my_game: fixed clock bounds catch-up" {
    let clock = sang.core.time.fixed_clock(0u64, 4u64)
    let (next_clock, advance) = sang.core.time.advance_fixed(mut clock, 100_000_000u64)
    assert advance.steps <= 4u64
    assert advance.steps > 0u64
}

test "my_game: isometric camera projects world to screen" {
    let cam = sang.render.iso_camera(math.Vec3.ZERO, 10.0f32, 5.0f32)
    let vp = sang.render.ortho_view_projection(cam, 960.0f32, 600.0f32)
    let p = sang.render.project_point(vp, math.Vec3.ZERO, 960.0f32, 600.0f32)
    assert p.visible
}
```

## Step 4: Build and run

```sh
blood test --release my_game
```

All tests pass. The simulation is deterministic: same inputs always
produce the same state, bit for bit.

## Step 5: Add rendering

To display 3D models, attach the GPU pass to a window. See
[`examples/minimal/`](../examples/minimal/) for a complete example and
the demo viewer (`viewer/`) in the SANG repository for every rendering
path:

```sh
./scripts/blood build sang_viewer.main --release -o out/sang-viewer
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb
```

## Next steps

- Read [ARCHITECTURE.md](ARCHITECTURE.md) for the engine layers and
  frame path.
- Build scenes without a UI: read [SCENES.md](SCENES.md) for the `.scene`
  format and check rules, [CLI.md](CLI.md) for the `sang` command and
  `--json` contract, and [api/scene.md](api/scene.md) for the `sang.scene.scene_*`
  API.
- Read [API reference](api/index.md) for the full API reference, organized by module
  in [`api/`](api/).
- Explore `viewer/main.blood` in the SANG repository for input handling,
  camera controls, and all rendering paths.