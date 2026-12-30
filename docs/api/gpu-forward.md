# GPU Forward Path

Real 3D rendering on the host's device via wgpu-native. Native depth
buffer, hardware clipping, indexed mesh submission, render scale, and
offscreen capture.

## GPU 3D pass — `gpu.blood`, `gpu_clip.blood`, `gpu_frame.blood`

The renderer (`sang/render/gpu_frame.blood`, package `sang.render`, see
[Architecture](../ARCHITECTURE.md)) attaches to the ui host via the
generic `blood_linux_pre_next` hook: the 3D pass encodes **before** the HUD
on the same device/queue/target (the UI pass does `loadOp Load`), with no
CPU readback or per-frame image upload. Headless PNG goes through this
same GPU pass.

```blood
// At the game root: provide { sang.platform.gpu.GpuHostLive } (like ui.WindowHost).
// After opening the host, before sh.close() (LIFO defers: detach first):
let ok = sang.scene.render.gpu_attach(ui.Window.host_handle(sh))
defer sang.scene.render.gpu_detach()

// Each frame, BEFORE the ui present:
sang.render.gpu_begin_frame()
sang.render.gpu_set_camera_ortho(cam, width, height)      // or gpu_set_camera (perspective)
let _ = sang.render.gpu_submit_rigged_scene(skinned, transform)
let _ = sh.present(mut scene, kind, active)        // the 3D pass triggers here
```

### Key types

| Item | Signature |
|---|---|
| `GpuVertex` | `@repr(C)` `{ position: Vec3, normal: Vec3, uv: Vec2, material_index: u32 }` (36 bytes) |
| `GpuMaterial` | `@repr(C)` `{ base_color: Vec4, emissive: Vec4, metallic, roughness, pad0, pad1 }` (48 bytes, **linear** colors) |
| `GPU_KEEP_MATERIAL` | constant — preserves each vertex's material index |

### Submission

| Item | Signature |
|---|---|
| `gpu_submit_mesh` | `(verts: [GpuVertex], indices: [u32], material_index) -> bool` — mesh-local indices (auto-rebased) |
| `gpu_set_materials` | `([GpuMaterial]) -> bool` — out-of-table index clamped shader-side |
| `gpu_submit_rigged_scene` | `(skinned: GlbSkinnedRiggedScene, transform) -> u64` — material table from glTF + all primitives |
| `gpu_submit_static_scene` | `(scene: GlbStaticScene, transform) -> u64` — same for static scenes |
| `gpu_submit_skinned` | `(skinned: GlbSkinned, material: GpuMaterial, transform) -> bool` — legacy single-primitive model |
| `gpu_bake_rigged_primitive` | `(prim: GlbSkinnedRiggedPrimitive, material_index, transform) -> Vec<GpuVertex>` — bakes instance transform; real UVs from TEXCOORD_0 |

### Uniforms

| Item | Signature |
|---|---|
| `gpu_set_view_proj` | `(math.Mat4)` — column-major |
| `gpu_set_eye` | `(Vec3)` |
| `gpu_set_light_dir` | `(Vec3)` |
| `gpu_set_clear_color` | `(r, g, b, a)` — linear |
| `gpu_set_ambient` | `(Vec3)` |
| `gpu_set_camera_ortho` | `(cam: OrthoCamera, w, h)` — convenience |
| `gpu_set_camera` | `(cam: Camera, w, h)` — perspective convenience |

### Frame lifecycle

| Item | Signature |
|---|---|
| `gpu_attach` | `(host_handle) -> bool` — attach to host device |
| `gpu_detach` | `()` — **required before host close** |
| `gpu_begin_frame` | `()` — reset per-frame state |
| `gpu_frame_stats` | `() -> GpuFrameStats` — counters (`frames_rendered`, `gpu_ready`) |
| `gpu_last_error` | `() -> u32` — 0=ok, 1/2/4/5=errors |
| `gpu_reset` | `()` — full reset including overflow |

### CPU reference clipping — `gpu_clip.blood`

Geometric ground truth for hardware clipping ("zo" convention
`0 <= z <= w`, `w > 0`):

| Item | Signature |
|---|---|
| `clip_triangle_near_far` | `(a, b, c: math.Vec4) -> Vec<math.Vec4>` — Sutherland-Hodgman homogeneous against near (`z >= 0`) then far (`z <= w`); 0 to 4 vertices |
| `clip_inside_near_far` | `(v: math.Vec4, eps: f32) -> bool` |
| `clip_to_screen` | `(v: math.Vec4, width, height) -> math.Vec2` — viewport projection (Y down) |

### Honest limits

- One renderer per process (singleton).
- Opaque output (no transparency blending).
- No configured culling (`cullMode None`, back faces shaded with flipped normal).
- Lambertian diffuse + ambient + emissive + approximate Blinn specular
  driven by metallic/roughness — **not yet** full PBR (Cook-Torrance BRDF,
  IBL), shadows, glow/bloom, GI, or offscreen HDR.
- No textures outside the opt-in texture path (real UVs read from
  TEXCOORD_0, baseColor sampling opt-in).
- `blood_ui_adopt` disarms the pre-pass hook (re-attach after an adopt).
- `gpu_detach()` is required before host close.
- The historical 2D path (`glb_triangles*`, `View.tris`,
  `rasterize_triangles_rgb`) is **unchanged** and remains the default.

### Render scale

`gpu_set_render_scale(scale: f32)` — renders the 3D scene at a scaled
resolution then upscales. Scale 1.0 = native. Below 1.0 renders fewer
pixels then upscales (bicubic Catmull-Rom). Accepted range 0.5..3.0.
The UI stays at native resolution.

### Offscreen capture

`gpu_offscreen_capture(w, h) -> Option<Vec<u8>>` renders the staged frame
(same HDR path as the pre-pass) into a temporary texture in host format
and returns `w*h*4` bytes RGBA8 sRGB straight-alpha. Synchronous, only
for cached portraits/previews (never per frame); device required (a
present since `gpu_attach`), `frames_rendered` unchanged, `.None` failure
(code 20) otherwise. UI side: `ui.Window.upload_image` / `replace_image`
+ `View.image`.