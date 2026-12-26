# Assets and Animation

glTF 2.0 loading, animation clips, CPU skinning, triangle submission,
and instance transforms.

## glTF 2.0 loader — `glb.blood`

Pure Blood, CPU-only glTF 2.0 (GLB) loader.

### Loading and inspection

| Item | Signature |
|---|---|
| `glb_parse` | `(move bytes: Vec<u8>) -> GlbFile fails { GlbError }` |
| `glb_load_file` | `(path) -> GlbFile needs { std.sys.Fs } fails { GlbError }` |
| `glb_info` | `(file) -> GlbInfo fails { GlbError }` — counts + `indexed` |
| `glb_clip_infos` | `(file) -> Vec<GlbClipInfo> fails { GlbError }` — clips without loading the model |
| `glb_accessor_view` | `(file, index) -> GlbAccessorView fails { GlbError }` |
| `glb_load_model` | `(file) -> GlbModel fails { GlbError }` |
| `glb_load_model_file` | `(path) -> GlbModel needs { std.sys.Fs } fails { GlbError }` |

`GlbInfo`: version, generator, chunk lengths, node/mesh/primitive/material/
accessor/bufferView/skin/joint/animation counts, `channel_count`,
`key_count`, `animation_duration` (clip 0), `vertex_count`, `index_count`,
`triangle_count`, **`indexed`** (false if sequential indices generated),
`extensions_required_count`.

`GlbModel`: `info`, `nodes`, `scene_roots`, `skin_joints`, `skin_ibms`,
**`animations: Vec<GlbAnimation>`** (all clips, file order),
**`animation_index`** (selected clip), **`animation`** (copy of selected
clip — historical compat, clip 0 at load), `mesh: GlbMeshData`
(`positions`, `normals`, `joints`, `weights` renormalized, `indices`,
`vertex_count`, `triangle_count`, **`normals_generated`**).

### Non-indexed primitives and missing normals

- Without `indices` field: sequential indices `0..vertex_count-1` generated;
  `vertex_count` must be a multiple of 3 (TRIANGLES mode), otherwise
  `BadTriangleCount`. `info.indexed == false`, `index_count == vertex_count`,
  `triangle_count == vertex_count / 3`.
- Without `NORMAL` attribute: smoothed normals computed from the triangle
  soup (face normal accumulated per vertex, area-weighted, then normalized;
  isolated vertex -> `(0,1,0)`); `mesh.normals_generated == true`.
- Explicit refusals preserved: modes != TRIANGLES (`UnsupportedPrimitiveMode`),
  multi-primitive (`UnsupportedMultiPrimitive`), sparse, CUBICSPLINE,
  required extensions, external buffers, `matrix`-animated nodes.

### Clips: listing and selection

| Item | Signature |
|---|---|
| `GlbClipInfo` | `{ index, name, duration, channel_count }` |
| `glb_clips` | `(model) -> Vec<GlbClipInfo>` |
| `glb_clip_count` | `(model) -> u64` |
| `glb_selected_clip` | `(model) -> u64` |
| `glb_find_clip` | `(model, name) -> u64 fails { GlbError }` |
| `glb_select_clip` | `(move model, clip) -> GlbModel fails { GlbError }` |
| `glb_pose_clip_at` | `(model, clip, t) -> GlbPose fails { GlbError }` |
| `glb_pose_clip_named_at` | `(model, name, t) -> GlbPose fails { GlbError }` |
| `glb_pose_at` | `(model, t) -> GlbPose fails { GlbError }` — **selected** clip |
| `glb_bind_pose` | `(model) -> GlbPose fails { GlbError }` |
| `glb_skin` | `(model, pose) -> GlbSkinned fails { GlbError }` |

**Name search rule** (`glb_find_clip`):

1. **Exact full name** first (e.g. `"EnemyArmature|EnemyArmature|EnemyArmature|Idle"`);
2. otherwise **unique suffix after the last `|`** (e.g. `"Idle"` matches
   `"EnemyArmature|...|Idle"`);
3. explicit errors: `NoSuchAnimation { name }` if absent,
   `AmbiguousAnimationName { name, matches }` if several clips share the
   suffix (use the full name then);
4. `AnimationIndexOutOfRange { index, count }` for out-of-bounds index.

Fox uses exact names (`Survey`/`Walk`/`Run`); CesiumMan has an **unnamed**
clip — index access (`glb_pose_clip_at(model, 0, t)`) is preserved.

`GlbError` also carries: `BadMagic`, `UnsupportedVersion`, `BadTotalLength`,
`TruncatedHeader/Chunk`, `BadChunkType`, `MissingJson/BinChunk`,
`JsonMalformed`, `MissingField`, `BadFieldType`, `IndexOutOfRange`,
`UnsupportedExtension`, and more. Use `glb_error_message(err)` for a
human-readable message.

### Rigged multi-mesh scenes

| Item | Signature |
|---|---|
| `glb_load_rigged_scene_file` | `(path) -> GlbRiggedScene needs { std.sys.Fs } fails { GlbError }` |
| `glb_rigged_scene_clips` | `(scene) -> Vec<GlbClipInfo>` |
| `glb_rigged_scene_pose_clip_at` | `(scene, clip, t) -> GlbRiggedPose fails { GlbError }` |
| `glb_rigged_scene_pose_clip_named_at` | `(scene, name, t) -> GlbRiggedPose fails { GlbError }` |
| `glb_rigged_scene_skin` | `(scene, pose) -> GlbSkinnedRiggedScene fails { GlbError }` |
| `glb_rigged_scene_triangles_ortho` | `(skinned, cam, w, h, transform, double_sided) -> Vec<TriInst>` |

Loads all `mesh`+`skin` nodes, all primitives with real JOINTS_0/WEIGHTS_0,
shared skin (joints + inverse bind matrices), all clips. Per-primitive
glTF materials (baseColor, emissive, metallic/roughness, doubleSided)
with **linear -> sRGB** conversion.

### Bone mask posing

`glb_pose_masked` / `glb_rigged_scene_pose_masked` — pose a subset of bones
from one clip while the rest come from another clip or the bind pose.
Used for upper-body aiming while the lower body runs. See source for
signatures.

### Static multi-mesh scenes

| Item | Signature |
|---|---|
| `glb_load_scene_file` | `(path) -> GlbStaticScene needs { std.sys.Fs } fails { GlbError }` |
| `glb_scene_triangles_ortho` | `(scene, cam, w, h, transform) -> Vec<TriInst>` |

Loads all nodes and primitives without skins, applies world transforms,
reads materials.

## Triangle submission — `glb_render.blood`

| Item | Signature |
|---|---|
| `glb_triangles` | `(skinned, camera: Camera, w, h) -> Vec<TriInst>` — perspective wrapper |
| `glb_triangles_transformed` | `(skinned, camera, w, h, transform) -> Vec<TriInst>` — perspective + instance |
| `glb_triangles_ortho` | `(skinned, cam: OrthoCamera, w, h, transform) -> Vec<TriInst>` — iso + instance |
| `glb_triangles_vp` | `(skinned, vp: math.Mat4, w, h, transform) -> Vec<TriInst>` — arbitrary view-projection |
| `render_rigged_scene_png` | `(scene, clip, t, w, h) -> Vec<u8>` — headless PNG render |

Pipeline: scale -> Y rotation -> translation on positions; face normal
recomputed (linear part, never translated); backface culling; flat shading
x tint; painter sort (no depth buffer). After translation, the triangle
count may vary by a few units (degenerate normals in floating point): do
not force equality between instances.

## Instance transforms — `model_transform.blood`

| Item | Signature |
|---|---|
| `ModelTransform` | struct Copy `{ position: Vec3, yaw: f32, scale: f32, tint: ui.Color }` |
| `model_matrix` | `(tr: ModelTransform) -> math.Mat4` — scale -> yaw -> translate |

Defaults: identity transform, white tint.

## Texture loading — `glb_texture.blood`

Embedded GLB baseColor texture extraction (PNG/JPEG). See
[gpu-effects.md](gpu-effects.md) for GPU texture sampling.