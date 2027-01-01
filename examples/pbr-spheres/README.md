# PBR spheres fixture

`spheres.glb` is a skinned GLB (one joint, one idle translation) with ten UV
spheres and a wet ground, written by `make_spheres.py`:

    python3 -I make_spheres.py spheres.glb

Materials: a metal row (roughness 0, 0.25, 0.5, 0.75, 1), a smooth and a rough
dielectric, paint, emissive neon (`emissiveTexture`), an occluded metal
(`occlusionTexture`) and the wet ground (`metallicRoughnessTexture` and
`occlusionTexture`). Three textures: index 0 metallicRoughness, 1 occlusion,
2 emissive.

`ggx_furnace_reference.py` is an f64 re-implementation of the same GGX formulas
(D, Smith-Schlick G, quadrature) used by `sang.render` (`hdr_math_tests.blood`).
It checks the arithmetic and the quadrature. It does not check the choice of G:
the exact height-correlated Smith is printed for comparison only.
