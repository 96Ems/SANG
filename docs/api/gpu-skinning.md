# GPU Skinning and Instancing

GPU-side skeletal animation with batched instanced draws.

## GPU skinning + instancing — `gpu_skin.blood`, `gpu_renderer.c`

Moves skinning out of the hot frame and batches instance waves: primitives
of a rigged scene are **merged into vertex/index buffers with per-vertex
material index, uploaded ONCE**; each frame, **only instances (model
transform, tint, `palette_base`) and joint palettes are re-uploaded** —
never vertices. The vertex shader does 4-influence skinning (same
semantics as `glb_rigged_scene_skin`: weights <= 0 ignored, division by
`wsum` if `wsum > 1e-6`, bind pose fallback otherwise) **then** applies
the instance model transform. **ONE instanced indexed draw per model
TYPE** draws all its instances (different transforms/tints/poses) in the
same draw.

Architecture: **vertex pulling in storage** — the vertex shader reads
vertices from a storage buffer indexed by `@builtin(vertex_index)`; no
vertex buffer or attribute layout. Layout is the WGSL struct `SkinVertex`
(**96 bytes, explicit padding — never `array<vec3>` in storage**, WGSL
stride 16 vs 12 in C), shared with the readback compute. The WGSL
skinning function is a **single source text** inserted into render and
compute modules: it cannot diverge.

```blood
// 1. once, at load time (pure, testable without GPU):
let data = sang.gpu_model_build(scene)?          // merge + rebase + material dedup
let model_id = sang.gpu_upload_model(data)       // UNIQUE upload (generational id)
defer sang.gpu_free_model(model_id)             // BEFORE gpu_detach()
// 2. each frame (after gpu_attach, before present):
sang.gpu_begin_frame()                           // REQUIRED on the skinning path
sang.gpu_set_camera_ortho(cam, w, h)
for i in 0..n {
    let pose = sang.glb_rigged_scene_pose_clip_at(scene, clip, t_i)?
    let tr = sang.ModelTransform { position: ..., yaw: ..., tint: ... }
    let _ = sang.gpu_submit_instance(model_id, sang.model_matrix(tr), tr.tint, pose.joint_palette.view_of())
}
let _ = sh.present(mut scene, kind, active)      // ONE instanced draw per model
let st = sang.gpu_draw_stats()                   // last frame counters
```

### Key types

| Item | Signature |
|---|---|
| `GpuSkinVertex` | `@repr(C)` 96 bytes: `position: Vec3, pad0, normal: Vec3, pad1, uv: Vec2, pad2: Vec2, joints: GpuU32x4, weights: Vec4, mat_pad: GpuU32x4` (x = material index) — offsets 0/16/32/48/64/80 |
| `GpuU32x4` | `@repr(C)` `{ x, y, z, w: u32 }` — 16 bytes |
| `GpuModelMaterial` | `@repr(C)` 48 bytes: `base_color: Vec4, emissive: Vec4, metallic, roughness, flags: u32, pad: u32` — `flags` bit0 = `GPU_MAT_DOUBLE_SIDED` |
| `GPU_MAT_DOUBLE_SIDED` | `1u32` |
| `GpuModelData` | `{ vertices: Vec<GpuSkinVertex>, indices: Vec<u32>, materials: Vec<GpuModelMaterial>, joint_count, primitive_count }` |
| `GpuDrawStats` | `{ draws, instances, indices, bytes_frame, bytes_static, models, frames_rendered }` |

### Functions

| Item | Signature |
|---|---|
| `gpu_model_build` | `(scene: GlbRiggedScene) -> GpuModelData fails { GlbError }` — **pure**: concatenates bind-pose vertices, indices copied in order and rebased, materials deduplicated by value |
| `gpu_upload_model` | `(data: GpuModelData) -> u64` — generational model_id `((generation << 8) \| (slot+1))`; stale id refused after free + reupload; 0 on error |
| `gpu_free_model` | `(model_id: u64) -> bool` — frees CPU copies + GPU buffers |
| `gpu_submit_instance` | `(model_id, model: math.Mat4, tint: ui.Color, palette: [math.Mat4]) -> bool` — per-instance palette; errors 9 (size != joint_count), 8 (budget 256 instances/model or 16384 matrices) |
| `gpu_draw_stats` | `() -> GpuDrawStats` |
| `gpu_model_info` | `(model_id) -> Option<(vertices, indices, materials, joints, gpu_ready, instances)>` |

### Frame discipline

The pass **does not consume** skinning instances — `gpu_begin_frame()` is
**required every frame** on the skinning path (it resets staged instances
and palettes). This lets debug readback access the last actually-drawn
frame after present. `gpu_submit_rigged_scene` (forward path) remains the
CPU reference.

### Budgets and limits

- 64 models maximum.
- 256 instances per model maximum.
- 16384 palette matrices maximum.
- `bytes_frame` = 128 (VP, if a draw occurs) + N*96 (instances) + N*J*64
  (palettes) on a 100% skinning frame — **no** forward-path bytes and no
  vertex re-upload.
- `doubleSided` per material in the single draw: `cullMode None` +
  `discard` of single-sided backfaces + normal flip via `front_facing`.
- Opaque output (alpha out of scope).
- Resize: VP must be re-submitted by the caller.

### Material glow

`gpu_model_set_material_glow(model_id, index, emissive: Vec4, mode, phase) -> bool`
updates the linear emissive color + mode of a material without
re-uploading the model. Modes: `GPU_GLOW_STEADY=0`, `BREATHE=1`, `FLOW=2`
(moving band along world position), `OVERDRIVE=3` (fast flicker). Mode 0
is a bit-identical neutral path. `gpu_set_visual_time(t)` sets the global
visual clock (render-only, reset by `gpu_reset()`).

### Bone mask posing

`glb_rigged_scene_pose_masked` — pose a subset of bones from one clip
while the rest come from another clip or bind pose. Used for upper-body
aiming while the lower body runs. See `glb.blood` for signatures.