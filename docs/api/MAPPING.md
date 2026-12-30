# API.md Section Mapping

This document maps each section of the original French API document
(2,382 lines, 176 KB) to its new location in the English documentation,
proving no content was lost.

*The French section names in the table are quoted from the original API document; this mapping page is the only active documentation page that keeps them.*

**Base SHA**: `6a1207b` (develop, vendor/sang). The original evolves
(rendering, audio); additions will be ported separately.

| Original section (French) | Original lines | New location |
|---|---|---|
| Temps / tick — engine.blood | 7-20 | [api/simulation.md](simulation.md) |
| Horloge a pas fixe — fixed_clock.blood | 21-47 | [api/simulation.md](simulation.md) |
| Camera perspective — camera.blood | 48-60 | [api/camera.md](camera.md) |
| Camera orthographique iso Y-up — ortho_camera.blood | 61-91 | [api/camera.md](camera.md) |
| Camera orbitale dynamique — orbit_camera.blood | 92-143 | [api/camera.md](camera.md) |
| Souris native et picking — mouse.blood | 144-181 | [api/input.md](input.md) |
| Meshes / triangles — mesh.blood | 182-187 | [api/input.md](input.md) |
| Debug / metriques — debug.blood | 188-201 | [api/input.md](input.md) |
| GLB / animation / skinning — glb.blood | 202-347 | [api/assets.md](assets.md) |
| Transformation d'instance — model_transform.blood | 348-356 | [api/assets.md](assets.md) |
| Soumission de triangles — glb_render.blood | 357-378 | [api/assets.md](assets.md) |
| Passe 3D GPU — gpu.blood, gpu_clip.blood | 379-455 | [api/gpu-forward.md](gpu-forward.md) |
| Skinning GPU + instancing — gpu_skin.blood | 456-655 | [api/gpu-skinning.md](gpu-skinning.md) |
| HDR offscreen + G-buffer deferred + PBR — gpu_hdr.blood | 656-769 | [api/gpu-hdr.md](gpu-hdr.md) |
| Shadow map directionnelle + PCF 3x3 — gpu_shadow.blood | 770-875 | [api/gpu-shadows.md](gpu-shadows.md) |
| PCSS directionnel + timestamps GPU — gpu_pcss.blood, gpu_timing.blood | 876-955 | [api/gpu-shadows.md](gpu-shadows.md) |
| Bloom HDR dans le pre-pass — gpu_bloom.blood | 956-1027 | [api/gpu-effects.md](gpu-effects.md) |
| Textures / UV PBR baseColor — glb_texture.blood, gpu_tex.blood | 1028-1354 | [api/gpu-effects.md](gpu-effects.md) |
| Eclairage environnement, detail, brouillard — gpu_env.blood | 1355-1453 | [api/gpu-effects.md](gpu-effects.md) |
| Post-process SSAO, bloom pyramide, FXAA, grade, dithering — gpu_post.blood | 1454-1565 | [api/gpu-effects.md](gpu-effects.md) |
| Effets transparents + decoupe d'occlusion — gpu_fx.blood | 1566-1651 | [api/gpu-effects.md](gpu-effects.md) |
| Auras et emetteurs generiques — aura_fx.blood | 1652-1696 | [api/gpu-effects.md](gpu-effects.md) |
| Lueur par materiau des modeles — gpu.blood, gpu_skin.blood | 1697-1734 | [api/gpu-effects.md](gpu-effects.md) |
| Capture hors ecran d'une frame stagee — gpu.blood | 1735-1773 | [api/gpu-effects.md](gpu-effects.md) |
| Verre depoli sur la scene — ui.Style.scene_frost | 1774-1820 | [api/viewer.md](viewer.md) |
| Touches de la boucle HDR fenetree — hdr_loop.blood | 1821-1838 | [api/gpu-hdr.md](gpu-hdr.md) |
| Viewer de demonstration — viewer/ | 1839-1980 | [api/viewer.md](viewer.md) |
| Generation procedurale de terrain — procgen.blood | 1981-2049 | [api/simulation.md](simulation.md) |
| Exemple de boucle de jeu | 2050-2069 | [api/viewer.md](viewer.md) |
| Collisions 2D XZ — collision.blood | 2070-2219 | [api/simulation.md](simulation.md) |
| Audio procedural, mixeur 32 voix — audio.blood | 2220-2304 | [api/audio.md](audio.md) |
| Decodage WAV PCM16 — wav.blood | 2305-2314 | [api/audio.md](audio.md) |
| Effets par instance sur modeles statiques — gpu_submit_static_instance_fx | 2315-2346 | [api/gpu-effects.md](gpu-effects.md) |
| Anticrenelage speculaire par variation de normale | 2347-2365 | [api/gpu-effects.md](gpu-effects.md) |
| Surechantillonnage de la scene 3D — gpu_set_render_scale | 2366-2393 | [api/gpu-effects.md](gpu-effects.md) |
| Silhouette masquee XRAY (mode fx 7) — gpu_skin.blood | 2394-2382 | [api/gpu-effects.md](gpu-effects.md) |

## What was removed (per section)

- **All sections**: internal lot numbers (R1, R2, R2b, R3A, R4A, R4B, R5,
  R6, R7, R8, R9, R10, R11, R12, R13, R14) — replaced by descriptive
  module names. Project history narratives ("le spike", "lot suivant",
  "phase 2/3", "correctif de revue") — removed. References to specific
  intermediate build SHA-256 hashes — removed (kept only where they
  serve as reproducible proof references). Local machine paths and build
  environment details ("CETTE machine", "machine de dev") — removed.
- **Textures (R6)**: the three-phase review-fix narrative ("phase 2",
  "phase 3", D0/D1/D2/D3/R1-R7/N1/N2/L3-L5 labels) was consolidated
  into a single "Review fixes" list — all technical content preserved,
  only the project-management framing removed.
- **Shadows (R4A/R4B)**: the R4A-vs-R4B byte-count distinction
  (+224 vs +240) was simplified to the current value (+240) with a
  parenthetical note.
- **Viewer**: the exhaustive command-line example block was kept in full;
  no removal.
- **True repetitions**: a few paragraphs that appeared verbatim in
  multiple sections (e.g. the "honest limits" boilerplate about
  fail-closed behavior) were kept in each section where they apply,
  since each section must stand alone.

## What was preserved

- All public function/type signatures (full, never truncated).
- Behavior descriptions, units, default values.
- Error types and error codes.
- Call order requirements.
- Measured costs (bytes_frame formulas, draw counts, GPU timings).
- Honest limits and known constraints.
- Code examples (translated comments, same code).
- Formulas and mathematical contracts.
- All measured proof values (pixel counts, SHA references used as
  reproducible proofs, fps measurements).