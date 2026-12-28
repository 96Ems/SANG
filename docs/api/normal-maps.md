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

## Status

Math only at this stage: glTF `normalTexture` / `TANGENT` reading,
texture import (linear data, renormalized mips), rendering in the direct
and HDR deferred paths, and the zero-cost vertex stream are separate
increments. Unhandled texture maps stay refused with a clear error.
