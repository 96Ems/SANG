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

## Scène riggée multi-mesh (Cyborg Bob : 97 primitives, 48 joints, 5 clips)

```blood
let scene = glb_load_rigged_scene_file("assets/models/cyborg-rig.glb")?
let clips = glb_rigged_scene_clips(scene)       // idle/walk/run/attack/death
let pose = glb_rigged_scene_pose_clip_named_at(scene, "idle", t)?
let skinned = glb_rigged_scene_skin(scene, pose)?
let tris = glb_rigged_scene_triangles_ortho(skinned, cam, w, h, transform, true)
view.tris(tris.view_of())
```

- Charge tous les nœuds `mesh`+`skin`, toutes primitives avec vrais
  JOINTS_0/WEIGHTS_0, skin 0 partagé (joints + IBMs), tous les clips.
- Matériaux glTF par primitive (baseColor, emissive, metallic/roughness,
  doubleSided) avec conversion **linear → sRGB** (lisibilité des couleurs
  sombres).
- Rendu headless PNG : `render_rigged_scene_png(scene, clip, t, w, h)`.

## Souris native et picking écran→XZ

```blood
// Dans la boucle : scanner les événements bruts (buffer réinitialisé à
// kind=0 avant chaque poll pour éviter le rejeu d'événements périmés).
state.mouse = mouse_handle_events(state.mouse, into, 32u64)

// Picking viseur : pixel écran → point monde sur le plan XZ (y=0).
let aim = pick_xz(cam, state.mouse.x, state.mouse.y, width, height)

// Direction de dash vers le curseur :
let dash = pick_dash_direction(cam, state.mouse.x, state.mouse.y, width, height, state.position)
```

- `mouse_handle_event(state, ev)` : traite un `HostEvent` brut (EV_MOVE=3,
  EV_DOWN=4, EV_UP=5 ; coords fixed-point ×16 (1/16 pt) dans `a`/`b` ; bouton dans
  `mods` bits 16..17 : 0=Left, 1=Right, 2=Middle — aligné sur
  `ui.engine.BUTTON_SHIFT`/`BUTTON_MASK`).
- Injection headless : `mouse_event_move(x, y, t_ns)`,
  `mouse_event_down(x, y, button, t_ns)`, `mouse_event_up(x, y, button, t_ns)`.
- `pick_ray_ortho(cam, sx, sy, w, h) -> (origin, dir)` : rayon monde (tous
  parallèles à la direction de vue pour l'ortho).
- `pick_xz(...) -> Option<Vec3>` : `None` si rayon parallèle au plan XZ ou
  intersection derrière.
- `poll_window_mouse(sh, wait_ms, ev, w, mouse, text) -> PollMouseResult`
  : préserve le `n` exact de `poll_window` (pour routage custom).
- **Câblage viewer** : `poll_inputs_with` ne retourne pas `n` (limite vendor
  non modifiable) ; le buffer est réinitialisé à `kind=0` avant chaque poll,
  puis scanné entièrement — les entrées vides sont ignorées.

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

## Decors statiques persistants (R9)

~~~blood
let data = sang.gpu_model_build_static(scene)?   // pur, joint_count=0
let id = sang.gpu_upload_static_model(data)
let _ = sang.gpu_submit_static_instance(id, sang.model_matrix(tr), tr.tint)
~~~

Un draw indexe instancie par modele, aucun sommet renvoye par frame, aucune palette (bytes_frame = 128 + N*96). Voir docs/API.md.

## Passe 3D GPU (lot R1) — depth natif + clipping near matériel

Alternative au chemin 2D ci-dessus pour les jeux qui veulent un vrai depth
buffer. Le renderer C (`sang/gpu_renderer.c`) s'attache au host ui via le hook
générique `blood_linux_pre_next` : la passe 3D s'encode **avant** le HUD sur le
même device/queue/target (la passe UI fait `loadOp Load`), sans readback CPU ni
upload d'image par frame. Le PNG headless passe par cette même passe GPU.

```blood
// À la racine du jeu : provide { sang.GpuHost } (comme ui.WindowHost).
// Après l'ouverture du host, avant sh.close() (defers LIFO : detach d'abord) :
let ok = sang.gpu_attach(ui.Window.host_handle(sh))
defer sang.gpu_detach()

// À chaque frame, AVANT le present ui :
sang.gpu_begin_frame()
sang.gpu_set_camera_ortho(cam, width, height)      // ou gpu_set_camera (perspective)
let _ = sang.gpu_submit_rigged_scene(skinned, transform)   // skinning CPU existant
let _ = sh.present(mut scene, kind, active)        // la passe 3D se déclenche ici
```

- `GpuVertex` `@repr(C)` : `{ position: Vec3, normal: Vec3, uv: Vec2, material_index: u32 }`
  (36 octets). `GpuMaterial` `@repr(C)` : `{ base_color: Vec4, emissive: Vec4,
  metallic, roughness, pad0, pad1 }` (48 octets, couleurs **linéaires**).
- `gpu_submit_mesh(verts, indices, material_index)` : indices **locaux** au mesh
  (rebasés auto) ; `sang.GPU_KEEP_MATERIAL` conserve l'index de chaque vertex.
- `gpu_set_materials([GpuMaterial])` ; index hors table borné côté shader.
- Uniformes : `gpu_set_view_proj(math.Mat4)` (column-major), `gpu_set_eye`,
  `gpu_set_light_dir`, `gpu_set_clear_color(r,g,b,a)` (linéaire), `gpu_set_ambient`.
- `gpu_frame_stats()` : compteurs (dont `frames_rendered`, `gpu_ready`) ;
  `gpu_last_error()` : 0/1/2/4/5.
- Côté UI sur ce chemin : le fond root doit être **transparent** (sinon il
  recouvre la 3D) — le viewer le fait sous `--gpu-3d` ; le HUD se compose
  au-dessus normalement.
- Référence géométrique CPU du clipping : `sang.clip_triangle_near_far(a, b, c)`
  (espace clip « zo » `0 <= z <= w`), `sang.clip_to_screen(v, w, h)`.
- **Limites R1** : un renderer par processus ; sortie opaque ; pas de culling
  configuré ; pas de textures hors opt-in R6 (`--textures`) ; shading diffus + émissif +
  spéculaire approché — pas encore PBR complet / ombres / glow / HDR ;
  `gpu_detach()` avant close ; `blood_ui_adopt` désarme le hook.
- Preuves : `viewer --depth-demo [--flip-order] [--demo-hud] --headless-render
  out.png` (sondes de pixels sur stdout ; `scripts/verify` les asserting).

- **Capture hors écran R10** : `sang.gpu_offscreen_capture(w, h) -> Option<Vec<u8>>` rend la frame stagée (même chemin HDR que le pre-pass) dans une texture temporaire au format host et retourne `w*h*4` octets RGBA8 sRGB straight-alpha. Synchrone, uniquement pour portraits/aperçus mis en cache (jamais par frame) ; device requis (un present depuis `gpu_attach`), `frames_rendered` inchangé, échec `.None` (code 20) sinon. Côté UI : `ui.Window.upload_image` / `replace_image` + `View.image`.

## Skinning GPU + instancing (lot R2) — pour les vagues d'instances

Quand le skinning CPU devient le goulot (beaucoup de mobs animés) : les
primitives d'une scène riggée multi-primitives sont **fusionnées une fois**
(`gpu_model_build` pur + `gpu_upload_model`) en vertex/index buffers avec index
matériau par vertex ; à chaque frame seules les **instances** (modèle, teinte,
`palette_base`) et les **palettes de joints** sont re-uploadées, et **UN draw
indexé instancié par type de modèle** dessine toutes les instances. Le vertex
shader skinne (4 influences, même sémantique que `glb_rigged_scene_skin` :
poids ≤ 0 ignorés, division par `wsum`, repli pose de bind si `wsum <= 1e-6`)
puis applique le model transform. Vertex pulling en storage (layout WGSL
96 octets à padding explicite — jamais de `array<vec3>` en storage).

```blood
// Une fois, au chargement :
let data = sang.gpu_model_build(scene)?        // pur, testable sans GPU
let model_id = sang.gpu_upload_model(data)     // id générationnel (ancien id refusé après free+réupload)
defer sang.gpu_free_model(model_id)           // AVANT gpu_detach()

// À chaque frame (gpu_begin_frame EXIGÉ sur ce chemin — la passe ne consomme
// pas les instances R2, contrairement à R1) :
sang.gpu_begin_frame()
sang.gpu_set_camera_ortho(cam, width, height)
for i in 0..n {
    let pose = sang.glb_rigged_scene_pose_clip_at(scene, clip, t_i)?  // t_i propre à l'instance
    let tr = sang.ModelTransform { position: ..., yaw: ..., tint: ... }
    let _ = sang.gpu_submit_instance(model_id, sang.model_matrix(tr), tr.tint, pose.joint_palette.view_of())
}
let _ = sh.present(mut scene, kind, active)
let st = sang.gpu_draw_stats()                 // draws == 1 par type de modèle
```

- `bytes_frame` = 128 (VP, ssi un draw a lieu) + N×96 (instances) + N×J×64
  (palettes) sur une frame 100 % R2 — **aucun** octet R1 ni sommet re-uploadé ;
  `bytes_static` = upload unique, constant entre frames.
- `doubleSided` par matériau dans le draw unique : `cullMode None` + discard
  des backfaces simple-face + flip de normale (diffère de R1 qui ombrageait
  les backfaces). Sortie opaque (alpha hors scope).
- Preuves : `viewer --gpu-skinning --instances N [--headless-render out.png]`
  (compteurs assertés), `--check-skin` (équivalence GPU vs CPU par readback
  compute, max |Δ| mesuré ~2e-7, tol 1e-4 ; cas poids nuls bit-exact),
  `--srgb-probe` (0.5 linéaire → 188 sur R1 et R2) ; `scripts/verify` les
  asserting, y compris un run natif au-delà du plafond TriInst (65536 tris).
- **Limites R2** : resize VP à re-soumettre par l'appelant ; pas de textures
  hors opt-in R6 (`--textures`, qui packe les UV réels) ; budgets 64 modèles / 256 instances / 16384 matrices de
  palette ; pas encore PBR complet / ombres / glow / HDR.

### Mobs legacy mono-primitives (lot R2b) — Goblin / Giant / Fox

Les `GlbModel` legacy mono-primitive passent par le **même** chemin GPU R2 :
`gpu_model_build_legacy(model)?` (pur, helpers partagés avec
`gpu_model_build`, indices dans l'ordre rebasés à zéro, `joint_count =
skin_joints.len()`) puis `gpu_upload_model`, et à chaque frame
`gpu_submit_instance(model_id, model_matrix(tr), tint, pose.joint_palette.view_of())`
avec `pose = glb_pose_clip_at(model, clip, t)?` — référence CPU `glb_skin`.
Fox non indexé à la source : indices séquentiels + normales générées du
loader préservés. Matériau = `gpu_legacy_default_material()` (bleu-gris
0.55/0.68/0.78, simple-face) — **défaut explicite, aucune parité matériau
prétendue** (`GlbMeshData` ne porte pas de matériau glTF ; parsing matériaux
legacy = lot PBR ; variante `gpu_model_build_legacy_with` pour plus tard).
Preuves : `--gpu-skinning` fonctionne avec `--model goblin.glb|Fox.glb|giant.glb`,
`--check-skin` legacy (équivalence vs `glb_skin`, max |Δp| ≤ 1.5e-5 mesuré,
tol 1e-4), `--lineup-demo --instances N` (1 Cyborg + N×3 mobs, **draws = 4
types**, tailles normalisées par hauteur car les assets n'ont pas la même
unité — Fox ~75 unités de haut) ; `scripts/verify` asserting tout, asset
manquant = échec explicite. Limites : UV zéro, alpha hors scope, resize VP
appelant ; matériau glTF parsé depuis R3A (repli défaut si atlas non samplée) ;
hors `--textures` UV zéro, avec `--textures` atlas réellement échantillonné via
`gpu_model_build_legacy_textured`.

## HDR deferred + PBR direct (lot R3A) — `--hdr-pbr`

Quand il faut de la lumière PBR cohérente (key/rim/fill, matériaux
métal/roughness distincts, émissif HDR) sans changer les chemins R1/R2 :
activer `sang.gpu_hdr_set_enabled(true)` puis, par frame, soumettre VP +
`math.Mat4.try_inverse(vp)` via `gpu_hdr_set_inv_view_proj`, les lumières via
`gpu_hdr_set_lights` (constructeurs `gpu_light_directional/point/spot`),
`l'ambiant` (`gpu_hdr_set_ambient`), l'exposition (`gpu_hdr_set_exposure`) et
les near/far caméra (`gpu_hdr_set_clip_planes`, pour les vues debug depth).
La passe 3D enchaîne alors **3 passes** : geometry → G-buffer offscreen SANG
(GB0 normale+roughness, GB1 baseColor+metallic, GB2 émissif HDR+flags, tous
RGBA16Float fallback RGBA32Float, + Depth32Float), lighting deferred →
`hdr_color` RGBA16Float (**linéaire HDR, émissif > 1, sans tonemap**),
composite → target host (exposition + ACES, linéaire vers la vue sRGB). Le
HUD/ui compose après, inchangé. `gpu_hdr_debug_read_hdr_color(x, y)` relit un
texel pré-tonemap **après le present** (preuve HDR > 1, décodage half) ;
`gpu_hdr_info()` expose ready/format/dimensions/recreations/hdr_color_ready.
Vues debug `gpu_hdr_set_debug_view` : FINAL/NORMAL/ALBEDO/DEPTH/EMISSIVE/
METALLIC/ROUGHNESS (**bypass tonemap**) + DEPTH_ORTHO (7) — depth perspective
(3) vs ortho (7) = **choix explicite de l'appelant** selon sa projection,
jamais déduit. sRGB : 0.5→188 sur les chemins forward ; HDR final =
sRGB(ACES(0.5)) ≈ **206**. Preuves dans `scripts/verify` : référence Python
indépendante comparée aux pixels GPU (écart max 1/255), bracket d'exposition,
resize avec readback <32 texels. Limites : pas de bloom/area lights/GI,
ambient diffus seulement, ACES seul, UV zéro, alpha hors scope, resize
VP + inv_view_proj à re-soumettre par l'appelant. Les ombres directionnelles
ont été ajoutées par R4A (section suivante).

## Shadow map directionnelle + PCF 3×3 (lot R4A) — `--hdr-pbr --shadows`

Quand il faut une ombre portée au sol qui suit l'animation sans changer les
chemins existants : avec `--hdr-pbr`, activer `sang.gpu_shadow_set_enabled(true)`
puis, par frame, `gpu_shadow_set_caster(i)` (index d'une **directionnelle** de
la table `GpuLight`), `gpu_shadow_set_light_vp(gpu_shadow_light_vp(target,
dir, distance, half_extents, near, far))` (pure, testée vs Python), et
`gpu_shadow_set_params(bias, normal_offset, near, far)` (défauts mesurés
**0.002 / 0.02** — sweep dans `scripts/verify` : offset 0 → acné sur 100 % du
sol éclairé, biais 0.05 → contact détaché/peter-panning). La passe depth-only
Depth32Float (taille `gpu_shadow_set_size`, bornée [256,4096], défaut 1024)
est encodée **avant** le G-buffer avec les **vrais VS R1/R2** (l'ombre suit
le skinning) et des **uniformes séparés** (jamais d'écrasement du VP caméra
entre passes du même encoder). Le deferred multiplie **uniquement** la
contribution directe du caster par la visibility **PCF 3×3** ; chaque tap
hors [0,1] et tout `z_ref` hors [0,1] après biais → **éclairé** (jamais de
clamp-to-edge, pas de NaN). `gpu_shadow_stats()` expose draws/indices
**séparés** de la passe couleur, size, recreations, ready, error. **Fail-closed
explicite** : ombres demandées + caster absent/invalide ou création échouée →
`gpu_last_error() == GPU_ERR_SHADOW (10)` + clear + sortie viewer code non nul
— jamais de rendu silencieux sans ombre. La map n'est **pas recréée au resize
écran** (recreations stable), seulement sur changement de config. Bytes_frame
**+240** quand la passe tourne (128 frame + 112 params depuis R4B — `params3`
PCSS ; +224 en R4A). Vues debug
`--hdr-debug shadow-map` (8) / `shadow-vis` (9). Sans `--shadows`, R3A reste
**byte-à-byte identique** (SHA-256 asserté dans `scripts/verify`). Limites :
1 seule directionnelle caster, biais constant+normal-offset (pas slope-scale),
PCF 3×3 (pas PCSS/contact shadows — R4B), hors map → éclairé, lineup sans
ombres, pas de timestamps GPU.

## PCSS directionnel + timestamps GPU (lot R4B) — flags explicites

**PCSS** (`--shadow-pcss`, avec `--hdr-pbr --shadows`) : le PCF 3×3 R4A reste
le défaut ; PCSS est un mode explicite `gpu_shadow_set_mode(GPU_SHADOW_MODE_PCSS)`
+ `gpu_shadow_set_pcss(softness, monde_par_texel, max_radius)` re-soumis par
frame. Pour une directionnelle **orthographique**, la pénombre ∝ distance
monde receiver→blocker × `softness` (tan du demi-angle source, 0.01 ≈ 0.573°)
/ `monde_par_texel` (= 2·extents/size, recalculé à chaque frame) — **jamais**
la formule perspective `/zb`. Blocker search grille 4×4 → profondeur moyenne
→ rayon `clamp(Δd·softness/monde_par_texel, 1, max)` → filtre à rayon
variable sur **8 échantillons disque FIXES (qualité non configurable)**.
Contact = net, blocker lointain = doux. Conservés : biais/normal-offset R4A,
taps hors map → éclairé, z hors [0,1] → 1.0, aucun blocker → 1.0 exact. Le
WGSL dispatche PCSS par early-return — le code PCF est textuellement
inchangé (hashes R4A assertés byte-à-byte dans `scripts/verify`). Maths
pures `gpu_shadow_pcss_*` testées vs Python f64 indépendant ; lab GPU
`--shadow-lab [--shadow-lab-height f]` (transition PCF=1 vs PCSS=6 sondes à
h=1.2, contact 0 à h=0.15). `SangGpuShadow` = 112 o (params3 offset 96) ;
`gpu_shadow_debug_read` = 31 mots.

**Timestamps GPU** (`--gpu-timings`, avec `--hdr-pbr` fenêtré) :
`gpu_timing_set_enabled(true)` puis, après present et à la demande,
`gpu_timing_read()` + `gpu_timing_pass_ns()` (shadow/gbuffer/lighting/
composite/total en ns) ; `gpu_timing_info()` (supported/ready/period_ns).
5 writes QuerySet + resolve **dans le même encoder** du pre_pass ; features
`TimestampQuery`+`TimestampQueryInsideEncoders` activées par le host
**uniquement si l'adapter les supporte** (vendor conditionnel, NOTICE.md).
Readback sur la **dernière frame résolue**, ticks validés en ordre **avant**
usage (jamais de sous-flux u64 ; `gpu_timing_durations_ns` pure avec garde,
testée) ; period≤0 ⇒ non supporté ; demandé mais non supporté ⇒
`GPU_ERR_TIMING (11)` + viewer exit non nul. **Le readback synchrone
perturve la cadence** (documenté) : les ns mesurent les passes 3D, sans UI
ni present — preuve de fonctionnement, pas une validation de performance.

## Touches de la boucle HDR fenêtrée — `hdr_loop.blood`

`run_hdr_window` (--hdr-pbr fenêtré) : **run_ms=0 = boucle jusqu'à
Échap/fermeture** (plus de budget implicite de 5 s — fix « Application ne
répond pas »), events **pollés à chaque itération** (`ui.Window.poll`), clip
animé par `fixed_clock`/`advance_fixed`. Contrôles **câblés dans ce chemin
uniquement** : Échap/fermeture (sortie 0), Espace (pause/reprise sans dette
via `fixed_reset`), N/P (clip ±1 wrap **depuis --clip**) ; flèches/A/E/T/R/
F/F12 **non** câblées ici. Transitions pures et testées :
`sang.hdr_loop_keys_initial(clip)` / `hdr_loop_apply_key(st, clip_count,
code)` / `hdr_loop_request_quit(st)` (struct `HdrLoopKeys` Copy ; codes
unifiés par l'appelant : EV_KEY `a` pour les touches nommées, **EV_TEXT `b`
pour les lettres** — sous Linux 'n'/'p' n'arrivent pas en EV_KEY).
`--clip` est résolu sur **tous** les chemins HDR (fenêtré/headless/resize,
erreur explicite si invalide) ; `--hdr-self-test-keys` prouve la chaîne
post_event→poll→scanner de bout en bout (asserté dans `scripts/verify`).

## Textures / UV baseColor (lot R6) — `--textures`

Opt-in désactivé par défaut : échantillonne les `baseColorTexture` GLB embarquées
(PNG/JPEG décodés réellement par `gpu_textures.c` via libpng/libjpeg-turbo, mipmaps
complètes en espace linéaire, `RGBA8UnormSrgb`) avec les UV réels `TEXCOORD_0`.

```blood
// À la racine du jeu (hors viewer) : provide { sang.GpuHost }.
sang.gpu_set_textures_enabled(true)                 // défaut false : R1..R5 inchangés
let tex_id = sang.gpu_upload_texture(bytes, sang.GPU_TEX_FMT_PNG, sampler) // ou fmt JPEG
// chargement strict des UV/textures (sinon loaders historiques pré-R6) :
let scene = sang.glb_load_rigged_scene_file_textured(path)?
let data = sang.gpu_model_build_textured(scene)?    // ou gpu_model_build_legacy_textured(model)
let bound = sang.gpu_model_bind_textures(data, tex_ids)?  // slots NONE si sans texture
let model_id = sang.gpu_upload_model(bound)
```

- Chemins couverts : forward R1/R2 (R1 via `gpu_set_material_textures`), G-buffer
  HDR deferred R3A ; la shadow pass n'échantillonne pas la baseColor. Les scènes
  statiques (R1 historique) ne sont pas texturées.
- `GlbMaterial` porte `base_color_texture` (`GLB_TEXTURE_NONE` si absente) et
  `base_color_texcoord` (set 0 seul) ; champs `uvs` (2 f32/sommet, vides si
  absents) sur `GlbMeshData`, `GlbSkinned`, primitives et scènes.
- Builds historiques = pré-R6 exact (UV zéro, aucun refus) ; builds texturés
  packent les UV réels et échouent `.MissingTexcoord` (43) si une texture exige
  des UV absents. Erreurs 43..50 (image externe, mime, bufferView, texCoord ≠ 0,
  sampler, > 8 slots/modèle, alphaMode MASK/BLEND).
- Limites honnêtes : **baseColor seulement** (autres maps PBR refusées) ; alpha
  MASK/BLEND refusés `.UnsupportedAlphaMode` **avec** baseColorTexture, mais le
  chemin facteur-seul **sans** baseColorTexture reste historique (alpha ignoré,
  pas de refus/blending) ; LOD explicite approché via dpdx/dy ; 8 slots/modèle,
  64 textures vivantes, dimensions ≤ 4096, 64 MiB max au niveau 0.
- `bytes_static` inclut, avec `--textures`, les mipmaps + bind groups texturés +
  fallback blanc 1×1 (`viewer/tex_load.blood::tex_static_bytes`) ; sémantique
  **cumulative** depuis le reset : il augmente aussi après un toggle OFF→ON, la
  formule ne vaut que pour le flux initial.
- Preuves : `--textures`, `--textures-late`, `--textures-toggle`,
  `--textures-r1-demo`, `scripts/verify-r6-textures` (A/B SHA-256 + pixels) ;
  tests `glb_texture_tests.blood` et `gpu_tex_tests.blood`. Build : libpng,
  libjpeg-turbo et zlib requis à l'édition de liens même textures OFF.

## Terrain procédural déterministe — `procgen.blood`

Mixer terrain + assets 3D sans dépendance externe (pur, sans service) :

```blood
let cfg = sang.ProcTerrainConfig {
    size: 200.0f32, cells: 96u64, seed: 42u64,
    flat_radius: 18.0f32, blend: 24.0f32, height: 14.0f32,
}
let y = sang.proc_terrain_height(cfg, x, z)   // exactement base_y dans flat_radius
let scene = sang.proc_terrain_scene(cfg)?      // GlbStaticScene heightfield indexé
let (lo, hi) = sang.glb_scene_bounds(scene)?
// soumission : sang.gpu_submit_static_scene(scene, transform) ou gpu_submit_mesh
```

- Bruit : `proc_hash_u64/u32`, `proc_value_noise2`, `proc_fbm2` ([-1,1],
  octaves borné 1..=8). Même `cfg`/coordonnées => mêmes bits f32.
- Hauteur bornée `[base_y, base_y + height]`, plate à `base_y` dans
  `r <= flat_radius`, transition lisse sur `blend`, ceinture de collines vers
  le bord. `cells <= PROC_TERRAIN_MAX_CELLS (160)` (défaut 96 ≈ 18,4k tris ;
  `cells = 1` => 2 tris). Matériau `proc_terrain` clair, simple face,
  roughness 0.92 ; pas de texture.
- Erreurs typées `ProcGenError` via `proc_terrain_scene(cfg)?` /
  `proc_terrain_validate`.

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
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --list-clips
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --headless-render out/idle.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --pick-debug 480 300
# R4A — ombres directionnelles (combiné à --hdr-pbr) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --headless-render out/hdr-shadow.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --hdr-debug shadow-vis --headless-render out/hdr-shadow-vis.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --run-ms 3000
# R4B — PCSS + timestamps GPU (flags explicites) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-pcss --headless-render out/hdr-pcss.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --gpu-timings --run-ms 2500
# Fix boucle HDR — --clip câblé, auto-test touches, sans --run-ms = jusqu'à Échap :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --clip walk --headless-render out/hdr-walk.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-self-test-keys
```

Fenêtre native iso, clips par nom (suffixe après `|`) ou index, `--list-clips`
sans fenêtre, `--run-ms` pour un test automatique (résumé presents/ticks) —
**sans `--run-ms`, la boucle `--hdr-pbr` fenêtrée tourne jusqu'à Échap ou
fermeture de la fenêtre** (fix « Application ne répond pas » : events pollés à
chaque itération, contrôles câblés = Échap/Espace/N-P uniquement, voir
`hdr_loop.blood` ci-dessus),
`--headless-render <png>` pour un rendu PNG sans fenêtre, `--pick-debug <x> <y>`
pour afficher curseur/rayon/point XZ/direction de dash. Détection automatique :
statique (pas de skin/anim), riggé legacy (1 mesh), riggé multi-mesh
(`mesh_count > 1`).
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

## Collisions 2D XZ déterministes — `collision.blood`

Module pur CPU (aucun GPU/UI/service) pour le monde statique, les entités en
cercle et les projectiles balayés, en XZ (Y-up) :

```blood
let world = sang.collision_world_new(4.0f32) // grille dense 128×128 centrée
sang.world_set_bounds(mut world, sang.collision_aabb(-100.0f32, -100.0f32, 100.0f32, 100.0f32))
let wall = sang.add_box(mut world, sang.collision_aabb(10.0f32, -4.0f32, 20.0f32, 4.0f32))
let rock = sang.add_circle(mut world, sang.collision_circle(-6.0f32, 8.0f32, 1.5f32))

let moved = sang.move_circle(world, 0.0f32, 0.0f32, 4.0f32, 1.0f32, 0.5f32)
// moved.0/1 = position finale (glissement + clamp), moved.2 = contact bool

let shot = sang.sweep_circle(world, 0.0f32, 0.0f32, 30.0f32, 0.0f32, 0.25f32)
match shot {
    .Some(h) => { /* h.t dans [0,1], h.index, h.is_box, h.normal_x/z */ },
    .None => (),
}
let near = sang.query_circle(world, 0.0f32, 0.0f32, 6.0f32) // indices triés uniques
```

- Types Copy : `CollisionCircle { x, z, radius }`,
  `CollisionAabb { min_x, min_z, max_x, max_z }`,
  `CollisionHit { t, index, is_box, normal_x, normal_z }`,
  `CollisionShape { Circle, Box }` ; `CollisionWorld` (non Copy) stocke les
  colliders à index stable et une grille dense bornée déterministe (Vec/listes
  chaînées, sans HashMap).
- Tests purs : `circles_overlap`, `circle_aabb_overlap`, `aabb_overlap`,
  containment (`circle_contains_*`, `aabb_contains_*`),
  `closest_point_aabb`, `circle_circle_normal`, `circle_aabb_normal`.
- Sweeps/rayons : `sweep_circle_circle`, `sweep_circle_aabb`,
  `sweep_circle`/`sweep_circle_world` (anti-tunneling, premier t dans
  [0,1], tie-break index puis cercle/boîte), `ray_circle`, `ray_aabb`,
  `segment_aabb`, `raycast`.
- Résolution : `resolve_circle_circle`, `resolve_circle_aabb`,
  `resolve_circle_world`, `clamp_circle_to_aabb`, `move_circle` (sweeps
  continus + glissement, borné à 8 itérations, dépénétration initiale).
- Limites : XZ pur (pas de pente Y ni de boîte tournée), grille par défaut
  128×128 cellules centrée (max 256×256 par côté, `collision_world_new_bounds`
  pour une autre origine/étendue), `cell_size <= 0` => 1.0, boîte inversée
  normalisée, rayon <= 0 => 0, coordonnées hors grille ramenées aux cellules
  de bord. Détails/signatures exactes dans `docs/API.md`.


## Éclairage R7 — `gpu_env.blood` (désactivé par défaut)

Chemin HDR deferred uniquement (`--hdr-pbr`) ; pipelines séparés quand actifs.

```blood
// Environnement analytique (IBL procédural sans cubemap) + néon
sang.gpu_env_set_enabled(true)
sang.gpu_env_set_colors(
    math.Vec3.new(0.05f32, 0.09f32, 0.22f32),   // ciel
    math.Vec3.new(0.26f32, 0.12f32, 0.36f32),   // horizon
    math.Vec3.new(0.02f32, 0.025f32, 0.04f32),  // sol
    2.2f32)                                      // intensité
sang.gpu_env_set_neon_enabled(true)
sang.gpu_env_set_neon(math.Vec3.new(1.0f32, 0.2f32, 0.75f32), math.Vec2.new(0.7f32, 0.7f32), 4.0f32, 6.0f32)
// Vue ortho : direction constante explicite + brouillard distance horizontale focus
sang.gpu_env_set_view_directional(true)
sang.gpu_env_set_view_dir(cam.eye.sub(cam.target).normalize_or_zero())
sang.gpu_env_set_fog_enabled(true)
sang.gpu_env_set_fog_color(math.Vec3.new(0.06f32, 0.08f32, 0.18f32), 0.22f32)
sang.gpu_env_set_fog_span(2.0f32, 14.0f32)
sang.gpu_env_set_fog_height(0.0f32, 3.0f32)
sang.gpu_env_set_fog_focus(joueur)
sang.gpu_env_set_fog_ortho(true)
// Détail procédural fin (R1 statique, 1 octave value, sans normale) + flaques
// rares/larges/douces (0.82+0.36×noise, roughness ×0.25 ; seuil
// mix(0.80,0.34,w), force 0.40→1, roughness 0.16, albedo ×0.38 ; néon diffus ×0.03)
sang.gpu_env_set_detail_enabled(true)
sang.gpu_env_set_detail(0.55f32, 0.45f32, 0.35f32, 3.0f32) // albedo, roughness, normale, échelle
sang.gpu_env_set_wet_enabled(true)
sang.gpu_env_set_wetness(0.40f32)
```

API : `gpu_env_set_enabled/neon_enabled/detail_enabled/wet_enabled/fog_enabled/view_directional`,
`gpu_env_set_colors/neon/view_dir/detail/wetness/fog_color/fog_span/fog_height/fog_focus/fog_ortho`,
`gpu_env_info() -> GpuEnvInfo`, `gpu_env_debug_read() -> Vec<u64>` (52 mots).
Setters validés (non fini/négatif/hors bornes ignoré, jamais de troncature) ;
uniforme `SangGpuEnv` 208 o (`GPU_ERR_ENV = 16`). Maths pures miroir :
`gpu_env_radiance/irradiance/brdf_approx/fog_factor/...`. Détail appliqué dans
le G-buffer R1 uniquement (jamais R2 skinné). Limites : IBL analytique, flou
spéculaire heuristique, pas de chemin forward.

## Post-process R8 — `gpu_post.blood`, `gpu_bloom.blood` (désactivé par défaut)

```blood
// SSAO (ambiant/IBL seulement), projection explicite
sang.gpu_post_set_ssao_enabled(true)
sang.gpu_post_set_ssao(0.8f32, 1.5f32, 0.015f32) // rayon monde, intensité, biais
sang.gpu_post_set_ssao_ortho(true)                // explicite (sinon perspective)
// FXAA après tonemap, avant UI
sang.gpu_post_set_fxaa_enabled(true)
sang.gpu_post_set_fxaa(0.05f32, 0.25f32)
// Étalonnage + dithering anti-banding
sang.gpu_post_set_grade_enabled(true)
sang.gpu_post_set_grade(1.12f32, 1.25f32, 0.35f32) // contraste, saturation, vignette
sang.gpu_post_set_grade_tints(math.Vec3.new(0.0f32, 0.01f32, 0.04f32), math.Vec3.new(0.04f32, 0.0f32, 0.03f32))
sang.gpu_post_set_dither_enabled(true)
sang.gpu_post_set_dither(1.0f32)
// Bloom qualité pyramide 5 niveaux (compatibilité R5 : CLASSIC par défaut)
sang.gpu_bloom_set_enabled(true)
sang.gpu_bloom_set_params(1.0f32, 0.5f32, 1.0f32)   // threshold, knee, intensity
sang.gpu_bloom_set_quality(sang.BLOOM_QUALITY_PYRAMID)
sang.gpu_bloom_set_pyramid_radius(1.0f32)
```

**Ordre par frame** : `gpu_begin_frame`, caméra (`gpu_set_camera_ortho`),
`gpu_hdr_set_inv_view_proj`, `gpu_hdr_set_clip_planes(near, far)`,
`gpu_env_set_view_directional/ortho`, `gpu_post_set_ssao_ortho`, soumettre,
present. (SSAO exige `inv_view_proj` + near/far à jour.)
API : `gpu_post_set_ssao_enabled/ssao/ssao_ortho/fxaa_enabled/fxaa/grade_enabled/grade/grade_tints/dither_enabled/dither`,
`gpu_post_info() -> GpuPostInfo`, `gpu_post_debug_read() -> Vec<u64>` (20 mots) ;
`gpu_bloom_set_quality(0|1)`, `gpu_bloom_set_pyramid_radius([0.25,4])`,
`GpuBloomInfo.quality/pyramid_radius` ; erreur `GPU_ERR_POST = 17`.
SSAO demi-résolution 8 échantillons spirale + bruit, flou bilatéral croix 5
taps ; AO uniquement sur ambiant/IBL (jamais lumières directes/émissif).
Bloom pyramide : 5 niveaux, downsample 13 taps, upsample tent 3×3 (4 taps
bilinéaires exacts à rayon 1), sampler linéaire sur RGBA16Float. FXAA 5+4
taps luma sqrt. Limites : SSAO 8 éch. fixes, fallback RGBA32Float nearest,
pas de LUT 3D, chemin HDR deferred seulement. Mesures 1920×1080 GTX 960 :
surcoût tout activé +1.78 ms en perspective (sous 2 ms), +2.28 ms en ortho
plein écran. Preuves/reglages : `scripts/verify-r7r8`, `out/r7r8/`, détails
dans `docs/API.md` sections R7/R8.

---

## R9 — effets transparents, découpe d'occlusion, silhouette (`sang::gpu_fx`)

Passe FX dans `hdr_color` **après lighting, avant bloom/tonemap** ; **opt-in** :
aucun appel `gpu_fx_*` = aucune ressource/passe/draw, image bit-identique
(SHA-256 R3A inchangé). Exige le chemin HDR deferred (sinon `GPU_ERR_FX=18`).
Erreurs : `GPU_ERR_FX=18`, `GPU_ERR_FX_CAPACITY=19` (budget rejeté en bloc
+ `overflow++`), `GPU_ERR_BAD_ARG=2`. Budgets **par mode** add/prémult : 4096 sprites,
4096 points/segments de ruban, 1024 décalques ; masque découpe 1024 matériaux.

**API** (toutes `needs { GpuHost }`) :
- `gpu_fx_submit_sprites(sprites: [FxSprite], additive: bool) -> bool`
- `gpu_fx_submit_ribbon(points: [FxRibbonPoint], color: Vec3, additive: bool) -> bool` (≥2 points)
- `gpu_fx_submit_decals(decals: [FxDecal], additive: bool) -> bool`
- `gpu_fx_set_camera(view_dir: Vec3, near_plane: f32, far_plane: f32)`
- `gpu_fx_set_orthographic(on: bool)`, `gpu_fx_set_soft_distance(d: f32)`, `gpu_fx_set_decal_offset(y: f32)`
- `gpu_fx_set_cutout_enabled(on: bool)`, `gpu_fx_set_cutout(focus: Vec3, radius_px: f32, softness_px: f32)`, `gpu_fx_set_cutout_material(index: u64, on: bool) -> bool`
- `gpu_fx_set_silhouette_enabled(on: bool)`, `gpu_fx_set_silhouette(center: Vec3, half_width: f32, half_height: f32, color: Vec3, alpha: f32)`
- `gpu_fx_info() -> GpuFxInfo`, `gpu_fx_stats() -> GpuFxStats`
- Formes pures (miroirs WGSL) : `fx_shape_alpha` (7 formes : `FX_SHAPE_HALO/SPARK/RING/SMOKE/FLAME/LIGHTNING/GLINT`),
  `fx_decal_alpha` (5 formes : `FX_DECAL_DISK/RING/CONE/LINE/BURN`), `fx_silhouette_alpha`,
  `fx_bayer_threshold`, `fx_cutout_coverage`, `fx_cutout_discard`, `fx_hash2/fx_noise2/fx_noise1/fx_fbm2`.
- `FxSprite` : position, half_size, rotation, color (HDR), alpha, shape, seed,
  orientation (`FX_ORIENT_BILLBOARD/GROUND/DIRECTIONAL`), direction.
  `FxRibbonPoint` : position, width, alpha. `FxDecal` : position, half_size,
  rotation, color, alpha, shape, fill (0..1), seed.

**Exemple par frame (HDR ortho iso)** :
`@
sang.gpu_fx_set_camera(view_dir, cam.z_near, cam.z_far)
sang.gpu_fx_set_orthographic(true)
sang.gpu_fx_set_soft_distance(0.5f32)
sang.gpu_fx_set_decal_offset(0.02f32)
sang.gpu_fx_set_cutout(joueur_pos, 140.0f32, 32.0f32)
let _ = sang.gpu_fx_set_cutout_material(MAT_MUR, true)   // jamais le sol/les personnages
sang.gpu_fx_set_silhouette(joueur_pos, 0.72f32, 1.12f32, math.Vec3.new(0.15f32, 0.85f32, 1.0f32), 0.95f32)
// par frame :
sang.gpu_begin_frame()
sang.gpu_fx_set_cutout_enabled(true)
sang.gpu_fx_set_silhouette_enabled(true)
let _ = sang.gpu_fx_submit_sprites(sprites_add.view_of(), true)
let _ = sang.gpu_fx_submit_sprites(sprites_pre.view_of(), false)
let _ = sang.gpu_fx_submit_ribbon(points.view_of(), math.Vec3.new(1.4f32, 0.5f32, 2.3f32), true)
let _ = sang.gpu_fx_submit_decals(decals.view_of(), true)
`@
(les listes FX sont vidées au `begin_frame` suivant ; les réglages persistent ;
`gpu_reset()` remet tout à zéro, overflow compris).

**Règles / pièges** :
- Ordre fixe dans la passe FX : prémultiplié (décalques → rubans → sprites)
  puis additif (décalques → rubans → sprites) puis silhouette.
- Sprites/rubans : test de profondeur manuel (`textureLoad` depth G-buffer,
  pas d'attachement depth) + soft fade linéaire ; donc seulement en HDR.
- Découpe : uniquement géométrie statique R1 dont `material_index` est coché ;
  jamais R2 skinné, jamais shadow pass, sol jamais découpé par défaut.
  Bayer 4×4 ordonné, rayon/douceur en pixels, foyer unique, fragments devant
  le focus uniquement. Silhouette = anneau billboard additif visible seulement
  sur les zones occluses (centre + fragment).
- Validation stricte : non fini/hors bornes → lot entier rejeté `BAD_ARG (2)` ;
  budget dépassé → lot entier rejeté + `FX_CAPACITY (19)` + `overflow++`.
- 7 formes WGSL sans texture ; `fbm2` 2 octaves, bruits 1D pour flamme/éclair ;
  hash rapide déterministe (miroir exact CPU Blood).

**Réglages nuit néon iso lisibles** : `soft_distance` 0.4–0.8,
`decal_offset` 0.02–0.05 ; halos/anneaux/étincelles additifs HDR 1.5–3.0,
fumée prémultipliée gris-bleu alpha 0.4–0.8 ; `cutout radius_px` 110–180
à 960×600 (proportionnel), `softness_px` 25–45, focus = centre joueur,
matériaux murs/props seulement ; silhouette cyan/teal (0.15, 0.85, 1.0) α 0.9,
demi-tailles 0.6–1.2. La passe FX précède le bloom : les particules néon
alimentent le halo.

**Preuves** : `sang/gpu_fx_tests.blood` (4 tests, 256 tests au total) ;
`./scripts/verify-r9` (readbacks GPU sprite additif/ordre pré→add/décalque/
découpe on-off-opt-out, PNG `out/r9/forms.png`, `cutout_off/on.png`,
`silhouette_on.png`, non-régression SHA-256 R3A, timings `gpu_timing` :
960×600, 2000 sprites + 20 rubans (140 segments) + 20 décalques = p50
0.824 → 1.699 ms = **+0.876 ms** < budget 1 ms ; logs `out/r9/timing_*.txt`).
Limites : HDR deferred seulement, pas de tri, découpe statique R1 uniquement,
silhouette mono-anneau, pas de projection de décalques sur géométrie arbitraire.

## R11 — lueur par matériau des modèles R2 (sang::gpu_skin, gpu.blood)

- gpu_model_set_material_glow(model_id, index, emissive: Vec4, mode, phase) -> bool
  met à jour la couleur émissive linéaire + le mode d'un matériau R2 (skinné ou
  statique) sans ré-uploader le modèle ; rend faux + BAD_ARG (2) si index/mode/
  valeurs invalides (aucune mutation partielle).
- Modes : GPU_GLOW_STEADY=0, BREATHE=1, FLOW=2 (bande mouvante le long de la
  position monde), OVERDRIVE=3 (scintillement rapide). Bits 1..2 de flags,
  phase en milliradians dans pad. Le shader n'applique rien en mode 0 → chemin
  neutre bit-identique.
- gpu_set_visual_time(t) règle l'horloge visuelle globale (frame.params.z),
  purement rendu, remise à 0 par gpu_reset().
- Mises à jour rares (changement d'équipement/signal), aucune allocation ;
  limites : R2 seulement, pas de dégradé par sommet, écriture GPU visible frame
  suivante. Tests : 2 tests gpu R11 dans gpu_skin_tests.blood (dont rendu GPU
  réel avec gpu_offscreen_capture).
