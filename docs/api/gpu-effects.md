# GPU Effects

Bloom, textures, environment lighting, post-processing, transparent
effects, per-material glow, offscreen capture, static instance effects,
specular antialiasing, render scale, and XRAY silhouettes.

## HDR bloom in the pre-pass — `gpu_bloom.blood`, `gpu_effects.blood`

A true HDR bloom **inside the existing 3D pass**, inserted between lighting
and composite of the deferred path — **BEFORE the UI pass** (the
headless-only `blood_linux_post_next` hook is NOT used, no fake glow drawn
in the HUD, no second GPU renderer owner in `sang.render`). Pass chain (fullscreen triangles,
same device/encoder/queue as the pre-pass):

`lighting -> hdr_color` (unchanged) -> **bright** (soft-knee threshold on
`hdr_color`, half-resolution target) -> **separable 9-tap blur H then V**
(half, ping-pong) -> **box 2x2 downsample** (quarter) -> **separable 9-tap
blur H then V** (quarter, ping-pong) -> **composite+glow**:
`hdr + (glow_half*0.6 + glow_quarter*0.4) * intensity` **BEFORE exposure +
ACES tonemap** -> host target -> UI pass on top (unchanged).

**DISABLED by default** (`--bloom`, combined with `--hdr-pbr`): without
activation, the deferred/shadow paths are **strictly unchanged** — same
WGSL modules, pipelines, bind groups, uploads — proven **byte-for-byte** by
SHA-256 in `scripts/verify`. The composite+glow lives in a **SEPARATE
module and pipeline** (`fs_composite_bloom`, group layouts 0/1 reused +
group 2 bloom): the original composite module is never modified. **Debug
views bypass bloom** like they bypass tonemap (original pipeline kept,
draws stay 4). A **single uniform write per frame** (wgpu queue writes are
ordered BEFORE submission — impossible to rewrite between two passes of
the same encoder): H/V direction and half/quarter scale are **distinct
WGSL entry points**. The blur uses `textureLoad` + edge clamp (**no
sampler** — also works on the non-filterable RGBA32Float fallback). Bloom
resource creation failure -> `last_error=BLOOM (12)` + fail-closed (clear),
explicitly detected by the viewer — never a silent pseudo-glow.

Counters when bloom is active (measured, asserted in verify): **draws 4 ->
10** (+6 fullscreen passes), **bytes_frame +64** (bloom
uniform, one write per frame); `bytes_static` unchanged. On the timestamp
side, bloom GPU time falls in the "after lighting -> after composite"
segment (writes 3->4 unchanged).

Proofs: pure maths mirroring the WGSL tested against independent Python
f64 (`gpu_bloom_tests.blood`, 6 tests: soft-knee with Python references,
9-tap weights sum=1/symmetry/decay, convolve9, combine, scale_dims edge
cases, staged C config layout + setter validation); headless A/B same
scene/same poses (`--hdr-pbr` vs `--hdr-pbr --bloom`): 51582/307200 pixels
modified (16.79%), **all brightened, 0 darkened** (additive glow), max
channel delta 199, differences localized (bbox around emissive and
character), corners identical, emissive probe (1,245,252) -> (2,251,255),
**`hdr_color` readback identical** (glow is added in composite, not
lighting); `--bloom --shadows` interop (bytes_frame +240+64, shadow draws
separate unchanged); `--bloom` without `--hdr-pbr` explicitly refused
(exit 2).

| Item | Signature |
|---|---|
| `gpu_bloom_set_enabled` | `(on: bool) needs { GpuHost }` — default **false**; only affects the HDR deferred path, FINAL view |
| `gpu_bloom_set_params` | `(threshold: f32, knee: f32, intensity: f32)` — defaults 1.0 / 0.5 / 1.0; non-finite or negative -> ignored |
| `gpu_bloom_set_shape` | `(weight_half, weight_quarter, radius_half, radius_quarter: f32)` — defaults 0.6 / 0.4 / 2 / 2; integer radii bounded [1, 8], fractional value -> ignored (never truncated in WGSL) |
| `gpu_bloom_info` | `() -> GpuBloomInfo` — staged config read back without GPU + enabled/ready |
| Pure maths | `gpu_bloom_soft_knee`, `gpu_bloom_bright`, `gpu_bloom_convolve9`, `gpu_bloom_combine`, `gpu_bloom_scale_dims` — exact WGSL mirror |
| Constants | `BLOOM_W0..W4` (classic 9-tap weights, sum = 1 — **not** an exact normalized sigma=2 gaussian), `BLOOM_RADIUS_MIN/MAX` = 1/8; `GPU_ERR_BLOOM = 12`; `SangGpuBloom` 32 B staged, `SangGpuBloomFrame` 64 B uploaded |
| Viewer flags | `--bloom`, `--bloom-threshold <f>`, `--bloom-knee <f>`, `--bloom-intensity <f>` (requires `--hdr-pbr`) |

**Honest limits**: 2 scales only (half + quarter, no N-level pyramid in
classic mode); fixed blur weights (classic 9 taps); no bloom on the
forward path (`hdr_color` exists only in deferred); brightness = max
channel (no weighted luminance); `textureLoad` nearest-texel sampling
without linear sampler — steps can remain visible in the halo of large
emissive flats; bloom is not enabled by default — the A/B captures above
justify the rendering, but the default stays OFF to preserve byte-for-byte
non-regression of existing gates.

## Textures / UV PBR baseColor — `glb_texture.blood`, `tex_image.blood`, `gpu_tex.blood`, `gpu_textures.blood`, `viewer/tex_load.blood`

REAL sampling of embedded GLB `baseColorTexture` (PNG + JPEG), `TEXCOORD_0`
UVs really read, exact sRGB conversion, full mipmap chain, integration
into **both forward and HDR deferred** paths (textured G-buffer), explicit
1x1 fallback for models without texture/UV. **DISABLED by default**
(`--textures` opt-in): all paths are strictly unchanged without the flag
(bit-for-bit non-regression proven by A/B SHA-256, see
`scripts/verify-r6-textures`).

**Honest scope**: the effects on this page sample baseColor. The other glTF
maps (normal, metallicRoughness, occlusion, emissive) are documented in
normal-maps.md (PBR section).

### Architecture

- `sang/assets/gltf/glb.blood`: `read_uvs_at` reads `TEXCOORD_0` (VEC2, count ==
  vertex_count, F32 or U8/U16 **normalized** — otherwise `BadFieldType`);
  `uvs: Vec<f32>` field on `GlbMeshData` / `GlbScenePrimitive` /
  `GlbRiggedPrimitive` / `GlbSkinnedRiggedPrimitive` (EMPTY if absent —
  never fake UVs); `parse_base_color_texture` parses
  `pbrMetallicRoughness.baseColorTexture` (index + `texCoord` validated
  == 0, only set read) into `GlbMaterial.base_color_texture`
  (`GLB_TEXTURE_NONE = 0xFFFF...` if absent). **Two distinct loading
  modes**: the HISTORICAL loaders (`glb_load_model`, `glb_load_model_file`,
  `glb_load_rigged_scene`, `glb_load_rigged_scene_file`, `glb_load_scene` —
  unchanged signatures) are the exact pre-textures behavior: TEXCOORD_0
  ignored **without even being validated**, baseColorTexture not validated
  (`has_base_color_texture` boolean + blue-gray placeholder unchanged),
  historical static AND rigged scenes keep the texture refusal of
  `scene_material`/`scene_reject_textures`; the TEXTURED loaders
  (`glb_load_model_textured`, `glb_load_model_file_textured`,
  `glb_load_rigged_scene_textured`, `glb_load_rigged_scene_file_textured`,
  `glb_load_scene_textured`, `glb_load_scene_file_textured`)
  are strict (UVs validated + baseColorTexture validated) and used by
  the viewer `--textures` path (wiring: OFF -> historical, ON ->
  textured) and by consumers loading textured static scenes. `glb_load_file` (container) and `glb_resolve_base_color`
  remain the strict resolution API called only when ON. The textured
  static variant `glb_load_scene_textured` shares `glb_load_scene_impl`
  with `textured=true`: real UVs, parsed base/normal textures and a
  tangent stream feed `gpu_model_build_static`; the historical
  `glb_load_scene` is unchanged.
- `sang/assets/gltf/glb_texture.blood`: validated image/texture/sampler resolution —
  see API table below.
- `sang/assets/textures/tex_image.blood`: PNG and JPEG decoding in pure Blood
  (package `image`, progressive JPEG included), without GPU nor FFI; exact
  sRGB<->linear conversion (internal f64, clamp [0,1], IEC 61966-2-1);
  COMPLETE box 2x2 mipmap chain **in linear space** (clamped edges, half-up
  rounding `floor(x*255+0.5)`). Bytes identical to the former
  libpng/libjpeg-turbo path, pinned by digests in `tex_image_tests.blood`.
  Two differences, both wanted: 16-bit PNGs are read as sRGB (glTF) and no
  longer as linear light, and a truncated or corrupt JPEG is refused where
  libjpeg filled the missing part with gray. Codes `GPU_TEX_ERR_*` 1..8,
  formats `GPU_TEX_FMT_PNG/JPEG`.
- `sang/render/gpu_tex.blood`: upload and lifecycle. `gpu_upload_texture` hands the
  packed chain to the renderer in ONE call, which keeps a copy and creates the GPU objects at
  the next frame.
- `sang/render/gpu_skin.blood`: `GpuModelData` carries `mat_gltf_textures`
  (key = glTF index + 1, 0 = none), `mat_slots`, `slot_textures`;
  **explicit UV policy per build**: HISTORICAL builders
  (`gpu_model_build`, `gpu_model_build_legacy`, `gpu_model_build_legacy_with`)
  are the exact pre-textures behavior — UVs packed to zero, NO
  `MissingTexcoord` refusal (vertices bit-identical to before); TEXTURED
  builders (`gpu_model_build_textured`, `gpu_model_build_legacy_textured`)
  pack real UVs and refuse `MissingTexcoord` (43) if a material requires a
  texture without UVs. Factorization: `priv fn ..._impl(..., require_uv:
  bool)` + clear public wrappers; `mat_gltf_textures` is filled in BOTH
  cases (metadata without rendering effect until `gpu_model_bind_textures`
  is called); `gpu_model_bind_textures` (pure, testable without GPU) maps
  GPU ids to slots (dedup by texture, `GPU_TEX_SLOT_NONE = 0xFFFFFFFF` for
  materials without texture, `TooManyModelTextures` 49 beyond
  `GPU_TEX_MAX_SLOTS = 8`); `gpu_upload_model` (validation: slot < 8 AND < textures_count, ids resolved — otherwise
  error 14, never a silent fallback).
- `sang/render/gpu_textures.blood`: text bind group (18 entries: tex_info uniform +
  mat_slots storage + 8 samplers + 8 textures); WGSL `sample_base_color`
  with `textureSampleLevel` (explicit LOD from dpdx/dy at shader top) and
  early-return `(1,1,1)` on slot NONE; textured pipelines forward AND
  deferred G-buffer; `RGBA8UnormSrgb` texture (hardware sRGB conversion
  at sampling) + sampler mapped from glTF params; internal white 1x1
  fallback; dummy "all NONE" bind group for models without config.
  **The shadow pass does NOT sample baseColor** (pipeline unchanged —
  proven by bit-identical A/B `--hdr-pbr --shadows` with/without
  `--textures`).
- `viewer/tex_load.blood`: fail-closed viewer chain (resolution -> bytes ->
  upload -> textured build -> bind), grep-able `gpu.tex id=... gltf=...
  mime=... WxH levels=... format=... sampler=...` prints, and
  `tex_static_bytes` (EXACT formula of texture bytes counted in
  `stat_bytes_static`: mipmap chains + text bind groups
  `material_count*4 + 128` + dummy 132 + white fallback 4).

### Public API (excerpts)

| Function | Signature / role |
|---|---|
| `glb_images` | `(file: GlbFile) -> Vec<GlbImageInfo> fails { GlbError }` — mime + bufferView + length validated; empty list if no images |
| `glb_image_bytes` | `(file, index) -> Vec<u8> fails { GlbError }` — bufferView bytes (owned copy) |
| `glb_textures` | `(file) -> Vec<GlbTextureInfo> fails { GlbError }` — source image + optional sampler, indices validated |
| `glb_sampler` / `glb_sampler_default` | resolved sampler (engine defaults: mag 9729 LINEAR, min 9987 LINEAR_MIPMAP_LINEAR, wrap 10497 REPEAT); filters/wraps outside glTF enum -> `BadSamplerFilter` 48 |
| `glb_resolve_base_color` | `(file, material_index) -> Option<GlbResolvedBaseColor> fails { GlbError }` — full texture->image->bytes+sampler chain; `.None` if the material references none (factor-only path) |
| `gpu_upload_texture` | `(bytes, declared_format, sampler) -> u64 needs { GpuHost }` — generational id or 0 (error 13 decode/format, 15 argument, 14 no more slot); C decode + mipmaps, lazy GPU objects at pre-pass |
| `gpu_tex_info` / `gpu_tex_read_pixel` / `gpu_tex_count` | debug WITHOUT GPU (CPU copies of levels kept) |
| `gpu_live_counts` / `gpu_model_count` | `GpuLiveCounts {models, textures, arrays, objects}`: GPU objects alive (host arrays and native objects through `array_live` / `object_live`); the refusal tests compare them before and after a failed load |
| gpu_engine_allocated_bytes | Bytes of engine-held GPU buffers and textures counted by the host from their descriptors (sang_gpu_live_bytes); render targets are host textures, so they are included; what the engine allocated, not driver VRAM |
| `gpu_set_textures_enabled` | `(on: bool)` — arms textured pipelines; **default false** |
| `glb_load_model` / `glb_load_model_file` | HISTORICAL pre-textures loading: UVs ignored without validation, bct not validated |
| `glb_load_model_textured` / `glb_load_model_file_textured` | strict TEXTURED loading: UVs validated + bct validated — used only by `--textures` |
| `glb_load_rigged_scene` / `glb_load_rigged_scene_file` | HISTORICAL rigged loading: total texture refusal via `scene_material` |
| `glb_load_rigged_scene_textured` / `glb_load_rigged_scene_file_textured` | strict TEXTURED rigged loading: UV + bct validated, other PBR maps refused |
| `gpu_model_build_textured` | `(scene) -> GpuModelData fails { GlbError }` — TEXTURED rigged build: real UVs + `MissingTexcoord` 43 if texture required without UVs (vs `gpu_model_build`, exact historical) |
| `gpu_model_build_legacy_textured` / `gpu_legacy_material_textured` | TEXTURED legacy build: parsed glTF material (real factors) + real UVs; `MissingTexcoord` 43 if texture required without UVs (historical `gpu_model_build_legacy[_with]` refuses NOTHING and packs UV = 0) |
| `gpu_model_bind_textures` | `(data, tex_ids: [u64]) -> GpuModelData fails { GlbError }` — pure; `tex_ids[i]` = GPU id of glTF texture at index i (0 invalid if referenced -> 12) |
| `gpu_model_tex_slots` | `(model_id) -> (Vec<u32>, Vec<u64>)` — slots read back |
| `gpu_set_material_textures` | global config (parallel to `gpu_set_materials`) |
| `uvs` fields | `GlbMeshData` / `GlbScenePrimitive` / `GlbRiggedPrimitive` / `GlbSkinnedRiggedPrimitive` / `GlbSkinned` — flattened TEXCOORD_0 (2 f32/vertex), EMPTY if absent |

### Error codes

- `GlbError` (via `error_code_of` in tests): `MissingTexcoord` 43,
  `ExternalImageUri` 44 (external uri — never a silent load),
  `UnsupportedImageMime` 45, `MissingImageBufferView` 46,
  `UnsupportedTexcoordSet` 47 (texCoord != 0), `BadSamplerFilter` 48,
  `TooManyModelTextures` 49, `UnsupportedAlphaMode` 50 (alphaMode BLEND or
  unknown — typed refusal; MASK is accepted with `alphaCutoff`);
  `IndexOutOfRange` 12 / `AccessorOutOfBounds` 20 for bounds.
- GPU: `SANG_GPU_ERR_TEX` 13 (decode/format), `TEX_SLOTS` 14 (invalid slot
  / unknown id), `TEX_STATE` 15 (pipeline state).
- Decoding (`gpu_tex_*`): OK 0, ARG 1, FORMAT 2, PNG 3, JPEG 4, CAP 5,
  DIM 6, MEMORY 7, MIME 8.

### sRGB / mipmaps / sampling contracts

- Base color uploaded as `RGBA8UnormSrgb`: sRGB->linear conversion is done
  by hardware at sampling; mipmaps are generated **in linear space** on
  the CPU (box 2x2, average of 2x2 texels converted to linear then
  reconverted sRGB half-up) — averaging in sRGB space would give different
  results (discriminating test: 2x2 (R,G,B,W) -> (188,188,188,255) in
  linear vs 191 in sRGB).
- Sampling: `textureSampleLevel` with explicit LOD computed from dpdx/dy
  (approximation of hardware LOD — documented, not a hardware implicit
  (derived) LOD); linear sampler mapped from glTF filters/wraps
  (9728/9729, 9984..9987, 33071/33648/10497).
- Texture x `baseColorFactor` multiplication in the shader
  (`sample_base_color` x material factor).
- Slot NONE -> early-return `(1,1,1)` WITHOUT sampling: the no-texture path
  is mathematically identical to before (`fl(a*1.0) = a`) — **proven
  bit-identical by A/B SHA-256** (forward, deferred, deferred+shadows: 0
  differing byte).

### Review fixes — all proven by execution

- **No-UV non-regression without `--textures`**: the `MissingTexcoord`
  refusal had been imposed unconditionally in historical builders (the
  no-UV fixture failed even with the flag OFF). Fixed by the `require_uv`
  policy (see Architecture): historical builders = exact pre-textures (zero
  UVs, no refusal), textured builders = real UVs + refusal. Discriminating
  test: historical build accepts the no-UV fixture (uv == 0.0 read back
  word for word), textured build refuses (43); end-to-end proof: no-UV
  fixture WITHOUT `--textures` -> exit 0 + PNG; WITH `--textures` -> exit 1
  MissingTexcoord.
- **Silent deferred fallback on late activation / toggle**:
  `sang_gpu_ensure_gbuf_tex_pipelines` was only called from
  `try_init_hdr_format`. Now the pre-pass (re)creates textured G-buffer
  pipelines when `hdr_enabled && hdr_ready && !gbuf_tex_ready` (covers HDR
  init THEN textures ON, and the OFF->ON cycle while HDR runs —
  `release_tex` destroys pipelines but keeps CPU copies, lazy re-upload);
  defense in depth at draw: `tex_active && !gbuf_tex_ready` -> `TEX_STATE`
  15 + clear + abort (fail-closed, never a silent fallback to untextured
  pipelines). **Execution proofs** (viewer flags `--textures-late` /
  `--textures-toggle`): final PNG of late mode **bit-identical** to
  always-ON; toggle (ON->OFF->ON) final PNG bit-identical to always-ON;
  OFF-frame captures bit-identical between themselves and different from
  always-ON — the OFF frame is truly untextured, no silent fallback.
  `last_error=0` at every frame of proof modes.
- **Debug readback**: sized from the model. Test: 70-material model -> 70 slots + 1 id read back WITHOUT
  trap or truncation.
- **Bind group XOR key collision**: `config_version ^ (tex_generation<<8) ^
  (material_count<<20)` collided (overlapping fields). Replaced by three
  separately compared fields.
- **Memory ceiling BEFORE allocation**: `TEX_MAX_DIM = 4096`, verified at
  PROBE (PNG and JPEG) before anything is allocated. 4096x4096 = 64 MiB
  exactly remains ACCEPTED (inclusive limit). Tests: 8192x8192 and 4097x1
  probes -> `DIM` 6; 4096x4096 probe -> OK; giant upload -> id 0 + error
  13 without consuming a slot; end-to-end: 8192x8192 fixture -> exit 1
  GPU error 13.
- **Textured forward path proven**: `gpu_set_material_textures` had no
  caller. New `--textures-r1-demo` demo (synthetic quads + PNGs generated
  in Blood): first user of `gpu_set_material_textures`, 9 **byte-exact**
  pixel probes (V orientation: top (255,0,0) / bottom (0,0,255); REPEAT
  wrap (250,255,0) vs CLAMP (0,255,0) discriminated at u = -0.125;
  texture x factor 0.5 = (188,188,188) = exact sRGB(0.5); minified gray
  LOD 187 span 12 vs magnified span 242; slot NONE -> exact orange
  (255,188,0)). A/B: without `--textures` the texture probes FAIL (rc 6,
  factor-only (255,255,255)) and slot NONE renders the SAME orange in both
  runs (fallback bit-identical to the untextured path).
- **alphaMode**: `GlbAlphaMode` parses OPAQUE/MASK and refuses BLEND or
  unknown modes (`UnsupportedAlphaMode` 50). MASK carries `alphaCutoff`
  (glTF default 0.5, validated in [0,1]) into `GPU_MAT_ALPHA_MASK` and the
  upper 24 bits of the material flags; `gpu_mat_alpha_cutoff` is the CPU
  mirror (0, 0.5 and 1 exact, precision ~6e-8). The cutoff is read only for
  MASK; OPAQUE ignores it as before. The R2 forward/deferred geometry passes
  reuse their single RGBA base-colour sample for alpha, and the lazy alpha
  shadow pipeline discards below cutoff.
  doubleSided keeps the back-face normal flip. OPAQUE materials keep their
  original writes bit for bit. GPU proof: front/back cutout quad, opaque
  control and shadow-map comparison in `gpu_alpha_mask_tests.blood`.
- **Leak on partial textured G-buffer pipeline failure**:
  `sang_gpu_ensure_gbuf_tex_pipelines` assigned `r1_gbuf_tex_pipeline` /
  `r2_gbuf_tex_pipeline` directly; if R1 succeeded and R2 failed, the R1
  pointer stayed set and was overwritten without release on the next frame
  (leak per error frame). Fixed: creation in LOCALS `p1`/`p2`, assignment
  of both fields only on double success, release of locals on failure, and
  defensive purge of any residual pointer at function entry.
- **OFF strictly unchanged false AT LOADING**: fixtures with bad UVs
  (TEXCOORD_0 as VEC3) and bad texCoord (texCoord=1) were refused even
  OFF. Fixed by separating loading modes (see Architecture): historical =
  exact pre-textures, textured = strict, viewer wired OFF->historical /
  ON->textured. **Proofs**: dedicated unit test + end-to-end: bad-uv /
  bad-texcoord fixtures OFF -> exit 0 + PNG **bit-identical to the
  original OFF goblin and the real pre-textures binary**, ON -> exit 1 +
  explicit message + no PNG.

### Honest limits

- **baseColor only** for the effects on this page; the glTF PBR maps are in
  normal-maps.md.
- 8 distinct texture slots per model (`GPU_TEX_MAX_SLOTS`), 64 live
  textures, 16 mip levels max.
- Manual approximated LOD (dpdx/dy) instead of hardware implicit LOD.
- The historical static loader (`glb_load_scene`) stays untextured; the strict
  textured static loader (`glb_load_scene_textured`, used by the resource
  loader for static scenes) samples base color, normal, metallicRoughness, occlusion and emissive maps;
  legacy mobs
  go through the textured legacy build.
- `bytes_static` now includes (when `--textures`) texture bytes: mipmap
  chains + text bind groups + white 1x1 fallback — formula replicated in
  `viewer/tex_load.blood` (`tex_static_bytes`) and asserted by demos.
  **Cumulative semantics**: `stat_bytes_static` is cumulative since reset
  and also INCREASES at each upload/rebuild — the formula above only holds
  for the initial flow, not for a cumulative counter after toggles.
- **Textured build drawn without textures**: a TEXTURED-built model
  rendered with the flag OFF uses its TRUE `baseColorFactor` (e.g. white),
  not the blue-gray placeholder (0.55/0.68/0.78) that the historical build
  substitutes when a baseColorTexture exists — pixels therefore differ
  slightly from the "always-OFF historical" run (proven and explained by
  measurements). This is documented behavior, not a silent fallback.
- Alpha/transparency: MASK is implemented with the baseColor factor alpha
  times the baseColorTexture alpha (or factor alpha alone without a map),
  in the R2 forward/deferred geometry passes and in the shadow pass.
  BLEND and unknown modes remain typed refusals (error 50). The cutoff is
  packed in the upper 24 bits of `GpuModelMaterial.flags`, so the public
  `@repr(C)` material layout is unchanged. OPAQUE materials do not take the
  discard branch and keep their previous output bit for bit. MASK base-colour
  textures receive independent coverage-preserving mip variants per exact
  cutoff at staged registration. Level 0, RGB bytes, OPAQUE users and non-MASK
  textures keep their original bytes; synchronous and progressive loaders
  produce the same chains and logical slots. A level keeps the base survivor
  fraction rounded half-up to a whole texel, so a fraction that a small level
  cannot represent is an explicit boundary, not a silent global filter change.
  The measured coverage and distant-foliage proofs are in `normal-maps.md`.

### Viewer and proofs

- Flag `--textures` (requires `--gpu-skinning`, `--hdr-pbr` or
  `--lineup-demo` — otherwise explicit exit 2); `gpu.tex ...` prints per
  uploaded texture.
- Proof flags: `--textures-late` (activates textures AFTER frame 1, HDR
  already initialized — `--frames >= 2`) and `--textures-toggle` (ON->OFF->ON
  cycle, `*.frame2-off.png` capture of the OFF frame — `--frames >= 3`);
  require `--textures --lineup-demo --hdr-pbr`.
- Flag `--textures-r1-demo`: textured forward demo without model
  (synthetic quads + generated PNGs, 9 byte-exact probes); with
  `--textures` -> rc 0, without -> control A/B run rc 6 (texture probes
  failing).
- `scripts/verify-r6-textures` (does NOT modify `scripts/verify`): replays
  headless GPU captures with/without `--textures`, A/B SHA-256 (fallback
  bit-identical, textured different), independent pixel measurements
  (Python stdlib PNG decoder + ImageMagick cross-check), end-to-end error
  paths (exit 2 without GPU path; exit 1 MissingTexcoord; exit 1 corrupted
  image GPU 13).
- Unit tests: `sang/host_tests/gpu_tex_tests.blood` + `sang/host_tests/glb_texture_tests.blood` —
  sRGB vs Python f64 references, 256-byte round-trip, mipmaps vs Python,
  real asset decoding vs ImageMagick, real UVs (exact f32 bits),
  normalized U8/U16, errors 43..50, bind slots, upload without GPU,
  require_uv policy, memory ceilings, alphaMode, 70-material readback,
  historical/textured loading modes.
## Environment lighting — `gpu_env.blood`, `gpu_lighting.blood`

**DISABLED by default**: without activation, modules, pipelines, bind groups
and uploads remain intact — proven by the neutral path producing the
reference byte-for-byte, and by `scripts/verify` (all references
unchanged). When at least one option is active, the HDR deferred pre-pass
uses a **separate extended lighting pipeline** (concatenated WGSL module
`SHADOW + ENV + LIGHTING_EXT`) and, for detail/wetness on merged geometry,
a **separate geometry pipeline** (`fs_gbuffer_detail`). Uploaded opaque R2
models keep their original G-buffer write unless `MODEL_WET` is explicitly
enabled; their fragment else branch is the original write, bit for bit.

1. **Analytical environment (procedural IBL, no cubemap)**: sky / horizon /
   ground (3 linear colors + intensity) + **optional neon band** (color,
   normalized horizontal direction, intensity, sharpness). Diffuse is
   hemispheric irradiance weighted by `n.y`; specular evaluates the
   environment in the reflected direction `reflect(-v, n)` with an
   **analytical blur** (widened sky/horizon/ground transition and widened/
   attenuated neon band according to roughness), multiplied by **Karis'
   `EnvBRDFApprox`** (`f0 = mix(0.04, base, metallic)`). Metals finally
   reflect the environment (before: `base * ambient * (1 - metallic)` = 0).
2. **Explicit view direction**: by default `v = normalize(eye - wp)`;
   `gpu_env_set_view_directional(true)` + `gpu_env_set_view_dir(dir_toward_
   observer)` use a **constant** direction (orthographic camera) chosen by
   the caller — never deduced from the matrix.
3. **World-space procedural detail (merged static geometry by default)**: **triplanar**
   value noise (1 octave, dominant-plane branches) at fine frequency
   (scale x2.4) modulating albedo (`0.82 + 0.36*noise`, reduced contrast)
   and roughness (x0.25): near-subliminal grain/wear, never stains (no
   normal perturbation; puddles smooth the normal toward +Y only on
   near-flat ground, gated by `smoothstep(0.94, 0.999, n.y)` — exactly 1.0
   for n.y >= 0.999 so flat ground stays bit-identical; on a slope the
   water follows the slope and only the roughness drop applies). Global
   parameters: albedo strength, roughness strength, normal strength (kept
   for API compatibility), scale. **Wetness 0..1**: soft irregular pools
   on up-facing faces (rotated low-frequency value noise, threshold
   `mix(0.78,0.30,w)`, wide transition 0.42, strength `mix(0.55,1,w)`).
   Uploaded textured R2 models read their glTF metallicRoughness map in
   `fs_gbuffer_tex` (row 1 of `mat_normals`: G = roughness multiplier,
   B = metallic multiplier; slot NONE samples white, so unmapped materials
   stay bit-identical in IEEE). The merged textured path has no extra-map
   rows (`need_material_textures` binds the shared NONE table), so it keeps
   the material factors instead of claiming an MR read that cannot happen.
   On every wet path, albedo darkening is scaled by `puddle * (1 - metallic)`:
   porous materials darken, metal is spared. Uploaded opaque models receive
   this detail only when `gpu_env_set_model_wet_enabled(true)` is also set.
   When a ground map is bound, the map's water level replaces the noise and
   the threshold is `mix(0.86,0.50,w)`: a wide damp rim (`edge-0.52` to
   `edge+0.18`) leads into the pool (`edge-0.10` to `edge+0.42`). The rim
   fades in with a wide damp transition, then the pool grows gradually:
   roughness falls smoothly to 0.075 at the centre, the normal flattens toward the geometric normal (rebuilt from the depth derivatives on normal-mapped ground, so neither the mask nor the water surface follows the map relief),
   and the albedo is only slightly dampened (>= 0.88) so a pool never reads
   darker than the wet ground around it. In the deferred lighting the water
   reflects the blurred environment skyline (roughness >= 0.32) with a
   readable sky/neon term and never clamps reflections to the sky colour;
   the SSR pass adds the sharp, vertically aligned scene reflection (26
   depth steps, 8 m, 2x2 colour average and a 5-tap soften in the add pass).
   Rain rings perturb the normal gently and add a bright crest. Applied in
   the lighting pass ONLY (no swimming on animated characters).
4. **Distance + height fog**: linear color + density, `start/end` span,
   exponential near-ground component (`height_base/falloff`), applied in
   lighting before exposure/tonemap. In ortho mode
   (`gpu_env_set_fog_ortho(true)`), the distance is the **horizontal XZ
   distance to the provided focal point** (`gpu_env_set_fog_focus`, e.g.
   the player); otherwise 3D distance to the eye.

`GpuEnv` uniform `@repr(C)` 752 bytes (47 vec4, align 16), whose size is
checked by a test; flag bits
`ENV=1, DETAIL=2, WET=4, FOG=8, VIEWDIR=16, SSAO=32 (internal), NEON=64, IBL=512, MODEL_WET=1024`.
Explicit error `GPU_ERR_ENV = 16`, clear fail-closed if init fails.

| Item | Signature |
|---|---|
| `GpuEnvInfo` | fields: flags, env_enabled, neon_enabled, view_directional, detail_enabled, wet_enabled, fog_enabled, fog_ortho, ibl_enabled, model_wet_enabled, wetness, intensity, detail_scale, fog_density |
| `gpu_env_set_enabled` / `set_neon_enabled` / `set_detail_enabled` / `set_wet_enabled` / `set_fog_enabled` / `set_view_directional` | `(on: bool) needs { GpuHost }` |
| `gpu_env_set_ibl_enabled` | `(on: bool) needs { GpuHost }` — analytical split-sum environment reflections (sky radiance blurred by roughness x Karis `EnvBRDFApprox`) added on the default ambient path; off by default (branch not taken, bit-identical), independent of `gpu_env_set_enabled` whose path already includes the term. Energy conservation: the diffuse ambient is scaled by `(1 - Fresnel Schlick)` when IBL is on (same kd as the full env path), AO multiplies both terms, and the sky colors should stay near the scene ambient level (a brighter sky legitimately brightens grazing reflections) |
| `gpu_env_set_model_wet_enabled` | `(on: bool) needs { GpuHost }` — opt-in world-space detail/wetness on uploaded opaque R2 models in the deferred G-buffer; off by default, WET alone leaves existing model rendering unchanged, and the fragment else branch is the original write bit for bit. The branch also requires DETAIL or WET; MODEL_WET alone does not switch the lighting pass |
| `gpu_env_set_colors` | `(sky, horizon, ground: math.Vec3, intensity: f32)` — linear colors, negative/NaN ignored |
| `gpu_env_set_neon` | `(color: math.Vec3, dir_xz: math.Vec2, intensity: f32, sharpness: f32)` — direction normalized, zero/negative/NaN ignored |
| `gpu_env_set_view_dir` | `(dir: math.Vec3)` — direction TOWARD the observer, normalized with guard |
| `gpu_env_set_detail` | `(albedo, roughness, normal, scale: f32)` — strengths in [0,1], scale > 0, whole batch ignored if invalid |
| `gpu_env_set_wetness` | `(w: f32)` — [0,1], out-of-bounds/NaN ignored |
| `gpu_env_set_fog_color` | `(color: math.Vec3, density: f32)` — linear rgb + density >= 0 |
| `gpu_env_set_fog_span` | `(start, end: f32)` — requires end > start |
| `gpu_env_set_fog_height` | `(base, falloff: f32)` — falloff > 0 |
| `gpu_env_set_fog_focus` | `(focus: math.Vec3)` — ortho fog focal point |
| `gpu_env_set_fog_ortho` | `(on: bool)` — horizontal focus distance vs eye mode (explicit) |
| `gpu_env_info` | `() -> GpuEnvInfo needs { GpuHost }` |
| `gpu_env_debug_read` | `() -> Vec<u64>` — 52 raw u32 words of `SangGpuEnv` |
| Pure maths | `gpu_env_smoothstep`, `gpu_env_gradient`, `gpu_env_neon_az`, `gpu_env_neon_radiance`, `gpu_env_radiance`, `gpu_env_irradiance`, `gpu_env_brdf_approx`, `gpu_env_fog_factor`, `gpu_env_detail_albedo_factor`, `gpu_env_detail_roughness`, `gpu_env_puddle_mask`, `gpu_env_puddle_roughness`, `gpu_env_puddle_albedo_scale`, `gpu_env_puddle_flat`, `gpu_env_puddle_normal`, `gpu_env_puddle_albedo_scale_metallic`, `gpu_env_ibl_furnace_total` — tested mirrors vs Python f64 |

**GPU white-furnace proof**: the test `gpu_env: IBL white furnace reads linear HDR pixels` renders a white dielectric at roughness 0 and n·v = 1 under a uniform radiance-1 environment, then reads five linear `hdr_color` texels before tonemap. All 15 channels match `gpu_env_ibl_furnace_total` within 0.01 (1 % of unit radiance, allowing implementation-specific floating-point and readback rounding): expected 1.005638, measured max 1.004883, max error 0.000755. An independent `max_value <= 1.02` bound guards energy creation. Removing only `col = col * (1 - f_env)` makes the same test fail at 1.044922 > 1.02 with error 0.039284; restoring the exact shader SHA restores green. The capture was inspected.

**Recommended settings (readable isometric neon night — viewer defaults)**:
`sky=(0.05,0.09,0.22)`, `horizon=(0.26,0.12,0.36)`, `ground=(0.02,0.025,
0.04)`, `intensity=2.2` (raise ~4 for a metal proof); neon
`color=(1.0,0.20,0.75)`, `dir_xz=(0.7,0.7)`, `intensity=4.0`, `sharpness=6`;
`view_dir = normalize(eye - target)`, `view_directional=true`; detail
`(0.55, 0.45, 0.35, scale=3.0)`, wetness `0.40`; fog `color=(0.06,0.08,
0.18)`, `density=0.22`, `span=(2,14)`, `height=(0,3)`, focus = player,
ortho=true.

**Proofs**: `scripts/verify-r7r8` generates `out/r7r8/` and asserts by pixel
measurements (Python stdlib PNG decoder): Cyborg metal torso ROI mean
luminance 51.72 -> 77.82 (+26.10), dark pixels 50.5% -> 15.5%; mega_arch
62245 px modified; ground detail total variation x2.44 (116k px modified),
mega_tile 54896 px modified (mean 1.4, subtle fine contrast); wetness rare
puddles: 10289 px modified, max 41, ground luma 132.61 -> 132.03; ortho fog
79254 px modified; extended neutral path == reference SHA. Captures opened
and inspected: `metal_off/on`, `metal_arch_off/on`, `detail_off/on`,
`detail_tile_off/on`, `wet_off/on` (+ `wet.png`), `fog_off/on`.
Base-vs-branch byte identity re-verified after the point-16 wet/IBL work:
`street --headless` captures (1280x720) built from 7ff33c7 and from the
branch are byte-identical (cmp + SHA-256) at t=3 (3a98e949...) and at
t=10 with rain FX active (1bbfee2f...), while t=3 and t=10 differ from
each other. Street sets no env flag (rain is FX sprites;
`gpu_env_set_rain` writes no flag bit), so every changed path stays
unreached and the expected rain difference is 0 bytes — confirmed.

**Honest limits**: **analytical** IBL (no cubemap or physical integration);
heuristic specular blur (gradient/neon widening), not a real convolution;
neon = directional band model, not a skyline; detail/wetness only on the
G-buffer path (not forward paths); uploaded opaque R2 models require the
opt-in MODEL_WET flag (off by default), merged geometry uses DETAIL/WET; deterministic
procedural noise (no textures); puddles only appear on `n.y > 0.15` faces;
fog applied before tonemap (background/clear is not fogged); environment
is not "darkened" by shadows (no ambient occlusion — see SSAO below).

### Environment map and world-space materials — `gpu_surface.blood`, `gpu_lighting.blood`

The map replaces the analytic sky in the extended lighting: sky gradient
(`gpu_env_set_colors`), city skyline with lit windows, and up to 24 light cards.
It is an octahedral 256² texture whose six levels are blurred analytically, one
per roughness; it is rendered again only when its description changes. Diffuse
ambient light reads the last level, reflections the level of the roughness. On
flat ground seen by an orthographic camera every pixel reflects the same
direction, so reflections are read on a ceiling fixed in the world.

The materials give every static model relief, wear and dirt from its world
position, without texture coordinates: metal above 0.35 metallic, ground on
upward faces, concrete elsewhere. They are evaluated once per pixel in the
lighting pass. Below 0.3 m the ground map says where water gathers (its level is
the wetness), where people walk and where slabs lie: no map, no water. Puddles
are only slightly dampened, reflect the blurred skyline and brighter lights,
and receive aligned SSR scene reflections.

| API | Effect |
|---|---|
| `gpu_env_set_map` / `gpu_env_set_map_enabled` | `(GpuEnvMap) -> bool` — false on invalid values or more than `GPU_ENV_CARDS_MAX` cards |
| `GpuEnvCard` | light rectangle: direction, half sizes in radians, linear color |
| `gpu_env_set_surface` / `gpu_env_set_surface_enabled` | `(GpuSurface)` — repeats per meter, albedo, roughness and relief strengths |
| `gpu_model_set_surface` | `(model_id, on) -> bool` — static uploads take the materials; turn it off for a static model that moves |
| `gpu_model_set_shadow` | `(model_id, on) -> bool` — leaves a model out of the shadow map (ground, flat geometry) |
| `gpu_env_set_ground_map` | `(px, w, h, x0, z0, size_x, size_z) -> bool` — 4 bytes per texel: water level, wear, slab strength, unused |
| `gpu_env_set_dry_zones` | `(zones: [f32])` — up to 32 rings (x, z, outer, inner radius) without water nor reflections, set every frame |
| `gpu_env_set_rain` | `(time, strength)` — rain rings on the water |
| `gpu_env_set_reflections` | `(strength)` — half-resolution screen-space scene reflections in puddles (26 steps, 8 m reach, thickness-bounded hits, 2x2 colour average, softened add pass); needs materials, wetness and the directional view |
| `gpu_post_set_filmic` | tone curve with a soft toe (`hdr_filmic_fit`) instead of `hdr_aces_fit` |

All of them are off by default and need `gpu_env_set_enabled(true)` on the HDR path.
## Post-processing — `gpu_post.blood`, `gpu_bloom.blood`, `gpu_effects.blood`

**DISABLED by default**; **SEPARATE** pipelines/modules when active.
`gpu_bloom_set_quality` preserves the classic API (CLASSIC mode = default
byte-identical).

- **SSAO**: half-resolution (`max(w/2,1) x max(h/2,1)`), **8 fixed spiral
  samples** (WGSL constant, in the requested 8..12 range) x rotation by
  `ssao_hash` of the **world cell** reconstructed from depth via
  `inv_view_proj` (cell quantized with `floor` at `SSAO_GRAIN_SCALE` = 4.8
  hash units per world unit, about seven half-resolution pixels per cell at
  the reference zoom, so a one-pixel camera glide rarely crosses a cell
  boundary and the grain stays stable under sub-pixel motion; Y mixed in so
  axis-aligned walls get a 2D-varying input): the grain follows the world
  under camera motion, not the screen pixel,
  radius in **world units**, occlusion compared by depth slope, then
  **bilateral blur** (5-tap depth-sensitive cross). **Explicit**
  projection: `gpu_post_set_ssao_ortho(true)` (linear formula) or `false`
  (perspective) — requires `gpu_hdr_set_inv_view_proj` and
  `gpu_hdr_set_clip_planes`. AO is sampled by the extended lighting
  (RGBA16Float + linear sampler; RGBA32Float fallback = nearest) and
  multiplies **ONLY** the ambient/IBL term — direct lights and emissive
  are never attenuated. 2 fullscreen passes (draws +2) +176 B uniform when
  active, FINAL view only (debug views bypass).
- **Quality bloom (5-level pyramid)**:
  `gpu_bloom_set_quality(GPU_BLOOM_QUALITY_PYRAMID)`. `hdr_color ->
  prefilter 13 taps (half-res downsample) + soft-knee threshold on the
  average -> 4 downsamples 13 taps -> 5 levels -> 4 additive tent 3x3
  upsamples` (when radius = 1.0, exact tent 3x3 via 4 bilinear taps with
  the linear sampler; otherwise 9 taps), result accumulated in `up[0]`
  added BEFORE exposure/tonemap. **Linear clamp** sampler on filterable
  `RGBA16Float` (RGBA32Float fallback: non-filtering nearest sampler,
  documented). Intensity via `gpu_bloom_set_params`, **radius**
  `gpu_bloom_set_pyramid_radius` — radius bounded to 0.25..4.0, out-of-bounds ignored.
  9 passes (+9 draws) +16 B uniform; CLASSIC mode unchanged (6 passes,
  +64 B).
- **FXAA**: after tonemap, **before the UI pass**: the extended composite
  writes to an offscreen LDR target at the host target format then the
  FXAA pass (5 detection taps + 4 directional taps + soft subpix blend,
  perceptual `sqrt` luma) writes to the host target. 1 draw (+1), +0 B;
  active only in FINAL view. Adjustable threshold/subpix.
- **Grading + dithering** (in the extended composite): contrast around
  0.5, saturation (Rec.709 luma), additive shadow/highlight tints
  (weights `(1-l)^2` / `l^2`), radial vignette `smoothstep(0.35,1,r*sqrt(2))`,
  clamp [0,1]; **triangular dithering** +/-0.5/255 in sRGB space
  (anti-banding) applied last (in FXAA if active, otherwise in composite).
  +112 B `SangGpuPostFrame` uniform when the extended composite is active.

| Item | Signature |
|---|---|
| `GpuPostInfo` | flags, ssao_enabled, fxaa_enabled, grade_enabled, dither_enabled, ssao_ortho, post_ready, bloom_pyr_ready, bloom_quality, bloom_pyr_radius |
| `gpu_post_set_ssao_enabled` / `set_fxaa_enabled` / `set_grade_enabled` / `set_dither_enabled` | `(on: bool) needs { GpuHost }` |
| `gpu_post_set_ssao` | `(radius: f32, intensity: f32, bias: f32)` — radius > 0, intensity >= 0, bias >= 0, non-finite/negative ignored |
| `gpu_post_set_ssao_ortho` | `(on: bool)` — explicit projection mode |
| `gpu_post_set_fxaa` | `(threshold: f32, subpix: f32)` — [0,1] |
| `gpu_post_set_grade` | `(contrast: f32, saturation: f32, vignette: f32)` — contrast > 0, saturation >= 0, vignette [0,1] |
| `gpu_post_set_grade_tints` | `(shadows: math.Vec3, highlights: math.Vec3)` — added linear tints |
| `gpu_post_set_dither` | `(strength: f32)` — [0,4] |
| `gpu_post_info` / `gpu_post_debug_read` | `GpuPostInfo` / 20 raw u32 words |
| `gpu_bloom_set_quality` / `gpu_bloom_set_pyramid_radius` | `(mode: u64)` (0 classic / 1 pyramid, other ignored) / `(radius: f32)` [0.25,4] |
| `GpuBloomInfo` | classic fields + `quality: u64`, `pyramid_radius: f32` (12 words read, first 10 compatible) |
| Pure maths | `gpu_post_hash12`, `gpu_post_ssao_rotation`, `gpu_post_ssao_spiral`, `gpu_post_ssao_depth_linear`, `gpu_post_fxaa_luma`, `gpu_post_lin_to_srgb`, `gpu_post_srgb_to_lin`, `gpu_post_dither`, `gpu_post_grade` — tested mirrors vs Python f64 |
| Constants | `GPU_POST_FLAG_SSAO/FXAA/GRADE/DITHER` 1/2/4/8, `GPU_SSAO_SAMPLES=8`, `GPU_SSAO_GRAIN_SCALE=4.8`, `BLOOM_QUALITY_CLASSIC=0`, `BLOOM_QUALITY_PYRAMID=1`, `BLOOM_PYR_RADIUS_MIN/MAX` 0.25/4; `SangGpuPostFrame` 112 B, `SangGpuSsaoFrame` 176 B, `SangGpuBloomPyrFrame` 16 B (static_asserts); `GPU_ERR_POST = 17` |

**Call order per frame (consumer, HDR deferred path)**:
1. persistent settings (once or on demand): `gpu_env_set_*`,
   `gpu_post_set_*`, `gpu_bloom_set_quality/set_pyramid_radius`;
2. per frame before present: `gpu_begin_frame()`; camera (`gpu_set_camera`
   or `gpu_set_camera_ortho`); `gpu_hdr_set_inv_view_proj` (required for
   SSAO and debug views); `gpu_hdr_set_clip_planes(near,far)` (SSAO
   ortho/persp + debug depth); `gpu_hdr_set_view_directional(ortho)` +
   `gpu_env_set_view_dir(normalize(eye-target))`; `gpu_env_set_fog_ortho(
   ortho)` + `gpu_env_set_fog_focus(player)`; `gpu_post_set_ssao_ortho(
   ortho)`; lights/shadows unchanged; submit meshes; `present`. (The
   renderer evaluates the internal order geometry -> SSAO -> lighting/IBL
   -> bloom -> composite/grade -> FXAA -> UI.)

**Recommended settings (readable iso neon night scene)**: SSAO radius
`0.6-1.2`, intensity `1.0-2.0`, bias `0.01-0.02`, ortho=true; FXAA
threshold 0.05, subpix 0.25; grade contrast 1.12, saturation 1.25,
vignette 0.35, shadows `(0, 0.01, 0.04)`, highlights `(0.04, 0, 0.03)`;
dither 1.0; bloom threshold 1.0, knee 0.5, intensity 1.0, PYRAMID quality,
radius 1.0. See `scripts/verify-r7r8` for the exact values used by
captures.

**Proofs**: `scripts/verify-r7r8` (pixel assertions): SSAO contact luma
82.25 -> 81.34 (99248 px modified, max 10), SSAO ortho mega_arch 19788 px
modified; bloom old/new 107850 px modified, halo laplacian 4.148 -> 1.918
and max jump 215.1 -> 185.8 (smoother halo), draws 13; FXAA 7752 px
modified, ROI edge energy 4.184 -> 3.938; dither background previously
constant std 0.000 -> 0.080; combinations `all_on` (draws 16),
`all_on_ortho`, `shadows_on` (shadow draws=2) verified by exact counters.
Captures: `ssao_off/on`, `ssao_ortho_off/on`, `bloom_old/new`,
`fxaa_off/on`, `grade_off/on`, `all_on`, `all_on_ortho`, `shadows_on`.

**Real GPU measurements** (gpu_timing, 1920x1080, 100 frames, p50 median,
readback every 20 frames):
- perspective (same scene, neutral base vs all enabled): total **2.617 ms
  -> 4.397 ms = +1.780 ms** (gbuffer +0.074, lighting +0.610, composite
  +1.097) — **under the targeted 2 ms budget**;
- fullscreen iso ortho (same camera, base vs all enabled): total **2.904
  ms -> 5.186 ms = +2.282 ms** (gbuffer +0.161, lighting +1.003, composite
  +1.111) — **exceeds the budget by 0.28 ms** in fullscreen ortho (ground
  pixels cover almost the whole image, SSAO 8-tap + IBL/fog/AO lighting
  cost per pixel); real unembellished numbers.

**Honest limits**: SSAO 8 fixed samples (not configurable), 5-tap cross
bilateral blur, rotation noise visible at half-resolution (especially in
close-up view); the wide world grain cell aliases more than a fine one
under strong zoom-out or camera rotation (measured on the game-scale glide
bench); AO applied to ambient/IBL only, no separate specular AO;
RGBA32Float fallback degrades AO linear filtering and pyramid (nearest);
pyramid bloom: soft-knee threshold applied after the 13-tap prefilter
average (not per tap), exact 4-tap tent only at radius 1.0 (9 taps
otherwise), no Karis average anti-firefly; simplified FXAA (5+4 taps, sqrt
luma) — not the full FXAA 3.11 implementation, operates in linear;
grading after ACES in linear space (no 3D LUT); dithering converts
linear<->sRGB by pow; all these options only apply to the HDR deferred
path (FINAL view); the extended composite duplicates debug views (tested
by unchanged scripts/verify).

## Transparent effects + occlusion cutout — `gpu_fx.blood`, `gpu_effects.blood`

Transparent FX pass into `hdr_color` (after lighting, before
bloom/tonemap/composite), occlusion cutout of static geometry and
fallback silhouette. **Everything is opt-in**: without any `gpu_fx_*` call,
no FX resource/pass/draw is created, `stat_fx_draws` stays 0 and the image
is **bit-identical** (neutral path SHA-256 == reference, verified by
`scripts/verify-r9`).

The merged (R1) draw uses the cutout shader only when at least one R1
material is opted in (`gpu_fx_set_cutout_material`, so
`cutout_material_count > 0`): that shader discards, which disables
early-Z, so a cutout active only for models (per-batch opt-in in
`draw_batches`) must not pay it on the merged draw. For non-opted
materials the cutout shader returns bit-identical values to the plain
detail pipeline (edge factor exactly 1.0), so the choice never changes
a pixel.

### Public API (`sang.render`, `sang/render/gpu_fx.blood`)

Constants:
- Sprite shapes: `FX_SHAPE_HALO=0`, `FX_SHAPE_SPARK=1`, `FX_SHAPE_RING=2`,
  `FX_SHAPE_SMOKE=3`, `FX_SHAPE_FLAME=4`, `FX_SHAPE_LIGHTNING=5`,
  `FX_SHAPE_GLINT=6` (7 procedural WGSL shapes without texture).
- Orientations: `FX_ORIENT_BILLBOARD=0` (facing camera), `FX_ORIENT_GROUND=1`
  (flat XZ), `FX_ORIENT_DIRECTIONAL=2` (aligned on `direction`).
- Decals: `FX_DECAL_DISK=0`, `FX_DECAL_RING=1`, `FX_DECAL_CONE=2`,
  `FX_DECAL_LINE=3`, `FX_DECAL_BURN=4`.
- Budgets **per mode** (additive / premultiplied separate):
  `FX_MAX_SPRITES=4096`, `FX_MAX_RIBBON_SEGMENTS=4096` (and 4096 points per
  mode), `FX_MAX_DECALS=1024`; cutout mask: `FX_MAX_CUTOUT_MATERIALS=1024`
  (32 `u32` words).
- Errors: `GPU_ERR_FX=18` (FX/cutout outside HDR or GPU init failed),
  `GPU_ERR_FX_CAPACITY=19` (budget exceeded), `GPU_ERR_BAD_ARG=2`
  (invalid/non-finite input).

Structures:
- `FxSprite`: `position: Vec3`, `half_size: Vec2`, `rotation: f32`, `color:
  Vec3` (HDR), `alpha: f32`, `shape: u32`, `seed: f32`, `orientation: u32`,
  `direction: Vec3` (required non-zero if `DIRECTIONAL`).
- `FxRibbonPoint`: `position: Vec3`, `width: f32` (world units), `alpha:
  f32` (0..1).
- `FxDecal`: `position: Vec3` (y = ground + `decal_offset`), `half_size:
  Vec2` (local XZ), `rotation: f32` (Y yaw), `color: Vec3` HDR, `alpha:
  f32`, `shape: u32`, `fill: f32` (0..1), `seed: f32`, `reveal: bool`
  (false by default), `slope_x: f32`, `slope_z: f32` (ground slope dy/dx,
  dy/dz; 0 keeps the decal horizontal).
- `GpuFxInfo`: `orthographic, view_dir: Vec3, near, far,
  soft_distance, decal_offset, cutout_enabled, cutout_focus: Vec3,
  cutout_radius_px, cutout_softness_px, cutout_material_count,
  silhouette_enabled`.
- `GpuFxStats` (last frame + cumulative overflow): `sprite_count,
  ribbon_count, ribbon_point_count, ribbon_segment_count, decal_count,
  fx_draws, sprite_draws, ribbon_draws, decal_draws, silhouette_draws,
  cutout_active, overflow`.

Functions (all `needs { GpuHost }` except pure shapes):

| Function | Role |
|---|---|
| `gpu_fx_submit_sprites(sprites: [FxSprite], additive: bool) -> bool` | Adds a sprite batch (1 draw per mode, instanced >=4096); total rejection if invalid/budget |
| `gpu_fx_submit_ribbon(points: [FxRibbonPoint], color: Vec3, additive: bool) -> bool` | Adds a ribbon (>=2 points -> instanced segments, 1 draw per mode) |
| `gpu_fx_submit_decals(decals: [FxDecal], additive: bool) -> bool` | Adds a ground decal batch (1 draw per mode) |
| `gpu_fx_set_camera(view_dir: Vec3, near_plane: f32, far_plane: f32)` | Normalized direction toward observer (billboard), near/far for soft particles |
| `gpu_fx_set_orthographic(on: bool)` | Ortho depth linearization (true in iso) vs perspective |
| `gpu_fx_set_soft_distance(d: f32)` | World distance of soft fade against geometry (>0) |
| `gpu_fx_set_decal_offset(y: f32)` | Decal Y offset (>=0, default 0.02) |
| `gpu_fx_set_cutout_enabled(on: bool)` | Enables occlusion cutout (global opt-in) |
| `gpu_fx_set_cutout(focus: Vec3, radius_px: f32, softness_px: f32)` | Disc: world focal point, screen radius (below 1 = no disc), half width in pixels of the ramp around the radius |
| `gpu_fx_set_cutout_path(field: Vec<u8>, x: f32, z: f32, span: f32, height: f32, prop_height: f32) -> bool` | Ground path that must not be hidden: `FX_CUTOUT_PATH_SIZE` squared bytes (64x64, rows along +z) over the square of side `span` whose lowest corner is (x, z); 0 = keep, 128 = edge, 255 = open. Cleared up to `height` meters. Empty field = no path; false without any change on bad values |
| `gpu_fx_set_cutout_prop(model_id: u64, on: bool) -> bool` | Prop standing in the path: whole below `prop_height` |
| `gpu_fx_set_cutout_material(index: u64, on: bool) -> bool` | **Per-material** opt-in (index < 1024), false if out of bounds |
| `gpu_fx_set_silhouette_enabled(on: bool)` | Enables the player fine silhouette fallback |
| `gpu_fx_set_silhouette(center: Vec3, half_width: f32, half_height: f32, color: Vec3, alpha: f32)` | Additive elliptical ring (world center, half-sizes, HDR color, alpha) |
| `gpu_fx_info() -> GpuFxInfo` | Reads back the configuration |
| `gpu_fx_stats() -> GpuFxStats` | Last frame counters + overflow |
| `fx_shape_alpha(shape, u, v, seed) -> f32` | Procedural sprite shape (pure, WGSL mirror, 7 shapes) |
| `fx_decal_alpha(shape, u, v, fill, seed) -> f32` | Decal shape (pure, WGSL mirror, 5 shapes, fill 0..1) |
| `fx_silhouette_alpha(u, v) -> f32` | Silhouette elliptical ring |
| `fx_hash2` / `fx_noise2` / `fx_noise1` / `fx_fbm2` | Deterministic procedural noise (WGSL mirrors) |

Behavior:
- **Sprites**: instanced 6-vertex/instance geometry, zero texture; 7
  procedural shapes (soft halo, stretched spark, shockwave ring, noisy
  smoke, noisy flame, lightning, glint/cross). Additive mode: `src=One,
  dst=One`; premultiplied mode: `src=One, dst=OneMinusSrcAlpha` (shader
  output is `rgb*a, a`). **Manual depth test without write** (reads
  G-buffer depth via `textureLoad`, rejects if `z_frag > z_scene`) + **soft
  particles** (linear fade over `soft_distance`, perspective or ortho).
  Fields: world position, x/y half-size, rotation, HDR color, alpha, shape,
  seed, orientation, direction.
- **Ribbons**: segments between consecutive points, width and alpha
  interpolated per point, camera-oriented quad, width/alpha/seed per
  segment, depth soft fade. 20 ribbons = 140 segments = **1 draw**.
- **Decals**: XZ plane at `y + decal_offset` with Y rotation, soft edge,
  progressive `fill` 0..1 (disk/ring/cone/line/burn extend from center or
  sweep angle/axis), depth test with `decal_offset` tolerance. Non-zero
  `slope_x`/`slope_z` tilt the quad in the terrain plane through `position`:
  the local offset `(dx, dz)` lifts by `slope_x * dx + slope_z * dz`, then
  the global `decal_offset`; non-finite slopes reject the batch. A hidden
  decal is not drawn, unless it is flagged `reveal` and `gpu_fx_xray_set(true)`
  is on: it then shows at half strength, as an even tint without grain, through
  fixed scenery only. Fixed scenery means static models that take the
  world-space materials, marked per pixel in the G-buffer (`g0.w` = 2/3). A
  skinned model always hides it, whatever its size; a static model that moves
  must turn `gpu_model_set_surface` off.
- **Occlusion cutout**: opted-in **static geometry** only (R1 material checked
  in the 1024-bit mask, or R2 model through `gpu_fx_set_cutout_model`), never
  skinned meshes nor the shadow pass. Two parts add up to one smooth value,
  hence one outline: the disc (fragments in front of the focal point) and the
  path (fragments whose view ray crosses the path between the ground and
  `height`, and that stand in front of it). Above 0.5 the fragment is removed;
  from 0.25 to 0.5 it darkens, by half at most. No grain. What lies less than
  0.1 m above the ground stays. The path is swept along the view rays on the
  CPU, only when it changes, so a fragment pays one texture read:
  **orthographic** views only.- **Fallback silhouette**: additive billboard (fine elliptical ring) drawn
  only if the player center is occluded (scene depth < center depth -
  0.02) AND on occluded fragments (scene < silhouette - 0.002); masked by
  depth on visible areas.
- **Render order** (in a single `hdr_color` pass `loadOp=Load`, without
  depth attachment): premultiplied decals -> premultiplied ribbons ->
  premultiplied sprites -> additive decals -> additive ribbons -> additive
  sprites -> additive silhouette. Verified by readback (batch submitted
  add then pre -> result `pre over` then `add` = (0.79, 0.49, 0.25)
  expected (0.8,0.5,0.25)).
- **Validation**: any non-finite or out-of-bounds input
  (size/alpha/fill/shape/orientation/zero direction/negative color/
  near>=far/radius<=0...) rejects the **whole batch** with `BAD_ARG (2)`
  without write; budget overflow rejects the whole batch, `overflow++` and
  `FX_CAPACITY (19)` (never silent truncation); FX/cutout submitted outside
  the HDR path -> `FX (18)` + clear-only frame. `gpu_reset()` zeroes
  settings, lists and overflow.

### Call order per frame (HDR deferred path)

1. Persistent settings (once): `gpu_fx_set_camera(view_dir, near, far)`,
   `gpu_fx_set_orthographic(ortho)` (true in iso), `gpu_fx_set_soft_distance`,
   `gpu_fx_set_decal_offset`, `gpu_fx_set_cutout` +
   `gpu_fx_set_cutout_material(i, true)`, `gpu_fx_set_silhouette`.
2. Per frame: `gpu_begin_frame()`; camera (`gpu_set_camera_ortho` in iso);
   `gpu_hdr_set_inv_view_proj`; `gpu_hdr_set_clip_planes(near, far)`;
   `gpu_fx_set_cutout_enabled(on)` / `gpu_fx_set_silhouette_enabled(on)`;
   submit meshes; `gpu_fx_submit_sprites/ribbon/decals`; `present` (flush).
   FX lists are zeroed at the start of each frame (after consumption);
   settings persist.

### Recommended settings (readable isometric neon night scene)

- Iso ortho camera: `gpu_fx_set_orthographic(true)`, `gpu_fx_set_camera(
  normalize(eye - target), near, far)`.
- Soft particles: `soft_distance 0.4-0.8` (world units), `decal_offset
  0.02-0.05`.
- Sprites: halos/rings/additives in additive mode with HDR colors 1.5-3.0;
  smoke in **premultiplied** blue-gray (0.15-0.35) alpha 0.4-0.8;
  flames/sparks additive HDR 2-3; half-screen sizes 0.15-0.6 (or 0.05-0.15
  for 2000 fine particles).
- Ribbons: width 0.05-0.16, decreasing alpha 0.95 -> 0.15; additive for
  neon electric arcs, premultiplied for smoke trails.
- Ground decals: additive HDR 0.8-2.0 disk/ring/cone/line for neon effect
  zones, burn in dark premultiplied alpha 0.8-0.95; animated `fill` 0->1
  for wave/telegraph.
- Occlusion cutout: `cutout_enabled(true)`; `focus = player center`;
  `radius_px ~ 110-180` at 960x600 (proportional to viewport), `softness_px
  ~ 0.3 x radius`; a path field that is already smooth gives a continuous
  outline; only opt in static walls and props, **never** the ground or
  characters; combine with the fallback silhouette: center =
  player, half-sizes 0.6-1.2, cyan/teal color (0.15, 0.85, 1.0), alpha
  0.9.
- Environment/post settings remain those of the previous sections; the FX
  pass inserts before bloom so neons/particles feed the halo.

### Proofs and measurements

- Unit tests: 256 green tests including `gpu_fx_tests.blood`: default
  state/setter validation, CPU parity of the 7 sprite shapes + 5 decals +
  silhouette + noise (Python f64 refs), cutout path (GPU readback), budgets
  4096/4096/1024 + explicit rejection + invalid inputs + mixed batch +
  overflow/reset.
- `scripts/verify-r9` (green, outputs `out/r9/`): GPU `hdr_color` readback
  (additive sprite 1.581/0.791/0.395 vs 1.5812/0.7906/0.3953 expected;
  pre->add order 0.7905/0.4941/0.2471 vs 0.8/0.5/0.25; decal
  0.5/0.25/0.1; cutout off green, magenta hole 0.2/0/0.2, non-opt-in
  green); 960x600 PNG `forms.png` (7 sprites + 2 ribbons + 5 decals, 5
  draws, 12502 sprite px / 5939 ribbon px / 11576 decal px colored),
  `cutout_off.png` / `cutout_on.png` (21560 px modified, max 111, hole
  luma 132.4 -> 54.3, wall outside zone byte-identical), `silhouette_on.png`
  (2343 px modified, ring +55.7 luma); neutral path non-regression without
  FX calls: 2 runs identical SHA-256 == reference; overflow=0.
- **Real GPU measurements** (gpu_timing, 960x600, 120 frames, p50 median,
  6 samples): scene + ground, 2000 sprites (add+premult) + 20 ribbons (140
  segments) + 20 decals: total **0.824 ms -> 1.699 ms = +0.876 ms**
  (composite +0.878 ms; p95 on 1.704 ms) — **under the targeted 1 ms
  budget**. Earlier runs measured +0.864 to +0.945 ms p50 with occasional
  p95 spikes ~2.4 ms (shared machine). Optimizations: fast 2D hash, 1D
  noise (2 hashes) for flame/lightning, shape early-outs, soft fade at one
  division, depth test/linearization after alpha discard.
- Viewer: `--fx-demo --fx-mode <forms|cutout_off|cutout_on|silhouette_on|
  readback|bench_off|bench_on> [--hdr-size w h] [--headless-render png]
  [--frames n]`.

### Honest limits

- FX and cutout only on the **HDR deferred** path (no forward path;
  outside HDR -> error 18 + clear-only frame).
- FX pass without depth attachment (manual test): no back-to-front sorting
  of sprites/ribbons/decals; order is fixed per mode (premultiplied then
  additive); decals are planar quads at ground Y + offset, optionally
  tilted by `slope_x`/`slope_z` (no projection on arbitrary geometry).
- Cutout: one disc and one path, the path in orthographic views only, only
  opt-in static geometry, no cutout of skinned meshes or shadows.
- Silhouette: single billboard ring (not multi-player), approximate
  (ellipse), no contour hugging the exact character shape.
- Budgets per mode: a batch exceeding capacity is entirely rejected (no
  automatic splitting); 4096 points max per ribbon/mode; CPU staging
  recopied every frame (no multi-frame ring buffer); soft particles depend
  on G-buffer depth (no fade against other FX).
- Measurements on shared GPU: stable p50 under 1 ms for the bench
  scenario, but possible p95 spikes; cost dominated by fragment shader and
  sprite overdraw (ribbons/decals alone cost ~0.04 ms in the same bench).
- Procedural shapes are a CPU/WGSL mirror tested on reference points (not
  bit-for-bit floating-point GPU equivalence, tolerances 2e-4); the fast
  hash can show slight patterns on very large seeds.

## Auras and generic emitters — `aura_fx.blood`

Purely visual and deterministic API for power auras: light trails,
bone-attached emitters, ray fans, falling shards, ground rings/lines and
global particle budget. No game names in the engine; same inputs -> same
sprites (no random source). Host-side validation pitfall:
`sang_gpu_fx_submit_sprites/decals` refuse the WHOLE batch if ONE element
is invalid (alpha outside [0,1], negative color or half_size,
out-of-bounds shape/orientation, zero direction in DIRECTIONAL). Clamp
alphas to 1.0 and non-zero directions.

- `FxBudget { remaining: u64 }`, `fx_budget(cap)`, `fx_budget_take(mut b,
  want) -> u64`: global sprite budget shared between emitters on one frame
  (withdrawal bounded by the remainder).
- `fx_path_length(points) -> f32`, `fx_path_sample(points, d) -> Vec3`,
  `fx_path_tangent(points, d) -> Vec3`: polyline sampled by arc length,
  clamped at extremities.
- `fx_emit_path_pulse(mut out, mut budget, points, head, tail, count,
  color, half_w, half_l, alpha, seed) -> u64`: pulse along a path (luminous
  head, comet tail, DIRECTIONAL/SPARK sprites aligned on the tangent).
- `fx_bone_point(model_m, pose, node, local) -> Vec3`: world point attached
  to a bone (`model_m * node_world[node] * local`; explicit fallback on
  `model_m` alone if the index is out of bounds).
- `fx_emit_bone_orbit(...) -> u64`: sprite circle around a bone point,
  phase driven by time.
- `fx_emit_falling_shards(...) -> u64`: shards that detach and fall
  (deterministic cyclic age, accelerated fall, entry/exit fade).
- `fx_emit_fan(...) -> u64`: fan of thin rays (wings, crowns) in a plane
  (`axis_u`, `axis_v`), arc `[ang0, ang1]`, time-driven beating.
- `fx_ground_ring(...) -> FxDecal`, `fx_ground_line(...) -> FxDecal`: pure
  ground decal constructors (RING / LINE).

Contract: pure functions (except `mut out` / `mut budget`), deterministic
and bounded by the passed budget. They only emit existing `FxSprite`/
`FxDecal` — no new WGSL shape; batches are submitted by the caller via
`gpu_fx_submit_sprites` / `gpu_fx_submit_decals`.

Honest limits: no distortion/refraction (a fullscreen pass would cost more
than the whole FX pass on the target GPU; air tremble is done with thin
sprites); linear sampling per segment (no spline); the budget counts
sprites, not pixels (overdraw remains the caller responsibility).

Tests: `sang/env/particles/aura_fx_tests.blood` (package `sang.env.particles`) (budget, sampling, determinism,
out-of-bounds fallbacks, decal constructors).

## Per-material glow on models — `gpu.blood`, `gpu_skin.blood`, `gpu_geometry.blood`

Models (skinned or static) can drive the emission of ONE material without
re-uploading the model: linear color + animation mode + phase. The
modulation is evaluated in the fragment shader from a global visual clock;
no vertex or instance buffer is touched.

Constants (exported by the package):
- `GPU_GLOW_STEADY = 0u32`: fixed emission;
- `GPU_GLOW_BREATHE = 1u32`: slow breathing `sin(t*2.4 + phase)` ->
  x0.70..1.00;
- `GPU_GLOW_FLOW = 2u32`: flow circulating along world position
  (`pos.y*4.6 + pos.x*1.4 + pos.z*1.0 - t*3.6 + phase`, square smoothing);
- `GPU_GLOW_OVERDRIVE = 3u32`: fast flicker `sin(t*24 + phase)`.

| Function | Role |
|---|---|
| `gpu_model_set_material_glow(model_id: u64, material_index: u64, emissive: math.Vec4, mode: u32, phase: f32) -> bool` | Replaces the linear RGBA emissive of material `material_index` of a model, sets flags bits 1..2 (bit 0 double_sided preserved) and stores phase in milliradians in pad. Updates the CPU copy and, if the model is already uploaded (`gpu_ready`), writes the 48 material bytes to the GPU buffer via `wgpuQueueWriteBuffer`. Returns false + `gpu_last_error()` == 2 (BAD_ARG) if model/index unknown, negative/non-finite emissive, mode > 3 or non-finite phase — no partial mutation. |
| `gpu_set_visual_time(t: f32)` | Sets the global visual clock (seconds, wrapped into [0, 3600); non-finite -> 0) in `frame.params.z`, free in shaders. Purely rendering, persistent between frames, reset to 0 by `gpu_reset()`. |

Behavior:
- The shader (forward and deferred G-buffer versions, textured and
  untextured) applies `skin_glow_emissive(base, flags, pad, world_pos,
  time)` only if the mode is non-zero; mode 0 -> base unchanged (neutral
  path bit-identical for all existing materials, flags/pad at zero).
- No allocation on the API side; updates happen on demand when the visual
  state changes, not necessarily every frame. `bytes_frame` remains the
  documented formula (material writes are not counted).
- Limits: skinned/static models only (not forward-path materials), one
  mode/phase per material (no per-vertex gradient), phase quantized to the
  milliradian, GPU writes visible on the next frame.

Tests: `sang/host_tests/gpu_skin_tests.blood` — per-material glow validation.

## Offscreen capture of a staged frame — `gpu.blood`, `gpu_frame.blood`

For cached previews/portraits (HUD texture, vignette), SANG can render **a
staged frame** into a small offscreen target then read it back on the CPU,
without going through the host surface:

```blood
// device already initialized by at least one present since gpu_attach.
// 1) stage the scene exactly like a frame (gpu_begin_frame,
//    gpu_set_view_proj/eye, hdr*/env*/post*/fx*, materials, meshes,
//    instances).
// 2) capture (synchronous, reserved for rare updates — never per frame):
let tex = sang.render.gpu_offscreen_capture(256u64, 256u64)   // Option<Vec<u8>>
match tex {
    .Some(rgba) => {
        // rgba: 256*256*4 RGBA8 sRGB straight-alpha bytes (alpha = 255),
        // ready for ui.Window.upload_image / replace_image.
    },
    .None => { /* fallback: no partial texture */ },
}
```

- The path is the **same HDR/deferred pre-pass** as the presented render
  (G-buffer, decals, sprites, post, FXAA), into a temporary texture at the
  host target format (BGRA8/RGBA8 handled, converted to RGBA8).
- Returns `None` (fail-closed) if the device is not ready (no present
  since `gpu_attach`), if `w`/`h` are zero or > 4096, or if the GPU
  copy/map fails; `gpu_last_error()` is then 2 (`BAD_ARG`) or 20
  (`SANG_GPU_ERR_OFFSCREEN`).
- The staged frame is consumed (like after a present); the `frames_rendered`
  counter is **not** incremented (only presented frames count) and the
  next present automatically resizes the G-buffer to the surface.
- On the UI side, the texture displays without new API:
  `ui.Window.upload_image` / `replace_image` + `View.image` (already
  supported by the UI vendor, linear image shader).
- Test: offscreen capture — staged scene readable in RGBA8, presented
  frames unchanged (skip without GPU) + dimension validation (0 or > 4096
  -> `None`).

## Per-instance effects on static models — `gpu_submit_static_instance_fx`

| Item | Signature |
|---|---|
| `gpu_submit_static_instance_fx` | `(model_id: u64, model: Mat4, tint: ui.Color, fx: Vec<f32>) -> bool` — static instance with 12 effect floats; `gpu_submit_static_instance` remains the no-effect entry (C forward). |

fx layout (12 floats = 3 WGSL vec4 in `SangGpuInstance.fx`, struct grown
from 96 to 144 bytes):

- `fx[0..4]` = (mode, cut_y, band_w, grid_freq)
- `fx[4..8]` = (dark_mix, scan_r, scan_g, scan_b)
- `fx[8..12]` = (edge_r, edge_g, edge_b, k_global)

mode 0 = no effect (default, memset). mode 1 = reconstruction, applied in
the fragment shader on world position wp (no transparency):

- `wp.y < cut_y`: normal rendering (finished bottom);
- `cut_y <= wp.y < cut_y + band_w`: horizontal scan band, emissive
  `scan * (0.5 + 1.7 k^2)` with `k = 1 - (wp.y - cut_y)/band_w`;
- `wp.y >= cut_y + band_w`: darkened volume (`mix(base, dark, dark_mix)`) +
  emissive edge grid on the lines of the 3D grid of step `1/grid_freq`,
  slow pulsation via frame time.

`fx[11]` (`k_global`) multiplies the total emissive of the top — scan band,
edge grid and material emissive included: value <= 0 = 1.0 (default),
otherwise the given value. Used to attenuate the foreground (e.g. grid
halved under the action bar) without touching the finished bottom or the
darkening.

The effect is wired into the 4 fragment variants (forward/gbuffer,
textured/untextured) via `apply_instance_fx`; instances without fx stay at
zero (memset) therefore unchanged. GPU proof: `gpu_fx_instance` test in
`gpu_skin_tests.blood` (offscreen readback, extended to the `k_global`
multiplier).

## Specular antialiasing by normal variation

In the forward fragment shaders (4 variants), the effective specular roughness
is widened according to screen-space normal variation with quad derivatives:

```
nvar = length(dpdx(n)) + length(dpdy(n))
rough_aa = clamp(rough + nvar * 0.8, 0, 1)
```

The deferred passes (`fs_lighting`, `fs_lighting_ext`) read the G-buffer
neighbors instead (forward differences with clamped borders, sky reading as
a zero normal): quad-anchored dpdx/dpdy jump under an odd one-pixel camera
glide, which showed up as glide residue. Measured on the game 1 px glide
(zone 5, 1080p): 0.506 -> 0.292 byte with SSAO and FXAA off, 0.440 -> 0.246
byte with the full post chain, for +0.09 ms on the lighting pass (GTX 960,
street --timings alternation; the four-tap central variant gained the same
for +0.16 ms, over the +0.15 ms budget). The forward shaders keep dpdx/dpdy:
their normals are interpolated varyings, with no G-buffer to read back in
that pass.

`rough_aa` replaces `rough` in `spec_power`/`spec` (forward), in
`brdf_direct` calls (deferred) and in the IBL specular (`env_radiance` /
`env_brdf_approx`). On a flat surface `nvar = 0` so `rough_aa = rough`:
rendering unchanged (existing readback tests exercise these shaders with
constant normals). Goal: soften aliased highlights on curved metals
(boots, scales) that FXAA does not correct. Constant 0.8 written in the
shaders (`gpu_wgsl_geometry.blood`, `gpu_wgsl_lighting.blood`).

Separately, direct point and spot specular can opt into a finite spherical
source radius with `gpu_hdr_set_light_radius(radius)` (default 0 = historical
path unchanged): the GGX alpha is widened in quadrature with
`atan(radius / distance)`, removing single-pixel white burns on smooth wet
ground. See `docs/api/gpu-hdr.md`.

## Point 16 reference scene and one-pixel stability

`sang/host_tests/gpu_p16_reference_tests.blood` adds two deterministic
headless GPU proofs; it does not change a runtime path. The scene builds its
own geometry and textures: an uploaded R2 road with a staged RGBA base-color
chain and a real linear metallicRoughness PNG, a 32x16 smooth UV sphere with
metallic 1 and roughness 0.15, red road paint, a cyan emissive card, and
separate MASK/OPAQUE foliage models sharing one alpha checker texture. The
small world uses environment detail scale 8 so several procedural puddles are
visible; DETAIL itself stays off. IBL, WET and MODEL_WET are on. SSAO, FXAA
and dither are off for the stability measurement.

The reference test asserts byte-identical repeated frames and byte identity
after a MODEL_WET off/on toggle. Its numeric controls measure: road roughness
239.00 -> 202.38 and albedo 69.74 -> 68.40; metal mask 255 over 4568 pixels,
roughness 107.98 and albedo gap exactly 0; paint RGB 149.6/74.7/70.1; neon RGB
99.9/150.6/156.3; foliage MASK/OPAQUE gap 8.69 with 1347 versus 2590 green
pixels. It writes `out/p16-reference-*.png` for real image inspection.

The stability test moves the orthographic camera by exactly
`2 * half_height / height` along `ground_base.right`, then compares frame B
at `x - 1` against frame A only on the metal mask. With neighbor normals,
4568 pixels compare with repeat gap 0, mean absolute RGB residue 0.04013 byte
and maximum 2. Replacing both `nvar_from_neighbors` calls in
`gpu_wgsl_lighting.blood` by `length(dpdx(n)) + length(dpdy(n))` makes the
same test fail at `gpu_p16_reference_tests.blood:482`: mean 1.41783 and
maximum 128. The asserted limits are mean <= 0.25 and max <= 16 bytes; the
mean is the primary regression gate and the max allowance covers shared-GPU
rasterization noise. Captures are `out/p16-stability-*.png`.

## Showing the last frame again — `gpu_hold_frame`

For a paused world behind a window (inventory, editor, menu): the scene does not
change, so drawing it again every frame is wasted work.

- `gpu_hold_frame(width, height) -> bool` asks the **next window frame** to show
  the last one again. The shadow, G-buffer, lighting, water, effects and bloom
  passes are skipped; only the final image is assembled (composite, FXAA,
  resampling). The bytes are identical as long as the settings are.
- `gpu_can_hold_frame(width, height) -> bool` answers without asking anything.
- Both return false when there is nothing to show: forward frame, other size,
  other render scale, refused frame, `gpu_offscreen_capture` or `gpu_reset`
  since then, new GPU device. Submit the scene as usual in that case.
- The request covers one frame: call it again for each held frame, and do not
  submit a scene for that frame. `width` and `height` are the physical pixels
  of the window.
- A held frame writes no GPU timings: `gpu_timing_*` keeps the last scene.
## 3D scene supersampling — `gpu_set_render_scale`

`gpu_set_render_scale(v)` (`sang.render`, needs `GpuHost`) sets the 3D render
scale: 1.0 = native (unchanged path, byte-for-byte), >1 = the whole 3D
scene is rendered into an intermediate target at (width*v, height*v) then
reduced into the native target by a fullscreen pass (fullscreen triangle,
uv interpolated by the vertex shader, `textureSampleLevel` with linear
clamp sampler). The interface (host UI pass) always stays at NATIVE
resolution. `v` is bounded to [0.5, 3]; non-finite or <0.5 gives 0.5. A
scale <1 renders the 3D scene below native resolution then enlarges it
into the native target (same pass, linear sampling); only a scale in
[0.99, 1.01] short-circuits the wrapper (native path).

- `gpu_get_render_scale()`: requested (bounded) scale.
- `gpu_last_render_scale()`: scale actually applied to the last pre_pass
  (1.0 = native path) — path proof for tests.
- `gpu_render` (`gpu_frame.blood`) dispatches: native scale draws straight into
  the target; otherwise into an intermediate target (reused, recreated if
  dimensions or format change), then resamples.
- `gpu_offscreen_capture(w, h, ...)` goes through the same path:
  the capture stays at native w*h regardless of scale.
- Cost: memory and fill rate grow in v^2 (gbuffer, HDR, depth at v-times
  resolution); to be measured per scene.
- Test: render scale (`gpu_skin_tests.blood`) — 16x16 capture of same
  dimensions at 1x and 2x, SSAA path proven by `gpu_last_render_scale`,
  uniform field preserved by the reduction (tolerance 6/255), bounds 9
  toward 3 and 0.5 toward 1.

## Masked XRAY silhouette (fx mode 7) — `gpu_skin.blood`, `gpu_geometry.blood`

Scan pass for instances HIDDEN by scenery: second pass of instanced
models in the G-buffer, INVERTED depth test (Greater, no write) and
additive blending on the sole emissive target g2 (g0/g1 in writeMask
None). Only fragments behind scenery pass; the visible part of the
instance remains normally rendered. Screen-stable grid, Fresnel contour,
slow scan-line sweep. No discard in the FS (early-z preserved): fragment
cost limited to hidden areas.

- `gpu_xray_set_enabled(on: bool)` — enables the pass (default: disabled).
- `gpu_xray_set_params(color: math.Vec3, grid_pitch_px: f32, scan_speed:
  f32, contour: f32, time: f32)` — rgb grid color, grid pitch in screen
  pixels (divided by per-instance density), scan speed in cycles/s,
  contour intensity, current time for scan animation.
- `gpu_xray_fx(opacity: f32, density: f32) -> Vec<f32>` — builds the 12 fx
  floats of an instance: mode 7 in `fx[0]`, opacity bounded 0..1 in
  `fx[1]`, density (min 0.05) in `fx[2]`, rest at zero.
- `gpu_submit_instance_fx(model_id, model, tint, palette, fx)` — skinned
  submission with fx (`gpu_submit_instance` contract + 12 floats copied
  into the instance).

Example (hidden enemy, opacity smoothed game-side):

```blood
sang.render.gpu_xray_set_enabled(true)
sang.render.gpu_xray_set_params(math.Vec3.new(1.0f32, 0.18f32, 0.50f32), 7.0f32, 0.10f32, 0.85f32, fx_time)
let fx = sang.render.gpu_xray_fx(opacity, if elite { 1.6f32 } else { 1.0f32 })
let ok = sang.render.gpu_submit_instance_fx(model_id, sang.render.model_matrix(tr), tr.tint, pose.joint_palette.view_of(), fx)
```

The mode-7 instance is rendered NORMALLY by the opaque pass
(`apply_instance_fx` returns unchanged for this mode) and as a scan by the
xray pass; an opacity <= 0.004 draws nothing in the xray pass. Cost: one
indexed draw per instanced model, fragments limited to hidden areas. Mode
7 is reserved for the scan; modes 0 (none) and 1 (reconstruction) are
unchanged. Tests: `gpu_xray_tests.blood` (packing, bounds); the GPU proof
lives in the game captures.
### Upscale mode (new, post-base addition)

The following functions were added after the base SHA `6a1207b` and are
documented here ahead of a reference update:

| Item | Signature |
|---|---|
| `gpu_set_upscale_mode` | `(m: u32) needs { GpuHost }` — upscale filter mode: 0 = linear, 1 = sharpness (5 taps). Generic, applies to the render-scale reduction pass. |
| `gpu_internal_width` | `() -> u64 needs { GpuHost }` — actual internal width rendered at the last pre_pass (differs from native when render scale != 1.0). |
| `gpu_internal_height` | `() -> u64 needs { GpuHost }` — actual internal height rendered at the last pre_pass. |

### Upscale modes and internal size (R17/R18)

- `gpu_set_render_scale` accepts [0.5, 3]: a scale <1 renders the 3D scene
  below native then enlarges it into the native target.
- `gpu_set_upscale_mode(0|1|2)`: 0 = linear sampling, 1 = 5-tap
  sharpness variant (center 1.36, neighbors 0.09, via `textureDimensions`,
  no extra uniform); 2 = bicubic Catmull-Rom 4x4 (slight negative weights,
  clamped edges) — sub-native enlargement stays smooth on fine lines.
- `gpu_internal_width` / `gpu_internal_height`: actual internal size rendered
  at the last pre_pass (readable for dynamic scale control).


## Baked volumetric light volume (R21)

Baked at zone load into a low-resolution 3D volume (128 x 128 x 12 layers,
RGBA16F, 88 x 88 m area over 12 m height) containing per cell:
- W texture: scalar weights of the 4 lamp groups (RGBA);
- D texture: encoded dominant direction (RGB = dir * 0.5 + 0.5) + total weight.

The bake casts a ray from each cell toward each point light and tests
occlusion against 3D AABBs of the scenery (footprints + height).
12 submits (one layer per submit), optional measurement by readback.

Sampling in `fs_lighting` / `fs_lighting_ext`: manual trilinear
interpolation between 2 layers of the texture array, offset along the
normal (`vol_noffset`, default 0.35 m) against leaks, wrap term (default
0.25), N.L with the dominant direction. Group colors and gains come from
uniforms (live, for the pulse wave).

Blood API (`sang`): `gpu_bake_volume(lights, boxes, ox, oy, oz, sx, sy, sz)`,
`gpu_light_point_group(pos, color, intensity, range, group)`,
`gpu_set_vol_group(idx, gain)`, `gpu_set_vol_color(idx, r, g, b)`,
`gpu_set_vol_wrap(w)`, `gpu_set_vol_noffset(m)`, `gpu_set_vol_measure(on)`,
`gpu_vol_last_ms()`. struct `GpuBox { bmin: Vec4, bmax: Vec4 }`.

Video memory: 2 x 128 x 128 x 12 x 8 B = 3.1 MB + light/box buffers.
Debug: composite view 10 = volume contribution alone
(constant `GPU_DEBUG_VOLUME = 10` in `gpu_hdr.blood`, set via`gpu_hdr_set_debug_view`).

## Flipbook sprites (textured animated effects) — gpu_fx_flipbook.blood

Textured, animated flipbook sprites for explosions, fire, plasma, smoke.
Additive to the procedural FX system: without any call, rendering is
bit-identical (no pass, no upload, no draw). Flipbook sprites run in a
SEPARATE pass right after the procedural FX pass, in the same HDR target.

### Texture content (RGBA8 per texel, per frame)

| Channel | Meaning | Use |
|---|---|---|
| R | heat (0..1) | emits HDR through palette (ember→flame→core) |
| G | smoke light (0..1) | light received by smoke (dark→light smoke) |
| B | free | reserved |
| A | density (0..1) | opacity / smoke mask; erodes at end of life |

Color comes from a 5-color PALETTE chosen at display time, so the same
simulation sheet serves fire, plasma or acid by swapping palette:

| Index | Role |
|---|---|
| 0 | dark smoke |
| 1 | light smoke |
| 2 | ember |
| 3 | flame |
| 4 | core |

### API

| Function | Signature | Notes |
|---|---|---|
| gpu_fx_set_flipbook | (slot: u64, size: u64, cols: u64, rows: u64, frames: u64, rgba: Vec<u8>) -> bool | 16 logical slots for composed effects (0..15); legacy gpu_fx_submit_flipbooks accepts only 0..3. Square sheets up to 2048, cols==rows, size%cols==0, 2<=frames<=cols*rows<=64. Cells extracted CPU-side, uploaded as wgpu texture array (1 layer/frame, CPU mipmaps per layer — no bleeding). 64 MiB total budget across slots, base chains AND six-way lighting sheets (refused with GPU_ERR_FX_FLIPBOOK when exceeded). |
| gpu_fx_set_flipbook_bc3_dds | (slot: u64, cols: u64, rows: u64, frames: u64, dds: Vec<u8>) -> bool | Standard DDS DX10 BC3_UNORM array, already compressed with independent per-frame mip chains. Requires texture-compression-bc on the attached device; otherwise use gpu_fx_set_flipbook RGBA. Real padded bytes count toward the same 64 MiB budget. |
| gpu_fx_flipbook_bc3_available | () -> bool | True only when an attached device exposed texture-compression-bc; false without a device or on unsupported hardware |
| fx_flip_bc3_level_bytes | (width: u64, height: u64) -> u64 | Real BC3 storage for one mip level: ceil(width/4) * ceil(height/4) * 16, including padded edge blocks |
| fx_flip_bc3_chain_bytes | (frames: u64, cell: u64) -> u64 | Real level-major BC3 chain bytes for all frames and all mips down to 1x1 |
| gpu_fx_set_flipbook_palette | (slot: u64, colors: [math.Vec3; 5]) -> bool | 16 palette slots, LINEAR RGB (convert sRGB hex authoring with hdr_srgb_to_linear per channel or hdr_srgb_to_linear3 for a Vec3), HDR allowed |
| gpu_fx_set_flipbook_palette_curve | (slot: u64, heat_gamma: f32, core_start: f32) -> bool | Heat curve per palette: gamma>1 keeps the core small and lets cooling regions fall back to the smoke tints; core_start = heat above which flame blends to the core color. Preserves relief and p3_at in curve z/w and the heat scale in the 7th vec4 |
| gpu_fx_set_flipbook_palette_relief | (slot: u64, relief: f32) -> bool | Nonnegative finite fire relief stored in curve z. Zero is bit-identical to the historical path; positive values multiply fire by 1 + relief*(G-0.5)*2, clamped component-wise at zero |
| gpu_fx_set_flipbook_palette_p3_at | (slot: u64, p3_at: f32) -> bool | Heat in 0..1 at which p3 is reached, stored in curve w. Zero selects the historical 0.6 endpoint bit-identically; set it to core_start to remove the color plateau. Preserved by palette and curve setters |
| gpu_fx_set_flipbook_palette_heat_scale | (slot: u64, heat_scale: f32) -> bool | Heat scale in 0..8, stored in x of the 7th palette vec4: R is multiplied by heat_scale before the gamma curve (h = sat(R * heat_scale)). 1.0 is the historical bit-identical path; 0.0 forces h = 0 (smoke-only palettes). Preserved by the palette, curve, relief and p3_at setters |
| gpu_fx_set_flipbook_lighting | (slot: u64, size: u64, cols: u64, rows: u64, frames: u64, rgba_b: Vec<u8>, rgba_c: Vec<u8>) -> bool | Six-way lighting sheets for a slot. Resolution may be smaller than the base sheet (for example 512² for 1024²); composed slots 4..15 require the same frame count as the base. Empty slices disable lighting for the slot. Counts toward the 64 MiB budget. |
| gpu_fx_set_flipbook_ambient | (r: f32, g: f32, b: f32) -> bool | Ambient light (linear RGB >= 0) added to the six-way smoke response; decoupled from the HDR ambient |
| gpu_fx_submit_flipbooks | (sprites: [FxFlipbookSprite], additive: bool) -> bool | Legacy submission, slots 0..3 only. Budget 4096/mode, whole-batch rejection on overflow |
| gpu_fx_submit_flipbook_effect | (layers: [FxFlipbookLayer]) -> bool | Submits ALL layers of one effect in one call, slots 0..15. The engine sorts and draws them in one composed pass; whole-batch rejection on invalid input or overflow |
| gpu_fx_flipbook_composed_count | () -> u64 | Number of composed layers staged for the current frame; zero selects the exact legacy path |
| gpu_fx_set_flipbook_optimizations | (options: FxFlipbookOptimizations) -> bool | Opt-in composed-path cost reductions; every flag defaults to false |
| gpu_fx_flipbook_visible_rect | (slot: u64) -> [f32; 4] | Read-back of the union of all per-frame visible rectangles |
| gpu_fx_flipbook_visible_rect_frame | (slot: u64, frame: u64) -> [f32; 4] | Read-back of one frame's visible rectangle; out-of-range frames return zeros |
| fx_flip_effect_light_mask | (layers: [FxFlipbookLayer], lights: [GpuLight]) -> u32 | Pure conservative eight-light mask for one composed effect |
| gpu_fx_flipbook_info | (slot: u64) -> GpuFxFlipbookInfo | Read-back slot state |

### BC3 DDS delivery and the asset pipeline

The compressed path uses a standard container, not a SANG-specific format.
For a current asset pipeline effect, the delivery step must
copy every original `planches/*.png` byte-for-byte and write the delivered JSON
manifest with all source fields preserved, then write one `.dds` beside each
PNG as `planches/<stem>.dds`. Each `planches`
entry keeps its original `sha256` and gains exactly `fichier_bc3` (the relative
DDS path) and `sha256_bc3` (the SHA-256 of those DDS bytes). The PNG remains
the fallback on devices without BC3; older `.rgba` deliveries remain valid.
The delivery has these exact properties:

- DDS magic, DDS_HEADER and DDS_HEADER_DXT10: 148 bytes total. DXGI format is
  BC3_UNORM (77), never SRGB; resourceDimension is TEXTURE2D (3); arraySize is
  the JSON `images` count; width and height are `taille_case`; mipMapCount is
  floor(log2(`taille_case`)) + 1. Alpha mode is straight (1) or unknown (0), not
  premultiplied. Cubemaps and trailing payloads are refused.
- Every animation frame is compressed independently as one array layer, with
  its complete mip chain down to 1x1. Layers are layer-major in DDS. Never
  generate mips from the whole sheet: that would blend adjacent cells. SANG
  reorders the layers to its level-major upload layout without decoding BC3.
- R=heat, G=smoke light, B=free and A=density remain linear UNORM data. The
  device requests texture-compression-bc only when the adapter exposes it.
  On other cards the game reads the original PNG + JSON route; older .rgba
  deliveries keep their existing route.
  A compressed call on an unsupported device fails with
  GPU_ERR_FX_COMPRESSION (27); malformed input uses GPU_ERR_BAD_ARG (2), and
  budget overflow uses GPU_ERR_FX_FLIPBOOK (26).
- Preserve `nom`, `recette_sha256`, `colonnes`, `images`, `taille_case`, `canaux`, `palette`,
  `paliers` (including `duree_s`, `largeur_m` and `eclats`), `graines`, `fondu_fin`, `miroir`
  and every `planches` `palier`/`graine`/`couche`/`debut_s` entry. The manifest keys are
  the original PNG filenames; keep their `sha256` unchanged. Add only the two
  BC3 fields above. Existing games ignore them. Keep `recette_sha256` as the
  source recipe identity and record source, delivery SHA-256 and license in
  `assets/livraisons.json`.

BC3 uses 16 bytes per 4x4 block, including padded 1x1 and 2x2 mips. For a
256x256 cell there are 9 levels and 87,408 bytes per frame. Twelve frames use
1,048,896 GPU bytes; their DDS file is 1,049,044 bytes including the header.
Nine such sheets (108 frames) use 9,440,064 GPU bytes (9,441,396 file bytes),
instead of 37,748,592 bytes for the RGBA mip chains. GPU_FMT_BC3_RGBA8 is
format code 9 and GpuDevice.texture_compression_bc exposes the feature.
Slot constants are `FX_FLIP_FORMAT_RGBA` (0) and `FX_FLIP_FORMAT_BC3` (1). GpuFxFlipbookInfo.format and .bytes report the actual stored format and bytes.

For repacked relief sheets, R stores alpha-weighted Rec.709 luminance of the
reference f_ image on one absolute scale shared by the animation (3-62% levels,
gamma 1.25, alpha below 3% masked; v2 uses R = level(L)^0.8 * A_f). G stores
local relief from an alpha-weighted blur (sigma 22), stretched per sheet with
5th/95th percentiles inside A>0.8 and a guard for amplitude below 20/255. B is
zero and A is unchanged. Fire reads R and, through opt-in palette relief, G;
smoke reads G.

Before BC3 compression, run `python3 tools/flipbook_extend_rg.py SOURCE OUTPUT --workers 4`. The filter is independent for every frame cell: pixels with integer A < 26
(A < 0.1) receive R/G from the confidence-weighted mean of their eight
neighbours. Six passes propagate outwards; confidence starts at A/255 on
confident pixels and is multiplied by 0.85 per pass. Unreached transparent
pixels stay unchanged, and A and B remain byte-identical. Only after this step
may each frame and its complete mip chain be compressed independently. The
tool writes `rg_extension` metadata and new PNG SHA-256 values; it never compresses or changes A.

Palette hex strings in delivery manifests are **sRGB**. The delivery loader
converts every channel to linear light with IEC 61966-2-1 before calling
`gpu_fx_set_flipbook_palette`; never pass sRGB fractions directly as linear
palette colors. R/G/A texture channels remain UNORM data and are not hardware
sRGB-decoded. Emission is applied once in `fs_flip`/`fs_flip_lit`:
`emissive_rgb = rgb * emissive * hdr * alpha` and
`smoke_rgb = rgb * (1-emissive) * alpha`. Linear HDR composition is
followed by ACES and sRGB encoding; fit palette, gamma and HDR offline with
that same chain. The manifest `chaleur` field is the palette heat scale:
the loader passes it to `gpu_fx_set_flipbook_palette_heat_scale` and the
shader computes `h = sat(R * chaleur)` before the gamma curve — the same
formula as the asset pipeline colorizer, applied once; emission is still
applied once. The viewer reads `chaleur`, `gamma`, `coeur`, `hdr`, `relief` and
`p3a` from the manifest. At the public palette API, heat scale 1.0,
zero relief and zero p3_at retain the historical bit-identical path.

Compressed input has no CPU alpha for crop measurement, so its visible rects
are the conservative full cell. tight_rects and early_reject therefore remain
correct but cannot shrink those slots. Calling gpu_fx_set_flipbook on the same
slot restores the RGBA format and its original upload path.

### FxFlipbookSprite fields

position, half_size, rotation, mirror (bit0=X, bit1=Y), slot (0..15; legacy
submission accepts 0..3), time (0..1 → real frame), palette_slot (0..15),
hdr_intensity, opacity (0..1), depth_offset (toward camera), seed,
posterize_steps (0=smooth), posterize_softness (0..1), exclude_light (six-way:
index of the scene light this sprite excludes — typically its own fire light —
or FX_FLIP_NO_EXCLUDE), thickness (0..1: 0 is the exact old flat card, 1 is the
full camera-facing ellipsoid, intermediate values interpolate fragment depth;
packed as flag bit 16 plus a 7-bit value in bits 17..23),
erosion (true applies the built-in end-of-life erosion; false preserves the
sheet density so the asset can own its fade, packed as mirror bit 2; the
default true keeps every existing sprite word bit-identical),

Packed as 16 floats (same stride as procedural sprites).

### Composed effects: one order for every layer

`FxFlipbookLayer` groups `sprite`, an explicit `layer` index, `additive`
and `time_offset`. Pass all layers of an effect to
`gpu_fx_submit_flipbook_effect` in one call; the recipe (positions, sizes,
palettes and offsets) remains game-side. The engine sorts by camera depth from
far to near, then by ascending `layer` at equal depth, then by submission
sequence. This single order applies to lit and unlit sheets and to additive and
premultiplied blends: fire can show through smoke holes and nearer smoke can
cover fire. `time_offset` is added to `sprite.time` and clamped to 0..1.

The composed API exposes 16 logical sheets (`FX_FLIPBOOK_COMPOSED_SLOTS=16`),
enough for 12–16 loaded layers. When no composed layer is staged, the historical
legacy path is unchanged. Do not mix `gpu_fx_submit_flipbooks` and
`gpu_fx_submit_flipbook_effect` in the same frame: a non-empty composed batch
draws only its own layers. Transparent sprites still do not write depth.

### Cost optimizations (opt-in, composed path)

`FxFlipbookOptimizations` has three flags, all false by default:
`tight_rects`, `early_reject` and `light_culling`. Set them with
`gpu_fx_set_flipbook_optimizations` before submitting effects. Leaving them
false preserves the E rendering path; the legacy submission path does not use
these options.

- **tight_rects**: at load, `fx_flip_visible_rect_frame` computes each frame's
  non-empty alpha bounds with one texel of padding. The composed vertex unions
  only the two frames currently blended, applies mirror X/Y to the rectangles,
  and transforms both clip position and UV. The fragment therefore keeps the
  original full-cell coordinates, sampling, erosion and thickness depth; no
  varying is added. `fx_flip_visible_rect` and
  `gpu_fx_flipbook_visible_rect` expose the union of all frames for readback,
  while `gpu_fx_flipbook_visible_rect_frame` exposes one frame.
- **early_reject**: on the lit fragment path, fragments with eroded density
  <= 0.003 skip the four B/C lighting-sheet fetches before being discarded.
  With the flag off, those fetches happen before the discard as in E.
- **light_culling**: `fx_flip_effect_light_mask` computes a conservative mask
  of the first eight scene lights whose range intersects at least one sprite
  bound (range + radius). Directional lights and lights without a range window
  are always included. Spot cones and per-sprite `exclude_light` remain in the
  shader. Set `gpu_hdr_set_lights` before effect submission; the mask is carried
  in the composed staging and applied only by composed lit vertex entry points.

The viewer modes `flipbook_cost[_lit]` (options off) and
`flipbook_cost_fast[_lit]` (all on) measure three effects of four layers with
paired on/off frames at 2560x1440. They print quad diameters, full and
average-effective megapixels, `fx_ns` percentiles and marginal ms per million
pixels.

### Shader features (WGSL_FX_FLIP)

- Frame blending: samples two successive frames, mixes by fractional time
- Soft circular edge against quad border (like procedural sprites)
- Depth test + soft fade against scenery (soft particles), ortho supported
- Optional thickness (0..1): 0 keeps the exact flat-card path, 1 reconstructs
  per-fragment depth on the camera-facing ellipsoid, and intermediate values
  interpolate between them for a short soft ground contact. The fragment reads
  the indexed sprite from storage, so no extra inter-stage variables are needed
- Transparent flipbooks do not write depth: thickness improves scenery
  occlusion and ground contact; composed effects order their own transparent
  layers explicitly as described above
- Posterization: adjustable steps and softness for stylized flat look
- Smoke erosion: linear threshold ramp from t=0.37 ((t-0.37)*1.67) — thin areas tear first, dense smoke is patchy-torn at t=0.8 (almost gone, not totally) instead of fading uniformly
- CPU mipmaps per frame (density-weighted box filter) + shader LOD from screen-space derivatives
- Premultiplied output: emissive heat adds HDR, smoke masks by density
- No per-frame allocation; texture arrays created once per slot

### Tool

tools/flipbook_prepare.py converts TGA/EXR sheets to R/G/A format:

    python3 -I tools/flipbook_prepare.py input.tga output.rgba --cols 5 --rows 5 \
        [--heat-from luminance|alpha|red] [--density-from luminance|alpha] \
        [--invert-heat] [--gamma 2.2]

### Six-way lighting (optional, per slot)

A slot can carry two extra RGBA sheets (B and C, same grid as the base
sheet) holding the smoke's diffuse response to 6 light directions in the
sprite local frame (before rotation/mirror):

| Sheet | Channels |
|---|---|
| B | R = response to light from the RIGHT, G = LEFT, B = UP, A = DOWN |
| C | R = FRONT (toward camera), G = BACK, B/A free |

Each channel is the N·L diffuse response for a white directional light from
that direction. At render time the 6 RGB coefficients are computed ONCE PER
SPRITE in the vertex shader from the scene lights (gpu_hdr_set_lights table,
up to FX_FLIP_MAX_LIGHTS=8 per sprite: point/directional/spot, range window,
spot cone), and the fragment multiplies the smoke color by
light_rgb = ambient + Σ coeff_d × response_d. The emissive fire is NOT
modulated (self-lit). exclude_light lets an effect exclude its own light.

Implementation notes and limits:
- Second bind group per slot; pipeline variants only exist for slots with
  lighting sheets — slots without them keep the exact old path (bit-identical,
  proven by capture MD5).
- Lighting sheets have a single mip level (textureSampleLevel clamps to
  level 0): no mips for lighting v1. Their resolution may be smaller than the
  base sheet; composed slots 4..15 require matching frame counts.
- Legacy blend order remains unlit sprites first, then lit sprites per slot.
  Composed effects instead use the single far-to-near/layer/sequence order
  above, regardless of lighting or blend mode.
- Memory: base chain + 2 × frames×cell×cell×4 per lit slot, all inside the
  shared 64 MiB budget (refused with GPU_ERR_FX_FLIPBOOK when exceeded).
  Example: a 2000² sheet, 5×5 cells (cell=400), 25 frames ≈ 21.3 MiB base
  + 32 MiB lighting ≈ 53.3 MiB for one lit slot.
- CPU mirrors: fx_flip_light_coeffs (6×RGB coefficients),
  fx_flip_light_rgb (coefficients × responses + ambient).

### Pure maths (CPU mirrors of WGSL, unit-tested)

fx_flip_frame_pair, fx_flip_posterize, fx_flip_palette_color, fx_flip_erosion,
fx_flip_mip_levels, fx_flip_chain_bytes, fx_flip_mip_down, fx_flip_mip_chain,
fx_flip_lod, fx_flip_light_coeffs, fx_flip_light_rgb, fx_flip_sphere_local
(square-sprite CPU mirror of the ellipsoid depth used by thickness),
fx_flip_visible_rect, fx_flip_visible_rect_frame (per-frame alpha bounds and
union), fx_flip_effect_light_mask (conservative eight-light effect mask).

fx_flip_palette_color takes (pal, curve: math.Vec4, heat, smoke_light, density),
with curve = (heat_gamma, core_start, relief, p3_at). Relief zero and p3_at
zero preserve the historical output bit-for-bit; positive p3_at moves the p3
endpoint, and positive relief modulates fire from G before the fire/smoke
blend. The WGSL lit and unlit paths use the same order and constants.

### Constants

FX_FLIPBOOK_SLOTS=4 (legacy), FX_FLIPBOOK_COMPOSED_SLOTS=16,
FX_FLIPBOOK_MAX_SIZE=2048, FX_FLIPBOOK_MAX_FRAMES=64,
FX_FLIPBOOK_PALETTES=16, FX_FLIPBOOK_MAX_SPRITES=4096,
FX_FLIPBOOK_MAX_BYTES=67108864 (64 MiB), FX_FLIP_MAX_LIGHTS=8,
FX_FLIP_NO_EXCLUDE=0xFFFFFFFF, GPU_ERR_FX_FLIPBOOK=26.
