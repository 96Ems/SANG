# Getting Started with SANG

This guide takes you from an empty directory to a project that uses SANG's
simulation, clock, camera and rendering packages.

## Prerequisites

- **Blood** 0.0.30 — see [blood-lang.org](https://blood-lang.org)
- **Clang** 19 or later (C23, `#embed`) for FFI C sources
- **Vulkan** driver and **wgpu-native** 29.0.1.1 — the runtime library
  (`libwgpu_native.so` / `wgpu_native.dll`) must sit next to the executables that
  link the GPU host (`sang`, `sang-mcp`, the viewer) or on the loader path; on
  Windows ship `dxcompiler.dll` and `dxil.dll` too (D3D12 shader compilation).
- **ALSA** development files
- **libvorbis** development files

Verify your Blood installation:

```sh
blood --version
# expected: 0.0.30
```

## Step 1: Lay out the project

SANG is a multi-package workspace, not a single `sang` library package.
Create a project directory, put your game package in `game/` and place a SANG
checkout inside the same workspace under `vendor/sang/` (a copy or a Git
submodule):

```text
my-game/
  workspace.blood
  game/
    package.blood
    main.blood
  vendor/sang/          # SANG repository checkout
    sang/
    sang_physics/
    vendor/
    examples/
    ...
```

```sh
mkdir -p my-game/game my-game/vendor
cp -r /path/to/sang my-game/vendor/sang
cd my-game
```

Create `game/package.blood`. It declares only the packages the game uses
directly:

```blood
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

Create `workspace.blood` at the project root. Besides `game`, list every
SANG package in the dependency closure as a member, plus the vendored
dependencies (including `vendor/verify`, which vendored packages name in
their tests):

```blood
Workspace {
    toolchain: "0.0.30"
    members: [
        "game",
        "vendor/sang/examples/minimal",
        "vendor/sang/sang/core/time",
        "vendor/sang/sang/tools/profiler_cpu",
        "vendor/sang/sang/tools/profiler_gpu",
        "vendor/sang/sang/core/platform_api",
        "vendor/sang/sang/core/render_api",
        "vendor/sang/sang/core/base",
        "vendor/sang/sang/core/input",
        "vendor/sang/sang/assets/gltf",
        "vendor/sang/sang/assets/textures",
        "vendor/sang/sang/render",
        "vendor/sang/vendor/image",
        "vendor/sang/vendor/math",
        "vendor/sang/vendor/ui",
        "vendor/sang/vendor/abi",
        "vendor/sang/vendor/ui.authority",
        "vendor/sang/vendor/ui.doc",
        "vendor/sang/vendor/ui.handoff",
        "vendor/sang/vendor/ui.render_plan",
        "vendor/sang/vendor/ui.tokens",
        "vendor/sang/vendor/verify",
    ]
}
```

Workspace members must be real directories inside the workspace root (not
symbolic links, and not `../sang` paths outside it). Packages that provide
or consume a service from an FFI package — for example a program that
provides `sang.platform.gpu.GpuHostLive`, `ui.WindowHost` or
`sang.platform.audio.AudioHostLive` — add `allow_ffi: true` on that
dependency (`Dep { name: "sang.platform.gpu", allow_ffi: true }`).

## Step 3: Write your first simulation

Create `game/main.blood`. This example demonstrates deterministic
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

From the project root:

```sh
blood test --release my_game
```

All three tests pass. The simulation is deterministic: same inputs always
produce the same state, bit for bit.

## Step 5: Add rendering

To display 3D models, add the window and GPU platform packages to the
workspace (`sang/platform/gpu`, `sang/platform/window`, `sang/platform/audio`,
`sang/scene/render`, `sang/core/resources` and the scene packages they
need), list them in your package with `allow_ffi: true` where you provide
their services, and attach the GPU pass to a window. See
[`examples/minimal/`](../examples/minimal/) for the timing/camera witness
and the demo viewer (`viewer/`) in the SANG repository for every rendering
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
  `--json` contract, and [api/scene.md](api/scene.md) for the
  `sang.scene.scene_*` API.
- Read [API reference](api/index.md) for the full API reference, organized by
  package in [`api/`](api/).
- Explore `viewer/main.blood` in the SANG repository for input handling,
  camera controls, and all rendering paths.
