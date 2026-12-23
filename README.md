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
  l'attribut NORMAL est absent, skinning CPU 4 poids.

Le `main`, le CLI applicatif, la boucle de fenêtre et la colle d'état de jeu ne
sont **pas** dans la bibliothèque : ils restent dans le jeu.

## État

- Blood **pré-alpha** `0.0.19` : pas de déterminisme flottant inter-plateforme ni
  de promesse de production. **Ce workspace Linux est celui validé** sur cette
  machine (Wayland/Vulkan, wgpu-native 29.0.1.1 dans `~/.local/wgpu-native`).
- Gates verts : `blood check`, tests release du package `sang`, `blood lint sang`
  — voir `./scripts/verify`.
- Assets vérifiés par les tests : CesiumMan (3273 sommets, 4672 triangles, 19
  joints, 1 clip de 2 s), goblin (2738 sommets, 7 clips), giant (3158 sommets,
  7 clips), Fox (1728 sommets non indexés, 576 triangles, clips Survey/Walk/Run).

## Prérequis

- Linux x86-64, Clang, Vulkan, Wayland/XCB.
- Blood `0.0.19` dans `~/.blood`.
- wgpu-native `29.0.1.1` dans `~/.local/wgpu-native` (utilisé via
  `tools/wgpu-cc`, référencé par `scripts/blood` avec `BLOOD_CC`).

Les dépendances Blood (`vendor/`) sont montées comme membres locaux du workspace
(depuis le tag officiel `v0.0.19`, commit `2d107f1`) — voir `vendor/NOTICE.md`.
Le host Linux vendoré contient un patch de présentation (sélection mailbox /
immediate / FIFO) nécessaire sur cette machine.

## Commandes

Depuis la racine du workspace :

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
```

Touches : flèches = déplacer au sol, A/E = yaw, T = teinte, N/P = clip
suivant/précédent, Espace = pause, R = reset, F = follow caméra, F12 = debug,
Échap = quitter. `env -u LD_LIBRARY_PATH` évite les bibliothèques embarquées de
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
- GLB : pas de sparse accessors, CUBICSPLINE, `extensionsRequired`, buffers
  externes, **multi-primitive**, Draco/meshopt ou textures — refus explicites.
  Mesh 0 / skin 0 / primitive unique uniquement.
- Renderer : pas de depth buffer (painter sort), pas de clipping proche, pas de
  textures ni de PBR ; flat shading uniquement.
- GPU/VRAM : mesures globales `nvidia-smi`, pas une attribution au processus.

## Licence

MIT — Copyright (c) 2026 96Ems. Voir [LICENSE](LICENSE). Les assets de
`assets/models/` ont leurs propres licences (voir `assets/models/README.md`) ;
les dépendances vendorées sont MIT (voir `vendor/LICENSE` et `vendor/NOTICE.md`).
