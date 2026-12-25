# Modèles de test

## CesiumMan.glb

- **Œuvre : _Cesium Man_**, © 2017 Cesium.
- **Source :** https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/CesiumMan
- **Fichier téléchargé :** https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/main/Models/CesiumMan/glTF-Binary/CesiumMan.glb
- **Licence :** Creative Commons Attribution 4.0 International (CC-BY-4.0), voir `CesiumMan.LICENSE.md`, le texte complet dans `CC-BY-4.0.txt` et https://creativecommons.org/licenses/by/4.0/legalcode
- **Modifications :** aucune ; le GLB est conservé octet pour octet pour servir de fixture d’import.
- **SHA-256 :** `b7001eaeea8254bd44773bcd247e78696d94169388fbb2a1800fc69434e777d9`
- **Taille :** 438 044 octets.
- **Contenu observé :** 3 273 sommets, 14 016 indices (4 672 triangles), 22 nœuds, 19 articulations, une animation LINEAR de 48 clés.

Attribution requise : **Cesium Man by Cesium, CC-BY-4.0, via Khronos glTF-Sample-Assets.**

Le logo/marque Cesium incorporé au modèle est soumis à des conditions séparées ; voir `CesiumMan.TRADEMARK.txt`. Cette utilisation de test ne concède aucun droit sur la marque dans un autre contexte. La documentation amont est conservée dans `CesiumMan.UPSTREAM.md`.

## goblin.glb / giant.glb

- **Contenu observé :** 1 mesh / 1 primitive / 1 skin (12 articulations),
  7 clips d'animation aux noms préfixés `EnemyArmature|EnemyArmature|EnemyArmature|<Clip>`
  (Attack, Death, HitRecieve, Idle, Jump, Run, Walk).
- **goblin :** 2 738 sommets, 8 736 indices (2 912 triangles), indexé, NORMAL présent.
- **giant :** 3 158 sommets, 11 436 indices (3 812 triangles), indexé, NORMAL présent.
- **Origine :** assets de travail du projet Directive (dogfood), copiés depuis
  `/tmp/goblin.glb` et `/tmp/giant.glb` ; `scripts/verify` compare leurs
  SHA-256 aux originaux. Licence/provenance amont à documenter par le projet.

## Fox.glb

- **Œuvre :** _Fox_ (Khronos glTF-Sample-Assets).
- **Source :** https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/Fox
- **Contenu observé :** 1 mesh / 1 primitive **non indexée** (pas de champ
  `indices` — indices séquentiels générés par le chargeur) / 1 skin
  (24 articulations), **sans attribut NORMAL** (normales lissées générées),
  1 728 sommets → 576 triangles, 3 clips aux noms exacts Survey / Walk / Run.
- **Taille :** 162 852 octets. Copie de `/tmp/Fox.glb` (SHA-256 comparé par
  `scripts/verify`).

## cyborg-rig.glb

- **Contenu :** Cyborg Bob riggé réel — 97 meshes / 97 primitives (1 par mesh),
  1 skin de 48 articulations, 13 matériaux, 7 898 sommets, 3 950 triangles,
  5 clips réels nommés `idle` / `walk` / `run` / `attack` / `death`.
  JOINTS_0 (u8 VEC4) et WEIGHTS_0 (f32 VEC4) présents sur les 97 primitives.
- **Origine :** prototype produit par le workstream Models (AssestFactory),
  copié depuis `/tmp/cyborg-rig.glb`. Fixture versionnée dans SANG pour des
  tests hermétiques (ne dépend pas du chemin AssestFactory changeant).
- **SHA-256 :** `a1167dbe8622ddca8d434e8c576fdf3284d102dfb9194036c3499a72d535435f`
- **Taille :** 608 216 octets.
- **Licence/provenance amont :** à documenter par le projet Directive.
