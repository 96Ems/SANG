# GPU Skinning and Instancing

GPU-side skeletal animation with batched instanced draws, legacy
single-primitive models, and persistent static meshes.

## GPU skinning + instancing — `gpu_skin.blood`, `gpu_models.blood`, `gpu_geometry.blood`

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
stride 16 vs 12 in host memory), shared with the readback compute. The WGSL
skinning function is a **single source text** inserted into render and
compute modules: it cannot diverge. Storage buffers per stage: VS reads
verts+palette+instances (3 storage + 1 uniform), FS reads materials
(1 storage + 1 uniform) — within default WebGPU limits (8/stage).
`doubleSided` is **per material**: single-sided triangles use a pipeline
with back-face culling, double-sided ones a pipeline without culling that
flips the normal via `front_facing` (differs from the forward path which
shaded backfaces). The model
transform is applied **after** skinning.

Frame discipline (differs from forward): the pass **does not consume**
skinning instances — `gpu_begin_frame()` is **required every frame** on
the skinning path (it resets staged instances and palettes). This lets
debug readback access the last actually-drawn frame after present.
`gpu_submit_rigged_scene` (forward) remains the CPU reference.

```blood
// 1. once, at load time (pure, testable without GPU):
let data = sang.render.gpu_model_build(scene)?          // merge + rebase + material dedup
let model_id = sang.render.gpu_upload_model(data)       // UNIQUE upload (generational id)
defer sang.render.gpu_free_model(model_id)             // BEFORE gpu_detach()
// 2. each frame (after gpu_attach, before present):
sang.render.gpu_begin_frame()                           // REQUIRED on the skinning path
sang.render.gpu_set_camera_ortho(cam, w, h)
for i in 0..n {
    let pose = sang.assets.gltf.glb_rigged_scene_pose_clip_at(scene, clip, t_i)?
    let tr = sang.render.ModelTransform { position: ..., yaw: ..., tint: ... }
    let _ = sang.render.gpu_submit_instance(model_id, sang.render.model_matrix(tr), tr.tint, pose.joint_palette.view_of())
}
let _ = sh.present(mut scene, kind, active)      // ONE instanced draw per model
let st = sang.render.gpu_draw_stats()                   // last frame counters
```

### Key types

| Item | Signature |
|---|---|
| `GpuSkinVertex` | `@repr(C)` 96 bytes: `position: Vec3, pad0, normal: Vec3, pad1, uv: Vec2, pad2: Vec2, joints: GpuU32x4, weights: Vec4, mat_pad: GpuU32x4` (x = material index) — offsets 0/16/32/48/64/80, layout proven word-by-word (24 words) by `gpu_debug_read_skin_vertex`, **without GPU**; no `Copy` (lint large_copy_struct) |
| `GpuU32x4` | `@repr(C)` `{ x, y, z, w: u32 }` — 16 bytes |
| `GpuModelMaterial` | `@repr(C)` 48 bytes: `base_color: Vec4, emissive: Vec4, metallic, roughness, flags: u32, pad: u32` — `flags` bit0 = `GPU_MAT_DOUBLE_SIDED` |
| `GPU_MAT_DOUBLE_SIDED` | `1u32` |
| `GpuModelData` | `{ vertices: Vec<GpuSkinVertex>, indices: Vec<u32>, materials: Vec<GpuModelMaterial>, joint_count, primitive_count }` |
| `GpuDrawStats` | `{ draws, instances, indices, bytes_frame, bytes_static, models, frames_rendered }` — counters of the **last submitted frame** + static cumulative |

### Functions

| Item | Signature |
|---|---|
| `gpu_model_build` | `(scene: GlbRiggedScene) -> GpuModelData fails { GlbError }` — **pure**: concatenates bind-pose vertices (joints/weights as-is), indices **copied in order** (no winding reversal) and rebased, materials deduplicated by value; fails `.BadJointIndex` if a >0-weight influence references a joint outside `skin_joints` (at weight <= 0 the index is not validated, like CPU) |
| `gpu_upload_model` | `(data: GpuModelData) -> u64` — generational model_id `((generation << 16) \| (slot+1))`: a stale id is **refused** after free + reupload of the same slot; 0 on error (6 = no more slots, 2 = invalid argument) |
| `gpu_model_materialize` | `(model_id: u64) -> bool` — creates geometry/material buffers, shared instance storage and the model bind group without a draw; call while loading after the first frame; idempotent; false on unknown/stale id or GPU error; material textures keep their first-use path |
| `gpu_free_model` | `(model_id: u64) -> bool` — frees CPU copies + GPU buffers; false if unknown/stale id (error 7) |
| `gpu_submit_instance` | `(model_id, model: math.Mat4, tint: ui.Color, palette: [math.Mat4]) -> bool` — **per-instance** palette (`palette_base` in the instance); errors 9 (size != joint_count), 8 (budget 256 instances/model or 16384 matrices) |
| `gpu_submit_instance_keyed` | `(model_id, model: math.Mat4, tint: ui.Color, palette: [math.Mat4], key: u64) -> bool` — `gpu_submit_instance` with a stable identity key for the TAA motion vectors (hash of the scene instance id; 0 = none); see `gpu-taa.md` |
| `gpu_draw_stats` | `() -> GpuDrawStats` |
| `gpu_cull_set_enabled` | `(on: bool)` — view culling, on by default |
| `gpu_cull_stats` | `() -> GpuCullStats` (submitted, camera, shadow) |
| `gpu_model_info` | `(model_id) -> Option<(vertices, indices, materials, joints, gpu_ready, instances)>` |
| `gpu_debug_read_skin_vertex` / `gpu_debug_read_model_material` / `gpu_debug_read_model_index` | debug reads **without GPU** (CPU copies) — layouts proven byte-by-byte |
| `gpu_debug_skinned` | `(model_id, instance_ix, vertex_count) -> Option<GpuSkinnedReadback>` — **GPU compute readback**: reapplies the SAME WGSL skinning as the VS for the last submitted frame's instance and reads back skinned world positions/normals (proof of equivalence vs `glb_rigged_scene_skin`) |
| `gpu_model_material_from_glb` | `(m: GlbMaterial) -> GpuModelMaterial` — tint NOT applied (carried by the instance) |

### Exact `bytes_frame` formula

Proof that only VP+instances+palettes are uploaded per frame: frame
uniform 128 bytes **iff an R1 or R2 draw occurs**; R1 uploads (materials
48 B/each + vertices 36 B/each + indices 4 B/each) **iff an R1 draw
occurs** — no R1 bytes (not even the 48 B default material) on a 100% R2
frame; R2: palettes 64 B x `palette_count` + instances 144 B x
the instances drawn, culled ones excluded. Pure R2 frame with N instances of a
J-joint model: `bytes_frame = 128 + N*144 + N*J*64`. `bytes_static` =
one-time upload (vertices*96 + indices*4 + materials*48), constant
between frames.

### Measured proofs

GPU vs CPU equivalence by compute readback — max |dp| = 2.4e-7, max |dn|
= 1.8e-7 over 20 samples (5 clips x 4 times) x 7898 vertices of the
fixture (tolerance 1e-4; WGSL `length`/division normalization is not
bit-identical to CPU max-component-scaled normalization — measured
difference, not claimed zero); zero-weight case **bit-exact** (mini-rig
test); `draws == 1` for N instances; sRGB 0.5 linear -> byte **188** on
both forward and skinning paths; native run 20 instances = 79000
triangles (> TriInst ceiling 65536) at ~60 FPS, presents == attempts.

### Honest limits

- Alpha/transparency out of scope (opaque output).
- No shadow/full PBR/glow/GI/HDR (separate modules).
- Resize recreates depth (shared forward behavior) but the **view-projection
  must be re-submitted by the caller** — resize VP is out of scope.
- `doubleSided`: single-sided backfaces are culled (the forward path
  shaded backfaces: possible visual difference on open meshes).
- Real UVs read from TEXCOORD_0 (`uvs` field of primitives) — baseColor
  sampling opt-in via the texture flag.
- Budgets: 256 instances per model / 16384 palette matrices per frame.
- Model slots: the number of live GPU models is capped by a compile-time
  constant (`GPU_MAX_MODELS`, 640 by default, shared by every uploaded model).
  A project can raise it manually for its game and target hardware: change
  `GPU_MAX_MODELS` in `sang/render/gpu_state.blood` (at most 65535 because
  the low 16 bits encode slot + 1). The usage table follows this cap. SANG's default keeps
  headroom (for example, handing over between two zones during a load).
- `gpu_reset()` also frees skinning models.
- GPU skinning targets **multi-primitive** rigged scenes (legacy
  single-primitive mobs are covered below).

### Persistent static meshes — `gpu_model_build_static`

Static decor (tiles, buildings, props) goes through the same
persistent/instanced path as skinning, **without skin or palette**: a
static scene is merged once into GpuModelData (joint_count = 0, zero
weights), vertices/indices/materials uploaded once, then only instances
(transform + tint + fx, 144 bytes) are re-uploaded per frame and drawn
in **one instanced indexed draw per model type**. No vertex is re-sent
per frame (unlike `gpu_submit_mesh`).

~~~blood
let data = sang.render.gpu_model_build_static(scene)?       // GlbStaticScene -> GpuModelData (pure)
let model_id = sang.render.gpu_upload_static_model(data)    // 0 if non-static data/error
defer sang.render.gpu_free_model(model_id)                  // like any skinning model
// each frame, after gpu_begin_frame():
let tr = sang.render.ModelTransform { position: ..., yaw: ..., scale: 1.0f32, tint: white }
let _ = sang.render.gpu_submit_static_instance(model_id, sang.render.model_matrix(tr), tr.tint)
~~~

| Item | Signature |
|---|---|
| `gpu_model_build_static` | `(scene: GlbStaticScene) -> GpuModelData fails { GlbError }` — **pure**: concatenates positions/normals/real UVs, zero weights, joint_count = 0, indices copied in order and rebased, materials deduplicated by value; refuses `.NoMesh` if empty scene |
| `gpu_upload_static_model` | `(data: GpuModelData) -> u64` — one-time generational upload; returns 0 if data.joint_count != 0 or GPU error |
| `gpu_submit_static_instance` | `(model_id, model: math.Mat4, tint: ui.Color) -> bool` — no palette; budget 256 instances/model; explicit refusal if model is not static (2) or budget exceeded (8) |
| `gpu_submit_static_instance_keyed` | `(model_id, model: math.Mat4, tint: ui.Color, key: u64) -> bool` — `gpu_submit_static_instance` with a stable identity key for the TAA motion vectors (hash of the scene instance id; 0 = none); see `gpu-taa.md` |

**Exact static `bytes_frame` formula**: 128 (frame uniform, if a draw
occurs) + N*144 (instances drawn, culled ones excluded) and **no palette or geometry bytes**;
`bytes_static` = vertices*96 + indices*4 + materials*48, constant between
frames. One draw per static model, even for N instances. Static models
are freed by `gpu_free_model` and `gpu_reset()`; they remain opaque and
HDR/shadow-compatible like skinning models.

### Legacy single-primitive mobs — Goblin / Giant / Fox

Legacy **single-primitive** `GlbModel`s (Goblin, Giant, Fox — unique
`mesh: GlbMeshData`) connect to the same GPU skinning path: same
persistent buffers, same VS, **ONE instanced draw per type**, per-instance
palette = `pose.joint_palette` from `glb_pose_clip_at` /
`glb_pose_clip_named_at`, CPU reference = `glb_skin`. The legacy builder
is **pure** and reuses shared helpers from `gpu_model_build`
(`gpu_pack_skin_vertex`, `gpu_append_indices`) — same validations,
indices **in order** rebased to zero, `joint_count = skin_joints.len()`.
Fox non-indexed at source: the loader already created sequential indices
and generated normals (`normals_generated`) — preserved as-is.

```blood
// once, at load time (pure, testable without GPU):
let data = sang.render.gpu_model_build_legacy(model)?   // GlbModel -> GpuModelData
let model_id = sang.render.gpu_upload_model(data)
defer sang.render.gpu_free_model(model_id)              // BEFORE gpu_detach()
// each frame:
sang.render.gpu_begin_frame()
let pose = sang.assets.gltf.glb_pose_clip_at(model, clip, t)?
let _ = sang.render.gpu_submit_instance(model_id, sang.render.model_matrix(tr), tr.tint, pose.joint_palette.view_of())
```

| Item | Signature |
|---|---|
| `gpu_legacy_default_material` | `() -> GpuModelMaterial` — blue-gray (0.55, 0.68, 0.78) linear, roughness 0.8, metal 0, **single-sided** (flags = 0): close to the historical 2D path appearance (`model_face_color`) and its backface culling |
| `gpu_model_build_legacy` | `(model: GlbModel) -> GpuModelData fails { GlbError }` — **pure**: single primitive -> GpuSkinVertex 96 B, indices in order rebased to zero, `joint_count = skin_joints.len()`, material = `gpu_legacy_default_material()`; fails `.NoSkin` if no skin, `.BadJointIndex` per the same rule as `gpu_model_build` |
| `gpu_model_build_legacy_with` | `(model: GlbModel, material: GpuModelMaterial) -> GpuModelData fails { GlbError }` — explicit-material variant |

**Honest limits** (updated): the single-primitive glTF material is
**parsed** (`GlbMeshData.material` + `has_base_color_texture`);
`gpu_model_build_legacy` keeps the explicit default above,
`gpu_model_build_legacy_with` and `gpu_legacy_material_for` use the
parsed material. With the texture flag, `gpu_model_build_legacy_textured`
uses the parsed glTF material **with** the sampled atlas: real UVs are
packed and the baseColorTexture is resolved/uploaded/bound — without the
flag, the documented fallback to the default color remains (**no texture
parity claimed** outside the flag); single-sided by default; alpha out
of scope; resize VP caller (unchanged); assets do not share the same
unit (Fox exported ~75 units tall / ~141 units in length vs Cyborg ~2) — the viewer
lineup normalizes sizes **by height** via `ModelTransform.scale`
(applied after skinning), it is a proof staging, not a game rule.

**Measured proofs**: GPU vs CPU `glb_skin` equivalence by compute
readback — goblin 28 samples (7 clips x 4 times) x 2738 vertices max
|dp| = 4.8e-7; giant 28 x 3158 max |dp| = 9.5e-7; Fox 12 (3 clips x 4)
x 1728 max |dp| = 1.5e-5 (positions ~141 units: larger absolute float32
error, still 6x under the 1e-4 tolerance); max |dn| = 1.8e-7 everywhere;
`draws == 1` for 4 instances of each mob; `bytes_frame` follows the
rule by joint count, with the instance stride exposed by the engine
(gpu_instance_stride(), printed as stride= in the viewer stats lines):
128 + 4*stride + 4*joints*64 per mob; mixed lineup 1 Cyborg + 4 Goblin +
4 Fox + 4 Giant = 13 entities, **draws = 4** (one per type), bytes_frame
= 128 + Σ count*(stride + joints*64); native runs 12 instances per mob
and windowed lineup: presents ==
attempts (~60 FPS vsync, lineup mailbox ~3800 presents/s).

### Material glow

`gpu_model_set_material_glow(model_id, index, emissive: Vec4, mode, phase) -> bool`
updates the linear emissive color + mode of a material without
re-uploading the model; returns false + BAD_ARG (2) if index/mode/values
are invalid (no partial mutation). Modes: `GPU_GLOW_STEADY=0`,
`BREATHE=1`, `FLOW=2` (moving band along world position), `OVERDRIVE=3`
(fast flicker). Bits 1..2 of flags, phase in milliradians in pad. The
shader applies nothing in mode 0 -> bit-identical neutral path.
`gpu_set_visual_time(t)` sets the global visual clock (frame.params.z),
render-only, reset to 0 by `gpu_reset()`. Rare updates (equipment
change/signal), no allocation.

## View culling

Instances of uploaded models are tested every frame against the camera and,
when shadows are on, against the shadow camera. An instance outside the camera
is skipped by the color passes; it still casts its shadow while it
touches the shadow camera. Nothing has to be called: submit everything, the
renderer keeps what is needed.

- **Bounds** are built once, at upload. A static model has one box. A skinned
  model has one box per joint, transformed by the submitted palette, so a pose
  that moves the mesh away from its bind position is followed.
- **The image does not change.** A box is rejected only when it lies entirely
  behind one clip plane, and the kept instances stay in submission order.
- `gpu_draw_stats().instances` and `.indices` count what is drawn;
  `gpu_cull_stats` gives the submitted, camera and shadow counts.
- **Limits**: a model is kept or skipped as a whole, so split a very large
  static mesh to benefit; `gpu_submit_mesh` geometry is merged and not culled;
  occluded instances are still drawn.

## Single-sided and double-sided materials

At upload the triangles of a model are grouped by the `double_sided` flag of
their material. Single-sided triangles are drawn with back-face culling,
double-sided ones without: a model that mixes both costs two draws per pass
instead of one. No fragment is discarded for its facing, so the GPU can write
the depth before shading.

A cutout model is drawn with the cutout only for the instances whose bounds
may hide the disc or the path. The others use the ordinary
pipelines.

## Batched instance submission

Single-instance submission (gpu_submit_static_instance, gpu_submit_instance)
costs about 4-6 host calls per instance (gpu_instance_add,
gpu_models.blood): model lookup, use read, one single-item instance push,
one use write, along with a palette count and push when skinned. Measured on the
reference machine: ~74-94 ns of CPU submit per instance, 4.18 ms p50 for
50 000 static instances.

Two batch APIs submit a whole batch of instances of ONE model with one
instance push (+ one palette push when skinned) and one use update:

| API | Contract |
|---|---|
| gpu_submit_static_instances(model_id, models: [math.Mat4], tints: [ui.Color]) -> u64 | static (rigid) model only; one host call for the whole batch; returns how many instances were accepted — compare with models.len(), gpu_last_error() says why fewer (per-model cap of 256 reached) |
| gpu_submit_instances(model_id, models: [math.Mat4], tints: [ui.Color], palettes: [math.Mat4]) -> u64 | skinned model; palettes holds the flat joint matrices of every instance, models.len() * joint_count entries in instance order; one palette push + one instance push; same accepted-count contract; palette_base of accepted instances is contiguous from the current palette array count |

Both refuse with GPU_ERR_BAD_ARG (unknown model, wrong rigidity, empty or
mismatched lengths) and GPU_ERR_BAD_PALETTE (flat palette length not
models.len() * joint_count), and clamp to the remaining per-model instance
budget and palette budget, reporting GPU_ERR_INSTANCE_CAP when clamped.
Implemented over the generic C symbol sang_gpu_array_push (item size + src
+ count) through the new slice wrapper GpuHost.push_instances — no C
change. Requires gpu_begin_frame() per frame, like the single-instance APIs.

Measured A/B with examples/scale --batch (reference machine, loaded):
CPU submit 3.5-4.8x faster on static instance scenes (1k: 79.7 -> 16.5 us
p50; 10k: 820 -> 202 us; 50k: 4177 -> 1180 us) with identical draws,
instances, triangles and bytes_frame; no significant win on skinned
characters, where per-frame pose evaluation dominates. Test:
gpu_skin_tests.blood "gpu skin: batch submit".
