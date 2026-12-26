# Viewer and Tools

Demo viewer, game loop example, and utility functions.

## Demo viewer — `viewer/` (package `sang_viewer`)

Executable that loads a GLB and animates it in a native window, with
headless PNG capture. Demonstrates every rendering path.

```sh
./scripts/blood build sang_viewer.main --release -o out/sang-viewer
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb
```

### Command-line options

| Option | Description |
|---|---|
| `--model <file.glb>` | model to load (required unless `--depth-demo`) |
| `--clip <name\|index>` | clip to animate (default: 0) |
| `--list-clips` | list model clips and exit |
| `--run-ms <n>` | exit after n ms and print summary |
| `--headless-render <png>` | headless PNG render without window |
| `--frames <n>` | frame count for `--headless-render` (default: 1) |
| `--gpu-3d` | GPU 3D path (depth + clipping) instead of 2D |
| `--gpu-skinning` | GPU skinning + instancing path |
| `--instances <n>` | instance count with `--gpu-skinning` (1..256) |
| `--hdr-pbr` | HDR deferred PBR path (requires multi-primitive rigged scene) |
| `--shadows` | directional shadow map (with `--hdr-pbr`) |
| `--bloom` | HDR bloom (with `--hdr-pbr`) |
| `--ssao` | SSAO post-processing (with `--hdr-pbr`) |
| `--fxaa` | FXAA antialiasing (with `--hdr-pbr`) |
| `--hdr-env` | analytical IBL environment (with `--hdr-pbr`) |
| `--hdr-fog` | distance + height fog (with `--hdr-pbr`) |
| `--textures` | sample embedded baseColor textures |
| `--gpu-timings` | real GPU timestamps (windowed `--hdr-pbr`) |
| `--depth-demo` | synthetic geometry proof (headless PNG) |
| `--fx-demo` | transparent FX demonstrations (headless) |
| `--lineup-demo` | multi-model proof scene |

### Keys (classic path)

Arrows = ground movement, A/E = yaw, T = tint, N/P = next/previous clip,
Space = pause, R = reset, F = follow, F12 = debug, Esc = quit.

### Keys (`--hdr-pbr` windowed)

Esc/close = quit, Space = pause/resume, N/P = clip +/-1 from `--clip`.
Arrows/A/E/T/R/F/F12 **not** wired on this path.

## Game loop example

```blood
// At the game root:
let clock = fixed_clock(std.sys.Clock.now(), 5u64)

// Each frame:
let next = advance_fixed(mut clock, now_ns)
for _ in 0..next.1.steps { state = game_tick(mut state) }
render(state)
clock = next.0
```

No timer chain: explicit loop + `advance_fixed`. The simulation runs at
a fixed 60 Hz regardless of frame rate; catch-up is bounded by
`max_steps`.

## Scene frost

`ui.Style.scene_frost` — frosted glass effect on the scene (Linux/wgpu).
A UI-level effect, not part of the sang package.