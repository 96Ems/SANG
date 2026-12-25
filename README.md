# SANG — bibliothèque de moteur de jeu en Blood

`sang` est une bibliothèque Blood (package `sang`, namespace `sang`, **sans entry
applicative**) extraite du spike `blood_engine` de Directive. Elle fournit à un jeu :

- **temps / tick** : simulation à pas fixe 60 Hz (`engine.blood`) et une vraie
  horloge à pas fixe réutilisable (`fixed_clock.blood`, `FixedClock` /
  `advance_fixed`) indépendante des timers UI — la boucle de jeu appelle
  `game_tick` `steps` fois puis rend, sans chaîne de timers ;
- **caméras** : perspective (`camera.blood`) et orthographique Y-up isométrique
  (`ortho_camera.blood`) avec base au sol (`ground_base`, `ground_move`) pour des
  entrées flèches/WASD visuellement cohérentes, et suivi de cible (`ortho_follow`) ;
- **meshes / triangles** : cube de référence (`mesh.blood`) et soumission de
  triangles skinnés mono- ou multi-entités (`glb_render.blood`, `ModelTransform`
  dans `model_transform.blood` : position, yaw, échelle, teinte) ;
- **debug / métriques** : `DebugState` — FPS compté uniquement sur les presents
  acceptés par le host, jamais sur les draw calls ou les ticks ;
- **GLB / animation / skinning** : chargeur glTF 2.0 pur Blood, CPU only
  (`glb.blood`) — tous les clips d'animation, sélection par index ou par nom,
  primitives non indexées (indices séquentiels générés), normales générées si
  l'attribut NORMAL est absent, skinning CPU 4 poids ;
- **scènes statiques multi-mesh** : `glb_load_scene_file` charge tous les nœuds
  et primitives sans skin ni clip factice, applique les transformations monde,
  lit les matériaux (`baseColor`, émission, metallic/roughness, `doubleSided`) ;
  `glb_scene_triangles*` les rend avec couleurs et double-face optionnel ;
- **scènes riggées multi-mesh/multi-primitives** : `glb_load_rigged_scene_file`
  charge tous les nœuds mesh+skin avec leurs vrais JOINTS_0/WEIGHTS_0, le skin
  partagé (joints + IBMs) et tous les clips — ex. Cyborg Bob : 97 primitives,
  48 joints, 5 clips (idle/walk/run/attack/death) ; rendu avec matériaux glTF
  par primitive et conversion linear→sRGB (`glb_rigged_scene_triangles*`) ;
- **souris native et picking** : `mouse.blood` — état souris dérivé des
  `HostEvent` bruts (EV_MOVE/EV_DOWN/EV_UP, bouton encodé bits 16..17 aligné sur
  `ui.engine.BUTTON_SHIFT`), injection headless (`mouse_event_*`), picking
  écran→plan XZ pour caméra orthographique (`pick_xz`, `pick_ray_ortho`,
  `pick_dash_direction`) ;
- **rendu headless PNG** : encodeur PNG 8-bit RGB (`encode_png_rgb`, deflate
  stored), rasterizer logiciel (`rasterize_triangles_rgb`), rendu complet
  (`render_rigged_scene_png`).
- **passe 3D GPU (lot R1)** : `gpu.blood` + `gpu_renderer.c` (FFI C du package) —
  vraie passe 3D sur le device/queue/target du host ui via le hook générique
  `blood_linux_pre_next` : **depth buffer Depth32Float natif** (test `Less`,
  write, clear 1.0), **clipping near/far matériel** par le rasterizer (positions
  clip avec w — un sommet derrière le near ne droppe plus le triangle), soumission
  de meshes indexés (position monde, normale, UV, index matériau) et uniformes
  caméra. La passe 3D s'encode **avant** le HUD ui (même encoder, `loadOp Load`
  côté UI) — aucun readback CPU ni upload d'image par frame ; le PNG headless
  `--gpu-3d`/`--depth-demo` utilise cette même passe GPU. Matériaux
  baseColor/emissive/metallic/roughness ; shading diffus + émissif + spéculaire
  approché (PBR complet, ombres, glow, HDR : lots suivants). Le chemin 2D
  historique reste le défaut et est inchangé.
- **skinning GPU + instancing (lot R2)** : `gpu_skin.blood` + extension de
  `gpu_renderer.c` — les primitives d'une scène riggée multi-primitives sont
  fusionnées en vertex/index buffers **uploadés une fois** (vertex pulling en
  storage, layout WGSL 96 octets) ; à chaque frame seules les instances et les
  palettes de joints sont re-uploadées, et **UN draw indexé instancié par type
  de modèle** dessine N instances (poses/transforms/teintes différents,
  palette par instance). Skinning 4 influences dans le vertex shader (même
  sémantique que le CPU, équivalence mesurée max |Δ| ~2e-7 par readback
  compute). Preuves : `--gpu-skinning --instances N`, `--check-skin`,
  `--srgb-probe` (0.5 → 188) ; run natif au-delà du plafond TriInst (65536
  triangles) à ~60 FPS.
- **mobs legacy sur le skinning GPU (lot R2b)** : `gpu_model_build_legacy`
  (pur) raccorde les `GlbModel` mono-primitives Goblin/Giant/Fox au même
  chemin R2 — un draw instancié par type, palette par instance =
  `pose.joint_palette`, référence CPU `glb_skin` (équivalence mesurée
  max |Δp| ≤ 1.5e-5, tol 1e-4). Matériau glTF de la primitive **parsé**
  (lot R3A : baseColor/metallic/roughness/emissive ×
  KHR_materials_emissive_strength/doubleSided) ; si l'albédo réel est dans
  une atlas non samplée (UV à zéro), repli documenté sur le défaut bleu-gris —
  **aucune parité de texture prétendue**.
  Preuves : `--gpu-skinning` sur les trois mobs, `--check-skin` legacy,
  `--lineup-demo` (1 Cyborg + N×3 mobs, draws = 4 types, tailles normalisées
  par hauteur car les assets n'ont pas la même unité).
- **HDR offscreen + G-buffer deferred + lighting PBR direct (lot R3A)** :
  flag `--hdr-pbr`. TROIS passes sur le même device/queue/target que le host,
  avant la passe UI : geometry → G-buffer offscreen SANG (3 cibles
  RGBA16Float + Depth32Float), deferred lighting → `hdr_color` offscreen
  RGBA16Float (couleur **linéaire HDR**, émissif > 1 préservé, sans tonemap),
  composite fullscreen → target host (exposition + ACES fitted, sortie
  linéaire vers la vue sRGB). Lumières directionnelle/point/spot configurables
  (64 max), BRDF Cook-Torrance par pixel (GGX/Smith/Schlick), attenuation
  1/d² + fenêtre de range, cone spot doux, ambient diffus. Preuves :
  référence Python **indépendante** de toute la chaîne comparée aux pixels
  GPU (écart max 1 octet/255), readback `hdr_color` pré-tonemap (émissif
  (0,2,4) relu tel quel), bracket d'exposition, vues debug G-buffer,
  resize 640×480→800×600→24×16→640×480. **sRGB** : 0.5→188 reste valable sur
  les chemins forward R1/R2 ; sur le chemin HDR final ACES(0.5)=0.6163 →
  **206**, pas 188. Limites : pas de bloom/area lights/GI (lots
  séparés), ambient diffus seulement, un seul tonemap (ACES), UV zéro,
  alpha hors scope.
- **Shadow map directionnelle + PCF 3×3 (lot R4A)** : flag `--shadows`
  combiné à `--hdr-pbr`. UNE directionnelle désignée caster, shadow map
  Depth32Float possédée par SANG (défaut 1024², borné [256,4096]), passe
  depth-only **avant** le G-buffer avec les **vrais vertex shaders R1/R2**
  (l'ombre suit le skinning animée) et des uniformes séparés, visibility
  PCF 3×3 dans le deferred lighting qui multiplie **uniquement** la
  contribution du caster. Biais constant + normal-offset (défauts 0.002/0.02
  justifiés par un sweep mesuré : acné à offset 0, peter-panning à biais
  0.05). Taps PCF hors map et z hors [0,1] → éclairé (jamais de
  clamp-to-edge). **Fail-closed explicite** : ombres demandées sans
  directionnelle → erreur 10 + exit non nul, jamais de rendu silencieux sans
  ombre. Stats shadow **séparées** (draws/indices), bytes_frame **+240**
(R4B ; +224 en R4A), map
  **non recréée au resize écran** (seulement sur changement de config).
  Sans `--shadows`, R3A reste **byte-à-byte identique** (SHA-256 asserté dans
  `scripts/verify`). Preuves : sondes ombrées vs éclairées bit-identiques hors
  ombre, lumière déplacée → ombre déplacée, animation → ombre animée, PCF aux
  bords, sweep biais mesuré, resize, natif presents==attempts (~585 fps,
  ~1.71 ms/frame wall à l'époque R4A). Limites : 1 seule
  directionnelle, pas de point/spot shadows, hors map → éclairé, lineup sans
  ombres.
- **PCSS directionnel + timestamps GPU (lot R4B)** : `--shadow-pcss` (mode
  explicite — le PCF 3×3 R4A reste le défaut, hashes byte-à-byte assertés).
  Pénombre ∝ distance monde receiver→blocker × `softness` (tan du demi-angle
  source) / `monde_par_texel` — formule **orthographique**, pas la `/zb`
  perspective. Blocker search 4×4 → profondeur moyenne → rayon borné
  [1, max] → filtre à rayon variable sur **8 échantillons disque fixes**
  (qualité non configurable) ; contact net, blocker lointain doux ; taps hors
  map → éclairé, aucun blocker → 1.0 exact. Lab synthétique `--shadow-lab`
  (transition PCF=1 vs PCSS=6 sondes à h=1.2, contact 0 à h=0.15) ; maths
  pures testées vs Python f64. `--gpu-timings` : QuerySet 5 writes + resolve
  dans le même encoder, features activées par le host **si l'adapter les
  supporte** (vendor conditionnel, NOTICE.md), readback **après present** sur
  la dernière frame résolue, ticks validés en ordre avant usage (jamais de
  sous-flux u64), `GPU_ERR_TIMING=11` si demandé mais non supporté. Limites :
  readback synchrone **perturbe la cadence**, ns = passes 3D sans UI/present,
  preuve de fonctionnement pas de performance.

Le `main`, le CLI applicatif, la boucle de fenêtre et la colle d'état de jeu ne
sont **pas** dans la bibliothèque : ils restent dans le jeu.

## État

- Blood **pré-alpha** `0.0.23` : pas de déterminisme flottant inter-plateforme ni
  de promesse de production. Le même code reste vérifié avec `0.0.19`. **Ce
  workspace Linux est celui validé** sur cette machine (Wayland/Vulkan,
  wgpu-native 29.0.1.1 dans `~/.local/wgpu-native`).
- Gates verts : `blood check`, tests release du package `sang`, `blood lint sang`
  — voir `./scripts/verify`.
- Assets vérifiés par les tests : CesiumMan (3273 sommets, 4672 triangles, 19
  joints, 1 clip de 2 s), goblin (2738 sommets, 7 clips), giant (3158 sommets,
  7 clips), Fox (1728 sommets non indexés, 576 triangles, clips Survey/Walk/Run),
  **cyborg-rig** (fixture versionnée : 97 primitives, 13 matériaux, 7898 sommets,
  3950 triangles, 48 joints, 5 clips idle/walk/run/attack/death — SHA-256
  documenté dans `assets/models/README.md`).

## Prérequis

- Linux x86-64, Clang, Vulkan, Wayland/XCB.
- Blood `0.0.23` dans `~/.blood` (ou `0.0.19`, même code compatible). Le
  compilateur peut être choisi avec `BLOOD_BIN_DIR` (défaut `~/.blood/bin`).
- wgpu-native `29.0.1.1` dans `~/.local/wgpu-native` (utilisé via
  `tools/wgpu-cc`, référencé par `scripts/blood` avec `BLOOD_CC`).

Les dépendances Blood (`vendor/`) sont montées comme membres locaux du workspace
(depuis le tag officiel `v0.0.19`, commit `2d107f1`), avec les adaptations
minimales de compatibilité `0.0.23` détaillées dans `vendor/NOTICE.md`.
Le host Linux vendoré contient un patch de présentation (sélection mailbox /
immediate / FIFO) nécessaire sur cette machine.

**Dépendances système à l'édition de liens (depuis le lot R6 textures)** :
`libpng`, `libjpeg-turbo` et `zlib` sont requis même avec les textures
DÉSACTIVÉES (libs `"jpeg", "png", "z"` du package `sang` — décodage PNG/JPEG
réel des baseColorTexture embarquées). Versions validées sur cette machine :
libpng 1.6.59, libjpeg-turbo 3.2.1 (JPEG_LIB_VERSION 80), zlib système.
Aucune portabilité au-delà de cette machine n'est prétendue (voir
docs/API.md, section R6 « Correctifs de revue », point R7).

## Commandes

Depuis la racine du workspace (compilateur `~/.blood/bin/blood` par défaut ;
choisir un autre binaire avec `BLOOD_BIN_DIR=/chemin/vers/bin`) :

```sh
./scripts/blood check                      # vérification du workspace
./scripts/blood test --release sang        # tests release du package sang (ciblé)
./scripts/blood lint sang                  # lint du package
./scripts/verify                           # gate complet : check + tests + lint + assets + viewer
```

## Viewer de démonstration (package `viewer/`, consommateur de la lib)

Le package `viewer/` (`sang_viewer`) est un **exécutable consommateur** de la
bibliothèque — le `main` et la boucle ne sont pas dans le package `sang`.
Fenêtre native Wayland/Vulkan, caméra iso orthographique, animation par
`sang.advance_fixed` (FixedClock), **sans chaîne de timers** :

```sh
./scripts/blood build sang_viewer.main --release -o out/sang-viewer

# Lister les clips d'un asset (sans fenêtre) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --list-clips

# Animer un clip à l'écran (nom complet, suffixe après '|', ou index) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --clip Idle
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/Fox.glb --clip Run
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/giant.glb --clip 6

# Test automatique : quitter après 3 s et imprimer presents/ticks/triangles :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --clip Idle --run-ms 3000

# Chemin GPU 3D (lot R1) — passe depth + clipping near, composée sous le HUD :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --gpu-3d
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --gpu-3d --headless-render out/cyborg-gpu.png --frames 2

# Preuves GPU headless (depth indépendant de l'ordre + clipping near + HUD) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --headless-render out/depth.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --flip-order --headless-render out/depth-flip.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --demo-hud --headless-render out/depth-hud.png --frames 2

# Chemin R2 — skinning GPU + N instances dans UN draw instancié :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 4
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 4 --headless-render out/skin-4.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 20 --run-ms 3000

# Preuves R2 : équivalence GPU vs CPU (readback compute) + sonde sRGB :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --check-skin
env -u LD_LIBRARY_PATH ./out/sang-viewer --srgb-probe

# Chemin R2b — mobs legacy Goblin/Fox/Giant sur le même skinning GPU :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --gpu-skinning --instances 4 --headless-render out/skin-goblin-4.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/Fox.glb --gpu-skinning --instances 12 --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/giant.glb --check-skin

# Lineup mixte de preuve — 1 Cyborg + N Goblin + N Fox + N Giant, draws = 4 types :
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --instances 4 --headless-render out/lineup.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --instances 4 --run-ms 3000

# Chemin R3A — HDR deferred + PBR (scène Cyborg + sol + billboard émissif HDR) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --headless-render out/hdr.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-lights rim_moved --headless-render out/hdr-rim-moved.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-debug normal --headless-render out/hdr-normals.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-resize-demo --headless-render out/hdr-resize --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --hdr-pbr --instances 4 --run-ms 3000

# Chemin R4A — shadow map directionnelle + PCF 3×3 (combiné à --hdr-pbr) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --headless-render out/hdr-shadow.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --hdr-lights key_moved --headless-render out/hdr-shadow-moved.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --hdr-debug shadow-vis --headless-render out/hdr-shadow-vis.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-resize-demo --shadows --headless-render out/hdr-resize-shadow --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --run-ms 3000
# Chemin R4B — PCSS directionnel (mode explicite, PCF reste le défaut) + timestamps GPU :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-pcss --headless-render out/hdr-pcss.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-pcss --shadow-lab --shadow-lab-height 1.2 --headless-render out/hdr-lab.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --gpu-timings --run-ms 2500
# Fix boucle fenêtrée HDR — --clip câblé sur tous les chemins HDR, auto-test des touches :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --clip walk --headless-render out/hdr-walk.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-self-test-keys
# Sans --run-ms, la démo HDR fenêtrée tourne JUSQU'À Échap/fermeture (plus de sortie implicite à 5 s) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --clip run
```

Touches (chemin classique) : flèches = déplacer au sol, A/E = yaw, T = teinte,
N/P = clip suivant/précédent, Espace = pause, R = reset, F = follow caméra,
F12 = debug, Échap = quitter. Touches (**chemin `--hdr-pbr` fenêtré
uniquement**) : Échap/fermeture = quitter, Espace = pause/reprise, N/P = clip
suivant/précédent depuis `--clip` — les autres touches n'y sont **pas**
câblées. `env -u LD_LIBRARY_PATH` évite les bibliothèques embarquées de
Vibe incompatibles avec Hyprland.

Un **binaire de preview Linux x86-64** est également versionné dans
[`preview/sang-viewer`](preview/sang-viewer) pour la machine de build :

```sh
env -u LD_LIBRARY_PATH ./preview/sang-viewer \
  --model assets/models/goblin.glb --clip Idle
```

Son SHA-256, ses dépendances et sa limite de portabilité (RUNPATH wgpu-native)
sont documentés dans [`preview/README.md`](preview/README.md).

Règles de build sur cette machine :

- **toujours `--release`** : les builds/tests **dev** échouent avec l'erreur TLS
  Blood connue ;
- **toujours cibler `sang`** pour les tests : un test workspace non ciblé
  sélectionne des milliers de tests vendorés ;
- ne jamais modifier `.blood/pkgs`, ne jamais désactiver la sandbox FFI, ne
  jamais réactiver l'assembleur inline GNU.

## Utilisation par un jeu

Le package se consomme comme membre de workspace (éventuellement imbriqué,
ex. `jeu/vendor/sang`) : les manifests vendorés n'ont **pas** de `batches` à
chemins racine, les batches par défaut de Blood suffisent. Chaque fichier
`sang/*.blood` déclare explicitement `namespace sang`.

```blood
namespace mon_jeu

// Dans le package jeu, avec Dep { name: "sang" } :
fn game_loop(mut clock: FixedClock, now_ns: u64) -> FixedClock {
    let next = advance_fixed(mut clock, now_ns)
    for _ in 0..next.1.steps { game_tick() }   // simulation à pas fixe
    render()                                    // puis rendu
    next.0
}
```

API détaillée : [docs/API.md](docs/API.md). Skill Vibe pour les sessions de jeu :
[skills/sang/SKILL.md](skills/sang/SKILL.md).

## Limites

- Blood pré-alpha (voir ci-dessus) ; builds dev cassés sur cette machine (TLS).
- GLB legacy (`glb_load_model`) : pas de sparse accessors, CUBICSPLINE,
  `extensionsRequired`, buffers externes, multi-primitive, Draco/meshopt ou
  textures — refus explicites. Mesh 0 / skin 0 / primitive unique uniquement.
- GLB riggé multi-mesh (`glb_load_rigged_scene`) : skin 0 uniquement (skin ≠ 0
  refusé), pas de textures ni morph targets ; les transformations monde des
  nœuds mesh ne sont pas appliquées (comportement glTF correct pour du skinning).
- Renderer 2D historique (`glb_triangles*`, `View.tris`) : pas de depth buffer
  (painter sort), pas de clipping proche, flat shading avec conversion
  linear→sRGB — inchangé, reste le défaut.
- Passe 3D GPU R1 (`--gpu-3d` / `--depth-demo`) : depth Depth32Float natif et
  clipping near/far matériel prouvés (voir `docs/API.md`) ; limites de CE
  chemin forward : un renderer par processus, sortie opaque (pas de blending),
  pas de culling configuré, pas de textures (UV portés, TEXCOORD_0 non lu par
  le chargeur GLB), shading diffus + émissif + spéculaire approché — le PBR,
  le HDR offscreen et les ombres sont sur les chemins séparés R3A/R4A
  ci-dessous ; `gpu_detach()` requis avant la fermeture du host ;
  `blood_ui_adopt` désarme le hook pre-pass.
- Chemins R3A (`--hdr-pbr`) / R4A (`--shadows`) / R4B (`--shadow-pcss`,
  `--gpu-timings`) : voir les limites détaillées dans les puces de
  fonctionnalités ci-dessus et `docs/API.md` — en résumé : ambient diffus
  seulement, ACES seul, UV zéro, alpha hors scope, resize VP + inv_view_proj
  à re-soumettre ; R4A : 1 seule directionnelle caster, biais
  constant+normal-offset (pas slope-scale), PCF 3×3, hors map → éclairé,
  lineup sans ombres ; R4B : PCSS directionnel orthographique à **8
  échantillons disque fixes (qualité non configurable)**, softness = tan du
  demi-angle source, aucun blocker → 1.0 exact ; timestamps GPU = preuve de
  fonctionnement (readback après present qui **perturbe la cadence**, passes
  3D sans UI/present), pas une validation de performance ; le FPS wall est
  sensible à la charge CPU de la machine.
- Boucle fenêtrée `--hdr-pbr` : sans `--run-ms`, tourne jusqu'à Échap ou
  fermeture de la fenêtre (events pollés à chaque itération — fix « Application
  ne répond pas ») ; contrôles câblés = Échap/fermeture, Espace, N/P depuis
  `--clip` uniquement ; `--clip` résolu avec erreur explicite sur tous les
  chemins HDR ; validation du clavier OS réel à faire interactivement
  (`--hdr-self-test-keys` prouve la chaîne d'events de bout en bout, assertée
  dans `scripts/verify`).
- Skinning GPU R2/R2b (`--gpu-skinning`) : scènes riggées multi-primitives **et**
  `GlbModel` legacy mono-primitives (Goblin/Giant/Fox, matériau default
  explicite — pas de parité matériau) ; `gpu_begin_frame()`
  exigé à chaque frame sur ce chemin ; `doubleSided` par matériau = discard des
  backfaces simple-face (R1 ombrageait les backfaces) ; resize VP à re-soumettre
  par l'appelant ; budgets 64 modèles / 256 instances par modèle / 16384
  matrices de palette par frame ; sortie opaque (alpha hors scope) ; UV à zéro.
- PNG headless : deflate « stored » (non compressé) — fichiers volumineux.
- Souris : `poll_inputs_with` ne retourne pas `n` (limite vendor) ; le viewer
  réinitialise le buffer à `kind=0` avant chaque poll. Pour le `n` exact,
  utiliser `poll_window_mouse`.
- GPU/VRAM : mesures globales `nvidia-smi`, pas une attribution au processus.

## Licence

MIT — Copyright (c) 2026 96Ems. Voir [LICENSE](LICENSE). Les assets de
`assets/models/` ont leurs propres licences (voir `assets/models/README.md`) ;
les dépendances vendorées sont MIT (voir `vendor/LICENSE` et `vendor/NOTICE.md`).
