# API.md Section Mapping

This document maps each section of the original French `docs/API.md`
(2,382 lines, vendor/sang @ develop) to its new location in the English
documentation, proving no content was lost.

| Original section (French) | Original lines | New location |
|---|---|---|
| Temps / tick — engine.blood | 7-20 | [api/simulation.md](simulation.md) |
| Horloge à pas fixe — fixed_clock.blood | 21-47 | [api/simulation.md](simulation.md) |
| Caméra perspective — camera.blood | 48-60 | [api/camera.md](camera.md) |
| Caméra orthographique iso Y-up — ortho_camera.blood | 61-91 | [api/camera.md](camera.md) |
| Caméra orbitale dynamique — orbit_camera.blood | 92-143 | [api/camera.md](camera.md) |
| Souris native et picking — mouse.blood | 144-181 | [api/input.md](input.md) |
| Meshes / triangles — mesh.blood | 182-187 | [api/input.md](input.md) |
| Debug / métriques — debug.blood | 188-201 | [api/input.md](input.md) |
| GLB / animation / skinning — glb.blood | 202-347 | [api/assets.md](assets.md) |
| Transformation d'instance — model_transform.blood | 348-356 | [api/assets.md](assets.md) |
| Soumission de triangles — glb_render.blood | 357-378 | [api/assets.md](assets.md) |
| Passe 3D GPU (lot R1) — gpu.blood, gpu_clip.blood | 379-455 | [api/gpu-forward.md](gpu-forward.md) |
| Skinning GPU + instancing (lot R2) — gpu_skin.blood | 456-655 | [api/gpu-skinning.md](gpu-skinning.md) |
| HDR offscreen + G-buffer deferred + PBR (lot R3A) — gpu_hdr.blood | 656-769 | [api/gpu-hdr.md](gpu-hdr.md) |
| Shadow map directionnelle + PCF 3x3 (lot R4A) — gpu_shadow.blood | 770-875 | [api/gpu-shadows.md](gpu-shadows.md) |
| PCSS directionnel + timestamps GPU (lot R4B) — gpu_pcss.blood, gpu_timing.blood | 876-955 | [api/gpu-shadows.md](gpu-shadows.md) |
| Bloom HDR dans le pre-pass (lot R5) — gpu_bloom.blood | 956-1027 | [api/gpu-effects.md](gpu-effects.md) |
| Textures / UV PBR baseColor (lot R6) — glb_texture.blood, gpu_tex.blood | 1028-1354 | [api/gpu-effects.md](gpu-effects.md) |
| Éclairage R7 — gpu_env.blood | 1355-1453 | [api/gpu-effects.md](gpu-effects.md) |
| Post-process R8 — gpu_post.blood, gpu_bloom.blood | 1454-1565 | [api/gpu-effects.md](gpu-effects.md) |
| Effets transparents + découpe R9 — gpu_fx.blood | 1566-1651 | [api/gpu-effects.md](gpu-effects.md) |
| Lueur par matériau (R11) — gpu.blood, gpu_skin.blood | 1652-1689 | [api/gpu-skinning.md](gpu-skinning.md) |
| Capture hors écran (R10) — gpu.blood | 1690-1728 | [api/gpu-forward.md](gpu-forward.md) |
| Verre dépoli — ui.Style.scene_frost | 1729-1775 | [api/viewer.md](viewer.md) |
| Touches de la boucle HDR fenêtrée — hdr_loop.blood | 1776-1793 | [api/gpu-hdr.md](gpu-hdr.md) |
| Viewer de démonstration — viewer/ | 1794-1935 | [api/viewer.md](viewer.md) |
| Génération procédurale de terrain — procgen.blood | 1936-2004 | [api/simulation.md](simulation.md) |
| Exemple de boucle de jeu | 2005-2024 | [api/viewer.md](viewer.md) |
| Collisions 2D XZ — collision.blood | 2025-2174 | [api/simulation.md](simulation.md) |
| Audio procédural, mixeur 32 voix — audio.blood | 2175-2259 | [api/audio.md](audio.md) |
| Décodage WAV PCM16 — wav.blood | 2260-2269 | [api/audio.md](audio.md) |
| Effets par instance sur modèles statiques (R12) | 2270-2301 | [api/gpu-effects.md](gpu-effects.md) |
| Anticrénelage spéculaire (R13) | 2302-2320 | [api/gpu-effects.md](gpu-effects.md) |
| Suréchantillonnage de la scène 3D (R14) — gpu_set_render_scale | 2321-2345 | [api/gpu-forward.md](gpu-forward.md) |
| Silhouette masquée XRAY (mode fx 7) — gpu_skin.blood | 2346-2382 | [api/gpu-effects.md](gpu-effects.md) |

## What was removed

- Internal lot numbers (R1, R2, R2b, R3A, R4A, R4B, R5, R6, R7, R8, R9,
  R10, R11, R12, R13, R14) — replaced by descriptive module names.
- Project history narratives ("le spike", "lot suivant", etc.).
- Repeated explanations across sections.
- References to specific SHA-256 hashes of intermediate builds.
- References to local machine paths and build environment details.

## What was preserved

- All public function/type signatures (full, never truncated).
- Behavior descriptions, units, default values.
- Error types and error codes.
- Call order requirements.
- Measured costs (bytes_frame formulas, draw counts).
- Honest limits and known constraints.
- Code examples (translated comments, same code).
- Formulas and mathematical contracts.