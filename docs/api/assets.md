# Assets and Animation

glTF 2.0 loading, animation clips, CPU skinning, triangle submission,
instance transforms, and headless rendering.

## glTF 2.0 loader — package `sang.assets.gltf` (`glb.blood`)

Pure package `sang.assets.gltf` (folder `sang/assets/gltf/`, namespace
`sang.assets.gltf`, `caps: []`, deps `math` and `sang.assets.textures`, no UI or
GPU host). `GlbMaterial.base_color` and `GlbMaterial.emissive` are `math.Vec4`
components. The GPU upload adapter `sang.render.glb_upload_material_textures` lives in
`sang/render/glb_gpu.blood` (package `sang.render`, needs `GpuHost`); triangle
submission lives in `sang/render/glb_render.blood` (package `sang.render`).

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

### Primitives without indices and missing normals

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
`UnsupportedExtension`, `UnsupportedComponentType`, `UnsupportedAccessorType`,
`SparseAccessor`, `MissingBufferView`, `ExternalBuffer`, `BufferLengthMismatch`,
`AccessorOutOfBounds`, `UnsupportedInterpolation`, `UnsupportedChannelPath`,
`UnsupportedPrimitiveMode`, `UnsupportedMultiPrimitive`, `NoSkin`, `NoAnimation`,
`NoMesh`, `BadJointIndex`, `BadVertexIndex`, `CycleInNodeGraph`,
`MatrixNodeAnimated`, `EmptyAnimation`, `NonFiniteTime`, `Io`,
`BadTriangleCount`. `glb_error_message(err) -> str` for display.

### Pose and skinning

`glb_pose_at` / `glb_pose_clip_at` / `glb_pose_clip_named_at` sample
LINEAR/STEP (clamp at extremes, `Vec3.lerp` / `Quat.slerp`), compute world
matrices (BFS, cycle detection) and the palette
`joint = world(joint) * IBM`. `glb_skin` skins positions (4 renormalized
weights) and normals on CPU -> `GlbSkinned { positions, normals, indices,
vertex_count, triangle_count }` in world space, ready to project.

### Rigged multi-mesh/multi-primitive scene

Dedicated API for GLBs with multiple skinned meshes sharing one skin
(e.g. Cyborg Bob: 97 meshes, 48 joints, 5 clips). The old `glb_load_model`
API (mesh 0 / single primitive) is preserved intact.

| Item | Signature |
|---|---|
| `GlbRiggedPrimitive` | `{ positions, normals, joints, weights, indices, material, vertex_count, triangle_count, normals_generated, uvs, node_index }` — `node_index` = owning glTF node (filter by name, e.g. hide `locks`) |
| `GlbRiggedScene` | `{ info, nodes, scene_roots, skin_joints, skin_ibms, animations, primitives, vertex_count, triangle_count }` |
| `GlbSkinnedRiggedPrimitive` | `{ positions, normals, indices, material, vertex_count, triangle_count }` |
| `GlbSkinnedRiggedScene` | `{ primitives, vertex_count, triangle_count }` |
| `glb_load_rigged_scene` | `(file) -> GlbRiggedScene fails { GlbError }` |
| `glb_load_rigged_scene_file` | `(path) -> GlbRiggedScene needs { std.sys.Fs } fails { GlbError }` |
| `glb_rigged_scene_clips` | `(scene) -> Vec<GlbClipInfo>` |
| `glb_rigged_scene_find_clip` | `(scene, name) -> u64 fails { GlbError }` — same rules as `glb_find_clip` |
| `glb_rigged_scene_bind_pose` | `(scene) -> GlbPose fails { GlbError }` |
| `glb_rigged_scene_pose_clip_at` | `(scene, clip, t) -> GlbPose fails { GlbError }` |
| `glb_rigged_scene_pose_clip_named_at` | `(scene, name, t) -> GlbPose fails { GlbError }` |
| `glb_rigged_scene_pose_blend_clips` | `(scene, clip_a, t_a, clip_b, t_b, blend) -> GlbPose fails { GlbError }` — TRS blend (linear translation/scale, shortest-path slerp rotation), `blend` clamped [0,1]; explicit clip/time/matrix-node errors |
| `GlbLocals` | struct — local TRS of one scene node (`translation`, `rotation`, `scale`); stored by a pose capture |
| `glb_rigged_scene_capture_blend` | `(scene, clip_a, t_a, clip_b, t_b, blend) -> Vec<GlbLocals> fails { GlbError }` — captures the blended local TRS of two clips as a pose snapshot (one entry per node); used by the animation graph on retarget during a fade |
| `glb_rigged_scene_capture_toward` | `(scene, capture, clip, t, blend) -> Vec<GlbLocals> fails { GlbError }` — re-captures a snapshot blended toward a clip (`lerp(capture, clip_pose, blend)`); used on chained retargets |
| `glb_rigged_scene_pose_from_capture` | `(scene, capture, clip, t, blend) -> GlbPose fails { GlbError }` — evaluates the pose from a capture blended toward a clip; weights clamped [0,1]; explicit clip/time/matrix-node errors |
| `glb_rigged_scene_pose_retarget` | `(source, clip, t, target) -> GlbPose fails { GlbError }` — retargeting by bone name: source clip locals transferred to same-named target nodes; target skin joint without counterpart -> `NoSuchBone` naming the bone; non-skin node without counterpart keeps its rest |
| `glb_rigged_scene_pose_upper_body` | `(scene, lower_clip, t_lower, upper_clip, t_upper, split_bone) -> GlbPose fails { GlbError }` — layers: `split_bone` + descendants follow upper clip (upper body), rest follows lower (legs); `NoSuchBone` if split bone absent |
| `glb_rigged_scene_pose_mask` | `(scene, base_clip, t_base, overlay_clip, t_overlay, bones: [str], blend) -> GlbPose fails { GlbError }` — arbitrary bone mask: bones in `bones` and their descendants follow overlay clip, all others follow base clip, hierarchy and palette rebuilt; `blend` (clamped 0..1) mixes masked node TRS (layer fade); `NoSuchBone` naming absent bone |
| `glb_rigged_scene_skin` | `(scene, pose) -> GlbSkinnedRiggedScene fails { GlbError }` |
| `glb_skinned_rigged_scene_bounds` | `(skinned) -> (Vec3, Vec3) fails { GlbError }` |
| `glb_rigged_scene_triangles` | `(skinned, camera: Camera, w, h, transform, force_double_sided) -> Vec<TriInst>` |
| `glb_rigged_scene_triangles_ortho` | `(skinned, camera: OrthoCamera, w, h, transform, force_double_sided) -> Vec<TriInst>` |
| `render_rigged_scene_png` | `(scene, clip_index, t, width, height) -> Vec<u8> fails { GlbError }` — headless PNG render |
| `encode_png_rgb` | `(width, height, pixels: [u8]) -> Vec<u8>` — 8-bit RGB PNG encoder (deflate stored) |
| `rasterize_triangles_rgb` | `(tris, width, height, bg_r, bg_g, bg_b) -> Vec<u8>` — software rasterizer |

The multi-mesh rigged loader: walks all nodes carrying `mesh` **and**
`skin`, loads all primitives with their real JOINTS_0/WEIGHTS_0, shares
skin 0 (joints + IBMs) and all clips. It explicitly refuses skin != 0,
morph targets and mode != TRIANGLES. In textured mode it parses baseColor,
normal, metallicRoughness, occlusion and emissive maps (texCoord must be 0,
else `UnsupportedTexcoordSet`; see normal-maps.md). The historical loader
keeps its explicit texture refusal; the non-textured legacy loader ignores
textureInfo contents by policy.
Since the texture update, `baseColorTexture` is **parsed** (index +
texCoord validated == 0) and TEXCOORD_0 UVs are read (`uvs` field).
Mesh node world transforms are **not** applied (in glTF, skinning ignores
the mesh node transform).

**Rendering**: `scene_face_color` applies **linear -> sRGB** conversion
(piecewise transfer function) on glTF factors, with raised ambient (0.42)
for dark material readability. Without this conversion, very dark
baseColors (e.g. 0.01) stay nearly black.

**Retargeting and layers**: `glb_rigged_scene_pose_retarget` plays a clip
read from a source scene (e.g. vane.glb) on another scene sharing the same
skeleton — bones are matched **by name**; a target skin joint without a
named counterpart raises `NoSuchBone { name }` (message naming the bone)
and non-skin nodes without counterpart keep their rest transform. This
avoids rebuilding clips in every armor GLB. `glb_rigged_scene_pose_upper_body`
overlays an upper-body clip (`split_bone` and descendants) on a lower-body
clip (legs) — e.g. guard or shooting while walking. Both functions also
fail on out-of-bounds clip, non-finite time, and matrix-animated node.

## Instance transforms — `model_transform.blood`

| Item | Signature |
|---|---|
| `ModelTransform` | struct Copy `{ position: Vec3 = ZERO, yaw: f32 = 0, scale: f32 = 1, tint: ui.Color = white }` — `ModelTransform {}` = identity |
| `model_matrix` | `(t) -> math.Mat4` — `T * R_y * S` |
| `transform_point` | `(t, p) -> Vec3` — scale -> Y rotation -> translation |
| `transform_normal` | `(t, n) -> Vec3` — linear part only (never translation), renormalized |

## Triangle submission — `glb_render.blood`

| Item | Signature |
|---|---|
| `load_model_result` | `(path) -> Result<GlbModel, str> needs { std.sys.Fs }` — error as message |
| `model_camera` | `() -> Camera` — character reference ~1.7 units |
| `glb_triangles` | `(skinned, camera: Camera, w, h) -> Vec<ui.engine.TriInst>` — **compatible perspective wrapper** (identity, white tint) |
| `glb_triangles_transformed` | `(skinned, camera: Camera, w, h, transform)` — multi-entity perspective |
| `glb_triangles_ortho` | `(skinned, camera: OrthoCamera, w, h, transform)` — multi-entity iso |
| `glb_triangles_vp` | `(skinned, vp, eye, view_dir, parallel, w, h, transform)` — arbitrary view-projection (`parallel` = constant orthogonal culling) |

Common pipeline: transformed positions (scale -> yaw -> translation) then
projected; face normal recomputed from transformed positions (equivalent
to linear part on the normal, never translated); backface culling
(perspective: face the eye; ortho: face constant `view_dir`); flat shading
multiplied component-wise by `tint`; painter sort from farthest to nearest
(no depth buffer in `View.tris`).

Note: after translation, the submitted triangle count may vary by a few
units (degenerate normals whose sign flips in floating point) — do not
force count equality between translated instances.

## Texture loading — package `sang.assets.gltf` (`glb_texture.blood`)

Pure image/texture/sampler resolution; the GPU upload function `sang.render.glb_upload_material_textures` is in `sang/render/glb_gpu.blood` (package `sang.render`).

Embedded GLB baseColor texture extraction (PNG/JPEG). See
[gpu-effects.md](gpu-effects.md) for GPU texture sampling.

GPU texture helpers in `sang/render/gpu_tex.blood` include `tex_level_offset(width, height, level) -> u64` (byte offset of a mip level in the packed chain; see also `gpu_tex_probe` and the texture helpers).
