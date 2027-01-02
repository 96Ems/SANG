# Normal Map Tangents

Deterministic per-vertex tangent frames for normal mapping, computed from
positions, normals and UVs, plus the tangent-space to world transform used
when shading. Conventions follow glTF: OpenGL normal maps (+Y up in texture
space) and a handedness sign in `w`.

## Functions — package `sang.assets.textures` (`tangent.blood`)

Pure package `sang.assets.textures` (folder `sang/assets/textures/`, namespace `sang.assets.textures`, `caps: []`, deps `image` and `math`).

| Item | Signature |
|---|---|
| `sanitize_file_tangents` | `(flat: [f32], normals: [math.Vec3]) -> Vec<math.Vec4> fails { GlbError }` — orthogonalizes, normalizes and sanitizes file TANGENT data (in `sang.assets.gltf`) |
| `compute_mesh_tangents` | `(positions: [math.Vec3], normals: [math.Vec3], uvs: [math.Vec2], indices: [u32]) -> Vec<math.Vec4>` — per-vertex frame `xyz` + `w = +/-1` |
| `tangent_fallback_for_normal` | `(n: math.Vec3) -> math.Vec4` — deterministic orthonormal frame for a vertex with no usable UV triangle; always finite, `w = +1` |
| `tangent_bitangent` | `(n: math.Vec3, t: math.Vec4) -> math.Vec3` — world bitangent `cross(n, t) * w` |
| `tangent_normal_to_world` | `(map_n: math.Vec3, t: math.Vec4, n: math.Vec3) -> math.Vec3` — tangent-space normal to world space; a flat map `(0, 0, 1)` returns `n` exactly |

## Computation

Per triangle, the tangent and bitangent directions carry the `sign(denom)`
factor of the UV determinant and are never divided by the UV area, so small
UV triangles cannot blow up. Directions are accumulated per vertex weighted
by the corner angle (the MikkTSpace default weighting), then Gram-Schmidt
orthogonalized against the vertex normal; the handedness `w` is the sign of
`dot(cross(n, t), accumulated_bitangent)`.

Degenerate triangles (zero geometric area, zero or non-finite UV
denominator, non-finite directions) are skipped. A vertex with no usable
triangle gets `tangent_fallback_for_normal`: a deterministic reference-axis
frame (X unless the normal is near X, then Z), always finite, never NaN.
Inputs shorter than the position count are clamped; out-of-range indices
are skipped.

## MikkTSpace alignment and deviations

- Aligned: sign-only UV determinant factor, corner-angle weighting,
  Gram-Schmidt orthogonalization, handedness from the accumulated
  bitangent.
- Deviation: no hard-edge splitting by a smoothing-angle threshold.
  glTF assets already split vertices at UV seams, and each vertex keeps
  its own normal.
- Deviation: mirrored UVs are resolved through the accumulated bitangent
  sign (`w`) instead of splitting vertices; a mirrored region flips `w`
  and keeps the same world bitangent, so relief is not inverted.
- Deviation: degenerate vertices use the deterministic reference-axis
  fallback described above instead of an arbitrary orthogonal basis.

## Prior art

Studied read-only, no code copied: the MIT-licensed Fletch engine
(c) 2026 Jonathan Peris (`compute_mesh_tangents`,
`fallback_tangent_for_normal`, `skin_tangents_into`,
`image_height_to_normal`, and its review notes on mixed batches dropping
tangents, handedness under negative scale, NaN guards, seam splitting).
MikkTSpace (MIT, (c) 2011-2022 Masaki SUMI) is the convention reference.

## glTF reading (current increment)

- `normalTexture` is parsed on the rigged and legacy textured paths: `index`,
  `texCoord` (only set 0, otherwise `UnsupportedTexcoordSet`) and
  `scale` (default 1, must be finite) are stored on `GlbMaterial`
  (`normal_texture`, `normal_texcoord`, `normal_scale`).
- The `TANGENT` attribute (VEC4) is read when present: F32 components
  only (signed normalized byte/short tangents are not supported, a
  documented deviation), count must match the vertex count, components
  must be finite. File tangents are Gram-Schmidt orthogonalized against
  the normal, normalized, and the handedness sign is kept in `w`
  (any negative `w` becomes -1, the rest +1); a tangent parallel to
  the normal falls back to `tangent_fallback_for_normal` with the
  file's `w` sign.
- Without `TANGENT`, tangents are computed with
  `compute_mesh_tangents` from positions, normals and TEXCOORD_0.
- Zero cost without a normal map: the tangent stream is read or computed
  only when the material carries a `normalTexture`; otherwise it
  stays empty.
- Rendering increment landed: the standard textured path samples the
  normal map — `glb_upload_material_textures` (glb_texture.blood)
  resolves and uploads every material texture in one call (baseColor in
  sRGB via `gpu_upload_texture`, normalTexture as linear data via
  `gpu_upload_normal_texture`), and the viewer `--textures` path and
  `examples/crowd` use it, so a normal-mapped GLB binds and renders
  with no special code. A glTF texture used as both base color and
  normal map is refused (`ConflictingTextureRoles`); the same image
  under two glTF texture indices is allowed. The async resource
  loader (resources.blood) resolves the same maps through the same role rules.
- The model-level stream `GpuModelData.tangents` is filled by
  `gpu_model_build_impl` (rigged) and `gpu_model_build_legacy_impl`
  (legacy) only when the primitives carry a full tangent stream
  (fallback frames keep it parallel to the vertices otherwise);
  unmapped models keep an empty stream.

## PBR glTF maps — metallicRoughness, occlusion, emissive

- `metallicRoughnessTexture`: G = roughness, B = metallic, multiplied by the
  factors (glTF convention). Linear data (`GPU_TEX_KIND_DATA`, RGBA8Unorm).
- `occlusionTexture`: R = occlusion, `strength` from 0 to 1 (default 1; outside
  the range the file is refused with `BadFieldType`). Applied to the indirect
  (ambient) term only, never to direct light. Linear data.
- `emissiveTexture`: sRGB colour, multiplied by `emissiveFactor` and
  `KHR_materials_emissive_strength`. Added in HDR. Colour data (sRGB).
- Every map accepts only `texCoord` 0 (otherwise `UnsupportedTexcoordSet`).
  A map that is absent keeps the glTF default: nothing is sampled and the
  shading is bit for bit the previous one. `KHR_texture_transform` is accepted
  only as the identity; any other transform is refused with
  `UnsupportedTextureExtension`, naming the material and the map.
  `KHR_materials_emissive_strength` multiplies the emissive factor.
- Loader policy: the textured loaders validate and sample these maps. The
  historical static and rigged-scene loaders keep their explicit
  `UnsupportedTexture` refusal. The non-textured legacy `glb_load_model`
  path intentionally ignores textureInfo contents (while reporting that
  textures exist), preserving its pre-R6 behavior; textureInfo extensions are
  not evaluated on that path either. This is an explicit compatibility policy,
  not a textured-path fallback: use a textured loader for validation or rendering.
- Roles: a glTF texture has one role. The two linear data maps
  (metallicRoughness and occlusion, the usual packed ORM image) may share one
  texture; any other mix (colour with data, colour with normal) is refused with
  `ConflictingTextureRoles`.
- Chains: data textures are averaged as linear values (`gpu_tex_data_chain`),
  colour textures are decoded from sRGB as before.
- One pool of 8 texture slots per model, shared by base colour, normal,
  metallicRoughness, occlusion and emissive. A ninth distinct texture is refused
  with `TooManyModelTextures`, never dropped.
- Per-material table: 8 words (32 bytes) per material, stored only when a
  material samples a map. Words: normal slot, normal scale, two reserved,
  metallicRoughness slot, occlusion slot, emissive slot, occlusion strength bits.
- Deferred path (`--hdr-pbr`): metallicRoughness, emissive and normal are applied
  per pixel. Occlusion has its own G-buffer target (R8, 1 byte per pixel, binding
  7): it scales the indirect light only (the ambient term and the SSAO-scaled
  indirect light). Unmapped materials write exactly 1.0 and shade as before.
- The deferred G-buffer has four colour targets (13 bytes per sample, limit 32),
  and the command stream carries up to four targets per pass. A pass with more is
  refused with `GPU_ERR_PASS_TARGETS` (25), not dropped.
- Point 16 status and remaining limits:
  - **Environment (IBL) and wet detail on uploaded textured models.** The R2
    `fs_gbuffer_tex` path reads the real metallicRoughness map (G roughness,
    B metal). IBL=512 and MODEL_WET=1024 are separate opt-ins, both off by
    default; MODEL_WET applies `env_apply_detail` only together with
    DETAIL/WET and keeps the original G-buffer write in its else branch. The
    older merged/static loader route does not gain these features.
  - **Normal maps on cutouts.** The cutout passes sample base colour and normal
    maps only; occlusion, metallicRoughness and emissive are not applied there.
  - **Foliage / alpha MASK.** MASK and `alphaCutoff` (default 0.5) are
    implemented on the uploaded R2 forward/deferred geometry passes and in a
    lazy depth-only shadow pass. doubleSided keeps the back-face normal flip;
    BLEND and unknown modes are typed refusals. OPAQUE ignores `alphaCutoff`
    and keeps its original output. MASK base-colour mip chains now have
    coverage-preserving variants per exact cutoff; OPAQUE users and non-MASK
    textures retain the original chain bit for bit. For an 8x8 card with 16/64
    opaque texels (25 %), the adjusted chain has exactly 16/64, 4/16 and 1/4
    survivors at levels 0, 1 and 2 (zero-texel tolerance). Level 3 is 1x1:
    25 % is not representable there, so the half-up target is zero and the
    original alpha 64/255 remains below the default 0.5 cutoff. This is the
    explicit last-useful-level boundary, not a claim that every fraction can
    survive every level. Equal-alpha choices use a deterministic spatial hash;
    synchronous and progressive loads are pixel-identical. A complementary
    8x8 checkerboard with 50 % of texels at alpha 128 averages to 64 throughout
    the original coarse chain and is discarded; the adjusted chain keeps 8/16,
    2/4 and 1/1 survivors at levels 1, 2 and 3, with level-3 alpha 128. At a
    forced coarse LOD the rendered before/after captures contain 0 and 4 green
    pixels respectively, and the original and nearest-neighbor-enlarged PNGs
    were inspected. Disabling the adjustment makes both proofs fail; restoring
    the exact file SHA makes them pass again. Alpha-to-coverage and blended
    foliage are not implemented.
  - **GGX energy.** The engine's Smith-Schlick G (k = alpha/2) loses energy
    against exact height-correlated Smith. At alpha 0.5 the directional albedo
    is 0.661 against 0.688 at normal incidence (about 4 % less) and 0.608
    against 0.698 at 60 degrees (about 13 % less). At alpha 1 they are equal at
    normal incidence, but at 60 degrees the values are 0.409 against 0.451
    (about 9 % less). Multi-scattering compensation is absent.
  - **Merged static geometry (R1, textured).** The merged pass samples only the
    base colour map and has no per-material metallicRoughness slots. Normal,
    metallicRoughness, occlusion and emissive maps are not applied there; the
    inert MR reads formerly claimed on this path were removed instead of being
    presented as support. Real MR maps apply to uploaded R2 rigged and legacy
    models.

Public names added by this increment:

| Name | Package and signature |
| --- | --- |
| `GlbResolvedTexture` | `sang.assets.gltf`: `material`, `texture`, `image`, `mime`, `byte_length`, `buffer_view` of one resolved map |
| `glb_resolve_metallic_roughness`, `glb_resolve_occlusion`, `glb_resolve_emissive` | `(file, material_index) -> Option<GlbResolvedTexture> fails { GlbError }`; `None` when the material does not reference the map; an out-of-range texture or image is `IndexOutOfRange` |
| `GPU_TEX_KIND_COLOR`, `GPU_TEX_KIND_NORMAL`, `GPU_TEX_KIND_DATA` | `sang.render`: 0 sRGB colour, 1 normal, 2 linear data (metallicRoughness, occlusion) |
| `gpu_upload_data_texture` | `(bytes, declared_format, sampler) -> u64` (needs GpuHost): linear data chain |
| `GPU_MATERIAL_WORDS` | `sang.render`: 8 words per material in the per-material table |
| `gpu_material_word` | `(data, mi, wi) -> u32`: word `wi` of material `mi` (layout above) |
| `GPU_FMT_R8` | `sang.core.render_api`: format code 8, R8Unorm (the occlusion target of the deferred G-buffer) |
| `GlbAlphaMode`, `GlbMaterial.alpha_mode`, `GlbMaterial.alpha_cutoff` | `sang.assets.gltf`: OPAQUE/MASK representation; cutoff read only for MASK, default 0.5; BLEND is a typed refusal |
| `GPU_MAT_ALPHA_MASK`, `gpu_mat_alpha_cutoff` | `sang.render`: cutout flag bit 4 and CPU mirror of the cutoff packed in flag bits 8..31 |
| `GPU_TEX_ALPHA_ORIGINAL`, `GpuStagedTexture.alpha_cutoff_bits`, `PendingTexture.alpha_cutoff_bits` | `sang.render`: sentinel preserving the exact input chain, or the 24-bit MASK cutoff requesting an independent coverage-preserving copy |
| `gpu_model_bind_alpha_textures` | `(move data, tex_ids) -> (GpuModelData, Vec<u64>)` (needs GpuHost, fails GlbError): binds original ids unchanged and returns owned synthetic MASK-variant ids; without MASK it is the pure bind with an empty list |
| `gpu_free_textures` | `(ids) -> ()` (needs GpuHost): releases every nonzero id, ignoring unknown or stale ids; cleanup companion for the variant list |
| `GPU_PASS_TARGETS_MAX`, `GPU_ERR_PASS_TARGETS`, `GPU_STREAM_PASS_TARGETS` | `sang.render`: four colour targets per pass, the explicit refusal code 25, and the stream flag that reports it |
| `gpu_submit_stream` | `(words, code) -> u64` (needs GpuHost): runs a command stream; returns 0 when it ran, else the refusal code (25 for a pass with more than four colour targets) and records it |
| `gpu_stream_code_for` | `(code, stream_error) -> u64`: the refusal code of a command stream; a pass with too many targets reports `GPU_ERR_PASS_TARGETS` |
| `gpu_model_has_maps` | `(data) -> bool`: some material samples a normal or extra map, so the table is stored |

## Normal map textures — package `sang.assets.textures` (`tex_normal.blood`)

A normal map stores directions, not light: it is sampled as **linear data,
never sRGB**. The color path (`tex_image.blood`) keeps sRGB bytes and the
renderer creates `RGBA8UnormSrgb` textures so the hardware applies the sRGB
transfer at sampling; a normal map bypasses both.

| Item | Signature |
|---|---|
| `TEX_MAX_DIM` | `u64 = 4096` — largest accepted image side (`sang.assets.textures`) |
| `tex_packed_chain` | `(move img: GpuTexImage) -> Vec<u8>` — packed chain from a decoded image (`sang.assets.textures`) |
| `gpu_tex_normal_chain` | `(move img: GpuTexImage) -> Vec<u8>` — complete packed chain, level 0 first |
| `gpu_tex_normal_mip` | `(src: [u8], src_w: u64, src_h: u64) -> Result<Vec<u8>, u64>` — one level from its parent |
| `normal_toksvig_roughness` | `(roughness: f32, filtered_len: f32) -> f32` — Toksvig roughness transfer |
| `gpu_upload_normal_texture` | `(bytes: [u8], declared_format: u64, sampler: GlbSamplerInfo) -> u64` — upload flagged as linear data (`gpu_tex.blood`) |

- **Level 0** keeps the authored RGB **byte-identical** (no sRGB decode, no
  re-encode); its alpha is stamped with the clamped length of the authored
  normal (255 for a well-formed unit normal). glTF assigns no meaning to
  `normalTexture.alpha`, so repurposing alpha is spec-safe.
- **Levels >= 1** are box-filtered in **normal space** (decode byte ->
  [-1,1], 2x2 average, clamped edges) and **renormalized to unit length**,
  then re-encoded half-up: a minified normal stays a direction instead of
  shrinking toward zero. A filtered length below `NORMAL_EPSILON` (1e-4)
  falls back to the flat normal `(128,128,255)` with alpha 0: deterministic,
  never NaN.
- **Toksvig factor in alpha**: each texel of each level carries in alpha the
  length of its filtered normal *before* renormalization (1 = no detail lost,
  0 = fully cancelled). `normal_toksvig_roughness(r, l)` transfers that lost
  detail into roughness against specular shimmer:
  `min(1, sqrt(r^2 + max(0, 1 - l^2)))` — identity at `l = 1` (a flat map
  changes nothing), fully rough at `l = 0`. The WGSL shaders of the
  rendering increment mirror this function: sample rgb + alpha, renormalize
  rgb, `r_eff = normal_toksvig_roughness(r, alpha)`.
- **Upload**: `gpu_upload_normal_texture` shares the slot lifecycle of
  `gpu_upload_texture` but builds the normal chain and stamps the `normal`
  flag on `GpuTexture` / `GpuStagedTexture` / `GpuTexInfo`; the renderer
  creates the GPU texture `RGBA8Unorm` (`GPU_FMT_RGBA8`) instead of
  `RGBA8UnormSrgb`. The textured model shaders sample it with the TBN frame;
  merged R1, cutout passes and staged loading remain unsupported.
- **Memory (measured by `tex_normal_tests.blood`)**: the chain layout is the
  color one — RGBA8, full chain, about `4/3 x w x h x 4` bytes; the Toksvig
  factor rides in the existing alpha, so a normal map costs exactly what a
  color map of the same size costs, on CPU (kept copy) and GPU (uploaded
  levels) alike:

  | Size | Levels | Chain bytes | MiB (one copy) |
  |---|---|---|---|
  | 512x512 | 10 | 1,398,100 | 1.33 |
  | 1024x1024 | 11 | 5,592,404 | 5.33 |
  | 2048x2048 | 12 | 22,369,620 | 21.33 |
  | 4096x4096 | 13 | 89,478,484 | 85.33 (formula) |

  CPU copy + GPU copy = 2x the table. On the reference GTX 960 (2-4 GB),
  sixteen 1024x1024 normal maps cost about 171 MiB total (< 9% of 2 GB);
  `g.stats.bytes_static` accounts the uploaded levels like any texture.
- **Approximations, documented**: each level filters its *renormalized*
  parent, so the Toksvig factor compounds approximately down the chain;
  hardware bilinear inside a level averages the stamped alphas (a Jensen
  gap, second order); level-0 alpha overwrites the authored alpha.

## GPU tangent stream (2b)

- `GpuModelData.tangents` (filled by the rigged and legacy builders
  only when a primitive carries a normal map) is stored by
  `gpu_model_add` in its own host array (`GpuModel.a_tangents`, one
  `vec4` per vertex, length validated against the vertex count) and
  uploaded once by `need_model` into a separate storage buffer, bound
  as group(1) binding 4 of the model layout. Models without a stream
  bind a shared 1-vec4 dummy (`GpuSkinning.tangents_dummy`, the R6
  white-texel precedent): zero per-model cost, and `g.stats.bytes_static`
  accounts the uploaded stream.
- `vs_main` reads `tangents[min(vertex_index, arrayLength - 1)]` (the
  clamp makes the dummy read index 0), skins the tangent through the
  same four joint influences as the normal (rotation part only),
  transforms it by the linear part of `instance.model`, renormalizes,
  and outputs it at `@location(8)` with the handedness `w` flat at
  `@location(9)`, flipped when `determinant(instance.model) < 0`
  (mirroring model matrices). The compute skinning path passes a
  constant tangent and outputs none.
- `gpu_debug_read_tangent(model_id, i)` reads the stored frame back
  without GPU, proving the stream Blood/C/WGSL.
- The merged static path (`GpuVertex`, `WGSL_R1_*`) is unchanged:
  `scene_reject_textures` still refuses textures there, and the staged
  resource loader does not carry tangents yet (follow-up with hot
  reload).

## Normal map sampling (2c)

- `gpu_model_bind_textures` maps each material normalTexture into the
  SAME slot pool as the base color (dedup included): `mat_normal_slots[m]`
  is the slot or `GPU_TEX_SLOT_NONE`. One texture shared by base color and
  normal reuses one slot; the 8-slot pool overflow stays an explicit
  `TooManyModelTextures` error.
- The texture bind group gains binding 18: per-material texture params
  (8 u32 per material: the normal row, then the extra-map row), stored by `gpu_model_add` in
  `GpuModel.a_normals` only when a material samples a map; groups without
  maps bind a shared NONE buffer (`GpuTexturing.none_normals`).
- `apply_normal_map` (WGSL_TEX_SAMPLE) builds the TBN from the
  interpolated tangent (re-orthogonalized against the normal) and the flat
  handedness `w`, decodes the map (`rgb * 2 - 1`, scale on the tangent-space
  XY only, renormalized) and returns the perturbed normal plus the Toksvig
  roughness `min(1, sqrt(r^2 + max(0, 1 - alpha^2)))` — the WGSL mirror of
  `normal_toksvig_roughness`. Slot NONE returns the inputs unchanged.
- Wired in the model path only: `fs_main_tex` (direct) and `fs_gbuffer_tex`
  (HDR deferred G-buffer) of WGSL_SKIN_RENDER_TEX_FS — rigid, instanced and
  animated models alike. The merged R1 path and the cutout passes are
  unchanged; the historical static load (glb_load_scene) stays pre-R6; the strict textured static loader `glb_load_scene_textured` / `glb_load_scene_file_textured` shares the same implementation (`glb_load_scene_impl(file, textured)`): real TEXCOORD_0, `rigged_material` parsing all five texture maps, and a tangent stream when a `normalTexture` is present. Textured static scenes feed `gpu_model_build_static` (UVs, tangents and normal-texture keys packed) and bind through `glb_upload_material_textures` + `gpu_model_bind_textures`.
- Deferred wet surfaces: `fs_gbuffer_tex` flags normal-mapped pixels that take the world-space materials in GB0.w (1 instead of 2/3, the free level of the RGB10A2 2-bit alpha); the extended lighting pass rebuilds the geometric normal from the depth derivatives for those pixels and `surface_apply` reads it for the puddle mask and the pool flattening, so a normal map can no longer break the wet ground (dry dots inside pools). Pixels without a map keep w = 2/3 and the bit-identical path.
- `gpu_debug_read_normal_params(model_id)` reads the stored params back
  without GPU.

## Status

Done: tangent math (`tangent.blood`), glTF reading on the rigged,
legacy and static textured paths (`glb.blood`), staged resource loading of
base color and normal textures for static scenes and rigged groups
(`resources.blood`), the model-level tangent
stream (`gpu_skin.blood`), normal-map textures as linear data
(`tex_normal.blood`: renormalized mips, Toksvig factor in alpha,
`gpu_upload_normal_texture`), GPU tangent streaming, TBN sampling,
byte-identical no-map proofs, image proofs and the `examples/normal_map`
armoured-door demonstration. The PBR increment also covers
`metallicRoughnessTexture`, `occlusionTexture` and `emissiveTexture` on
the textured model paths. Merged R1, cutout passes and the environment and
wet-ground routes keep the limits listed above.

## Visual proofs

### Armoured door (current)

- `door_mesh.blood` builds a real 51,234-triangle detailed front with
  recessed plates, rivets, grooves, a six-slat vent and beveled borders, and
  a 66-triangle light cage with the same UV layout and shared shell/neon.
- `door_bake.blood` rasterizes the detailed triangles in UV space with
  an orthographic z-buffer. It reads positions and normals from that mesh and
  writes a deterministic 1024px PNG; `--bake-only` reproduces the map
  without opening a GPU window.
- `door_render.blood` uses SANG HDR, PCF directional shadows, painted
  metal, a grazing key light, cyan/magenta neon and bloom. It captures three
  rows: key left, key right and a rivet close-up, each with light/mapped/
  detailed columns.
- The inspected comparison board (`door_render.blood` capture, 2448x2640
  pixels, with triangle counts written in every cell) shows the mapped middle
  column reading as the detailed right column, not as the flat left column, in
  all three rows.
- Normalized ImageMagick RMSE for unmapped/detailed versus mapped/detailed:
  row 1 `0.09290` versus `0.05240`, row 2 `0.09599` versus
  `0.04261`, row 3 `0.07429` versus `0.01677`. The mapped image is
  closer to the detailed image on every row.
- The public example image is `docs/images/normal-map-door.png`.

### Legacy grid proof

The `--grid` mode retains the earlier eight captures for mirrored UVs,
rotation, negative scale and flat-map pixel identity. Reference scenes without
normal maps remain covered by `scripts/reference-hashes`.
## Upload API — glb_texture.blood (rendering increment)

| Item | Signature |
|---|---|
| `GlbResolvedNormal` | struct: material, texture, image, mime, byte_length, buffer_view, sampler, scale |
| `glb_resolve_normal` | (file: GlbFile, material_index: u64) -> Option<GlbResolvedNormal> fails { GlbError } — validated normalTexture chain, .None when absent |
| `glb_upload_material_textures` | (file: GlbFile) -> Vec<u64> needs { GpuHost } fails { GlbError } — uploads every referenced texture, ids indexed by glTF texture index (0 = none), the format gpu_model_bind_textures expects |

Policy: baseColorTexture uploads in sRGB (gpu_upload_texture), normalTexture
as linear data (gpu_upload_normal_texture: renormalized mips, Toksvig factor
in alpha). One glTF texture index used in both roles is refused
(ConflictingTextureRoles); the same image under two indices uploads twice
with the right format each. A refused GPU upload fails with
TextureUploadFailed { texture, code }. Known limit: resources.blood (async
loader) still resolves base colors only — a normal-mapped GLB loaded through
resource_load_sync fails at bind with an explicit error.
