# PBR spheres fixture

`make_spheres.py` deterministically generates a skinned GLB (one joint, one
idle translation) with ten UV spheres and a wet ground. No GLB is tracked:
from the repository root, generate it on demand under `out/`:

    python3 -I examples/pbr-spheres/make_spheres.py out/spheres.glb

Materials: a metal row (roughness 0, 0.25, 0.5, 0.75, 1), a smooth and a rough
dielectric, paint, emissive neon (`emissiveTexture`), an occluded metal
(`occlusionTexture`) and the wet ground (`metallicRoughnessTexture` and
`occlusionTexture`). Three textures: index 0 metallicRoughness, 1 occlusion,
2 emissive. The host tests build their own small GLB in memory;
`scripts/verify-pbr-occlusion` uses this generator for its GPU captures.

`ggx_furnace_reference.py` is an f64 re-implementation of the same GGX formulas
(D, Smith-Schlick G, quadrature) used by `sang.render` (`hdr_math_tests.blood`).
It checks the arithmetic and the quadrature and prints only those Smith-Schlick
values. It does not check the choice of G and does not print the exact
height-correlated Smith comparison; the measured comparison and its limits are
documented in `docs/api/normal-maps.md`.
