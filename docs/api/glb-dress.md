# Glb Dress

Package `sang.assets.gltf` (folder `sang/assets/gltf/`); `glb_dress_set_material` takes `math.Vec4` base and emissive colours.

Dressing a rigged character with extra pieces, by bone name. Used by the
`crowd` example to wear armor pieces and hold weapons; the same pattern serves
any modular character.

## Bone-name joint map

A skinned piece shares the bone names of its host skeleton.
`glb_dress_joint_map(host, piece)` returns, for each joint of the piece, the
index of the host node with the same name. A piece bone with no host
counterpart is an error (`GlbError`), never a silent misbinding.

## Palette composition

`glb_dress_palette(host_pose, map, piece_ibms)` composes the piece palette:
for each piece joint j, `palette[j] = host_pose.node_world[map[j]] * piece_ibms[j]`.
The result is submitted with `gpu_submit_instance` like any skinned model, so
the piece follows the host animation exactly.
`glb_dress_piece_palette(host, host_pose, piece)` is the one-call variant that
builds the map first.

## Rigid attachment

A static piece (weapon, backpack) is loaded with `glb_load_scene_file`, built
with `gpu_model_build_static` and submitted with `gpu_submit_static_instance`.
Its world matrix is `model_matrix * host_pose.node_world[bone] * local`, where
`local` is a scale-rotation-translation offset and `glb_find_node` gives the
bone index. See `examples/crowd` for the full chain.

## Hiding nodes and setting materials

`glb_dress_without_node(scene, node_name)` returns a copy of the scene without
the primitives of the named node (hair hidden under a helmet, for instance).
`glb_dress_set_material(scene, name, base, emissive, metallic, roughness)`
rewrites every primitive material with that name and returns how many changed;
upload-time material tuning happens before `gpu_model_build_textured`.

## API

| Item | Signature |
|---|---|
| `glb_find_node` | `glb_find_node(scene: GlbRiggedScene, name: str) -> u64 fails { GlbError }` |
| `glb_dress_joint_map` | `glb_dress_joint_map(host: GlbRiggedScene, piece: GlbRiggedScene) -> Vec<u64> fails { GlbError }` |
| `glb_dress_palette` | `glb_dress_palette(host_pose: GlbPose, map: [u64], piece_ibms: [math.Mat4]) -> Vec<math.Mat4> fails { GlbError }` |
| `glb_dress_piece_palette` | `glb_dress_piece_palette(host: GlbRiggedScene, host_pose: GlbPose, piece: GlbRiggedScene) -> Vec<math.Mat4> fails { GlbError }` |
| `glb_dress_without_node` | `glb_dress_without_node(scene: GlbRiggedScene, node_name: str) -> GlbRiggedScene` |
| `glb_dress_set_material` | `glb_dress_set_material(mut scene: GlbRiggedScene, name: str, base: ui.Color, emissive: ui.Color, metallic: f32, roughness: f32) -> u64` |
