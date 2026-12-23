---
name: sang
description: Utilise la bibliothèque de moteur de jeu SANG (package Blood `sang`, namespace `sang`) pour une session de jeu — horloge à pas fixe FixedClock/advance_fixed, tick 60 Hz, caméra isométrique orthographique Y-up avec base au sol (WASD/flèches cohérents) et follow, soumission de triangles multi-entités (ModelTransform : position/yaw/échelle/teinte), chargement GLB riggé avec liste et sélection de clips d'animation par index ou par nom, skinning CPU, debug/FPS. À charger quand le jeu dépend du package sang ou demande moteur/tick/caméra iso/GLB/animation dans ce projet.
---

# SANG — bibliothèque de moteur de jeu (Blood)

Package Blood `sang` (namespace `sang`, sans entry) : bibliothèque de moteur
pour un jeu. Le `main`, le CLI et la boucle de fenêtre restent dans le jeu.
Référence complète : `docs/API.md` du dépôt SANG. Blood est **pré-alpha** ;
utiliser **toujours `--release`** et **cibler le package** pour les tests.

## Initialisation et boucle (pas de chaîne de timers)

```blood
namespace mon_jeu

// Dépendance : Dep { name: "sang" } dans package.blood du jeu.

let clock = fixed_clock(std.sys.Clock.now(), 5u64)   // max_steps = rattrapage max

// À chaque frame :
let next = advance_fixed(mut clock, now_ns)
for _ in 0..next.1.steps { state = game_tick(mut state) }  // simulation 60 Hz
render(state)                                               // puis rendu
clock = next.0
```

- `advance_fixed(mut clock, now_ns) -> (FixedClock, FixedAdvance)` : `steps`
  ticks à exécuter (≤ `max_steps`), `dropped_ns` = temps de stall abandonné,
  reste `< FRAME_NS` conservé. `FRAME_NS = 16_666_667`.
- Horloge reculante (`now < last`) : aucun tick, pas de rafale.
- Pause/restart : `clock = fixed_reset(clock, now_ns)` (efface la dette).
- Simulation de base : `state = tick(mut state)`, `apply_input(mut state, .Left)`,
  `toggle_pause(mut state)`, `same_state(a, b)` (compare des bits).

## Caméra isométrique (sol XZ, Y = hauteur)

```blood
let cam = iso_camera(target, 12.0f32, 6.0f32)   // eye = target + normalize(1,1,1)*distance
let vp = ortho_view_projection(cam, width, height)
let p = project_point(vp, world_pos, width, height)   // réutilisable tel quel

// Entrées flèches/WASD cohérentes visuellement :
let move = ground_input_vector(cam, right_input, forward_input)  // Vec3 XZ normalisé
state.position = state.position.add(move.scale(speed * FIXED_DT))

// Suivre le joueur sans changer l'offset (angle/distance/zoom inchangés) :
cam = ortho_follow(cam, state.position)
```

- `half_height` = zoom (doubler = taille apparente divisée par deux).
- `ground_base(cam)` donne `right`/`forward` (XZ normalisés) ; iso classic :
  `right ≈ (1,0,-1)/√2`, `forward ≈ (-1,0,-1)/√2`.
- Caméra perspective toujours disponible : `default_camera()`,
  `view_projection(cam, w, h)`, `project_point(...)`.

## Charger un GLB et choisir un clip

```blood
let model = glb_load_model_file("assets/models/goblin.glb")?   // needs std.sys.Fs
let clips = glb_clips(model)          // Vec<GlbClipInfo { index, name, duration, channel_count }>
let n = glb_clip_count(model)

// Sélection par nom : nom complet exact d'abord, sinon suffixe unique après '|'.
let idle = glb_find_clip(model, "Idle")?        // matche "EnemyArmature|...|Idle"
// Erreurs explicites : NoSuchAnimation (absent), AmbiguousAnimationName (suffixe
// partagé → utiliser le nom complet), AnimationIndexOutOfRange (index).

// Pose + skinning CPU :
let pose = glb_pose_clip_named_at(model, "Idle", t)?   // ou glb_pose_clip_at(model, i, t)
let skinned = glb_skin(model, pose)?                   // GlbSkinned monde
// glb_pose_at(model, t) utilise le clip sélectionné ; glb_select_clip(move model, i)
// change la sélection. Clip sans nom (CesiumMan) : accès par index préservé.
```

- Primitives **non indexées** supportées : indices séquentiels générés
  (`info.indexed == false`, count multiple de 3 sinon `BadTriangleCount`) ;
  normales générées si `NORMAL` absent (`mesh.normals_generated`).
- Refus explicites : multi-primitive, modes ≠ TRIANGLES, sparse, CUBICSPLINE,
  extensions required, buffers externes. Mesh 0 / skin 0 / primitive unique.
- Inspection sans charger : `glb_info(file)`, `glb_clip_infos(file)`.
- Erreurs en message : `glb_error_message(err)` ou `load_model_result(path)`
  (`Result<GlbModel, str>`).

## Soumettre des triangles (mono/multi-entités)

```blood
let transform = ModelTransform {          // défauts : identité, teinte blanche
    position: state.position,
    yaw: state.yaw,
    scale: 1.0f32,
    tint: ui.Color { r: 1.0f32, g: 0.4f32, b: 0.4f32, a: 1.0f32 },
}
let tris = glb_triangles_ortho(skinned, cam, width, height, transform)
view.tris(tris.view_of())
```

- `glb_triangles(skinned, camera: Camera, w, h)` : wrapper perspective
  compatible (identité). `glb_triangles_transformed(...)` : perspective +
  instance. `glb_triangles_ortho(skinned, cam: OrthoCamera, w, h, transform)` :
  iso + instance. `glb_triangles_vp(...)` : view-projection quelconque.
- Pipeline : échelle → rotation Y → translation sur les positions ; normale de
  face recalculée (partie linéaire, jamais translatée) ; backface culling ;
  flat shading × teinte ; painter sort (pas de depth buffer).
- Après translation, le count de triangles peut varier de quelques unités
  (normales dégénérées en flottant) : ne pas forcer l'égalité entre instances.
- Cube de référence : `cube_mesh(yaw, pitch, camera, w, h)`.

## Debug / métriques

`DebugState` + `record_present(mut d, now_ns, submit_us, triangles)` (seuls les
presents acceptés comptent — jamais draw calls/ticks), `refresh_fps`,
`sample_process` (needs `std.sys.Fs`), `sample_gpu` (needs `std.sys.Process`,
`nvidia-smi`). `decimal_1(x10)` pour l'affichage.

## Viewer de démonstration (package `viewer/`, consommateur de la lib)

```sh
./scripts/blood build sang_viewer.main --release -o out/sang-viewer
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --list-clips
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --clip Idle
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/Fox.glb --clip Run --run-ms 3000
```

Fenêtre native iso, clips par nom (suffixe après `|`) ou index, `--list-clips`
sans fenêtre, `--run-ms` pour un test automatique (résumé presents/ticks).
Boucle explicite + `advance_fixed` + `scene.invalidate()` — **pas de chaîne de
timers**. Dans un package consommateur, qualifier les items `sang.xxx`.

Un binaire de preview est aussi fourni sur la machine de build :

```sh
env -u LD_LIBRARY_PATH ./preview/sang-viewer \
  --model assets/models/goblin.glb --clip Idle
```

Voir `preview/README.md` pour le SHA-256 et le RUNPATH wgpu-native ; sur une
autre machine, recompiler le viewer en release.

## Vérification (depuis le workspace SANG)

```sh
./scripts/blood check
./scripts/blood test --release sang     # ciblé, release — jamais dev (erreur TLS)
./scripts/blood lint sang
./scripts/verify                        # gate complet + assets /tmp vs copies
```

Contraintes : ne pas modifier `.blood/pkgs`, ne pas désactiver la sandbox FFI,
ne pas réactiver l'asm inline, ne pas éditer `vendor/` pour du changement
applicatif. Chaque fichier `sang/*.blood` déclare `namespace sang`.
