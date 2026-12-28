# Normal Map Tangents

Deterministic per-vertex tangent frames for normal mapping, computed from
positions, normals and UVs, plus the tangent-space to world transform used
when shading. Conventions follow glTF: OpenGL normal maps (+Y up in texture
space) and a handedness sign in `w`.

## Functions — `tangent.blood`

| Item | Signature |
|---|---|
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

Studied read-only, no code copied: the MIT-licensed Fletch engine,
(c) 2026 Jonathan Peris — `pkg/fletch_3d/render3d.blood`
(`compute_mesh_tangents`, `fallback_tangent_for_normal`),
`pkg/fletch_3d/anim.blood` (`skin_tangents_into`),
`pkg/fletch_2d/textures.blood` (`image_height_to_normal`), and its
`docs/ADVERSARIAL-REVIEW-M86.md` axis A3 (mixed batches dropping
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
- Boundaries until the rendering increment lands: the parsed normal map
  is stored but never sampled; the static scene path still refuses all
  textures, the historical rigged mode still refuses any texture, and
  `occlusionTexture` / `emissiveTexture` /
  `metallicRoughnessTexture` remain refused with
  `UnsupportedTexture`.

- The model-level stream `GpuModelData.tangents` is filled by
  `gpu_model_build_impl` only when at least one primitive carries a
  full tangent stream (fallback frames keep it parallel to the vertices
  otherwise); unmapped models keep an empty stream.

## Status

Done: tangent math (`tangent.blood`), glTF reading on the rigged and
legacy textured paths (`glb.blood`), and the model-level tangent
stream (`gpu_skin.blood`). Next increments: texture import (linear
data, renormalized mips, Toksvig roughness), rendering in the direct and
HDR deferred paths with a separate zero-cost vertex stream, then
`metallicRoughnessTexture` / `occlusionTexture` /
`emissiveTexture`. Unhandled texture maps stay refused with a
clear error.
