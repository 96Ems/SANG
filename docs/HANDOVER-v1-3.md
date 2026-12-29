# Handover V1.3 - asset packages

Date: 2026-12-30. Branch: v1-packages. Base: develop 74df170 (Blood 0.0.26).

## Delivered

- `sang.assets.gltf` (`sang/assets/gltf/`, `caps: []`, deps `math` + `sang.assets.textures`): `glb.blood`,
  `glb_dress.blood`, pure `glb_texture.blood`, 8 pure glb test files (33
  tests). `GlbMaterial.base_color`/`emissive` use `math.Vec4`; no `ui` and no
  `GpuHost` in the package. `glb_upload_material_textures` moved to
  `sang/glb_gpu.blood` (sang package); `glb_render.blood` and the GPU glb
  tests stay in sang.
- `sang.assets.textures` (`sang/assets/textures/`, `caps: []`, deps `image` + `math`):
  `tex_image.blood`, `tex_normal.blood`, `tangent.blood`; 8 tangent
  tests in package. `tex_image_tests` and `tex_normal_tests` stay in sang
  (they use `GpuHost`); `tex_packed_chain` and `TEX_MAX_DIM` are public for
  `gpu_tex.blood`.
- `sang.assets.audio` (`sang/assets/audio/`, `caps: []`, no deps): `wav.blood`,
  `ogg.blood`, `audio_clip.blood` (`AudioClip` + `AUDIO_SAMPLE_RATE`), tests
  (11 WAV + 3 Ogg). Ogg FFI block moved here with `ogg_vorbis.c` and the
  vendored libogg/libvorbis sources under `sang/assets/audio/vendor/`.
- Workspace: 44 members. `sang` depends on the three asset packages (audio
  with `allow_ffi: true`); examples/editor/viewer/cli add direct deps where
  they use asset symbols. Audio files keep `AudioClip` references qualified.

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang.assets.gltf`: 33/33.
- `./scripts/blood test --release sang.assets.textures`: 8/8.
- `./scripts/blood test --release sang.assets.audio`: 14/14.
- `./scripts/blood test --release sang`: 628/628 (all tests under `sang/`
  unchanged: 111 glb tests total, 14 WAV/Ogg tests, image/normal GPU tests
  and map-picking/camera/render tests remain with sang).
- `./scripts/check_docs`: ok; no `ui`/`GpuHost` in the glTF and texture
  packages (grep verified).
- Render fingerprints: asset-only split; `scripts/verify` stops on the
  pre-existing `bytes_static` +16 stale assertions; the 19 baseline PNGs in
  `out/verify` stayed byte-identical and the HDR references match.
