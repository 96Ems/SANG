# Viewer and Tools

Demo viewer, frosted glass UI, windowed HDR loop, and game loop example.

## Frosted glass on the scene — `ui.Style.scene_frost`, Linux/wgpu

A UI panel lets the 3D scene show **blurred** behind it.

| Element | Signature / value |
|---|---|
| `ui.Style.scene_frost` | `f32` 0..1, default 0 (off): fraction by which the box **own** fill fades in favor of the blurred scene |
| `ui.QUAD_SCENE_FROST` | `128u32`, encoded quad flag (with `QUAD_FROST`) |
| `ui.engine.scene_frosted` | `(q: QuadInst, frost: f32, opacity: f32) -> QuadInst` |

```blood
let glass = v.style(ui.Style {
    bg: .Some(ui.Color.srgb(14u8, 21u8, 30u8, 0.80f32)), // fallback rendering
    scene_frost: 0.6f32,                                  // with blur: 0.80 x 0.4 tint
    glass: ui.Glass.Surface,
    radius: 7.0f32,
})
```

**Contract.** The declared color is the rendering **without** blur. With
blur, the fill is multiplied by `1 - scene_frost` and the blurred scene is
laid underneath; borders, reflections, glow and children keep their
strength. The box paints exactly as declared when blur does not exist: no
armed pre-pass (`blood_linux_pre_next`, therefore no 3D renderer), window
surface without `TextureBinding` usage, or other backend. The application
turns the effect off (low quality) by declaring `scene_frost: 0`: there is
no global setting.

**What is blurred.** Only what the pre-pass drew. UI located under the box
does not appear in it: at high `scene_frost`, a panel placed on another
shows the scene, not the panel below. Highlights are compressed
(`rgb / (1 + 4 * luminance)`) so that light text remains readable above a
streetlamp or flame; a fixed grain masks the enlargement.

**Cost.** Zero if no quad of the frame carries the flag. Otherwise, **once
per frame**, regardless of panel count: target -> 1/4 -> 1/8 -> 1/16 ->
1/8 -> 1/4 (five small passes, "dual" filtering), then one sample per
panel pixel, in the quad itself. The bloom pyramid is not reused: it only
contains thresholded HDR highlights, not the scene image, and bloom is off
by default.

**On Mac**, a frosted overlay quad receives the `QUAD_FROST` blur at the
box opacity; the base layer is unchanged. `scene_frost` has not been
compiled or verified on Mac and Windows.

Tests: `sang/host_tests/gpu_backdrop_tests.blood` (path encoding; pixel proof on a
real pre-pass, and exact replacement without pre-pass).

## Demo viewer — `viewer/` (package `sang_viewer`)

**Consumer** executable of the library (the `main` is not in the `sang`
package). Native window, iso camera, animation by `advance_fixed` without
timer chains (`scene.invalidate()` when animation advances outside ui
messages).

```sh
./scripts/blood build sang_viewer.main --release -o out/sang-viewer
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --list-clips
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --clip Idle
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/Fox.glb --clip Run --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --list-clips
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --headless-render out/idle.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --pick-debug 480 300
# GPU 3D path:
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --gpu-3d
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --gpu-3d --headless-render out/cyborg-gpu.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --headless-render out/depth.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --flip-order --headless-render out/depth-flip.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --demo-hud --headless-render out/depth-hud.png --frames 2
# GPU skinning + instancing path:
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 4
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 4 --headless-render out/skin-4.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 20 --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --check-skin
env -u LD_LIBRARY_PATH ./out/sang-viewer --srgb-probe
# Legacy mono-primitive mobs on GPU skinning:
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --gpu-skinning --instances 4 --headless-render out/skin-goblin-4.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/Fox.glb --gpu-skinning --instances 12 --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/giant.glb --check-skin
# Mixed proof lineup (1 Cyborg + N Goblin + N Fox + N Giant, draws = 4 types):
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --instances 4 --headless-render out/lineup.png --frames 2
# HDR deferred + PBR path:
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --headless-render out/hdr.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-lights rim_moved --headless-render out/hdr-rim-moved.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-debug depth-ortho --headless-render out/hdr-depth-ortho.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-resize-demo --headless-render out/hdr-resize --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --hdr-pbr --instances 4 --run-ms 3000
# Directional shadow map + PCF (combined with --hdr-pbr):
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --headless-render out/hdr-shadow.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --hdr-lights key_moved --headless-render out/hdr-shadow-moved.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --hdr-debug shadow-vis --headless-render out/hdr-shadow-vis.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-time 0.9 --headless-render out/hdr-shadow-t09.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-resize-demo --shadows --headless-render out/hdr-resize-shadow --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --run-ms 3000
# PCSS + GPU timestamps (explicit flags):
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-pcss --headless-render out/hdr-pcss.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-pcss --shadow-lab --shadow-lab-height 1.2 --headless-render out/hdr-lab.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --gpu-timings --run-ms 2500
# HDR bloom (DISABLED by default, requires --hdr-pbr):
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --bloom --headless-render out/hdr-bloom.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --bloom --bloom-threshold 0.8 --bloom-intensity 1.5 --headless-render out/hdr-bloom-custom.png --frames 2
# Embedded baseColor textures (DISABLED by default, requires a GPU 3D path):
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --gpu-skinning --textures --headless-render out/goblin-tex.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/CesiumMan.glb --gpu-skinning --textures --headless-render out/cesium-tex.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --textures --headless-render out/cyborg-hdr-tex.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --hdr-pbr --textures --headless-render out/lineup-hdr-tex.png --frames 2 --instances 2
# Reproducible texture proofs (A/B SHA-256 + independent pixels + error paths):
./scripts/verify-r6-textures
# Windowed HDR loop fix: --clip wired everywhere, key auto-test, without --run-ms = loop until Esc:
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --clip walk --headless-render out/hdr-walk.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-self-test-keys
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --clip run
```

**Windowed `--hdr-pbr` loop ("Application not responding" fix)**:
`run_ms == 0` (default, **without** `--run-ms`) = loop **until Esc or
window close** — no more implicit budget; `run_ms > 0` = explicit budget
(verify, `presents == attempts` required). Host events are **polled each
iteration** (non-blocking `ui.Window.poll` — without this the window
manager declared the application "not responding"), and the clip
advances by `sang.core.time.fixed_clock`/`advance_fixed` (max 5 caught-up ticks, no
timer chain). **Controls wired in THIS path only**: Esc/close = quit
(exit 0 "user stop"), Space = pause/resume (resume without debt via
`fixed_reset`), N/P = next/previous clip **from the `--clip` selection**
(wrap); the classic path keys (arrows, A/E/T/R/F/F12) are **not** wired
here. `--clip <name|index>` is resolved after loading (`resolve_rigged_clip`
+ bounds validation) on **all** HDR paths (windowed, headless, resize) —
name and index give **byte-for-byte identical** PNGs, an invalid clip is
explicitly refused (exit 1). `--hdr-self-test-keys` (without `--run-ms`)
injects Space/N/P/'a'/Esc via the existing host API `post_event` into its
own window and **asserts end-to-end transitions** (post_event -> poll ->
EV_KEY/EV_TEXT scanner -> `hdr_loop_apply_key` chain) — reproducible proof
in `scripts/verify`; real OS keyboard validation remains to be done
interactively.

Options: `--model <glb>` (required unless `--depth-demo`), `--clip
<name|index>` (full name or suffix after `|`; **also resolved on
windowed/headless/resize `--hdr-pbr` paths** — explicit error if not
found or out of bounds), `--list-clips` (without window), `--run-ms <n>`
(presents/ticks/triangles summary; **without `--run-ms`, the windowed
`--hdr-pbr` loop runs until Esc/close** — no more implicit budget),
`--headless-render <png>` (PNG render without window — historical CPU, or
**GPU pass** with `--gpu-3d` / `--depth-demo`), `--frames <n>` (animation
time for headless), `--gpu-3d` (GPU 3D path: depth pass + near clipping of
the `sang.render` GPU pass composed under the HUD, transparent root background on this
path), `--gpu-skinning` (GPU skinning + N instances in ONE instanced draw
— multi-primitive rigged scene **or** legacy mono-primitive `GlbModel`
Goblin/Giant/Fox; with `--headless-render`, PNG capture + `draw_stats`
counters verified against the exact formula), `--instances <n>` (1..256,
with `--gpu-skinning`: instances at different poses/transforms/tints in
the same draw; with `--lineup-demo`: mobs per type, 1..64), `--lineup-demo`
(mixed proof scene: 1 armed Cyborg + N Goblin + N Fox + N Giant normalized
by height, **draws = 4 model types** — not one draw per entity;
`--headless-render` for PNG capture, `--run-ms` for native run),
`--check-skin` (GPU vs CPU equivalence by compute readback, several
clips/times, max |delta| printed, tolerance 1e-4), `--srgb-probe` (0.5
linear -> byte ~188 on forward paths, no model required), `--depth-demo`
(synthetic proof geometry: two crossing triangles + one triangle crossing
the near, headless render via the GPU pass + pixel probes on stdout),
`--flip-order` (with `--depth-demo`: reverses submission order — pixel
counts must remain identical), `--demo-hud` (with `--depth-demo`:
composes a yellow UI quad above the 3D), `--pick-debug <x> <y>` (displays
screen cursor, world ray, XZ point, dash direction — without window),
`--hdr-pbr` (HDR offscreen + deferred G-buffer + direct PBR + ACES, does
not replace forward paths), `--hdr-lights <preset>`
(all|key|key_moved|fill|rim|none|rim_moved), `--hdr-debug <view>`
(final|normal|albedo|depth|depth-ortho|emissive|metallic|roughness|
shadow-map|shadow-vis), `--hdr-resize-demo` (G-buffer/hdr_color recreation
on resize + shadow map stability), `--shadows` (directional shadow map +
PCF 3x3, **requires `--hdr-pbr`**; explicit non-zero exit if requested
without directional), `--shadow-bias <f>` / `--shadow-normal-offset <f>`
(defaults 0.002/0.02 justified by the measured sweep), `--shadow-size
<256..4096>` (default 1024, out-of-bounds -> warning + default),
`--shadow-time <s>` (frozen animation pose for the "animation drives the
shadow" proof), `--shadow-extents <f>` (light camera half-extents,
default 4.0), `--shadow-pcss` (directional PCSS mode — PCF 3x3 remains
the default; 8 fixed disk samples, non-configurable quality),
`--shadow-softness <f>` / `--shadow-max-radius <f>` (with `--shadow-pcss`:
source half-angle tan, default 0.01 ~ 0.573 deg; max radius in texels),
`--shadow-lab [--shadow-lab-height <f>]` (synthetic lab scene with occluder
at known height to measure contact vs far penumbra), `--gpu-timings` (real
GPU timestamps, with windowed `--hdr-pbr`: supported/period/per-pass
durations, post-present readback that perturbs pacing — documented;
explicit fail if unsupported), `--hdr-self-test-keys` (end-to-end auto-test
of windowed HDR loop keys, without `--run-ms`), `--help`. Automatic mode
detection: static (no skin/anim), legacy rigged (1 mesh), multi-mesh
rigged (`mesh_count > 1`).

## Game loop example

```blood
namespace my_game

fn frame(mut clock: FixedClock, mut cam: OrthoCamera, now_ns: u64, move input: (f32, f32)) -> (FixedClock, OrthoCamera) {
    let next = advance_fixed(mut clock, now_ns)
    for _ in 0..next.1.steps {
        // game_tick(mut state): fixed-step simulation
    }
    let move = ground_input_vector(cam, input.0, input.1)
    // state.position = state.position.add(move.scale(speed * FIXED_DT))
    cam = ortho_follow(cam, state.position)
    // let vp = ortho_view_projection(cam, w, h)
    // let tris = glb_triangles_ortho(skinned, cam, w, h, ModelTransform { position: state.position })
    // view.tris(tris.view_of())
    (next.0, cam)
}
```