# SANG — référence de l'API publique

Package `sang`, namespace `sang`, bibliothèque sans entry. Toutes les fonctions
ci-dessous sont `pub` dans `sang/*.blood`. Les helpers `priv` (lecteurs
d'accesseurs `glb_read_*`, builders JSON) sont internes au package.

## Temps / tick — `engine.blood`

| Item | Signature |
|---|---|
|_constantes_| `TICKS_PER_SECOND = 60`, `FRAME_NS = 16_666_667`, `FIXED_DT = 0.016666667f32` |
| `Input` | enum Copy : `Idle Left Right Up Down Reset` |
| `EngineState` | `{ tick, yaw, pitch, turn, tilt, paused, generation, debug: DebugState }` |
| `apply_input` | `(mut s: EngineState, input: Input) -> EngineState` — sans avancer le temps |
| `tick` | `(mut s: EngineState) -> EngineState` — exactement un pas fixe (sauf pause) |
| `toggle_pause` | `(mut s: EngineState) -> EngineState` — incrémente `generation` |
| `same_state` | `(a, b: EngineState) -> bool` — compare les **bits** (replays) |

Pattern d'appel : `s = tick(mut s)`.

## Horloge à pas fixe — `fixed_clock.blood`

Indépendante des timers UI. La boucle de jeu appelle `advance_fixed` à chaque
frame, exécute `game_tick` `steps` fois, puis rend — **sans chaîne de timers**
(contrairement au spike qui réarma `cmds.after(FRAME_NS, Msg.Frame(gen))`).

| Item | Signature |
|---|---|
| `FixedClock` | struct Copy `{ last_ns, accumulator_ns, max_steps }` |
| `FixedAdvance` | struct Copy `{ steps, dropped_ns }` |
| `fixed_clock` | `(now_ns: u64, max_steps: u64) -> FixedClock` — `max_steps` 0 borné à 1 |
| `fixed_reset` | `(clock: FixedClock, now_ns: u64) -> FixedClock` — pause/restart sans dette |
| `advance_fixed` | `(mut clock: FixedClock, now_ns: u64) -> (FixedClock, FixedAdvance)` |

Contrat de `advance_fixed` : `elapsed = now - last` (0 si `now < last`, horloge
reculante : aucun tick, nouvelle base acceptée sans rafale) ; rattrapage borné à
`max_steps * FRAME_NS` par appel, excédent compté dans `dropped_ns` ; `steps =
capped / FRAME_NS` (≤ `max_steps`) ; reste `< FRAME_NS` conservé dans
`accumulator_ns`.

```blood
let next = advance_fixed(mut clock, now_ns)
for _ in 0..next.1.steps { state = game_tick(mut state) }
render(state)                          // puis rendu
clock = next.0
```

## Caméra perspective — `camera.blood`

| Item | Signature |
|---|---|
| `Camera` | struct Copy `{ eye, target, up, fov_y_rad, z_near, z_far }` |
| `Projected` | struct Copy `{ x, y, z, visible }` (pixels logical, Y vers le bas) |
| `default_camera` | `() -> Camera` |
| `view_projection` | `(camera, width, height) -> math.Mat4` |
| `project_point` | `(vp, point, width, height) -> Projected` — utilisable avec **toute** view-projection, y compris orthographique |

`visible` signale un sommet dans le frustum ; le clipping des triangles n'est
pas fait ici.

## Caméra orthographique iso Y-up — `ortho_camera.blood`

Le sol est le plan **XZ**, **Y** est la hauteur (convention des GLB). Type
séparé de `Camera` (perspective inchangée).

| Item | Signature |
|---|---|
| `OrthoCamera` | struct Copy `{ eye, target, up, half_height, z_near, z_far }` |
| `GroundBase` | struct Copy `{ right, forward }` — directions monde XZ normalisées |
| `iso_camera` | `(target, distance, half_height) -> OrthoCamera` — `eye = target + normalize(1,1,1) * distance` (azimut 45°, élévation ≈ 35.264°) |
| `ortho_camera` | `(eye, target, up, half_height, z_near, z_far) -> OrthoCamera` |
| `ortho_view_projection` | `(cam, width, height) -> math.Mat4` |
| `ground_base` | `(cam) -> GroundBase` |
| `ground_move` | `(base, right, forward) -> math.Vec3` — entrée écran → déplacement XZ normalisé (`(0,0)` → `ZERO`) |
| `ground_input_vector` | `(cam, right, forward) -> math.Vec3` — raccourci |
| `ortho_follow` | `(cam, new_target) -> OrthoCamera` — conserve l'offset `eye - target` |

Formules :

- `ortho_view_projection` : `view = look_at_rh(eye, target, up)` ;
  `proj = orthographic_rh_zo(±half_width, ±half_height, near, far)` avec
  `half_width = half_height * width / height`. `half_height` est le **zoom** :
  le doubler divise par deux la taille apparente. `project_point` s'y réutilise.
- `ground_base` : `view_dir = normalize(target - eye)` ;
  `right = normalize_XZ(cross(view_dir, up))` (écran-droite) ;
  `forward = normalize_XZ(view_dir)` (écran-haut = éloignement). Pour l'iso
  classic : `right ≈ (1,0,-1)/√2`, `forward ≈ (-1,0,-1)/√2`,
  `cross(right, forward) = +Y`.
- `ground_move` : `normalize(right * input_right + forward * input_forward)` —
  les flèches/WASD restent visuellement cohérents quelle que soit l'orientation.

## Caméra orbitale dynamique — `orbit_camera.blood`

Caméra orbitale pilotée par le jeu, image par image : cible, yaw, inclinaison
(pitch), distance et zoom se lisent et se changent à chaque frame, avec avance
lissée (dt, vitesse) vers la valeur demandée — le yaw par le chemin angulaire
le plus court. Les **limites sont des paramètres du jeu** (`OrbitLimits`) ;
le moteur n'impose que ses garde-fous mathématiques (horizon et verticale),
avec erreur claire (`OrbitError`). Aucune valeur de jeu dans le moteur.

| Item | Signature |
|---|---|
| `OrbitError` | enum Copy Eq : `NonFinite PitchBelowGuard PitchAboveGuard ZoomNotPositive DistanceNotPositive HalfHeightNotPositive LimitsInvalid` |
| `OrbitLimits` | struct Copy `{ pitch_min_rad, pitch_max_rad, zoom_min, zoom_max, yaw_bounded, yaw_min_rad, yaw_max_rad }` — limites données par le jeu |
| `OrbitCamera` | struct Copy `{ target, yaw_rad, pitch_rad, distance, half_height, zoom, want_yaw_rad, want_pitch_rad, want_zoom, z_near, z_far }` — courant + demandé ; demi-hauteur effective = `half_height / zoom` |
| `ORBIT_PITCH_GUARD_MIN_RAD / MAX_RAD` | garde-fous moteur (horizon / verticale), ~1° / ~89° |
| `ORBIT_SNAP_EPS` | seuil de snap de l'avance lissée |
| `orbit_dir` | `(yaw_rad, pitch_rad) -> Vec3` — direction de l'œil |
| `orbit_yaw_delta_shortest` | `(from, to) -> f32` — écart dans [-π, π[ (chemin le plus court) |
| `orbit_wrap_yaw` | `(yaw_rad) -> f32` — ramène dans [0, 2π[ |
| `orbit_camera` | `(target, yaw, pitch, distance, half_height, zoom, z_near, z_far) -> OrbitCamera fails { OrbitError }` — constructeur validé |
| `orbit_to_ortho` | `(cam) -> OrthoCamera` — conversion pure (valeurs courantes) |
| `orbit_set_target` | `(cam, target) -> OrbitCamera fails { OrbitError }` |
| `orbit_request_yaw / pitch / zoom` | `(cam, v) -> OrbitCamera fails { OrbitError }` — valeur demandée (want_*) |
| `orbit_set_distance / half_height` | `(cam, v) -> OrbitCamera fails { OrbitError }` |
| `orbit_clamp_to_limits` | `(cam, limits) -> OrbitCamera fails { OrbitError }` — borne courant + demandé dans les limites du jeu ; `LimitsInvalid` si les limites violent les garde-fous |
| `orbit_step` | `(cam, dt, speed) -> OrbitCamera` — avance lissée `k = 1 - exp(-speed*dt)`, yaw par plus court chemin, snap sous `ORBIT_SNAP_EPS` ; `speed <= 0` → snap, `dt <= 0` → rien |

Exemple court (limites et valeurs propres au jeu, jamais dans le moteur) :

```blood
let limits = OrbitLimits {
    pitch_min_rad: 0.4363323f32, pitch_max_rad: 0.8726646f32, // 25°..50° (jeu)
    zoom_min: 1.0f32, zoom_max: 1.5f32,                       // jeu
    yaw_bounded: false, yaw_min_rad: 0.0f32, yaw_max_rad: 0.0f32,
}
let cam = orbit_camera(player_pos, 0.7853982f32, 0.6154797f32, 60.0f32, 7.8f32, 1.0f32, 0.1f32, 260.0f32)?
// à chaque image :
cam = orbit_set_target(mut cam, player_pos)?
cam = orbit_request_yaw(mut cam, wanted_yaw)?
cam = orbit_clamp_to_limits(mut cam, limits)?
cam = orbit_step(mut cam, dt, 14.0f32)
let ortho = orbit_to_ortho(cam) // → gpu_set_camera_ortho, picking, projections HUD
```

`iso_camera` (ortho_camera.blood) reste le constructeur de commodité « iso
classic » (direction (1,1,1)) ; la voie dynamique est `orbit_camera`.
Tout ce qui supposait un angle fixe dérive déjà de la caméra courante :
base au sol et picking (VP courante), billboards via `gpu_fx_set_camera(view_dir, …)`,
brouillard via `gpu_env_set_view_dir`, ombre via `gpu_shadow_light_vp(target, dir, …)`,
SSAO via depth + VP inverse. `render_rigged_scene_png` (glb_render.blood) garde sa
propre caméra iso de prévisualisation (utilitaire headless, hors gameplay).

## Souris native et picking écran→XZ — `mouse.blood`

État souris dérivé du flux brut `ui.engine.HostEvent` (EV_MOVE=3 / EV_DOWN=4 /
EV_UP=5, coordonnées fixed-point ×16 (1/16 pt) dans `a`/`b`, bouton dans `mods` :
0=left, 1=right, 2=middle). **Aucun changement du host vendoré** : le viewer
appelle `mouse_handle_event` pour chaque événement brut ; les tests injectent
des événements synthétiques via `mouse_event_*`.

| Item | Signature |
|---|---|
| `MouseButton` | enum Copy Eq : `Left Right Middle` |
| `MouseState` | struct Copy `{ x, y, left_down, right_down, middle_down, inside }` — pixels logiques, origine haut-gauche |
| `mouse_state_init` | `() -> MouseState` — hors fenêtre, aucun bouton |
| `mouse_handle_event` | `(state, ev: ui.engine.HostEvent) -> MouseState` — traite un événement brut |
| `mouse_handle_events` | `(state, events: [ui.engine.HostEvent], count: u64) -> MouseState` — slice complet |
| `mouse_event_move` | `(x, y, t_ns) -> ui.engine.HostEvent` — injection headless EV_MOVE |
| `mouse_event_down` | `(x, y, button, t_ns) -> ui.engine.HostEvent` — injection headless EV_DOWN |
| `mouse_event_up` | `(x, y, button, t_ns) -> ui.engine.HostEvent` — injection headless EV_UP |
| `pick_ray_ortho` | `(cam: OrthoCamera, sx, sy, width, height) -> (Vec3, Vec3)` — (origine, direction) du rayon monde |
| `pick_xz` | `(cam, sx, sy, width, height) -> Option<Vec3>` — intersection avec le plan XZ (y=0) |
| `pick_dash_direction` | `(cam, sx, sy, width, height, from: Vec3) -> Vec3` — direction XZ normalisée vers le point pické |

**Picking ortho** : tous les rayons sont parallèles à la direction de vue.
`pick_ray_ortho` unprojete deux points NDC (near z=0, far z=1) via l'inverse de
`ortho_view_projection`. `pick_xz` résout `origin.y + t * dir.y = 0` ; retourne
`None` si le rayon est parallèle au plan (`|dir.y| ≤ 1e-6`) ou si l'intersection
est derrière (`t < 0`). `pick_dash_direction` projette le vecteur
`hit - from` sur XZ et normalise (`ZERO` si picking échoue ou points confondus).

```blood
// Dans la boucle viewer : scanner les événements bruts avant routage UI.
let mouse = mouse_handle_events(mouse, into, n)
// Picking pour le viseur :
let aim = pick_xz(cam, mouse.x, mouse.y, width, height)
// Dash vers le curseur :
let dash_dir = pick_dash_direction(cam, mouse.x, mouse.y, width, height, state.position)
```

## Meshes / triangles — `mesh.blood`

`CubeTri`, `CUBE_VERTICES` (8), `CUBE_TRIANGLES` (12, enroulement sortant),
`cube_mesh(yaw, pitch, camera, width, height) -> Vec<ui.engine.TriInst>`
(backface culling + flat shading ; soumettre via `View.tris` côté jeu).

## Debug / métriques — `debug.blood`

`DebugState` (anneau de 128 presents, FPS fenêtre 1 s glissante, submit CPU,
ticks/s, CPU processus, RSS, GPU `nvidia-smi` toutes les 2 s si visible) ;
`decimal_1`, `refresh_fps(mut d, now_ns)`,
`record_present(mut d, now_ns, submit_us, triangles)` (seuls les presents
acceptés, `submit_us > 0`, comptent), `sample_process(mut d, now_ns, tick)`
(needs `std.sys.Fs`), `sample_gpu(mut d, now_ns)` (needs `std.sys.Process`).
Constantes : `DEBUG_RING_CAP = 128`, `DEBUG_SAMPLE_NS = 500 ms`,
`DEBUG_GPU_SAMPLE_NS = 2 s`.

**Contrat FPS** : seuls les `present()` dont le retour est strictement
supérieur à zéro comptent — jamais les draw calls ni les ticks.

## GLB / animation / skinning — `glb.blood`

### Chargement et inspection

| Item | Signature |
|---|---|
| `glb_parse` | `(move bytes: Vec<u8>) -> GlbFile fails { GlbError }` |
| `glb_load_file` | `(path) -> GlbFile needs { std.sys.Fs } fails { GlbError }` |
| `glb_info` | `(file) -> GlbInfo fails { GlbError }` — comptes + `indexed` |
| `glb_clip_infos` | `(file) -> Vec<GlbClipInfo> fails { GlbError }` — clips sans charger le modèle |
| `glb_accessor_view` | `(file, index) -> GlbAccessorView fails { GlbError }` |
| `glb_load_model` | `(file) -> GlbModel fails { GlbError }` |
| `glb_load_model_file` | `(path) -> GlbModel needs { std.sys.Fs } fails { GlbError }` |

`GlbInfo` : version, generator, longueurs de chunks, node/mesh/primitive/
material/accessor/bufferView/skin/joint/animation counts, `channel_count`,
`key_count`, `animation_duration` (clip 0), `vertex_count`, `index_count`,
`triangle_count`, **`indexed`** (faux si indices séquentiels générés),
`extensions_required_count`.

`GlbModel` : `info`, `nodes`, `scene_roots`, `skin_joints`, `skin_ibms`,
**`animations: Vec<GlbAnimation>`** (tous les clips, ordre du fichier),
**`animation_index`** (clip sélectionné), **`animation`** (copie du clip
sélectionné — compat historique, clip 0 au chargement), `mesh: GlbMeshData`
(`positions`, `normals`, `joints`, `weights` renormalisés, `indices`,
`vertex_count`, `triangle_count`, **`normals_generated`**).

### Primitives non indexées et normales absentes

- Sans champ `indices` : indices séquentiels `0..vertex_count-1` générés ;
  `vertex_count` doit être multiple de 3 (mode TRIANGLES), sinon
  `BadTriangleCount`. `info.indexed == false`, `index_count == vertex_count`,
  `triangle_count == vertex_count / 3`.
- Sans attribut `NORMAL` : normales lissées calculées depuis la triangle-soup
  (normale de face accumulée par sommet, pondérée par l'aire, puis normalisée ;
  sommet isolé → `(0,1,0)`) ; `mesh.normals_generated == true`.
- Refus explicites conservés : modes ≠ TRIANGLES (`UnsupportedPrimitiveMode`),
  multi-primitive (`UnsupportedMultiPrimitive`), sparse, CUBICSPLINE,
  extensions required, buffers externes, nœuds animés en `matrix`.

### Clips : liste et sélection

| Item | Signature |
|---|---|
| `GlbClipInfo` | `{ index, name, duration, channel_count }` |
| `glb_clips` | `(model) -> Vec<GlbClipInfo>` |
| `glb_clip_count` | `(model) -> u64` |
| `glb_selected_clip` | `(model) -> u64` |
| `glb_find_clip` | `(model, name) -> u64 fails { GlbError }` |
| `glb_select_clip` | `(move model, clip) -> GlbModel fails { GlbError }` |
| `glb_pose_clip_at` | `(model, clip, t) -> GlbPose fails { GlbError }` |
| `glb_pose_clip_named_at` | `(model, name, t) -> GlbPose fails { GlbError }` |
| `glb_pose_at` | `(model, t) -> GlbPose fails { GlbError }` — clip **sélectionné** |
| `glb_bind_pose` | `(model) -> GlbPose fails { GlbError }` |
| `glb_skin` | `(model, pose) -> GlbSkinned fails { GlbError }` |

**Règle de recherche par nom** (`glb_find_clip`) :

1. **nom complet exact** d'abord (ex. `"EnemyArmature|EnemyArmature|EnemyArmature|Idle"`) ;
2. sinon **suffixe unique après le dernier `|`** (ex. `"Idle"` matche
   `"EnemyArmature|...|Idle"`) ;
3. erreurs explicites : `NoSuchAnimation { name }` si absent,
   `AmbiguousAnimationName { name, matches }` si plusieurs clips partagent le
   suffixe (utiliser alors le nom complet) ;
4. `AnimationIndexOutOfRange { index, count }` pour un index hors limites.

Fox utilise des noms exacts (`Survey`/`Walk`/`Run`) ; CesiumMan a un clip **sans
nom** — l'accès par index (`glb_pose_clip_at(model, 0, t)`) est préservé.

`GlbError` porte aussi : `BadMagic`, `UnsupportedVersion`, `BadTotalLength`,
`TruncatedHeader/Chunk`, `BadChunkType`, `MissingJson/BinChunk`, `JsonMalformed`,
`MissingField`, `BadFieldType`, `IndexOutOfRange`, `UnsupportedExtension`,
`UnsupportedComponentType`, `UnsupportedAccessorType`, `SparseAccessor`,
`MissingBufferView`, `ExternalBuffer`, `BufferLengthMismatch`,
`AccessorOutOfBounds`, `UnsupportedInterpolation`, `UnsupportedChannelPath`,
`UnsupportedPrimitiveMode`, `UnsupportedMultiPrimitive`, `NoSkin`, `NoAnimation`,
`NoMesh`, `BadJointIndex`, `BadVertexIndex`, `CycleInNodeGraph`,
`MatrixNodeAnimated`, `EmptyAnimation`, `NonFiniteTime`, `Io`,
`BadTriangleCount`. `glb_error_message(err) -> str` pour l'affichage.

### Pose et skinning

`glb_pose_at` / `glb_pose_clip_at` / `glb_pose_clip_named_at` échantillonnent
LINEAR/STEP (clamp aux extrémités, `Vec3.lerp` / `Quat.slerp`), calculent les
matrices monde (BFS, détection de cycles) et la palette
`joint = monde(joint) * IBM`. `glb_skin` skinne positions (4 poids
renormalisés) et normales sur CPU → `GlbSkinned { positions, normals, indices,
vertex_count, triangle_count }` en espace monde, prêt à projeter.

### Scène riggée multi-mesh/multi-primitives

API dédiée aux GLB avec plusieurs meshes skinnés partageant un skin (ex. Cyborg
Bob : 97 meshes, 48 joints, 5 clips). L'ancienne API `glb_load_model` (mesh 0 /
primitive unique) est préservée intacte.

| Item | Signature |
|---|---|
| `GlbRiggedPrimitive` | `{ positions, normals, joints, weights, indices, material, vertex_count, triangle_count, normals_generated, uvs, node_index }` — `node_index` = nœud glTF propriétaire (filtrage par nom, ex. masquer `locks`) |
| `GlbRiggedScene` | `{ info, nodes, scene_roots, skin_joints, skin_ibms, animations, primitives, vertex_count, triangle_count }` |
| `GlbSkinnedRiggedPrimitive` | `{ positions, normals, indices, material, vertex_count, triangle_count }` |
| `GlbSkinnedRiggedScene` | `{ primitives, vertex_count, triangle_count }` |
| `glb_load_rigged_scene` | `(file) -> GlbRiggedScene fails { GlbError }` |
| `glb_load_rigged_scene_file` | `(path) -> GlbRiggedScene needs { std.sys.Fs } fails { GlbError }` |
| `glb_rigged_scene_clips` | `(scene) -> Vec<GlbClipInfo>` |
| `glb_rigged_scene_find_clip` | `(scene, name) -> u64 fails { GlbError }` — mêmes règles que `glb_find_clip` |
| `glb_rigged_scene_bind_pose` | `(scene) -> GlbPose fails { GlbError }` |
| `glb_rigged_scene_pose_clip_at` | `(scene, clip, t) -> GlbPose fails { GlbError }` |
| `glb_rigged_scene_pose_clip_named_at` | `(scene, name, t) -> GlbPose fails { GlbError }` |
| `glb_rigged_scene_pose_blend_clips` | `(scene, clip_a, t_a, clip_b, t_b, blend) -> GlbPose fails { GlbError }` — fondu TRS (translation/échelle linéaires, rotation slerp plus court chemin), `blend` borné [0,1] ; erreurs explicites clips/temps/matrix node |
| `glb_rigged_scene_pose_retarget` | `(source, clip, t, target) -> GlbPose fails { GlbError }` — rétargetage par nom d'os : les locaux du clip source sont transférés aux nœuds cibles de même nom ; joint du skin cible sans homologue → `NoSuchBone` nommant l'os ; nœud hors skin sans homologue garde son repos |
| `glb_rigged_scene_pose_upper_body` | `(scene, lower_clip, t_lower, upper_clip, t_upper, split_bone) -> GlbPose fails { GlbError }` — calques : `split_bone` + descendants suivent le clip upper (haut du corps), le reste suit lower (jambes) ; `NoSuchBone` si l'os de séparation est absent |
| `glb_rigged_scene_pose_mask` | `(scene, base_clip, t_base, overlay_clip, t_overlay, bones: [str], blend) -> GlbPose fails { GlbError }` — masque d'os quelconque : les os de `bones` et leurs descendants suivent le clip overlay, tous les autres le clip de base, hiérarchie et palette reconstruites ; `blend` (borné 0..1) mélange les TRS des nœuds masqués (fondu de calque) ; `NoSuchBone` nommant l'os absent |
| `glb_rigged_scene_skin` | `(scene, pose) -> GlbSkinnedRiggedScene fails { GlbError }` |
| `glb_skinned_rigged_scene_bounds` | `(skinned) -> (Vec3, Vec3) fails { GlbError }` |
| `glb_rigged_scene_triangles` | `(skinned, camera: Camera, w, h, transform, force_double_sided) -> Vec<TriInst>` |
| `glb_rigged_scene_triangles_ortho` | `(skinned, camera: OrthoCamera, w, h, transform, force_double_sided) -> Vec<TriInst>` |
| `render_rigged_scene_png` | `(scene, clip_index, t, width, height) -> Vec<u8> fails { GlbError }` — rendu headless PNG |
| `encode_png_rgb` | `(width, height, pixels: [u8]) -> Vec<u8>` — encodeur PNG 8-bit RGB (deflate stored) |
| `rasterize_triangles_rgb` | `(tris, width, height, bg_r, bg_g, bg_b) -> Vec<u8>` — rasterizer logiciel |

Le chargeur riggé multi-mesh : parcourt tous les nœuds portant `mesh` **et**
`skin`, charge toutes les primitives avec leurs vrais JOINTS_0/WEIGHTS_0,
partage le skin 0 (joints + IBMs) et tous les clips. Refuse explicitement :
skin ≠ 0, maps de textures **autres que baseColorTexture**
(normal/occlusion/emissive/metallicRoughness → `UnsupportedTexture`),
morph targets, mode ≠ TRIANGLES. Depuis R6, `baseColorTexture` est **parsée**
(index + texCoord validé == 0) et les UV TEXCOORD_0 sont lus (champ `uvs`) —
voir section R6. Les transformations monde
des nœuds mesh ne sont **pas** appliquées (en glTF, le skinning ignore la
transformation du nœud mesh).

**Rendu** : `scene_face_color` applique une conversion **linear → sRGB**
(fonction de transfert piecewise) sur les facteurs glTF, avec ambient relevé
(0.42) pour lisibilité des matériaux sombres. Sans cette conversion, les
baseColor très sombres (ex. 0.01) restent quasi noires.

**Rétargetage et calques** : `glb_rigged_scene_pose_retarget` joue un clip lu
dans une scène source (ex. vane.glb) sur une autre scène partageant le même
squelette — les os sont associés **par nom** ; un joint du skin cible sans
homologue nommé lève `NoSuchBone { name }` (message nommant l'os) et les nœuds
hors skin sans homologue gardent leur transformation de repos. Cela évite de
reconstruire les clips dans chaque GLB d'armure. `glb_rigged_scene_pose_upper_body`
superpose un clip du haut du corps (l'os `split_bone` et ses descendants) sur un
clip du bas (jambes) — ex. garde ou tir pendant la marche. Ces deux fonctions
échouent aussi sur clip hors limites, temps non fini et nœud matrice animé.

## Transformation d'instance — `model_transform.blood`

| Item | Signature |
|---|---|
| `ModelTransform` | struct Copy `{ position: Vec3 = ZERO, yaw: f32 = 0, scale: f32 = 1, tint: ui.Color = blanc }` — `ModelTransform {}` = identité |
| `model_matrix` | `(t) -> math.Mat4` — `T * R_y * S` |
| `transform_point` | `(t, p) -> Vec3` — échelle → rotation Y → translation |
| `transform_normal` | `(t, n) -> Vec3` — partie linéaire seulement (jamais la translation), renormalisée |

## Soumission de triangles — `glb_render.blood`

| Item | Signature |
|---|---|
| `load_model_result` | `(path) -> Result<GlbModel, str> needs { std.sys.Fs }` — erreur en message |
| `model_camera` | `() -> Camera` — référence personnage ~1,7 unité |
| `glb_triangles` | `(skinned, camera: Camera, w, h) -> Vec<ui.engine.TriInst>` — **wrapper perspective compatible** (identité, teinte blanche) |
| `glb_triangles_transformed` | `(skinned, camera: Camera, w, h, transform)` — perspective multi-entités |
| `glb_triangles_ortho` | `(skinned, camera: OrthoCamera, w, h, transform)` — iso multi-entités |
| `glb_triangles_vp` | `(skinned, vp, eye, view_dir, parallel, w, h, transform)` — view-projection quelconque (`parallel` = culling orthogonal constant) |

Pipeline commun : positions transformées (échelle → yaw → translation) puis
projetées ; normale de face recalculée depuis les positions transformées
(équivaut à la partie linéaire sur la normale, jamais translatée) ; backface
culling (perspective : face à l'œil ; ortho : face à `view_dir` constante) ;
flat shading multiplié composante par composante par `tint` ; painter sort du
plus lointain au plus proche (pas de depth buffer dans `View.tris`).

Note : après translation, le compte de triangles soumis peut varier de quelques
unités (normales dégénérées dont le signe bascule en flottant) — ne pas forcer
l'égalité de counts entre instances translatées.

## Passe 3D GPU (lot R1) — `gpu.blood`, `gpu_clip.blood`, `gpu_renderer.c`

Vraie passe 3D GPU : **depth buffer Depth32Float natif** (depth test `Less`,
write activé, clear à 1.0), **clipping near/far matériel** par le rasterizer sur
les positions clip (w inclus — un triangle dont un sommet passe derrière le near
n'est plus droppé), soumission de meshes indexés portant position monde,
normale, UV et index matériau, uniformes caméra. Le renderer C
(`sang/gpu_renderer.c`, FFI du package `sang`) ne crée **ni device ni surface** :
il s'attache au host ui via le hook générique `blood_linux_pre_next`
(`vendor/ui/linux/ui_linux.h`) et encode sa passe **avant** la passe UI, sur le
même `WGPUDevice`, la même queue et la même target ; la passe UI charge ensuite
la target (`loadOp Load`) et compose le HUD par-dessus. **Aucun readback CPU ni
upload d'image 3D par frame** ; le PNG headless passe par cette même passe GPU
(`Window.screenshot` ne fait le readback qu'une fois, à la demande).

Cycle de vie (à respecter) :

```blood
// 1. après l'ouverture du host ui :
let ok = sang.gpu_attach(ui.Window.host_handle(sh))   // needs { sang.GpuHost }
defer sang.gpu_detach()                                // AVANT sh.close() (defers LIFO)
// 2. à chaque frame, avant le present ui :
sang.gpu_begin_frame()
sang.gpu_set_camera_ortho(cam, w, h)                   // ou gpu_set_camera / gpu_set_view_proj
let _ = sang.gpu_submit_rigged_scene(skinned, transform)
let _ = sh.present(mut scene, kind, active)            // la passe 3D se déclenche ici
```

| Item | Signature |
|---|---|
| `GpuVertex` | `@repr(C)` `{ position: Vec3, normal: Vec3, uv: Vec2, material_index: u32 }` — 36 octets, layout prouvé bit à bit par les tests |
| `GpuMaterial` | `@repr(C)` `{ base_color: Vec4, emissive: Vec4, metallic, roughness, pad0, pad1 }` — 48 octets (stride WGSL multiple de 16) ; couleurs **linéaires** |
| `GPU_KEEP_MATERIAL` | `0xFFFFFFFFu32` — conserve le `material_index` de chaque vertex dans `gpu_submit_mesh` |
| `GpuFrameStats` | `{ vertices, indices, meshes, materials, frames_rendered, gpu_ready }` |
| `GpuHost` | `pub extern service` (symboles `sang_gpu_*`) — se `provide` à la racine comme `ui.WindowHost` |
| `gpu_attach` / `gpu_detach` / `gpu_attached` | `(host: u64) -> bool` / `()` / `() -> bool` — attache au host ui via le hook pre-pass |
| `gpu_reset` | `()` — reset complet de l'état CPU (tests) ; sans effet sur les objets GPU |
| `gpu_begin_frame` | `()` — réinitialise la soumission (optionnel : la passe la consomme à chaque present) |
| `gpu_set_view_proj` | `(m: math.Mat4)` — column-major, 16 flottants ; `clip = view_proj * position` dans le vertex shader |
| `gpu_set_eye` / `gpu_set_light_dir` | `(v: math.Vec3)` — œil monde / direction **vers** la lumière |
| `gpu_set_clear_color` | `(r, g, b, a: f32)` — linéaire RGBA (la target sRGB encode) |
| `gpu_set_ambient` | `(a: f32)` — terme ambient du shading R1 (0.35 par défaut) |
| `gpu_set_camera` / `gpu_set_camera_ortho` | `(cam, w, h)` — view-projection + œil en un appel |
| `gpu_set_materials` | `(mats: [GpuMaterial]) -> u64` — remplace la table ; un index hors table est borné **côté shader** au dernier matériau |
| `gpu_submit_mesh` | `(verts: [GpuVertex], indices: [u32], material_index: u32) -> bool` — indices **locaux** au mesh (rebasés auto) ; `material_index` stampe tous les vertices sauf `GPU_KEEP_MATERIAL` |
| `gpu_last_error` | `() -> u64` — 0 aucun, 1 capacité, 2 argument invalide, 4 init GPU, 5 attache refusée |
| `gpu_frame_stats` | `() -> GpuFrameStats` |
| `gpu_material_from_glb` | `(m: GlbMaterial, tint: ui.Color) -> GpuMaterial` |
| `gpu_vertices_from_skinned` | `(prim: GlbSkinnedRiggedPrimitive, material_index, transform) -> Vec<GpuVertex>` — cuit la transformation d'instance ; UV réels depuis R6 (champ `uvs` de la primitive, lus depuis TEXCOORD_0), non échantillonnés hors `--textures` |
| `gpu_submit_rigged_scene` | `(skinned: GlbSkinnedRiggedScene, transform) -> u64` — table de matériaux depuis les glTF + soumission de toutes les primitives |
| `gpu_submit_static_scene` | `(scene: GlbStaticScene, transform) -> u64` — idem scène statique |
| `gpu_submit_skinned` | `(skinned: GlbSkinned, material: GpuMaterial, transform) -> bool` — modèle legacy mono-primitive |
| `gpu_debug_read_vertex` / `gpu_debug_read_material` / `gpu_debug_read_index` / `gpu_debug_read_frame` | lectures de debug (mots u32 bruts) pour les tests de layout, **sans GPU** |

Clipping de référence CPU — `gpu_clip.blood` (vérité terrain géométrique du
clipping matériel, convention « zo » `0 <= z <= w`, `w > 0`) :

| Item | Signature |
|---|---|
| `clip_triangle_near_far` | `(a, b, c: math.Vec4) -> Vec<math.Vec4>` — Sutherland–Hodgman homogène contre near (`z >= 0`) puis far (`z <= w`) ; 0 à 4 sommets |
| `clip_inside_near_far` | `(v: math.Vec4, eps: f32) -> bool` |
| `clip_to_screen` | `(v: math.Vec4, width, height) -> math.Vec2` — projection viewport (Y vers le bas) |

**Limites R1 (honnêtes)** : un seul renderer par processus (singleton) ; sortie
opaque (pas de blending de transparence) ; pas de culling configuré
(`cullMode None`, faces arrière ombrées avec la normale inversée) ; shading
diffus lambertien + ambient + émissif + spéculaire de Blinn approché piloté par
metallic/roughness — **pas encore** de PBR complet (BRDF Cook-Torrance, IBL),
d'ombres (shadow maps), de glow/bloom, de GI, ni de HDR offscreen (la swapchain
fenêtrée est RenderAttachment-only : le futur bloom demandera une offscreen
sampleable + composite) ; pas de textures hors `--textures` (lot R6 : UV
réels lus depuis TEXCOORD_0, échantillonnage baseColor opt-in) ;
`blood_ui_adopt` désarme le hook pre-pass (ré-attacher après un adopt) ;
`gpu_detach()` est requis avant la fermeture du host. Le chemin 2D historique
(`glb_triangles*`, `View.tris`, `rasterize_triangles_rgb`) est **inchangé** et
reste le défaut sans `--gpu-3d`.

## Skinning GPU + instancing (lot R2) — `gpu_skin.blood`, `gpu_renderer.c`

Le lot R2 sort le skinning CPU de la frame chaude et batch les vagues
­d'instances : les primitives d'une scène riggée sont **fusionnées en
vertex/index buffers avec index matériau par vertex, uploadés UNE FOIS** ;
à chaque frame, **seules les instances (transformation modèle, teinte,
`palette_base`) et les palettes de joints sont re-uploadées** — jamais les
sommets. Le vertex shader fait le skinning 4 influences (même sémantique que
`glb_rigged_scene_skin` : poids ≤ 0 ignorés, division par `wsum` si
`wsum > 1e-6`, repli sur la pose de bind sinon) **puis** applique la
transformation modèle de l'instance. **UN draw indexé instancié par TYPE de
modèle** dessine toutes ses instances (transforms/tints/poses différents) dans
le même draw.

Architecture : **vertex pulling en storage** — le vertex shader lit les
sommets dans un storage buffer indexé par `@builtin(vertex_index)` (en draw
indexé, c'est la valeur de l'index buffer) ; aucun vertex buffer ni attribute
layout. Le layout est celui du struct WGSL `SkinVertex` (**96 octets, padding
explicite — jamais de `array<vec3>` en storage**, stride WGSL 16 vs 12 en C),
partagé avec le compute de readback. La fonction WGSL de skinning est un
**unique texte source** inséré dans les modules render et compute : elle ne
peut pas diverger. Storage buffers par stage : VS lit verts+palette+instances
(3 storage + 1 uniform), FS lit materials (1 storage + 1 uniform) — dans les
limites WebGPU par défaut (8/stage). `doubleSided` reste **par matériau**
dans un draw unique : `cullMode None` + `discard` des backfaces simple-face +
flip de normale via `front_facing` (diffère du chemin R1 qui ombrageait les
backfaces). Le model transform est appliqué **après** le skinning.

Discipline de frame R2 (diffère de R1) : la passe **ne consomme pas** les
instances R2 — `gpu_begin_frame()` est **exigé à chaque frame** sur le chemin
R2 (il remet à zéro instances et palettes stagées). Cela permet au readback
debug d'accéder à la dernière frame réellement dessinée après le present.
`gpu_submit_rigged_scene` (R1) reste la référence CPU.

```blood
// 1. une fois, au chargement (pur, testable sans GPU) :
let data = sang.gpu_model_build(scene)?          // fusion + rebase + dédup matériaux
let model_id = sang.gpu_upload_model(data)       // upload UNIQUE (id générationnel)
defer sang.gpu_free_model(model_id)             // AVANT gpu_detach()
// 2. à chaque frame (après gpu_attach, avant le present) :
sang.gpu_begin_frame()                           // EXIGÉ sur le chemin R2
sang.gpu_set_camera_ortho(cam, w, h)
for i in 0..n {
    let pose = sang.glb_rigged_scene_pose_clip_at(scene, clip, t_i)?  // t_i propre à l'instance
    let tr = sang.ModelTransform { position: ..., yaw: ..., tint: ... }
    let _ = sang.gpu_submit_instance(model_id, sang.model_matrix(tr), tr.tint, pose.joint_palette.view_of())
}
let _ = sh.present(mut scene, kind, active)      // UN draw instancié par modèle
let st = sang.gpu_draw_stats()                   // compteurs de la dernière frame
```

| Item | Signature |
|---|---|
| `GpuSkinVertex` | `@repr(C)` 96 octets : `position: Vec3, pad0, normal: Vec3, pad1, uv: Vec2, pad2: Vec2, joints: GpuU32x4, weights: Vec4, mat_pad: GpuU32x4` (x = index matériau) — offsets 0/16/32/48/64/80, layout prouvé mot à mot (24 mots) par `gpu_debug_read_skin_vertex`, **sans GPU** ; pas de `Copy` (lint large_copy_struct) |
| `GpuU32x4` | `@repr(C)` `{ x, y, z, w: u32 }` — 16 octets |
| `GpuModelMaterial` | `@repr(C)` 48 octets : `base_color: Vec4, emissive: Vec4, metallic, roughness, flags: u32, pad: u32` — `flags` bit0 = `GPU_MAT_DOUBLE_SIDED` |
| `GPU_MAT_DOUBLE_SIDED` | `1u32` |
| `GpuModelData` | `{ vertices: Vec<GpuSkinVertex>, indices: Vec<u32>, materials: Vec<GpuModelMaterial>, joint_count, primitive_count }` |
| `GpuDrawStats` | `{ draws, instances, indices, bytes_frame, bytes_static, models, frames_rendered }` — compteurs de la **dernière frame passée** + cumul statique |
| `gpu_model_build` | `(scene: GlbRiggedScene) -> GpuModelData fails { GlbError }` — **pur** : concatène les sommets de bind (joints/poids tels quels), indices **recopiés dans l'ordre** (aucun winding inversé) et rebasés, matériaux dédupliqués par valeur ; échoue `.BadJointIndex` si une influence à poids > 0 référence un joint hors `skin_joints` (à poids ≤ 0 l'index n'est pas validé, comme le CPU) |
| `gpu_upload_model` | `(data: GpuModelData) -> u64` — model_id **générationnel** `((génération << 8) \| (slot+1))` : un ancien id est **refusé** après free + réupload du même slot ; 0 si erreur (6 = plus de slot, 2 = argument invalide) |
| `gpu_free_model` | `(model_id: u64) -> bool` — libère copies CPU + buffers GPU ; faux si id inconnu/périmé (erreur 7) |
| `gpu_submit_instance` | `(model_id, model: math.Mat4, tint: ui.Color, palette: [math.Mat4]) -> bool` — palette **par instance** (`palette_base` dans l'instance) ; erreurs 9 (taille ≠ joint_count), 8 (budget 256 instances/modèle ou 16384 matrices) |
| `gpu_draw_stats` | `() -> GpuDrawStats` |
| `gpu_model_info` | `(model_id) -> Option<(vertices, indices, matériaux, joints, gpu_ready, instances)>` |
| `gpu_debug_read_skin_vertex` / `gpu_debug_read_model_material` / `gpu_debug_read_model_index` | lectures de debug **sans GPU** (copies CPU) — layouts prouvés octet par octet |
| `gpu_debug_skinned` | `(model_id, instance_ix, vertex_count) -> Option<GpuSkinnedReadback>` — **readback compute GPU** : réapplique le MÊME skinning WGSL que le VS pour l'instance de la dernière frame passée et relit positions/normales monde skinnées (preuve d'équivalence vs `glb_rigged_scene_skin`) |
| `gpu_model_material_from_glb` | `(m: GlbMaterial) -> GpuModelMaterial` — teinte NON appliquée (portée par l'instance) |

**Formule exacte de `bytes_frame`** (preuve « seuls VP+instances+palettes sont
uploadés par frame ») : uniforme frame 128 o **ssi un draw R1 ou R2 a lieu** ;
uploads R1 (matériaux 48 o/u + vertices 36 o/u + indices 4 o/u) **ssi un draw
R1 a lieu** — aucun octet R1 (même pas le matériau default de 48 o) sur une
frame 100 % R2 ; R2 : palettes 64 o × `palette_count` + instances 96 o ×
`instance_count` par modèle. Frame R2 pure avec N instances d'un modèle à
J joints : `bytes_frame = 128 + N×96 + N×J×64`. `bytes_static` = upload unique
(vertices×96 + indices×4 + matériaux×48), constant entre frames.

**Preuves mesurées** (scripts/verify + viewer) : équivalence GPU vs CPU par
readback compute — max |Δp| = 2.4e-7, max |Δn| = 1.8e-7 sur 20 échantillons
(5 clips × 4 temps) × 7898 vertices de la fixture (tolérance 1e-4 ; la
normalisation WGSL `length`/division n'est pas bit-identique à la
normalisation CPU scalée par max-composante — écart mesuré, pas prétendu
nul) ; cas poids nuls **bit-exact** (test mini-rig) ; `draws == 1` pour
N instances ; sRGB 0.5 linéaire → octet **188** sur les chemins R1 et R2 ;
run natif 20 instances = 79000 triangles (> plafond TriInst 65536) à
~60 FPS, presents == attempts.

**Limites R2 (honnêtes)** : alpha/transparence hors scope (sortie opaque) ;
pas de shadow/PBR complet/glow/GI/HDR (lots ultérieurs) ; le redimensionnement
recrée le depth (comportement R1 partagé) mais la **view-projection doit être
re-soumise par l'appelant** — le resize VP est hors scope ; `doubleSided` =
discard des backfaces simple-face (le chemin R1 ombrageait les backfaces :
différence visuelle possible sur meshes ouverts) ; UV réels lus depuis R6
(TEXCOORD_0, champ `uvs` des primitives) — échantillonnage baseColor opt-in
via `--textures` (lot R6, voir section dédiée) ; 192 modèles / 256 instances par modèle /
16384 matrices de palette par frame (budgets documentés) ; `gpu_reset()`
libère aussi les modèles R2 ; le skinning GPU vise les scènes riggées
**multi-primitives** (les mobs legacy mono-primitive sont couverts par le lot
R2b ci-dessous).

### Maillages statiques persistants et instanciés (lot R9) — décors

Les décors statiques (dalles, bâtiments, props) passent par le même chemin
persistant/instancié que R2, **sans peau ni palette** : une scène statique est
fusionnée une fois en GpuModelData (joint_count = 0, poids nuls), les
sommets/indices/matériaux sont uploadés une fois, puis seules les instances
(transformation + teinte + fx, 144 octets) sont ré-uploadées par frame et dessinées
en **un draw indexé instancié par type de modèle**. Aucun sommet n'est
renvoyé par frame (contrairement à gpu_submit_mesh).

~~~blood
let data = sang.gpu_model_build_static(scene)?       // GlbStaticScene -> GpuModelData (pur)
let model_id = sang.gpu_upload_static_model(data)    // 0 si data non statique/erreur
defer sang.gpu_free_model(model_id)                  // comme tout modèle R2
// à chaque frame, après gpu_begin_frame() :
let tr = sang.ModelTransform { position: ..., yaw: ..., scale: 1.0f32, tint: white }
let _ = sang.gpu_submit_static_instance(model_id, sang.model_matrix(tr), tr.tint)
~~~

| Item | Signature |
|---|---|
| gpu_model_build_static | (scene: GlbStaticScene) -> GpuModelData fails { GlbError } — **pur** : concatène positions/normales/UV réels, poids nuls, joint_count = 0, indices recopiés dans l'ordre et rebasés, matériaux dédupliqués par valeur (même clé complète que R6) ; refuse .NoMesh si scène vide |
| gpu_upload_static_model | (data: GpuModelData) -> u64 — upload unique générationnel ; rend 0 si data.joint_count != 0 ou erreur GPU |
| gpu_submit_static_instance | (model_id, model: math.Mat4, tint: ui.Color) -> bool — aucune palette ; budget 256 instances/modèle ; refus explicite si le modèle n'est pas statique (2) ou budget dépassé (8) |
| gpu_model_info | pour un modèle statique : joints == 0, instances reflète les instances soumises |

**Formule exacte de bytes_frame statique** : 128 (uniforme frame, si un
draw a lieu) + N×96 (instances) et **aucun octet de palette ni de
géométrie** ; bytes_static = vertices×96 + indices×4 + matériaux×48,
constant entre frames. Un seul draw par modèle statique, même pour N
instances. Les modèles statiques sont libérés par gpu_free_model et
gpu_reset() ; ils restent opaques et compatibles HDR/ombres comme R2.
gpu_fx_set_cutout_model(model_id, true) active la découpe d’occlusion R9
sur un modèle statique opt-in (bâtiments/props, jamais les dalles) : la
variante G-buffer R2 découpée est sélectionnée par modèle, sans masque de
matériaux global.


### Mobs legacy mono-primitives (lot R2b) — Goblin / Giant / Fox

Le lot R2b raccorde les `GlbModel` legacy **mono-primitive** (Goblin, Giant,
Fox — `mesh: GlbMeshData` unique) au même chemin skinning GPU R2 : mêmes
buffers persistants, même VS, **UN draw instancié par type**, palette par
instance = `pose.joint_palette` de `glb_pose_clip_at` / `glb_pose_clip_named_at`,
référence CPU = `glb_skin`. Le builder legacy est **pur** et réutilise les
helpers partagés de `gpu_model_build` (`gpu_pack_skin_vertex`,
`gpu_append_indices`) — mêmes validations, indices **dans l'ordre** rebasés à
zéro, `joint_count = skin_joints.len()`. Fox non indexé à la source : le
loader a déjà créé des indices séquentiels et des normales générées
(`normals_generated`) — préservés tels quels.

```blood
// une fois, au chargement (pur, testable sans GPU) :
let data = sang.gpu_model_build_legacy(model)?   // GlbModel -> GpuModelData
let model_id = sang.gpu_upload_model(data)
defer sang.gpu_free_model(model_id)              // AVANT gpu_detach()
// à chaque frame :
sang.gpu_begin_frame()
let pose = sang.glb_pose_clip_at(model, clip, t)?
let _ = sang.gpu_submit_instance(model_id, sang.model_matrix(tr), tr.tint, pose.joint_palette.view_of())
```

| Item | Signature |
|---|---|
| `gpu_legacy_default_material` | `() -> GpuModelMaterial` — bleu-gris (0.55, 0.68, 0.78) linéaire, rugosité 0.8, métal 0, **simple-face** (flags = 0) : proche de l'apparence du chemin 2D historique (`model_face_color`) et de son culling backface |
| `gpu_model_build_legacy` | `(model: GlbModel) -> GpuModelData fails { GlbError }` — **pur** : primitive unique → GpuSkinVertex 96 o, indices dans l'ordre rebasés à zéro, `joint_count = skin_joints.len()`, matériau = `gpu_legacy_default_material()` ; échoue `.NoSkin` si pas de skin, `.BadJointIndex` selon la même règle que `gpu_model_build` |
| `gpu_model_build_legacy_with` | `(model: GlbModel, material: GpuModelMaterial) -> GpuModelData fails { GlbError }` — variante à matériau explicite (pour le futur lot PBR) |

**Limites honnêtes R2b** (mises à jour R3A puis R6) : le matériau glTF de la
primitive unique est **parsé depuis R3A** (`GlbMeshData.material` +
`has_base_color_texture`, voir section R3A) ; `gpu_model_build_legacy` garde
le défaut explicite ci-dessus, `gpu_model_build_legacy_with` et
`gpu_legacy_material_for` utilisent le matériau parsé. Depuis R6,
`gpu_model_build_legacy_textured` utilise le matériau glTF parsé **avec**
l'atlas samplé (flag viewer `--textures`) : les UV réels sont packés et la
baseColorTexture est résolue/uploadée/liée — sans `--textures`, le repli
documenté sur la couleur du défaut demeure (**aucune parité de texture
prétendue** hors flag) ; simple-face par
défaut (proche du culling legacy, mais le chemin 2D ombrageait les backfaces
avec une normale flippée — différence visuelle possible sur meshes ouverts) ;
alpha hors scope ; resize VP appelant (inchangé) ; les
assets n'ont pas la même unité (Fox exporté ~75 unités de haut / ~141 de long
vs Cyborg ~2) — le viewer `--lineup-demo` normalise les tailles **par hauteur**
via `ModelTransform.scale` (appliqué après le skinning), c'est une mise en
scène de preuve, pas une règle de jeu.

**Preuves mesurées R2b** (scripts/verify, assets versionnés — absence d'un
asset = échec explicite, jamais de skip) : équivalence GPU vs CPU `glb_skin`
par readback compute — goblin 28 échantillons (7 clips × 4 temps) × 2738
vertices max |Δp| = 4.8e-7 ; giant 28 × 3158 max |Δp| = 9.5e-7 ; Fox 12
(3 clips × 4) × 1728 max |Δp| = 1.5e-5 (positions ~141 unités : erreur
absolue float32 plus grande, reste 6× sous la tolérance 1e-4) ; max |Δn| =
1.8e-7 partout ; `draws == 1` pour 4 instances de chaque mob ; `bytes_frame`
suit la formule par nombre de joints (goblin/giant 12 joints : 128 + 4×96 +
4×12×64 = 3584 ; Fox 24 joints : 6656) ; lineup mixte 1 Cyborg + 4 Goblin +
4 Fox + 4 Giant = 13 entités, **draws = 4** (un par type), bytes_frame =
16736 ; runs natifs 12 instances par mob et lineup windowed : presents ==
attempts (~60 FPS vsync, lineup mailbox ~3800 presents/s).

## HDR offscreen + G-buffer deferred + PBR direct (lot R3A) — `gpu_hdr.blood`, `hdr_math.blood`, `gpu_renderer.c`

Flag viewer `--hdr-pbr` (ne remplace jamais `--gpu-3d`/`--gpu-skinning` ;
désactivé, le chemin forward R1/R2 est strictement inchangé, probe
0.5 linéaire → 188 compris). À l'activation, la passe 3D du pre-pass enchaîne
**TROIS passes explicites** sur le même `WGPUDevice`/queue/target que le host
ui, AVANT la passe UI (loadOp Load par-dessus, inchangée) ; le headless
emprunte ce même chemin :

1. **geometry → G-buffer** offscreen possédé par SANG : GB0 RGBA16Float
   (normale monde .xyz + roughness .w), GB1 RGBA16Float (baseColor linéaire
   .rgb + metallic .a), GB2 RGBA16Float (émissif linéaire HDR .rgb > 1
   préservé + flags .a), + Depth32Float (RenderAttachment|TextureBinding).
   Fallback documenté si RGBA16Float refusé : RGBA32Float (même layout,
   sampleType UnfilterableFloat). Échec des deux : erreur explicite +
   fail-closed (clear), jamais de forward déguisé. 4 attachments (limite
   défaut 8). Le skinning GPU/instancing R2 fonctionne dans cette passe.
2. **deferred lighting → `hdr_color`** offscreen RGBA16Float (fallback
   RGBA32Float), usage RenderAttachment|TextureBinding|CopySrc : couleur
   **LINÉAIRE HDR finale** (ambient + Σ lumières + émissif), **SANS
   exposition ni tonemap**. Le fond (depth ≥ 1) y écrit `clear_color`
   linéaire — le composite tonemap TOUTE l'image, fond compris (choix
   documenté, révisé en review). Jamais lié en texture ET attachment dans la
   même passe.
3. **composite fullscreen → target view du host** : exposition + tonemap
   **ACES fitted (Narkowicz)** par canal, sortie **linéaire** vers la vue
   sRGB du host (encodage matériel une seule fois). Les vues debug lisent le
   G-buffer directement et **bypassent** le tonemap.

G-buffer + `hdr_color` recréés au resize (compteur `gpu_hdr_info.recreations`),
libérés dans `release_hdr` y compris les chemins d'échec. Draw calls : +2
fullscreen par frame HDR (lighting + composite) — documenté, pas caché.

**Clarification sRGB (review R3A)** : le probe 0.5 linéaire → octet **188**
reste valable sur les chemins **forward** R1/R2 (sans tonemap) et sur les
vues debug qui bypassent le tonemap (linéaire direct vers la vue sRGB). Sur le
chemin **HDR final**, ACES(0.5) = 0.61630695 donc la sortie attendue est
sRGB(0.61630695) ≈ **206**, PAS 188 — vérifié contre Python indépendant
(sonde `hdr.srgb` du viewer + `scripts/verify`).

| Item | Signature |
|---|---|
| `GpuLight` | `@repr(C) @derive(Copy)`, 64 o = 4 × math.Vec4 : `pos_range` (xyz position, w range), `dir_cone` (xyz direction, w cos_inner spot), `color_intensity` (rgb linéaire, a intensité), `params` (x type 0=point/1=directionnel/2=spot, y cos_outer, z enabled, w pad) — layout prouvé mot à mot par `gpu_hdr_debug_read_light` |
| `gpu_light_directional` | `(dir_vers_lumière: Vec3, color: Vec3, intensity: f32) -> GpuLight` — direction normalisée |
| `gpu_light_point` | `(pos: Vec3, color: Vec3, intensity: f32, range: f32) -> GpuLight` |
| `gpu_light_spot` | `(pos: Vec3, dir_axe: Vec3, color: Vec3, intensity: f32, range: f32, inner_rad: f32, outer_rad: f32) -> GpuLight` — cos via `std.f32.cos` |
| `gpu_hdr_set_enabled` | `(on: bool) needs { GpuHost }` — à activer AVANT les frames HDR |
| `gpu_hdr_set_lights` | `(lights: [GpuLight]) -> bool` — 64 max, faux + `gpu_last_error` si invalide |
| `gpu_hdr_set_inv_view_proj` | `(m: Mat4)` — `math.Mat4.try_inverse(vp)` côté appelant, re-soumis à chaque changement de caméra |
| `gpu_hdr_set_clip_planes` | `(near: f32, far: f32)` — POUR LES VUES DEBUG depth uniquement (défauts 0.1/100), sans effet sur le lighting |
| `gpu_hdr_set_exposure` / `gpu_hdr_set_ambient` / `gpu_hdr_set_tonemap` | exposition (>0 sinon 1.0) ; ambient rgb + intensité (diffus seulement, ×(1−metallic)) ; ACES seul (toute autre valeur retombe sur ACES, documenté) |
| `gpu_hdr_set_debug_view` | `(view: u64)` — 0 FINAL, 1 NORMAL, 2 ALBEDO, 3 DEPTH (formule **perspective**), 4 EMISSIVE (HDR÷4 pour l'affichage), 5 METALLIC, 6 ROUGHNESS, 7 DEPTH_ORTHO (formule **orthographique**) ; 8 SHADOW, 9 PCF, 10 VOLUME seul (R21) ; hors plage → FINAL |
| `gpu_hdr_info` | `() -> GpuHdrInfo` (10 champs : enabled, ready, gbuf_w/h, recreations, gbuf_format, light_count, debug_view, hdr_color_ready, hdr_color_format) |
| `gpu_hdr_debug_read_hdr_color` | `(x: u64, y: u64) -> (f32, f32, f32, f32)` — texel de `hdr_color` **AVANT tonemap** (décodage half si RGBA16Float) ; à appeler **APRÈS le present** de la frame (copie soumise sur la queue après elle) ; bande de 32 texels **bornée aux dimensions** (largeur <32 et bord droit gérés, bytesPerRow 256/512 aligné) ; hors dimensions → (0,0,0,0) fail-closed |
| `hdr_depth_view` | `(z, near, far, orthographic: bool) -> f32` (pur, `hdr_math.blood`) — miroir testé des deux formules de vue depth : perspective `lin=(n·f)/max(f−z·(f−n),1e-6)`, ortho `lin=n+z·(f−n)` (depth WebGPU déjà linéaire en ortho), retour `lin/f` **clampé [0,1]** (annulation f32 près de z=1 bornée à l'affichage) ; la projection est un **choix explicite de l'appelant**, jamais déduite |

**Matériaux legacy parsés (R3A, textures samplées depuis R6)** : `GlbMeshData` porte désormais
`pub material: GlbMaterial` + `pub has_base_color_texture: bool`, remplis par
`glb_load_model` via `legacy_material(root, prim)` — baseColorFactor /
metallicFactor / roughnessFactor / emissiveFactor ×
**KHR_materials_emissive_strength** / doubleSided. Les **textures sont
signalées** (flag + index parsé depuis R6), pas refusées — goblin/giant/Fox ont tous une
baseColorTexture atlas. `gpu_legacy_material_for(model) -> GpuModelMaterial` :
facteurs parsés ; si `has_base_color_texture`, base_color = défaut bleu-gris
**hors `--textures`** (l'albédo réel est dans l'atlas) — avec `--textures`
(lot R6), `gpu_model_build_legacy_textured` sample l'atlas réellement ;
**aucune parité de texture prétendue hors flag**. Extensions ignorées documentées : KHR_materials_sheen (cyborg),
KHR_lights_punctual (spots "area_*" du cyborg — non parsés, rig propre) ;
pas de sheen/textures prétendus.

**Maths PBR** (`hdr_math.blood`, miroir exact du WGSL) : GGX D, Smith G
(k = alpha/2), Fresnel Schlick (F0 = mix(0.04, base, metallic)), diffus
energy-conserving kd = (1−F)(1−metallic), attenuation 1/d² × fenêtre
clamp(1−(d/range)⁴,0,1)², cone spot smoothstep(cos_outer, cos_inner),
ACES fitted. Testée contre des valeurs **Python f64 indépendantes**
(`hdr_math_tests.blood`, tol rel 1e-5 ; cas mirror chrome rel 2e-2 documenté —
sensibilité du pic spéculaire en f32).

**Preuves mesurées R3A** (`scripts/verify`, tout asserting) : référence Python
**indépendante** de toute la chaîne (caméra look_at_rh/perspective_rh_zo,
projection des sondes au pixel exact, reconstruction du point monde par
rayon centre-pixel ∩ sol, BRDF + attenuation + cone + ambient + ACES + sRGB)
comparée aux pixels GPU sur 6 presets de lumières × 4 sondes — **écart
maximal 1 octet/255** (tol assert 4) ; `hdr_color` relu pré-tonemap :
émissif (0, 2.0, 4.0) survit en HDR (b = 4.0 > 3) même avec 0 lumière ;
bracket exposition 1.0 vs 0.25 : `hdr_color` **bit-identique**, pixel final
différent (l'exposition n'agit qu'au composite) ; inégalités physiques :
key on/off (ground_front 122 vs 6), pool spot borné (rim éclaire
ground_front 45, pas ground_back 6), déplacement rim→rim_moved **échange les
pools** (front 45→6, left 6→39) ; `hdr.srgb` = 206 = sRGB(ACES(0.5)) Python ;
resize 640×480→800×600→640×480→**24×16** (<32 texels : readback borné relit
le clear (0.02, 0.025, 0.04) en half, hors-dimensions fail-closed)→640×480,
recreations 1/2/3/4, sondes finales identiques ; vues debug normal/albedo/
depth/emissive/metallic/roughness capturées ; lineup HDR draws = 6
(4 geometry + lighting + composite), bytes_frame = 16736 + 144 + 3×64 =
17072 ; natif `--hdr-pbr` presents == attempts (~1390/3 s) et lineup HDR
(~1334/3 s). Formule bytes_frame HDR : 128 (VP) + R1 + R2 + **144**
(uniform deferred) + lights×64 — scène démo : 3872 + lights×64 (4064 à
3 lumières).

**Limites honnêtes R3A** : pas de bloom/glow, pas d'area
lights LTC, pas de GI/réflexions/environnement (lots SÉPARÉS — les métaux
ne reflet que les highlights directs, pas d'IBL) ; ambient diffus seulement ;
un seul tonemap (ACES) ; 64 lumières max ; UV réels lus depuis R6 mais
échantillonnage baseColor opt-in via `--textures` (lot R6 — hors flag,
comportement R3A inchangé, prouvé bit-identique par A/B SHA-256) ;
alpha/transparence hors scope ; resize : VP + inv_view_proj +
clip planes à re-soumettre par l'appelant ; fond tonemappé comme le reste
(choix documenté) ; vues debug depth : deux formules explicites
(perspective/ortho) choisies par l'appelant ; wgpu valide en panic (SIGABRT)
les erreurs de format/binding — les formats sont validés à la création.
Les ombres ont été ajoutées par le lot **R4A** ci-dessous (directionnelle
uniquement) ; point/spot shadows restent hors scope.

## Shadow map directionnelle + PCF 3×3 (lot R4A) — `gpu_shadow.blood`, `gpu_renderer.c`

Flag viewer `--shadows`, **combiné à `--hdr-pbr`** (refusé seul). Sans lui,
tous les chemins R1/R2/R2b/R3A sont strictement inchangés — prouvé
**byte-à-byte** : le PNG `hdr-all` ombres OFF régénéré avec le binary R4A est
SHA-256-identique à la référence R3A d'avant R4A
(`3013114f7f0026716992bd0753c95b2526be642a2b8fc383d4e0651adfe6a675`, asserté
dans `scripts/verify`).

**Architecture** : UNE light directionnelle désignée *shadow-caster* ; une
shadow map **Depth32Float** possédée par SANG (taille configurable bornée
[256, 4096], défaut 1024), usage RenderAttachment|TextureBinding,
`sampler_comparison` (LessEqual, nearest, clamp-to-edge). Une passe
**depth-only** (fragment NULL, cullMode None) est encodée **AVANT la
geometry pass** du G-buffer, sur le même device/encoder, avec les **VRAIS
vertex shaders** R1 (`vs_main`) et R2 (skinning 4 influences + palettes par
instance) — l'ombre suit donc l'animation. Les uniformes shadow sont des
**buffers séparés** (`shadow_uni_buf` 128 o layout `SangGpuFrame` avec
`view_proj = light_vp` + `shadow_params_buf` 96 o) : jamais d'écrasement du
VP caméra entre deux passes du même encoder. Dans le deferred lighting,
`shadow_visibility()` reconstruit la position monde comme R3A, la transforme
par `light_vp`, applique **normal-offset + biais constant**, puis un **PCF
3×3 manuel** (`textureSampleCompareLevel`, 9 taps) ; le résultat multiplie
**UNIQUEMENT la contribution directe du caster** — ambient, émissif et
autres lumières inchangés (sondes hors ombre bit-identiques on/off).

**Light camera** : orthographique explicite construite par la fonction pure
`gpu_shadow_light_vp(target, dir_vers_lumière, distance, half_extents, near,
far)` (`math.Mat4.look_at_rh` + `orthographic_rh_zo`, up = Y sauf |dir.y| >
0.99 → X, dégénéré → IDENTITY) — testée contre des valeurs **Python f64
indépendantes** (16 floats column-major, tol 1e-6).

| Item | Signature |
|---|---|
| `gpu_shadow_set_enabled` | `(on: bool) needs { GpuHost }` |
| `gpu_shadow_set_caster` | `(index: u64)` — index dans la table `GpuLight` ; doit désigner une directionnelle (`params.x == 1.0`) |
| `gpu_shadow_set_light_vp` | `(m: [f32; 16])` — typiquement `gpu_shadow_light_vp(...)`, re-soumis à chaque frame |
| `gpu_shadow_set_params` | `(bias: f32, normal_offset: f32, near: f32, far: f32)` — biais constant + normal-offset en unités depth/monde ; invalides (biais < 0, near ≥ far) ignorés, défauts conservés |
| `gpu_shadow_set_size` | `(size: u64)` — borné [256, 4096], **hors bornes ignoré** (défaut 1024 conservé) ; un changement de taille en cours de session **recrée** la map (compteur `recreations`) |
| `gpu_shadow_stats` | `() -> GpuShadowStats` (`@derive(Copy)`, 8 champs : shadow_draws, shadow_indices, size, recreations, ready, enabled, caster, error) — stats **SÉPARÉES** de la passe couleur |
| `gpu_shadow_debug_read` | `() -> [u64; 27]` — état stagé relu mot à mot (light_vp 16 + params 4 + params2 4 + enabled/caster/size 3), layout prouvé par test |
| `gpu_shadow_light_vp` | pure, voir ci-dessus |
| `gpu_shadow_coord` | `(light_vp, point_monde) -> Option<(u, v, z)>` — pure, testée vs Python |
| `gpu_shadow_pcf3x3` / `gpu_shadow_pcf3x3_uv` | pures — miroir testé du WGSL ; `*_uv` gère les **bords** : chaque tap hors [0,1] contribue **1.0 (éclairé)**, jamais de clamp-to-edge réutilisant la depth du bord ; `z_ref` hors [0,1] après biais → 1.0 |
| Constantes | `GPU_DEBUG_SHADOW_MAP = 8`, `GPU_DEBUG_SHADOW_VIS = 9` (vues debug `--hdr-debug shadow-map` / `shadow-vis`), `GPU_SHADOW_SIZE_DEFAULT/MIN/MAX` = 1024/256/4096, `GPU_ERR_SHADOW = 10` |

**Biais par défaut justifié par la mesure** (sweep dans `scripts/verify`,
métrique ROI image sur le sol éclairé vs référence ombres-off) : biais
constant **0.002** + normal-offset **0.02**. À normal-offset 0 : **100 %**
des octets du sol éclairé diffèrent (écart max 62) — acné massive ; 0.005 :
49.8 % ; **0.02 : 0 octet différent (propre)**. À offset 0.02, biais 0.05 :
la sonde de contact se **détache** (retour à la valeur ombres-off =
peter-panning) et le ROI d'ombre rétrécit (24.0 % → 23.0 %) ; offset 0.2 :
21.4 %. Le défaut est dans la zone mesurée propre, 25× sous le seuil de
peter-panning, avec le contact encore ombré.

**Échec explicite (fail-closed visible)** : si `--shadows` est demandé et que
le caster est absent/non directionnel ou que la création de la map échoue,
le pre-pass pose `last_error = GPU_ERR_SHADOW (10)`, encode un **clear** et
s'interrompt AVANT les uploads ; le viewer imprime
`FAILED (ombres demandées mais erreur shadow=10…)` et sort avec **code 6**.
Jamais de rendu silencieux sans ombre quand elles sont demandées. Le bind
group « dummy » (visibilité 1.0) n'existe que quand les ombres sont OFF.

**Stats et bytes** : `gpu.shadow draws=2 indices=11862` (1 draw R1 fusionné
+ 1 draw R2 instancié, mêmes indices que la passe couleur), comptés
**séparément** des draws couleur. `bytes_frame` : **+240** quand la passe
shadow tourne (128 frame shadow + 112 params shadow depuis R4B — `params3`
16 o pour PCSS ; **+224** en R4A avec 96 o) — scène démo HDR :
4064 + 240 = **4304** (4288 en R4A). La shadow map n'est **pas recréée au resize écran**
(prouvé : `recreations` reste 1 à travers 640×480→800×600→640×480→24×16→
640×480) ; elle est recréée uniquement sur changement de config explicite
(étape 6 du `--hdr-resize-demo` : taille 1024→2048 → `recreations` 1→2).

**Preuves mesurées R4A** (`scripts/verify`, tout asserting) : sondes dans
l'ombre assombries on vs off (shadow_a (139,144,155)→(50,63,85), shadow_b
(125,127,132)→(14,17,24), contact (157,167,182)→(93,113,143)) ; sondes
hors ombre, émissif (1,245,252) et fond tonemappé (206) **bit-identiques** ;
lumière déplacée (`key_moved`) : shadow_a redevient éclairé
((50,63,85)→(122,123,128) ≈ lit_a) — l'ombre change de côté ; PCF aux
bords : `--shadow-extents 0.3` → shadow_b hors frustum éclairé
**bit-exact** valeur off ; sweep biais ci-dessus ; resize ci-dessus ; natif
`--hdr-pbr --shadows --run-ms 3000` : presents == attempts (~1750/3 s),
draws 4 couleur + 2 shadow, bytes_frame 4288 (mesure R4A — 4304 depuis R4B),
~585 fps / ~1.71 ms par frame
wall (pas de timestamps GPU — R4B) ; coût mesuré des ombres vs off :
~630 → ~585 fps (−7 %), +224 octets/frame (chiffres R4A ; le FPS wall R4B,
sensible à la charge machine, est documenté dans la section R4B ci-dessus). Captures inspectées
(`out/hdr/`) : shadow-off/on (ombre portée nette à droite, contact aux
pieds), shadow-key-moved (ombre à gauche), shadow-map (diamant du sol vu de
la lumière + silhouette), shadow-vis (silhouette noire de l'ombre),
shadow-vis à `--shadow-time 0.0` vs `0.9` **différents** (l'animation
pilote l'ombre), shadow-acne (moiré d'acné sur tout le sol), shadow-peterpan
(ombre détachée des pieds), shadow-default (sol propre, ombre attachée).

**Limites honnêtes R4A** : **une seule** directionnelle caster (pas de
point/spot shadows) ; biais **constant + normal-offset** (pas de
slope-scale) ; **PCF 3×3 manuel** (pas PCSS/contact shadows — R4B) ; hors
shadow map ou `z_ref` hors [0,1] → **éclairé** (comportement sûr documenté,
pas de NaN) ; pas de recréation au resize écran (par conception) ; lineup
R2b **sans ombres** en R4A ; pas de timestamps GPU (temps GPU non mesuré —
R4B) ; la mémoire GPU de la map (4 MiB à 1024²) n'apparaît pas dans le RSS
CPU ; taille hors bornes ignorée silencieusement côté C (le viewer avertit) ;
`wgpuQueueWriteBuffer` ne peut pas changer un uniforme entre deux passes du
même encoder — d'où les buffers shadow séparés.

## PCSS directionnel + timestamps GPU (lot R4B) — `gpu_pcss.blood`, `gpu_timing.blood`, `gpu_renderer.c`

Deux ajouts **activés uniquement par flag explicite** ; sans eux, les chemins
R4A sont strictement inchangés — prouvé **byte-à-byte** dans `scripts/verify`
(ombres off `3013114f…`, PCF shadow-on `bfc32edf…`, acne/peter-pan inchangés).

**PCSS directionnel** (`--shadow-pcss`, combiné à `--hdr-pbr --shadows`) :
le mode PCF 3×3 R4A reste le **défaut** ; PCSS est un mode explicite
(`gpu_shadow_set_mode(GPU_SHADOW_MODE_PCSS)`). Pour une lumière
directionnelle **orthographique**, la pénombre est proportionnelle à la
**distance monde receiver→blocker** × `softness` (＝ tan du demi-angle
source, 0.01 ≈ 0.573°), convertie en texels par `monde_par_texel`
(= 2·half_extents / shadow_size, recalculé à chaque frame) — **jamais** la
formule perspective `(zr−zb)/zb` d'une point light. Chaîne : blocker search
grille **4×4** dans le carré de rayon `max_radius` (taps hors map ignorés,
pas des blockers) → profondeur **moyenne** des blockers → rayon
`clamp(Δd_monde·softness / monde_par_texel, 1.0, max_radius)` → filtrage à
rayon variable sur **8 échantillons disque FIXES** (`gpu_pcss_disk`) —
**la qualité n'est PAS configurable** (8 échantillons fixes, assumé et
documenté). Contact (blocker proche) = rayon minimal net ; blocker lointain
= ombre plus douce. Comportements conservés : normal-offset/biais R4A, taps
hors map → **éclairé**, `z_ref` hors [0,1] → 1.0, **aucun blocker →
visibilité 1.0 exacte**. Le WGSL dispatche PCSS par early-return en tête de
`shadow_visibility` — le code PCF en dessous est **textuellement identique**
(leçon FMA R4A). Preuves : maths pures testées contre Python f64 indépendant
(`gpu_pcss_tests.blood`, largeurs de transition mesurées 2/5/13 texels
contact/moyen/lointain) ; lab GPU synthétique (`--shadow-lab
[--shadow-lab-height f]`) : transition PCF=1 sonde vs PCSS=6 sondes à
h=1.2, contact PCSS=0 à h=0.15 ; zones franches GPU vs Python 131/131
exactes.

| Item | Signature |
|---|---|
| `gpu_shadow_set_mode` | `(mode: u64)` — `GPU_SHADOW_MODE_PCF`=0 (défaut) / `GPU_SHADOW_MODE_PCSS`=1 |
| `gpu_shadow_set_pcss` | `(softness: f32, monde_par_texel: f32, max_radius_texels: f32)` — re-soumis à chaque frame par le viewer |
| `gpu_shadow_pcss_radius_texels` | pure — rayon en texels (formule ortho ci-dessus), bornes [1.0, max] |
| `gpu_shadow_pcss_blocker_search` | pure — `(profondeur_moyenne_blockers, count)` sur les depths d'une région |
| `gpu_shadow_pcss_filter` / `gpu_shadow_pcss_visibility` | pures — miroir testé du WGSL (visibilité complète : search + rayon + filtre) |
| `gpu_pcss_disk` | pure — `(x, y)` du i-ème échantillon disque (8 fixes) |
| Constantes | `GPU_PCSS_MIN_RADIUS_TEXELS`=1.0, `GPU_PCSS_DISK_COUNT`=8, `GPU_PCSS_SEARCH_GRID`=4 ; `SangGpuShadow` étendu à **112 o** (`params3` offset 96 : mode, softness, monde_par_texel, max_radius) ; `gpu_shadow_debug_read` retourne **31 mots** (positions R4A 0–26 préservées) |
| Flags viewer | `--shadow-pcss`, `--shadow-softness <f>` (défaut 0.01), `--shadow-max-radius <f>`, `--shadow-lab [--shadow-lab-height <f>]` |

**Timestamps GPU réels** (`--gpu-timings`, avec `--hdr-pbr` fenêtré) : le
device du host ui active les features `TimestampQuery` +
`TimestampQueryInsideEncoders` **uniquement si l'adapter les supporte**
(changement vendor minimal conditionnel dans `vendor/ui/linux/wgpu_linux.c`,
documenté dans `vendor/NOTICE.md`, verify-host 26/26 plain + scrub). Côté
renderer : QuerySet Timestamp (5 writes dans le pre_pass : avant shadow,
après shadow, après G-buffer, après lighting, après composite) + ResolveQuerySet
**dans le même encoder** ; `wgpuQueueGetTimestampPeriod` (1.0 ns/tick sur la
machine de dev). Le readback est **à la demande, APRÈS present**, sur la
**dernière frame résolue** — buffer MapRead temporaire + attente heap à 2
refs (pattern `SangMapWait` éprouvé, pas de UAF sur callback tardif) ; les
ticks sont **validés en ordre t0≤t1≤…≤t4 et period>0 AVANT** de poser
`last_valid` (sinon `last_error=TIMING`, retour 0) — jamais de sous-flux u64
silencieux. `period==0` ⇒ non supporté ; `set_enabled(true)` avant l'init
du device sans les features ⇒ `last_error=TIMING` à l'init et le viewer sort
non zéro. **Le readback synchrone perturbe la cadence** (documenté) : les
chiffres mesurent le temps GPU des passes 3D, **sans le pass UI ni le
present** ; pas de promesse de FPS. Stats robustes frame-pacing : lot ultérieur.

| Item | Signature |
|---|---|
| `gpu_timing_set_enabled` | `(on: bool) needs { GpuHost }` |
| `gpu_timing_info` | `() -> GpuTimingInfo` (supported, ready, period_ns, last_valid) |
| `gpu_timing_read` | `() -> bool` — readback de la dernière frame résolue (après present) |
| `gpu_timing_pass_ns` | `() -> GpuTimingPassNs` (shadow_ns, gbuffer_ns, lighting_ns, composite_ns, total_ns) |
| `gpu_timing_durations_ns` | **pure** — 5 ticks + period → durées ns ; **garde anti-underflow** : ticks désordonnés ou period≤0 → toutes nulles |
| `gpu_timing_percentile` | pure — percentile nearest-rank sur copie triée |
| Constantes | `GPU_ERR_TIMING = 11` |

**Limites honnêtes R4B** : PCSS = **8 échantillons fixes, qualité non
configurable** ; pas de point/spot shadows, pas d'area lights, pas de
glow/GI/SSR ; timestamps = preuve de fonctionnement + échantillons (médiane
p50 relevée ~1.7–2.1 ms total selon charge machine), **pas** une validation
de performance — le FPS wall est sensible à la charge CPU de la machine
(constaté ~630→~260 fps entre R4A et R4B **sans** que le changement vendor
en soit la cause, prouvé par test contrôlé features off) ; le readback de
debug perturbe la cadence.

## Bloom HDR dans le pre-pass (lot R5) — `gpu_bloom.blood`, `gpu_renderer.c`

Un vrai bloom HDR **dans la passe 3D existante**, inséré entre le lighting et
le composite du chemin deferred R3A — **AVANT la passe UI** (le hook
headless-only `blood_linux_post_next` n'est PAS utilisé, aucun faux glow
dessiné dans le HUD, pas de second owner `sang::gpu`). Chaîne de passes
(fullscreen triangles, même device/encoder/queue que le pre-pass) :

`lighting → hdr_color` (R3A inchangé) → **bright** (seuil soft-knee sur
`hdr_color`, cible demi-résolution) → **flou séparable 9 taps H puis V**
(demi, ping-pong) → **downsample box 2×2** (quart) → **flou séparable 9 taps
H puis V** (quart, ping-pong) → **composite+glow** : `hdr + (glow_demi×0.6 +
glow_quart×0.4) × intensité` **AVANT exposition + tonemap ACES** → target
host → passe UI par-dessus (inchangée).

**DÉSACTIVÉ par défaut** (`--bloom`, combiné à `--hdr-pbr`) : sans activation,
le chemin R3A/R4A/R4B est **strictement inchangé** — mêmes modules WGSL,
mêmes pipelines, mêmes bind groups, mêmes uploads — prouvé **byte-à-byte**
par SHA-256 dans `scripts/verify` (ombres off `3013114f…` régénéré à
l'identique avec le binary R5). Le composite+glow vit dans un **module et un
pipeline SÉPARÉS** (`fs_composite_bloom`, layout groupes 0/1 réutilisés +
groupe 2 bloom) : le module composite R3A d'origine n'est jamais modifié.
Les **vues debug bypassent le bloom** comme elles bypassent le tonemap
(pipeline R3A d'origine conservé, draws restent 4). Une **seule écriture
d'uniforme par frame** (les queue writes wgpu sont ordonnés AVANT la
soumission — impossible de re-écrire entre deux passes du même encoder) :
direction H/V et échelle demi/quart sont des **entry points WGSL distincts**.
Le flou utilise `textureLoad` + clamp aux bords (**aucun sampler** —
fonctionne aussi sur le fallback RGBA32Float non filtrable). Échec de
création des ressources bloom → `last_error=BLOOM (12)` + fail-closed
(clear), détecté explicitement par le viewer — jamais de pseudo-glow
silencieux.

Compteurs quand le bloom est actif (mesurés, assertés dans verify) :
**draws 4 → 10** (+6 passes fullscreen), **bytes_frame +64** (uniforme
`SangGpuBloomFrame`, une écriture par frame) ; `bytes_static` inchangé.
Côté timestamps R4B, le temps GPU du bloom tombe dans le segment
« après lighting → après composite » (writes 3→4 inchangées).

Preuves : maths pures miroir du WGSL testées contre Python f64 indépendant
(`gpu_bloom_tests.blood`, 6 tests : soft-knee avec références Python,
poids 9 taps somme=1/symétrie/décroissance, convolve9, combine,
scale_dims cas limites, layout config stagée C + validation des setters) ;
A/B headless même scène/mêmes poses (`--hdr-pbr` vs `--hdr-pbr --bloom`) :
51582/307200 pixels modifiés (16,79 %), **tous éclaircis, 0 assombri**
(glow additif), delta max canal 199, différences localisées (bbox autour de
l'émissif et du personnage), coins identiques, sonde émissive
(1,245,252) → (2,251,255), **`hdr_color` relu identique** (le glow est
ajouté dans le composite, pas dans le lighting) ; interop `--bloom
--shadows` (bytes_frame +240+64, draws shadow séparés inchangés) ;
`--bloom` sans `--hdr-pbr` refusé explicitement (exit 2).

| Item | Signature |
|---|---|
| `gpu_bloom_set_enabled` | `(on: bool) needs { GpuHost }` — défaut **false** ; n'a d'effet que dans le chemin HDR deferred, vue FINAL |
| `gpu_bloom_set_params` | `(threshold: f32, knee: f32, intensity: f32)` — défauts 1.0 / 0.5 / 1.0 ; non fini ou négatif → ignoré |
| `gpu_bloom_set_shape` | `(weight_half, weight_quarter, radius_half, radius_quarter: f32)` — défauts 0.6 / 0.4 / 2 / 2 ; rayons entiers bornés [1, 8], valeur fractionnaire → ignorée (jamais tronquée dans WGSL) |
| `gpu_bloom_info` | `() -> GpuBloomInfo` — config stagée relue mot à mot côté C (layout prouvé sans GPU) + enabled/ready |
| Maths pures | `gpu_bloom_soft_knee`, `gpu_bloom_bright`, `gpu_bloom_convolve9`, `gpu_bloom_combine`, `gpu_bloom_scale_dims` — miroir exact du WGSL |
| Constantes | `BLOOM_W0..W4` (poids 9 taps classiques, somme = 1 — **pas** une gaussienne σ=2 normalisée exacte), `BLOOM_RADIUS_MIN/MAX` = 1/8 ; `GPU_ERR_BLOOM = 12` ; `SangGpuBloom` 32 o stagé, `SangGpuBloomFrame` 64 o uploadé |
| Flags viewer | `--bloom`, `--bloom-threshold <f>`, `--bloom-knee <f>`, `--bloom-intensity <f>` (requiert `--hdr-pbr`) |

**Limites honnêtes R5** : 2 échelles seulement (demi + quart, pas de
pyramide à N niveaux) ; poids de flou fixes (9 taps classiques) ; pas de
bloom sur le chemin forward R1/R2 (`hdr_color` n'existe qu'en deferred) ;
brightness = canal max (pas de luminance pondérée) ; échantillonnage
`textureLoad` au texel le plus proche, sans sampler linéaire — des marches
peuvent donc rester visibles dans le halo de grands aplats émissifs ; pas de
ray tracing matériel (GTX 960, `ray_query=0`) ; le bloom n'est pas activé par défaut —
les captures A/B ci-dessus justifient le rendu, mais le défaut reste OFF
pour préserver la non-régression byte-à-byte des gates existants.

## Textures / UV PBR baseColor (lot R6) — `glb_texture.blood`, `gpu_tex.blood`, `gpu_textures.c`, `gpu_renderer.c`, `viewer/tex_load.blood`

Échantillonnage RÉEL des `baseColorTexture` GLB embarquées (PNG + JPEG),
UV `TEXCOORD_0` lus réellement, conversion sRGB exacte, chaîne de mipmaps
complète, intégration dans les chemins **forward R1/R2** ET **HDR deferred
R3A** (G-buffer texturé), fallback explicite 1×1 pour les modèles sans
texture/UV. **DÉSACTIVÉ par défaut** (`--textures` opt-in) : tous les chemins
R1..R5 sont strictement inchangés sans le flag (non-régression prouvée
bit-à-bit par A/B SHA-256, voir `scripts/verify-r6-textures`).

**Scope honnête** : baseColor UNIQUEMENT. Pas de normalMap /
metallicRoughness / occlusion / emissive texture (refusées explicitement à
`UnsupportedTexture` par le chargeur riggé ; non promises ailleurs).

### Architecture

- `sang/glb.blood` : `read_uvs_at` lit `TEXCOORD_0` (VEC2, count ==
  vertex_count, F32 ou U8/U16 **normalisés** — sinon `BadFieldType`) ;
  champ `uvs: Vec<f32>` sur `GlbMeshData` / `GlbScenePrimitive` /
  `GlbRiggedPrimitive` / `GlbSkinnedRiggedPrimitive` (VIDE si absent —
  jamais d'UV factice) ; `parse_base_color_texture` parse
  `pbrMetallicRoughness.baseColorTexture` (index + `texCoord` validé == 0,
  seul set lu) dans `GlbMaterial.base_color_texture`
  (`GLB_TEXTURE_NONE = 0xFFFF…` si absent). **N2 (phase 3) — deux modes de
  chargement distincts** : les loaders HISTORIQUES (`glb_load_model`,
  `glb_load_model_file`, `glb_load_rigged_scene`, `glb_load_rigged_scene_file`,
  `glb_load_scene` — signatures inchangées) sont le comportement pré-R6
  EXACT : TEXCOORD_0 ignoré **sans même être validé**, baseColorTexture non
  validée (booléen `has_base_color_texture` + placeholder bleu-gris
  inchangés), scène statique ET riggée historiques conservent le refus de
  textures de `scene_material`/`scene_reject_textures` ; les loaders
  TEXTURÉS (`glb_load_model_textured`, `glb_load_model_file_textured`,
  `glb_load_rigged_scene_textured`, `glb_load_rigged_scene_file_textured`)
  sont stricts (UV validés + baseColorTexture validée) et utilisés
  UNIQUEMENT par le chemin viewer `--textures` (câblage : OFF → historique,
  ON → texturé). `glb_load_file` (conteneur) et `glb_resolve_base_color`
  restent l'API de résolution stricte appelée uniquement ON. Pas de variante
  texturée de `glb_load_scene` (le viewer ne texture jamais le chemin
  statique).
- `sang/glb_texture.blood` (NOUVEAU) : résolution validée image/texture/
  sampler — voir table API ci-dessous.
- `sang/gpu_textures.c` (NOUVEAU) : décodage RÉEL PNG (libpng API
  simplifiée) et JPEG (libjpeg `jpeg_mem_src`, gère le progressif SOF2 de
  CesiumMan via handler setjmp) ; conversion sRGB↔linéaire exacte
  (double interne, clamp [0,1], IEC 61966-2-1) ; chaîne de mipmaps COMPLÈTE
  box 2×2 **en espace linéaire** (bords clampés, arrondi half-up
  `floor(x*255+0.5)`). Validé byte-identique à ImageMagick sur les 4 images
  embarquées et à une référence Python f64 indépendante sur tous les niveaux.
- `sang/gpu_tex.blood` (NOUVEAU) : wrappers typés au-dessus du service FFI
  `GpuHost` (codes `GPU_TEX_ERR_*` 1..8, formats `GPU_TEX_FMT_PNG/JPEG`).
- `sang/gpu_skin.blood` : `GpuModelData` porte `mat_gltf_textures`
  (clé = index glTF + 1, 0 = aucune), `mat_slots`, `slot_textures` ;
  **politique d'UV explicite par build (correctif D0)** : les builders
  HISTORIQUES (`gpu_model_build`, `gpu_model_build_legacy`,
  `gpu_model_build_legacy_with`) sont le comportement pré-R6 EXACT —
  UV packés à zéro, AUCUN refus `MissingTexcoord` (sommets bit-identiques
  à l'avant-R6) ; les builders TEXTURÉS (`gpu_model_build_textured`,
  `gpu_model_build_legacy_textured`) packent les UV réels et refusent
  `MissingTexcoord` (43) si un matériau exige une texture sans UV.
  Factorisation : `priv fn …_impl(…, require_uv: bool)` + wrappers publics
  clairs ; `mat_gltf_textures` est remplie dans les DEUX cas (métadonnée
  sans effet de rendu tant que `gpu_model_bind_textures` n'est pas appelé) ;
  `gpu_model_bind_textures`
  (pur, testable sans GPU) mappe les ids GPU aux slots (dédup par texture,
  `GPU_TEX_SLOT_NONE = 0xFFFFFFFF` pour les matériaux sans texture,
  `TooManyModelTextures` 49 au-delà de `GPU_TEX_MAX_SLOTS = 8`) ;
  `gpu_upload_model` → `upload_model_ex` (validation C : slot < 8 ET
  < textures_count, ids résolus — sinon erreur 14, jamais de repli
  silencieux).
- `sang/gpu_renderer.c` : group de bindings texte (18 entrées : uniforme
  tex_info + storage mat_slots + 8 samplers + 8 textures) ; WGSL
  `sample_base_color` avec `textureSampleLevel` (LOD explicite depuis
  dpdx/dy en tête de shader) et early-return `(1,1,1)` sur slot NONE ;
  pipelines texturés forward R1/R2 **et** G-buffer deferred (créés dans
  `sang_gpu_try_init_hdr_format` où `gbuf_fmt` est connu) ; texture
  `RGBA8UnormSrgb` (conversion sRGB matériel à l'échantillonnage) +
  sampler mappé depuis les params glTF ; fallback blanc 1×1 interne ;
  bind group dummy « tout NONE » pour les modèles sans config. **La shadow
  pass n'échantillonne PAS la baseColor** (pipeline inchangé — prouvé par
  A/B bit-identique `--hdr-pbr --shadows` avec/sans `--textures`).
- `viewer/tex_load.blood` (NOUVEAU) : chaîne viewer fail-closed
  (résolution → octets → upload → build texturé → bind), impressions
  `gpu.tex id=… gltf=… mime=… WxH levels=… format=… sampler=…` grep-ables,
  et `tex_static_bytes` (formule EXACTE des octets textures comptés dans
  `stat_bytes_static` : chains de mipmaps + bind groups texte
  `material_count×4 + 128` + dummy 132 + fallback blanc 4).

### API publique (extraits)

| Fonction | Signature / rôle |
|---|---|
| `glb_images` | `(file: GlbFile) -> Vec<GlbImageInfo> fails { GlbError }` — mime + bufferView + longueur validés ; liste vide si pas d'images |
| `glb_image_bytes` | `(file, index) -> Vec<u8> fails { GlbError }` — octets du bufferView (copie possédée) |
| `glb_textures` | `(file) -> Vec<GlbTextureInfo> fails { GlbError }` — source image + sampler optionnel, index validés |
| `glb_sampler` / `glb_sampler_default` | sampler résolu (défauts moteur : mag 9729 LINEAR, min 9987 LINEAR_MIPMAP_LINEAR, wrap 10497 REPEAT) ; filtres/wraps hors enum glTF → `BadSamplerFilter` 48 |
| `glb_resolve_base_color` | `(file, material_index) -> Option<GlbResolvedBaseColor> fails { GlbError }` — chaîne complète texture→image→octets+sampler ; `.None` si le matériau n'en référence pas (chemin facteur-seul) |
| `gpu_upload_texture` | `(bytes, declared_format, sampler) -> u64 needs { GpuHost }` — id générationnel ou 0 (erreur 13 décodage/format, 15 argument, 14 plus de slot) ; décodage + mipmaps C, objets GPU paresseux au pre-pass |
| `gpu_tex_info` / `gpu_tex_read_pixel` / `gpu_tex_count` | debug SANS GPU (copies CPU des niveaux conservées) |
| `gpu_set_textures_enabled` | `(on: bool)` — arme les pipelines texturés ; **défaut false** |
| `glb_load_model` / `glb_load_model_file` | chargement legacy HISTORIQUE pré-R6 exact (N2) : UV ignorés sans validation, bct non validée |
| `glb_load_model_textured` / `glb_load_model_file_textured` | chargement legacy TEXTURÉ strict (N2) : UV validés + bct validée — utilisé uniquement par `--textures` |
| `glb_load_rigged_scene` / `glb_load_rigged_scene_file` | chargement riggé HISTORIQUE pré-R6 exact (N2) : refus total de textures via `scene_material` (comme R5) |
| `glb_load_rigged_scene_textured` / `glb_load_rigged_scene_file_textured` | chargement riggé TEXTURÉ strict (N2) : UV + bct validés, autres maps PBR refusées |
| `gpu_model_build_textured` | `(scene) -> GpuModelData fails { GlbError }` — build riggé TEXTURÉ : UV réels + `MissingTexcoord` 43 si texture requise sans UV (à opposer à `gpu_model_build`, historique pré-R6 exact) |
| `gpu_model_build_legacy_textured` / `gpu_legacy_material_textured` | build legacy TEXTURÉ : matériau glTF parsé (facteurs réels) + UV réels ; `MissingTexcoord` 43 si texture requise sans UV (le build historique `gpu_model_build_legacy[_with]` ne refuse RIEN et packe UV = 0) |
| `gpu_model_bind_textures` | `(data, tex_ids: [u64]) -> GpuModelData fails { GlbError }` — pur ; `tex_ids[i]` = id GPU de la texture glTF d'index i (0 invalide si référencé → 12) |
| `gpu_model_tex_slots` | `(model_id) -> (Vec<u32>, Vec<u64>)` — slots relus côté C |
| `gpu_set_material_textures` | config R1 globale (parallèle à `gpu_set_materials`) |
| Champs `uvs` | `GlbMeshData` / `GlbScenePrimitive` / `GlbRiggedPrimitive` / `GlbSkinnedRiggedPrimitive` / `GlbSkinned` — TEXCOORD_0 aplatis (2 f32/sommet), VIDE si absent |

### Codes d'erreur

- `GlbError` (via `error_code_of` dans les tests) : `MissingTexcoord` 43,
  `ExternalImageUri` 44 (uri externe — jamais de chargement silencieux),
  `UnsupportedImageMime` 45, `MissingImageBufferView` 46,
  `UnsupportedTexcoordSet` 47 (texCoord ≠ 0), `BadSamplerFilter` 48,
  `TooManyModelTextures` 49, `UnsupportedAlphaMode` 50 (alphaMode
  MASK/BLEND sur le chemin texturé — refus explicite, le shader force
  alpha = 1) ; `IndexOutOfRange` 12 / `AccessorOutOfBounds` 20
  pour les bornes.
- GPU : `SANG_GPU_ERR_TEX` 13 (décodage/format), `TEX_SLOTS` 14 (slot
  invalide / id inconnu), `TEX_STATE` 15 (état pipelines).
- Décodage (`gpu_tex_*`) : OK 0, ARG 1, FORMAT 2, PNG 3, JPEG 4, CAP 5,
  DIM 6, MEMORY 7, MIME 8.

### Contrats sRGB / mipmaps / sampling

- Base color uploadée en `RGBA8UnormSrgb` : la conversion sRGB→linéaire est
  faite par le matériel à l'échantillonnage ; les mipmaps sont générés **en
  espace linéaire** côté CPU (box 2×2, moyenne des texels 2×2 convertis en
  linéaire puis reconvertis sRGB half-up) — un moyenne en espace sRGB
  donnerait des résultats différents (test discriminant : 2×2
  (R,G,B,W) → (188,188,188,255) en linéaire vs 191 en sRGB).
- Sampling : `textureSampleLevel` avec LOD explicite calculé depuis
  dpdx/dy (approximation du LOD matériel — documenté, pas un LOD implicite
  matériel (derived)) ; sampler linéaire mappé depuis les filtres/wraps glTF
  (9728/9729, 9984..9987, 33071/33648/10497).
- Multiplication texture × `baseColorFactor` dans le shader
  (`sample_base_color` × facteur du matériau).
- Slot NONE → early-return `(1,1,1)` SANS échantillonner : le chemin sans
  texture est mathématiquement identique à l'avant-R6
  (`fl(a×1.0) = a`) — **prouvé bit-identique par A/B SHA-256** sur Cyborg
  (forward, deferred, deferred+ombres : 0 octet différent).

### Correctifs de revue R6 (phase 2) — tous prouvés par exécution

Revue orchestrateur/indépendante après la première livraison ; chaque point
ci-dessous a un test unitaire discriminant ET/OU une preuve d'exécution dans
`scripts/verify-r6-textures` (section 5).

- **D0 — non-régression no-UV sans `--textures`** : le refus
  `MissingTexcoord` avait été imposé inconditionnellement dans les builders
  historiques (la fixture no-UV échouait même flag OFF, alors que le binaire
  R5 la rendait). Corrigé par la politique `require_uv` (voir Architecture) :
  builders historiques = pré-R6 exact (UV zéro, aucun refus), builders
  texturés = UV réels + refus. Test discriminant : build historique accepte
  la fixture no-UV (uv == 0.0 relu mot à mot), build texturé refuse (43) ;
  preuve de bout en bout : fixture no-UV SANS `--textures` → exit 0 +
  `gpu.skin result: ok` + PNG ; AVEC `--textures` → exit 1 MissingTexcoord.
- **D1 — repli silencieux deferred sur activation tardive / toggle** :
  `sang_gpu_ensure_gbuf_tex_pipelines` n'était appelé que depuis
  `try_init_hdr_format`. Désormais le pre-pass (re)crée les pipelines
  G-buffer texturés quand `hdr_enabled && hdr_ready && !gbuf_tex_ready`
  (couvre HDR init PUIS textures ON, et le cycle OFF→ON pendant que le HDR
  tourne — `release_tex` détruit les pipelines mais conserve les copies CPU,
  ré-upload paresseux) ; défense en profondeur au draw : `tex_active &&
  !gbuf_tex_ready` → `TEX_STATE` 15 + clear + interruption (fail-closed,
  jamais de repli silencieux sur les pipelines non texturés). **Preuves
  d'exécution** (flags viewer `--textures-late` / `--textures-toggle`,
  `--lineup-demo --hdr-pbr --textures --headless-render`) : PNG final du mode
  late (activation APRÈS le frame 1, HDR déjà initialisé) **bit-identique**
  au always-ON (`e340aaa1…`) ; PNG final du toggle (ON→OFF→ON) bit-identique
  au always-ON ; captures du frame OFF (frame 1 late à froid vs frame 2
  toggle après un frame ON) bit-identiques entre elles (`0cbd67f5…`) et
  différentes du always-ON — le frame OFF est bien non texturé, pas de
  repli silencieux. `last_error=0` à chaque frame des modes preuve.
- **D2 — test de feature JPEG mort** : `#if defined(JCS_EXT_RGBA)` est mort
  (`JCS_EXT_RGBA` est une enum, pas une macro). Remplacé par
  `#ifdef JCS_EXTENSIONS` (macro portable libjpeg-turbo) ; le décodage
  reste byte-identique à ImageMagick sur les 4 images (JPEG progressif
  CesiumMan inclus).
- **D3 — readback debug hors capacité** : `sang_gpu_debug_read_model_tex_slots`
  incrémentait `n` même quand l'écriture était sautée (→ `n > out_cap`,
  lecture `out[64]` / trap Blood avec ≥ 64 matériaux). Corrigé des deux
  côtés : le C calcule `needed = 2 + mc + slot_textures_count` AVANT toute
  écriture et échoue explicitement (erreur 14, retour 0, AUCUNE écriture)
  si `needed > out_cap` ; le wrapper Blood dimensionne son buffer depuis
  `gpu_model_info` (`cap = 2 + mats + 8`). Test : modèle à 70 matériaux →
  70 slots + 1 id relus SANS trap ni troncation.
- **R1 — clé XOR de bind group R1** : `config_version ^ (tex_generation<<8) ^
  (material_count<<20)` collisionnait (champs qui se chevauchent). Remplacé
  par trois champs comparés séparément (`r1_tex_bg_cfg_version`,
  `r1_tex_bg_tex_generation`, `r1_tex_bg_material_count`).
- **R2 — plafond mémoire AVANT allocation** : `SANG_TEX_MAX_DIM = 4096`
  (était 16384 → ~1 GiB de malloc avant contrôle) + `SANG_TEX_MAX_LEVEL0_BYTES
  = 64 MiB`, vérifiés au PROBE (PNG et JPEG) puis re-vérifiés dans
  `sang_gpu_upload_texture` avant le malloc du niveau 0. 4096×4096 = 64 MiB
  exactement reste ACCEPTÉ (limite inclusive). Tests : probe 8192×8192 et
  4097×1 → `DIM` 6 ; probe 4096×4096 → OK ; upload géant → id 0 + erreur 13
  sans consommer de slot ; preuve de bout en bout : fixture 8192×8192 →
  exit 1 erreur GPU 13.
- **R4/R5 — chemin R1 texturé prouvé** : `gpu_set_material_textures` n'avait
  aucun appelant. Nouvelle démo `--textures-r1-demo` (`viewer/r1_tex_demo.blood`,
  7 quads synthétiques + PNG générés en Blood) : première utilisatrice de
  `gpu_set_material_textures`, 9 sondes de pixels **byte-exactes**
  (orientation V : haut (255,0,0) / bas (0,0,255) ; wrap REPEAT (250,255,0)
  vs CLAMP (0,255,0) discriminés à u = −0.125 ; texture × facteur 0.5 =
  (188,188,188) = sRGB(0.5) exact ; LOD minifié gris 187 span 12 vs agrandi
  span 242 ; slot NONE → orange (255,188,0) exact). A/B : sans `--textures`
  les sondes texture ÉCHOUENT (rc 6, facteur seul (255,255,255)) et le slot
  NONE rend le MÊME orange dans les deux runs (fallback bit-identique au
  chemin non texturé).
- **R6 — alphaMode** : MASK/BLEND refusés explicitement (`UnsupportedAlphaMode`
  50) à la résolution sur le chemin texturé (le shader force alpha = 1) ;
  le chemin facteur-seul (sans baseColorTexture) est inchangé ; les assets
  versionnés OPAQUE passent. Tests + preuve de bout en bout (fixture MASK →
  exit 1 + message explicite).
- **R7 — contrat de build** : libpng, libjpeg-turbo et zlib sont requis à
  l'ÉDITION DE LIENS même avec les textures OFF (libs `"jpeg", "png", "z"`
  du package sang ; la variante `optional=` ne fonctionne pas pour des libs
  système). Versions validées sur CETTE machine : libpng 1.6.59,
  libjpeg-turbo 3.2.1 (JPEG_LIB_VERSION 80, macro `JCS_EXTENSIONS`), zlib
  système. Aucune portabilité non testée n'est prétendue.

### Correctifs de revue R6 (phase 3) — N1, N2, L3

- **N1 — leak sur échec partiel des pipelines G-buffer texturés** :
  `sang_gpu_ensure_gbuf_tex_pipelines` assignait directement
  `s->r1_gbuf_tex_pipeline` / `s->r2_gbuf_tex_pipeline` ; si R1 réussissait
  et R2 échouait, le pointeur R1 restait posé et était écrasé sans release
  au frame suivant (leak par frame d'erreur, pre-pass D1 compris).
  Corrigé : création dans des LOCALES `p1`/`p2`, assignation des deux champs
  uniquement en double succès, release des locales en échec, et
  purge défensive de tout pointeur résiduel en entrée de fonction. Revue de
  error path explicite : tout échec laisse `gbuf_tex_ready = 0` et les deux
  champs NULL → le pre-pass D1 réessaie au frame suivant depuis un état
  propre, fail-closed TEX_STATE inchangé.
- **N2 — OFF strictement inchangé faux AU CHARGEMENT** (prouvé par exécution
  orchestrateur : fixtures `goblin-bad-uv.glb` — TEXCOORD_0 en VEC3 — et
  `goblin-bad-texcoord.glb` — texCoord=1, refusées par R6 phase 2 même OFF
  alors que R5 les rendait). Corrigé par la séparation des modes de
  chargement (voir Architecture) : historiques = pré-R6 exact, texturés =
  stricts, viewer câblé OFF→historique / ON→texturé. **Preuves** : test
  unitaire N2 dédié (goblin historique uvs vides + sentinelle NONE vs
  texturé 5476 UV + index 0 ; bad-uv historique accepté / texturé 11 ;
  bad-texcoord historique accepté / texturé 47 ; CesiumMan en scène riggée :
  historique refuse 39 comme R5, texturé accepte) + bout en bout dans
  `scripts/verify-r6-textures` section 6 : fixtures bad-uv/bad-texcoord OFF
  → exit 0 + PNG **bit-identiques au goblin original OFF et au binaire R5
  réel** (`4df99988…`), ON → exit 1 + message explicite + aucun PNG.
- **L3 — vérification défensive JPEG** : après `jpeg_start_decompress`,
  `cinfo.output_components == 4` exigé dans le chemin `JCS_EXTENSIONS`
  (et == 3 dans le chemin RGB + expansion) avant toute écriture — erreur
  explicite `SANG_TEX_ERR_JPEG` sinon, jamais d'écritures hors format.
- **L4/L5/coquilles** : doc alphaMode (MASK/BLEND sans baseColorTexture =
  comportement historique facteur-seul, distinct du refus avec texture) ;
  démo R1 : capacités 8 et commentaire « 8 quads » (il y a 8 quads Q0..Q7) ;
  coquilles nettoyées dans commentaires/doc sans changement de comportement.

### Limites honnêtes R6

- **baseColor seulement** — pas de normal/metallicRoughness/occlusion/
  emissive maps (refusées explicitement, jamais simulées).
- 8 slots de textures distincts par modèle (`GPU_TEX_MAX_SLOTS`), 64
  textures vivantes (`SANG_GPU_MAX_TEXTURES`), 16 niveaux de mip max.
- LOD manuel approximé (dpdx/dy) au lieu du LOD implicite matériel.
- Le chargeur de scène STATIQUE R1 ne sample pas les textures (chemin R1
  forward texture via `gpu_set_material_textures` seulement) ; les mobs
  legacy passent par le build R2b texturé.
- `bytes_static` inclut désormais (quand `--textures`) les octets textures :
  chains de mipmaps (`Σ row_bytes×h` par niveau) + bind groups texte
  (`material_count×4 + 128` par modèle texturé + 132 dummy) + fallback
  blanc 1×1 (4) — formule reprise dans `viewer/tex_load.blood`
  (`tex_static_bytes`) et assertée par les démos. **Sémantique cumulative
  (limite R3 documentée)** : `stat_bytes_static` est cumulatif depuis le
  reset et AUGMENTE aussi à chaque upload/reconstruction (ré-init après
  toggle OFF→ON : 7 229 916 → 12 833 952 octets observés dans les logs
  `--textures-toggle`) — la formule ci-dessus ne vaut que pour le flux
  initial, pas pour un compteur cumulé après toggles.
- **Build texturé dessiné sans textures** : un modèle build TEXTURÉ rendu
  avec le flag OFF utilise son VRAI `baseColorFactor` (ex. blanc), pas le
  placeholder bleu-gris (0.55/0.68/0.78) que le build historique substitue
  quand une baseColorTexture existe — les pixels diffèrent donc
délicatement du run « always-OFF historique » (prouvé et expliqué par
  mesures : zone goblin mean RGB (71.5, 75.1, 90.7) vs (60.7, 68.1, 85.9)).
  C'est un comportement documenté, pas un repli silencieux.
- Alpha/transparence (L4 — distinction explicite) : **avec** baseColorTexture,
  alphaMode MASK/BLEND sont refusés explicitement (erreur 50) car le shader
  force alpha = 1 ; **sans** baseColorTexture (chemin facteur-seul), MASK/BLEND
  restent le comportement HISTORIQUE inchangé : le matériau est rendu avec ses
  facteurs, l'alpha est ignoré (pas de refus, pas de blending) — c'est le
  comportement pré-R6, distinct du refus ci-dessus. Seul OPAQUE (explicite ou
  défaut glTF) est accepté sur le chemin texturé.

### Viewer et preuves

- Flag `--textures` (requiert `--gpu-skinning`, `--hdr-pbr` ou
  `--lineup-demo` — sinon exit 2 explicite) ; impressions `gpu.tex …` par
  texture uploadée.
- Flags de preuve D1 : `--textures-late` (active les textures APRÈS le
  frame 1, HDR déjà initialisé — `--frames >= 2`) et `--textures-toggle`
  (cycle ON→OFF→ON, capture `*.frame2-off.png` du frame OFF —
  `--frames >= 3`) ; exigent `--textures --lineup-demo --hdr-pbr`.
- Flag `--textures-r1-demo` : démo R1 forward texturée sans modèle
  (7 quads + PNG générés, 9 sondes byte-exactes) ; avec `--textures` →
  rc 0, sans → run A/B de contrôle rc 6 (sondes texture en échec).
- `scripts/verify-r6-textures` (NE modifie PAS `scripts/verify`) : rejoue
  captures headless GPU avec/sans `--textures` (goblin PNG, CesiumMan JPEG
  progressif, Cyborg fallback forward/deferred/ombres, lineup deferred +
  vraies textures), A/B SHA-256 (fallback bit-identique, texturé différent,
  fallback deferred == référence R3A `3013114f…`), mesures pixels
  indépendantes (décodeur PNG Python stdlib + cross-check ImageMagick),
  chemins d'erreur de bout en bout (exit 2 sans chemin GPU ; exit 1
  MissingTexcoord ; exit 1 image corrompue GPU 13) et section 5 « correctifs
  de revue » (D0 no-UV OFF exit 0 ; alphaMode MASK exit 1 ; plafond R2
  8192×8192 exit 1 erreur 13 ; D1 late/toggle PNG bit-identiques au
  always-ON + captures OFF déterministes ; démo R1 9/9 sondes ON + A/B OFF)
  et section 6 « N2 » (bad-uv/bad-texcoord : OFF accepté bit-identique au
  goblin original et au binaire R5 réel, ON refusé exit 1).
- Tests unitaires : `sang/gpu_tex_tests.blood` (15) + `sang/glb_texture_tests.blood`
  (17) — sRGB vs références Python f64, round-trip 256 octets, mipmaps vs
  Python, décodage des assets réels vs ImageMagick, UVs réels (bits f32
  exacts), U8/U16 normalisés, erreurs 43..50, bind slots, upload sans GPU,
  politique require_uv (D0), plafonds R2, alphaMode (R6), readback 70
  matériaux (D3), modes de chargement historique/texturé (N2) — 195 tests
  sang au total.

## Éclairage R7 — environnement analytique, détail procédural, brouillard — `gpu_env.blood`, `gpu_renderer.c`

**DÉSACTIVÉ par défaut** (flags R7 = 0) : sans activation, les modules, pipelines,
bind groups et uploads R3A/R4/R5/R6 restent intacts — prouvé par le chemin
neutre étendu qui produit la référence R3A byte-à-byte
(`3013114f7f0026716992bd0753c95b2526be642a2b8fc383d4e0651adfe6a675`), et par
`scripts/verify` (toutes les références R1..R6 inchangées). Quand au moins une
option R7 est active, le pre-pass HDR deferred utilise un **pipeline lighting
étendu séparé** (module WGSL concaténé `SHADOW + ENV + LIGHTING_EXT`) et, pour
le détail/wetness, un **pipeline geometry R1 séparé** (`fs_gbuffer_detail`) —
jamais les meshes skinnés R2.

1. **Environnement analytique (IBL procédural, sans cubemap)** : ciel / horizon /
   sol (3 couleurs linéaires + intensité) + **bande néon optionnelle** (couleur,
   direction horizontale normalisée, intensité, netteté). Le diffus est
   l'irradiance hémisphérique pondérée par `n.y` ; le spéculaire évalue
   l'environnement dans la direction réfléchie `reflect(-v, n)` avec un
   **flou analytique** (transition ciel/horizon/sol élargie et bande néon
   élargie/atténuée selon la roughness), multiplié par
   **`EnvBRDFApprox` de Karis** (`f0 = mix(0.04, base, metallic)`). Les métaux
   reflètent enfin l'environnement (avant : `base × ambient × (1 − metallic)` = 0).
2. **Direction de vue explicite** : par défaut `v = normalize(eye − wp)` ;
   `gpu_env_set_view_directional(true)` + `gpu_env_set_view_dir(dir_vers_observateur)`
   utilisent une direction **constante** (caméra orthographique) choisie par
   l'appelant — jamais déduite de la matrice.
3. **Détail procédural espace monde (géométrie statique R1 seulement)** :
   bruit value **triplanaire** (1 octave, branches par plan dominant) à
   fréquence fine (échelle ×2.4) qui module albedo (`0.82 + 0.36×noise`,
   contraste réduit) et roughness (×0.25) : grain/usure presque subliminal,
   jamais des taches (pas de perturbation de normale ; les flaques lissent la
   normale vers +Y). Paramètres globaux : force albedo, force roughness, force
   normale (conservée pour compatibilité API), échelle. **Wetness 0..1** :
   flaques RARES et larges sur les faces tournées vers le haut (bruit value
   basse fréquence tourné, seuil `mix(0.80,0.34,w)`, transition douce 0.32,
   force `mix(0.40,1,w)` : couverture ~5–10 % à wetness 0.40 ; roughness →
   0.16, albedo → ×0.38, normale lissée vers +Y ×0.72) : plus sombres et plus
   lisses que le sol, bord doux irrégulier, reflet néon discret. La
   contribution diffuse du néon est atténuée (`0.03` au lieu de `0.2`) pour
   ne plus teinter tout le sol en rose. Appliqué dans le fragment shader du
   G-buffer **R1 uniquement** (aucune nage sur les personnages animés R2).
4. **Brouillard distance + hauteur** : couleur linéaire + densité, span
   `start/end`, composante exponentielle près du sol (`height_base/falloff`),
   appliqué dans le lighting avant exposition/tonemap. En mode ortho
   (`gpu_env_set_fog_ortho(true)`), la distance est la **distance horizontale
   XZ au point focal fourni** (`gpu_env_set_fog_focus`, ex. le joueur) ;
   sinon distance 3D à l'œil.

Uniforme `SangGpuEnv` `@repr(C)` 208 octets (13 vec4, align 16) vérifié par
`_Static_assert` + tests de layout (52 mots relus sans GPU) ; flags bits
`ENV=1, DETAIL=2, WET=4, FOG=8, VIEWDIR=16, SSAO=32 (interne C), NEON=64`.
Erreur explicite `GPU_ERR_ENV = 16`, fail-closed clair si l'init échoue.

| Item | Signature |
|---|---|
| `GpuEnvInfo` | champs : flags, env_enabled, neon_enabled, view_directional, detail_enabled, wet_enabled, fog_enabled, fog_ortho, wetness, intensity, detail_scale, fog_density |
| `gpu_env_set_enabled / set_neon_enabled / set_detail_enabled / set_wet_enabled / set_fog_enabled / set_view_directional` | `(on: bool) needs { GpuHost }` |
| `gpu_env_set_colors` | `(sky, horizon, ground: math.Vec3, intensity: f32)` — couleurs linéaires, négatif/NaN ignoré |
| `gpu_env_set_neon` | `(color: math.Vec3, dir_xz: math.Vec2, intensity: f32, sharpness: f32)` — direction normalisée côté C, zéro/négatif/NaN ignoré |
| `gpu_env_set_view_dir` | `(dir: math.Vec3)` — direction VERS l'observateur, normalisée avec garde |
| `gpu_env_set_detail` | `(albedo, roughness, normal, scale: f32)` — forces ∈ [0,1], scale > 0, tout le lot ignoré si invalide |
| `gpu_env_set_wetness` | `(w: f32)` — [0,1], hors bornes/NaN ignoré |
| `gpu_env_set_fog_color` | `(color: math.Vec3, density: f32)` — rgb linéaire + densité ≥ 0 |
| `gpu_env_set_fog_span` | `(start, end: f32)` — exige end > start |
| `gpu_env_set_fog_height` | `(base, falloff: f32)` — falloff > 0 |
| `gpu_env_set_fog_focus` | `(focus: math.Vec3)` — point focal brouillard ortho |
| `gpu_env_set_fog_ortho` | `(on: bool)` — mode distance horizontale focus vs œil (explicite) |
| `gpu_env_info` | `() -> GpuEnvInfo needs { GpuHost }` |
| `gpu_env_debug_read` | `() -> Vec<u64>` — 52 mots u32 bruts de `SangGpuEnv` |
| Maths pures | `gpu_env_smoothstep`, `gpu_env_gradient`, `gpu_env_neon_az`, `gpu_env_neon_radiance`, `gpu_env_radiance`, `gpu_env_irradiance`, `gpu_env_brdf_approx`, `gpu_env_fog_factor`, `gpu_env_detail_albedo_factor`, `gpu_env_detail_roughness`, `gpu_env_puddle_mask`, `gpu_env_puddle_roughness`, `gpu_env_puddle_albedo_scale` — miroirs testés vs Python f64 |

**Réglages conseillés (nuit néon isométrique lisible — défauts viewer)** :
`sky=(0.05,0.09,0.22)`, `horizon=(0.26,0.12,0.36)`, `ground=(0.02,0.025,0.04)`,
`intensity=2.2` (monter ~4 pour une preuve métal) ; néon
`color=(1.0,0.20,0.75)`, `dir_xz=(0.7,0.7)`, `intensity=4.0`, `sharpness=6` ;
`view_dir = normalize(eye − target)`, `view_directional=true` ;
détail `(0.55, 0.45, 0.35, scale=3.0)`, wetness `0.40` ; brouillard
`color=(0.06,0.08,0.18)`, `density=0.22`, `span=(2,14)`, `height=(0,3)`,
focus = joueur, ortho=true.

**Preuves R7** : `scripts/verify-r7r8` génère `out/r7r8/` et asserte par
mesures pixels (décodeur PNG Python stdlib) : métaux Cyborg ROI torse luminance
moyenne 51.72 → 77.82 (+26.10), pixels sombres 50.5 % → 15.5 % ; mega_arch
62 245 px modifiés ; détail sol variation totale ×2.44 (116 k px modifiés),
mega_tile 54 896 px modifiés (moyenne 1.4, contraste fin subtil) ; wetness
flaques rares : 10 289 px modifiés, max 41, luma sol 132.61 → 132.03 ; brouillard ortho 79 254 px modifiés ; chemin neutre ext == SHA
R3A `3013114f…`. Captures ouvertes et inspectées : `metal_off/on`,
`metal_arch_off/on`, `detail_off/on`, `detail_tile_off/on`, `wet_off/on`
(+ `wet.png`), `fog_off/on`.

**Limites honnêtes R7** : IBL **analytique** (pas de cubemap ni intégration
physique) ; flou spéculaire heuristique (élargissement du dégradé/néon), pas
une convolution réelle ; néon = bande directionnelle modèle, pas une skyline ;
détail/wetness seulement sur le chemin **R1 G-buffer** (pas les meshes skinnés
R2, pas les chemins forward R1/R2) ; bruit procédural déterministe (pas de
textures) ; les flaques n'apparaissent que sur les faces `n.y > 0.15` ;
brouillard appliqué avant tonemap (le fond/clear n'est pas fogué) ;
l'environnement n'est pas « assombri » par les ombres (pas d'occlusion
ambiante en R7 — voir SSAO R8).

## Post-process R8 — SSAO, bloom pyramide, FXAA, étalonnage, dithering — `gpu_post.blood`, `gpu_bloom.blood`, `gpu_renderer.c`

**DÉSACTIVÉ par défaut** ; pipelines/modules **SÉPARÉS** quand actifs. Le
`gpu_bloom_set_quality` conserve l'API R5 (mode `CLASSIC` = défaut
byte-identique).

- **SSAO** : demi-résolution (`max(w/2,1) × max(h/2,1)`), **8 échantillons
  en spirale** fixes (constante WGSL, dans la plage demandée 8..12) × rotation
  par bruit `ssao_hash(coord)`, reconstruction monde via `inv_view_proj`,
  rayon en **unités monde**, occlusion comparée par pente de profondeur,
  puis **flou bilatéral** (croix 5 taps sensible à la profondeur). Projection
  **explicite** : `gpu_post_set_ssao_ortho(true)` (formule linéaire) ou
  `false` (perspective) — nécessite `gpu_hdr_set_inv_view_proj` et
  `gpu_hdr_set_clip_planes`. L'AO est échantillonnée par le lighting étendu
  (RGBA16Float + sampler linéaire ; fallback RGBA32Float = nearest) et
  multiplie **uniquement** le terme ambiant/IBL — les lumières directes et
  l'émissif ne sont jamais atténués. 2 passes fullscreen (draws +2) +176 o
  d'uniforme quand active, vue FINAL seulement (vues debug bypassent).
- **Bloom qualité (pyramide 5 niveaux)** : `gpu_bloom_set_quality(GPU_BLOOM_QUALITY_PYRAMID)`.
  `hdr_color → prefilter 13 taps (downsample demi-rés) + seuil soft-knee sur
  la moyenne → 4 downsamples 13 taps → 5 niveaux → 4 upsamples tent 3×3
  additifs` (quand rayon = 1.0, tent 3×3 exact via 4 taps bilinéaires avec le
  sampler linéaire ; sinon 9 taps), résultat accumulé dans `up[0]` ajouté
  AVANT exposition/tonemap. Sampler **linéaire clamp** sur `RGBA16Float`
  filtrable (fallback `RGBA32Float` : sampler nearest non filtrant,
  documenté). Intensité via `gpu_bloom_set_params`, **rayon**
  `gpu_bloom_set_pyramid_radius` [0.25, 4.0] (hors bornes ignoré). 9 passes
  (+9 draws) +16 o d'uniforme ; mode CLASSIC inchangé (6 passes, +64 o).
- **FXAA** : après tonemap, **avant la passe UI** : le composite étendu écrit
  dans une cible LDR offscreen au format de la target host puis la passe FXAA
  (5 taps de détection + 4 taps directionnels + mélange subpix doux, luma
  `sqrt` perceptuelle) écrit dans la target host. 1 draw (+1), +0 o ; actif
  seulement vue FINAL. Seuil/subpix réglables.
- **Étalonnage + dithering** (dans le composite étendu) : contraste autour de
  0.5, saturation (luma Rec.709), teintes additives ombres/hautes lumières
  (poids `(1−l)²` / `l²`), vignette radiale `smoothstep(0.35,1,r×√2)`,
  clamp [0,1] ; **dithering** triangulaire ±0.5/255 en espace sRGB (anti-
  banding) appliqué en dernier (dans FXAA s'il est actif, sinon dans le
  composite). +112 o d'uniforme `SangGpuPostFrame` quand le composite étendu
  est actif.

| Item | Signature |
|---|---|
| `GpuPostInfo` | flags, ssao_enabled, fxaa_enabled, grade_enabled, dither_enabled, ssao_ortho, post_ready, bloom_pyr_ready, bloom_quality, bloom_pyr_radius |
| `gpu_post_set_ssao_enabled` / `gpu_post_set_fxaa_enabled` / `gpu_post_set_grade_enabled` / `gpu_post_set_dither_enabled` | `(on: bool) needs { GpuHost }` |
| `gpu_post_set_ssao` | `(radius: f32, intensity: f32, bias: f32)` — radius > 0, intensity ≥ 0, bias ≥ 0, non fini/négatif ignoré |
| `gpu_post_set_ssao_ortho` | `(on: bool)` — mode projection explicite |
| `gpu_post_set_fxaa` | `(threshold: f32, subpix: f32)` — [0,1] |
| `gpu_post_set_grade` | `(contrast: f32, saturation: f32, vignette: f32)` — contrast > 0, saturation ≥ 0, vignette [0,1] |
| `gpu_post_set_grade_tints` | `(shadows: math.Vec3, highlights: math.Vec3)` — teintes linéaires ajoutées |
| `gpu_post_set_dither` | `(strength: f32)` — [0,4] |
| `gpu_post_info` / `gpu_post_debug_read` | `GpuPostInfo` / 20 mots u32 bruts |
| `gpu_bloom_set_quality` / `gpu_bloom_set_pyramid_radius` | `(mode: u64)` (0 classic / 1 pyramid, autre ignoré) / `(radius: f32)` [0.25,4] |
| `GpuBloomInfo` | champs R5 + `quality: u64`, `pyramid_radius: f32` (12 mots lus, 10 premiers compatibles) |
| Maths pures | `gpu_post_hash12`, `gpu_post_ssao_spiral`, `gpu_post_ssao_depth_linear`, `gpu_post_fxaa_luma`, `gpu_post_lin_to_srgb`, `gpu_post_srgb_to_lin`, `gpu_post_dither`, `gpu_post_grade` — miroirs testés vs Python f64 |
| Constantes | `GPU_POST_FLAG_SSAO/FXAA/GRADE/DITHER` 1/2/4/8, `GPU_SSAO_SAMPLES=8`, `BLOOM_QUALITY_CLASSIC=0`, `BLOOM_QUALITY_PYRAMID=1`, `BLOOM_PYR_RADIUS_MIN/MAX` 0.25/4 ; `SangGpuPostFrame` 112 o, `SangGpuSsaoFrame` 176 o, `SangGpuBloomPyrFrame` 16 o (static_asserts) ; `GPU_ERR_POST = 17` |

**Ordre d'appel par frame (consommateur, chemin HDR deferred)** :
1. réglages persistants (une fois ou à la demande) : `gpu_env_set_*`,
   `gpu_post_set_*`, `gpu_bloom_set_quality/set_pyramid_radius` ;
2. par frame avant present : `gpu_begin_frame()` ; caméra
   (`gpu_set_camera` ou `gpu_set_camera_ortho`) ; `gpu_hdr_set_inv_view_proj`
   (obligatoire pour SSAO et vues debug) ; `gpu_hdr_set_clip_planes(near,far)`
   (SSAO ortho/persp + debug depth) ; `gpu_hdr_set_view_directional(ortho)` +
   `gpu_env_set_view_dir(normalize(eye-target))` ; `gpu_env_set_fog_ortho(ortho)`
   + `gpu_env_set_fog_focus(joueur)` ; `gpu_post_set_ssao_ortho(ortho)` ;
   lumières/ombres inchangées ; soumettre les meshes ; `present`.
   (Le renderer évalue l'ordre interne geometry → SSAO → lighting/IBL →
   bloom → composite/grade → FXAA → UI.)

**Réglages conseillés (scène nuit néon iso lisible)** : SSAO radius `0.6–1.2`,
intensity `1.0–2.0`, bias `0.01–0.02`, ortho=true ; FXAA threshold 0.05,
subpix 0.25 ; grade contrast 1.12, saturation 1.25, vignette 0.35, ombres
`(0, 0.01, 0.04)`, hautes lumières `(0.04, 0, 0.03)` ; dither 1.0 ; bloom
threshold 1.0, knee 0.5, intensity 1.0, qualité PYRAMID, rayon 1.0. Voir
`scripts/verify-r7r8` pour les valeurs exactes utilisées par les captures.

**Preuves R8** : `scripts/verify-r7r8` (assertions de pixels) : SSAO contact
luma 82.25 → 81.34 (99 248 px modifiés, max 10), SSAO ortho mega_arch 19 788 px
modifiés (logs `ortho=1, viewdir=1`) ; bloom old/new 107 850 px modifiés,
laplacien du halo 4.148 → 1.918 et saut max 215.1 → 185.8 (halo plus lisse),
draws 13 ; FXAA 7 752 px modifiés, énergie de bord ROI 4.184 → 3.938 ; dither
fond auparavant constant std 0.000 → 0.080 ; combinaisons `tout_on` (draws
16), `tout_on_ortho`, `shadows_on` (shadow draws=2) vérifiées par compteurs
exacts. Captures : `ssao_off/on`, `ssao_ortho_off/on`, `bloom_old/new`,
`fxaa_off/on`, `grade_off/on`, `tout_on`, `tout_on_ortho`, `shadows_on`.

**Mesures GPU réelles (gpu_timing, GTX 960, 1920×1080, 100 frames, médiane p50,
readback toutes les 20 frames)** :
- perspective (même scène Cyborg, base neutre vs tout activé) : total
  **2.617 ms → 4.397 ms = +1.780 ms** (gbuffer +0.074, lighting +0.610,
  composite +1.097) — **sous le budget visé 2 ms** ;
- ortho iso plein écran (même caméra, base `--hdr-ortho` vs tout activé) :
  total **2.904 ms → 5.186 ms = +2.282 ms** (gbuffer +0.161, lighting +1.003,
  composite +1.111) — **dépasse le budget de 0.28 ms** en plein écran ortho
  (les pixels de sol couvrent presque toute l'image, coût SSAO 8 taps +
  lighting IBL/fog/AO par pixel) ; chiffres réels non maquillés.
  Logs : `out/r7r8/timing_*_1080.txt`.

**Limites honnêtes R8** : SSAO 8 échantillons fixes (pas configurable), flou
bilatéral 5 taps en croix, bruit de rotation visible en demi-résolution
(surtout en vue rapprochée) ; AO appliqué au seul ambiant/IBL, pas d'AO
spéculaire séparée ; fallback RGBA32Float dégrade le filtrage linéaire AO et
pyramide (nearest) ; bloom pyramide : seuil soft-knee appliqué après la
moyenne 13 taps du prefilter (pas par tap), tent 4-taps exact seulement à
rayon 1.0 (9 taps sinon), pas de Karis average anti-firefly ; FXAA simplifié
(5+4 taps, luma sqrt) — pas l'implémentation FXAA 3.11 complète, opère en
linéaire ; étalonnage après ACES en espace linéaire (pas de LUT 3D) ; le
dithering convertit linéaire↔sRGB par pow ; toutes ces options ne
s'appliquent qu'au chemin HDR deferred (vue FINAL) ; le composite étendu
duplique les vues debug R3A/R4A (testées par scripts/verify inchangé).

## Effets transparents + découpe d'occlusion R9 — `gpu_fx.blood`, `gpu_renderer.c`

Lot R9 : passe FX transparente dans `hdr_color` (après lighting, avant bloom/tonemap/composite), découpe d'occlusion tramée de la géométrie statique et silhouette de repli. **Tout est opt-in** : sans aucun appel `gpu_fx_*`, aucune ressource/passe/draw FX n'est créé, `stat_fx_draws` reste 0 et l'image est **bit-identique** (SHA-256 chemin neutre == référence R3A `3013114f…`, vérifié par `scripts/verify-r9`).

### API publique exacte (`sang::gpu_fx`, réexportée par `sang::gpu`)

Constantes :
- Formes de sprites : `FX_SHAPE_HALO=0`, `FX_SHAPE_SPARK=1`, `FX_SHAPE_RING=2`, `FX_SHAPE_SMOKE=3`, `FX_SHAPE_FLAME=4`, `FX_SHAPE_LIGHTNING=5`, `FX_SHAPE_GLINT=6` (7 formes procédurales WGSL sans texture).
- Orientations : `FX_ORIENT_BILLBOARD=0` (face caméra), `FX_ORIENT_GROUND=1` (à plat XZ), `FX_ORIENT_DIRECTIONAL=2` (aligné sur `direction`).
- Décalques : `FX_DECAL_DISK=0`, `FX_DECAL_RING=1`, `FX_DECAL_CONE=2`, `FX_DECAL_LINE=3`, `FX_DECAL_BURN=4`.
- Budgets **par mode** (additif / prémultiplié séparés) : `FX_MAX_SPRITES=4096`, `FX_MAX_RIBBON_SEGMENTS=4096` (et 4096 points par mode), `FX_MAX_DECALS=1024` ; masque de découpe : `FX_MAX_CUTOUT_MATERIALS=1024` (32 mots `u32`).
- Erreurs : `GPU_ERR_FX=18` (FX/découpe hors HDR ou init GPU échouée), `GPU_ERR_FX_CAPACITY=19` (budget dépassé), `GPU_ERR_BAD_ARG=2` (entrée invalide/non finie).

Structures :
- `FxSprite` : `position: Vec3`, `half_size: Vec2`, `rotation: f32`, `color: Vec3` (HDR), `alpha: f32`, `shape: u32`, `seed: f32`, `orientation: u32`, `direction: Vec3` (requise non nulle si `DIRECTIONAL`).
- `FxRibbonPoint` : `position: Vec3`, `width: f32` (unités monde), `alpha: f32` (0..1).
- `FxDecal` : `position: Vec3` (y = sol + `decal_offset`), `half_size: Vec2` (XZ local), `rotation: f32` (lacet Y), `color: Vec3` HDR, `alpha: f32`, `shape: u32`, `fill: f32` (0..1), `seed: f32`.
- `GpuFxInfo` (relu C) : `orthographic, view_dir: Vec3, near, far, soft_distance, decal_offset, cutout_enabled, cutout_focus: Vec3, cutout_radius_px, cutout_softness_px, cutout_material_count, silhouette_enabled`.
- `GpuFxStats` (dernière frame + overflow cumulatif) : `sprite_count, ribbon_count, ribbon_point_count, ribbon_segment_count, decal_count, fx_draws, sprite_draws, ribbon_draws, decal_draws, silhouette_draws, cutout_active, overflow`.

Fonctions (toutes `needs { GpuHost }` sauf formes pures) :

| Fonction | Rôle |
|---|---|
| `gpu_fx_submit_sprites(sprites: [FxSprite], additive: bool) -> bool` | Ajoute un lot de sprites (1 draw par mode, instancié ≥4096) ; rejet total si invalide/budget |
| `gpu_fx_submit_ribbon(points: [FxRibbonPoint], color: Vec3, additive: bool) -> bool` | Ajoute un ruban (≥2 points → segments instanciés, 1 draw par mode) |
| `gpu_fx_submit_decals(decals: [FxDecal], additive: bool) -> bool` | Ajoute un lot de décalques au sol (1 draw par mode) |
| `gpu_fx_set_camera(view_dir: Vec3, near_plane: f32, far_plane: f32)` | Direction vers l'observateur normalisée (billboard), near/far pour soft particles |
| `gpu_fx_set_orthographic(on: bool)` | Linéarisation depth ortho (true en iso) vs perspective |
| `gpu_fx_set_soft_distance(d: f32)` | Distance monde du fondu doux contre la géométrie (>0) |
| `gpu_fx_set_decal_offset(y: f32)` | Décalage Y des décalques (≥0, défaut 0.02) |
| `gpu_fx_set_cutout_enabled(on: bool)` | Active la découpe d'occlusion (opt-in global) |
| `gpu_fx_set_cutout(focus: Vec3, radius_px: f32, softness_px: f32)` | Point focal monde + rayon écran + douceur (pixels) |
| `gpu_fx_set_cutout_material(index: u64, on: bool) -> bool` | Opt-in **par matériau** (index < 1024), false si hors bornes |
| `gpu_fx_set_silhouette_enabled(on: bool)` | Active le repli silhouette fine du joueur |
| `gpu_fx_set_silhouette(center: Vec3, half_width: f32, half_height: f32, color: Vec3, alpha: f32)` | Anneau elliptique additif (centre monde, demi-tailles, couleur HDR, alpha) |
| `gpu_fx_info() -> GpuFxInfo` | Relit la configuration C |
| `gpu_fx_stats() -> GpuFxStats` | Compteurs de la dernière frame + overflow |
| `fx_shape_alpha(shape, u, v, seed) -> f32` | Forme procédurale de sprite (pure, miroir WGSL, 7 formes) |
| `fx_decal_alpha(shape, u, v, fill, seed) -> f32` | Forme de décalque (pure, miroir WGSL, 5 formes, remplissage 0..1) |
| `fx_silhouette_alpha(u, v) -> f32` | Anneau elliptique de silhouette |
| `fx_bayer_threshold(x, y) -> f32` (compat), `fx_cutout_threshold(x, y) -> f32`, `fx_cutout_coverage(dist, radius, softness) -> f32`, `fx_cutout_discard(x, y, dist, radius, softness, between) -> bool` | Seuil stochastique haute fréquence (Interleaved Gradient Noise, grain par pixel sans trame 4×4 visible) + couverture/décision (pures ; miroir exact du WGSL) |
| `fx_hash2 / fx_noise2 / fx_noise1 / fx_fbm2` | Bruit procédural déterministe (miroirs WGSL) |

Comportement :
- **Sprites** : géométrie instanciée 6 sommets/instance, zéro texture ; 7 formes procédurales (halo doux, étincelle étirée, anneau onde de choc, fumée bruitée, flamme bruitée, éclair, éclat/croix). Mode additif : `src=One, dst=One` ; mode prémultiplié : `src=One, dst=OneMinusSrcAlpha` (la sortie shader est `rgb*a, a`). Test de profondeur **manuel sans écriture** (lecture `textureLoad` de la depth du G-buffer, rejet si `z_frag > z_scene`) + **soft particles** (fondu linéaire sur `soft_distance`, perspective ou ortho). Champs : position monde, demi-taille x/y, rotation, couleur HDR, alpha, forme, graine, orientation, direction.
- **Rubans** : segments entre points consécutifs, largeur et alpha interpolés par point, quad orienté caméra, largeur/alpha/seed par segment, soft fade profondeur. 20 rubans = 140 segments = **1 draw**.
- **Décalques** : plan XZ à `y + decal_offset` avec rotation Y, bord doux, remplissage progressif `fill` 0..1 (disque/anneau/cône/ligne/burn s'étendent depuis le centre ou balaient l'angle/axe), test de profondeur avec tolérance `decal_offset`.
- **Découpe d'occlusion** : uniquement géométrie **statique R1** du G-buffer dont l'`material_index` est coché (masque 1024 bits). Sont **jamais** découpés : meshes skinnés R2 (personnages/joueurs), shadow pass (depth-only), sol sauf opt-in explicite de son matériau. Fragment candidat si `z_frag < z_focus` (entre caméra et focus) et distance écran au focus dans `radius_px` ; couverture 1 dans le cœur, décroît sur `softness_px`, retirée si `fx_cutout_threshold(pixel) < couverture` (seuil stochastique par pixel, pas de blending). Pipeline/module dédiés R1 cutout (texturé et non texturé), le chemin R1 standard reste intact.
- **Silhouette de repli** : billboard additif (anneau elliptique fin) dessiné seulement si le centre joueur est occlus (depth scène < profondeur centre − 0.02) ET sur les fragments occlus (scène < silhouette − 0.002) ; masqué par la profondeur sur les zones visibles.
- **Ordre de rendu** (dans une seule passe `hdr_color` `loadOp=Load`, sans attachement depth) : décalques prémultipliés → rubans prémultipliés → sprites prémultipliés → décalques additifs → rubans additifs → sprites additifs → silhouette additive. Vérifié par readback (lot soumis add puis pre → résultat `pre over` puis `add` = (0.79, 0.49, 0.25) attendu (0.8,0.5,0.25)).
- **Validation** : toute entrée non finie ou hors bornes (taille/alpha/fill/shape/orientation/direction nulle/couleur négative/near≥far/rayon≤0…) rejette le **lot entier** avec `BAD_ARG (2)` sans écriture ; dépassement de budget rejette le lot entier, `overflow++` et `FX_CAPACITY (19)` (jamais de troncature silencieuse) ; FX/découpe soumis hors chemin HDR → `FX (18)` + frame clear-only. `gpu_reset()` remet réglages, listes et overflow à zéro.

### Ordre d'appel par frame (chemin HDR deferred)

1. Réglages persistants (une fois) : `gpu_fx_set_camera(view_dir, near, far)`, `gpu_fx_set_orthographic(ortho)` (true en iso), `gpu_fx_set_soft_distance`, `gpu_fx_set_decal_offset`, `gpu_fx_set_cutout` + `gpu_fx_set_cutout_material(i, true)`, `gpu_fx_set_silhouette`.
2. Par frame : `gpu_begin_frame()` ; caméra (`gpu_set_camera_ortho` en iso) ; `gpu_hdr_set_inv_view_proj` ; `gpu_hdr_set_clip_planes(near, far)` ; `gpu_fx_set_cutout_enabled(on)` / `gpu_fx_set_silhouette_enabled(on)` ; soumettre les meshes R1/R2 ; `gpu_fx_submit_sprites/ribbon/decals` ; `present` (flush).
   Les listes FX sont remises à zéro au début de chaque frame (après consommation) ; les réglages persistent.

### Réglages conseillés (scène nuit néon isométrique lisible)

- Caméra iso ortho : `gpu_fx_set_orthographic(true)`, `gpu_fx_set_camera(normalize(eye - target), near, far)`.
- Soft particles : `soft_distance 0.4–0.8` (unités monde), `decal_offset 0.02–0.05`.
- Sprites : halos/anneaux/additifs en mode additif avec couleurs HDR 1.5–3.0 ; fumée en **prémultiplié** gris-bleu (0.15–0.35) alpha 0.4–0.8 ; flammes/étincelles additives HDR 2–3 ; tailles demi-écran 0.15–0.6 (ou 0.05–0.15 pour 2000 particules fines).
- Rubans : largeur 0.05–0.16, alpha décroissant de 0.95 → 0.15 ; additif pour arcs électriques néon, prémultiplié pour traînées de fumée.
- Décalques au sol : disque/anneau/cône/ligne additifs HDR 0.8–2.0 pour zones d'effet néon, burn en prémultiplié sombre alpha 0.8–0.95 ; `fill` animé 0→1 pour onde/télégraphe.
- Découpe d'occlusion : `cutout_enabled(true)` ; `focus = centre du joueur` ; `radius_px ≈ 110–180` à 960×600 (proportionnel au viewport), `softness_px ≈ 25–45` ; n'activer que les matériaux de murs/props statiques (masque), **jamais** le sol ni les personnages ; combiner avec la silhouette de repli : centre = joueur, demi-tailles 0.6–1.2, couleur cyan/teal (0.15, 0.85, 1.0), alpha 0.9.
- Les réglages R7/R8 (IBL/néon, SSAO, bloom pyramide, FXAA, grade) restent ceux des sections précédentes ; la passe FX s'insère avant le bloom pour que les néons/particules alimentent le halo.

### Preuves et mesures R9

- Tests unitaires : `TMPDIR=~/Work/blood-tmp ./scripts/blood test --release sang --show-output` → **256 tests verts** dont 4 `gpu_fx_tests.blood` : état par défaut/validation setters, parité CPU des 7 formes sprites + 5 décalques + silhouette + bruit (refs Python f64), Bayer/couverture/décision, budgets 4096/4096/1024 + rejet explicite + entrées invalides + lot mixte + overflow/reset.
- `scripts/verify-r9` (vert, sorties `out/r9/`) : readback GPU `hdr_color` (sprite additif 1.581/0.791/0.395 vs 1.5812/0.7906/0.3953 attendu ; ordre pré→add 0.7905/0.4941/0.2471 vs 0.8/0.5/0.25 ; décalque 0.5/0.25/0.1 ; découpe off vert, hole magenta 0.2/0/0.2, non opt-in vert) ; PNG 960×600 `forms.png` (7 sprites + 2 rubans + 5 décalques, 5 draws, 12 502 px sprites / 5 939 rubans / 11 576 décalques colorés), `cutout_off.png` / `cutout_on.png` (21 560 px modifiés, max 111, luma trou 132.4 → 54.3, mur hors zone identique octet pour octet), `silhouette_on.png` (2 343 px modifiés, anneau +55.7 luma) ; non-régression chemin neutre sans appel FX : 2 runs SHA-256 identiques == réf R3A `3013114f…` ; overflow=0.
- **Mesures GPU réelles** (`gpu_timing`, GTX 960, 960×600, 120 frames, médiane p50, 6 échantillons) : scène Cyborg + sol, 2000 sprites (add+prémult) + 20 rubans (140 segments) + 20 décalques : total **0.824 ms → 1.699 ms = +0.876 ms** (composite +0.878 ms ; p95 on 1.704 ms) — **sous le budget visé 1 ms**. Des runs antérieurs ont mesuré +0.864 à +0.945 ms p50 avec parfois des pics p95 ~2.4 ms (machine partagée). Logs : `out/r9/timing_bench_off.txt`, `out/r9/timing_bench_on.txt`. Optimisations : hash 2D rapide, bruit 1D (2 hashes) pour flamme/éclair, early-outs des formes, fondu doux à une division, test de profondeur/linéarisation après discard alpha.
- Viewer : `--fx-demo --fx-mode <forms|cutout_off|cutout_on|silhouette_on|readback|bench_off|bench_on> [--hdr-size w h] [--headless-render png] [--frames n]`.

### Limites honnêtes R9

- FX et découpe uniquement sur le chemin **HDR deferred** (pas de forward R1/R2 ; hors HDR → erreur 18 + frame clear-only).
- Passe FX sans attachement depth (test manuel) : pas de tri back-to-front des sprites/rubans/décalques ; l'ordre est fixe par mode (prémultiplié puis additif) ; les décalques sont coplanaires au sol Y + offset (pas de projection sur géométrie quelconque).
- Découpe : un seul point focal, rayon/douceur en pixels, uniquement géométrie statique R1 opt-in par matériau (≤1024 matériaux), pas de découpe des meshes skinnés ni des ombres ; le seuil stochastique IGN évite la trame 4×4 régulière sur les bords adoucis (captures `cutout_on.png`).
- Silhouette : un seul anneau billboard (pas multi-joueurs), approximatif (ellipse), pas de contour épousant la forme exacte du personnage.
- Budgets par mode : un lot dépassant la capacité est entièrement rejeté (pas de découpage automatique) ; 4096 points max par ruban/mode ; staging CPU recopié à chaque frame (pas de ring buffer multi-frame) ; soft particles dépendent de la depth G-buffer (pas de fade contre les autres FX).
- Mesures sur GTX 960 partagée : p50 stable sous 1 ms pour le scénario de bench, mais pics p95 possibles ; coût dominé par le fragment shader et l'overdraw des sprites (les rubans/décalques seuls coûtent ~0.04 ms dans le même bench).
- Les formes procédurales sont un miroir CPU/WGSL testé sur points de référence (pas une équivalence bit-à-bit GPU flottant, tolérances 2e-4) ; le hash rapide peut montrer de légers motifs sur de très grandes graines.

## Auras et émetteurs génériques — aura_fx.blood

API purement visuelle et déterministe pour les auras de puissance : trajets
lumineux, émetteurs attachés à un os, éventails de rayons, éclats tombants,
anneaux/lignes au sol et budget global de particules. Aucun nom de jeu dans
le moteur ; mêmes entrées → mêmes sprites (aucune source aléatoire).
Piège de validation côté hôte : sang_gpu_fx_submit_sprites/decals refusent
TOUT le lot si UN seul élément est invalide (alpha hors [0,1], couleur ou
half_size négative, shape/orientation hors bornes, direction nulle en
DIRECTIONAL). Borner les alphas à 1.0 et les directions non nulles.

- FxBudget { remaining: u64 }, fx_budget(cap), fx_budget_take(mut b, want) -> u64 :
  budget global de sprites partagé entre émetteurs sur une frame (prélèvement
  borné par le restant).
- fx_path_length(points) -> f32, fx_path_sample(points, d) -> Vec3,
  fx_path_tangent(points, d) -> Vec3 : polyligne échantillonnée par longueur
  d arc, clampée aux extrémités.
- fx_emit_path_pulse(mut out, mut budget, points, head, tail, count, color, half_w, half_l, alpha, seed) -> u64 :
  impulsion le long d un trajet (tête lumineuse, queue de comète, sprites
  DIRECTIONAL/SPARK alignés sur la tangente).
- fx_bone_point(model_m, pose, node, local) -> Vec3 : point monde attaché à
  un os (model_m × node_world[node] × local ; repli explicite sur model_m
  seul si l indice est hors bornes).
- fx_emit_bone_orbit(...) -> u64 : cercle de sprites autour d un point d os,
  phase pilotée par le temps.
- fx_emit_falling_shards(...) -> u64 : éclats qui se détachent et tombent
  (âge cyclique déterministe, chute accélérée, fondu entrée/sortie).
- fx_emit_fan(...) -> u64 : éventail de rayons fins (ailes, couronnes) dans
  un plan (axis_u, axis_v), arc [ang0, ang1], battement piloté par le temps.
- fx_ground_ring(...) -> FxDecal, fx_ground_line(...) -> FxDecal :
  constructeurs purs de décalques au sol (RING / LINE).

Contrat : fonctions pures (hors mut out / mut budget), déterministes et
bornées par le budget passé. Elles n émettent que des FxSprite/FxDecal
existants — aucune nouvelle forme WGSL ; les lots sont soumis par l appelant
via gpu_fx_submit_sprites / gpu_fx_submit_decals.

Limites honnêtes : pas de distorsion/refraction (une passe plein écran
coûterait plus cher que toute la passe FX sur le GPU cible ; le tremblement
d air se fait avec des sprites fins) ; échantillonnage linéaire par segment
(pas de spline) ; le budget compte des sprites, pas des pixels (l overdraw
reste à la charge de l appelant).

Tests : sang/aura_fx_tests.blood (budget, échantillonnage, déterminisme,
replis hors bornes, constructeurs de décalques).
## Lueur par matériau des modèles R2 (R11) — gpu.blood, gpu_skin.blood, gpu_renderer.c

Les modèles R2 (skinnés ou statiques, ex. équipement de Vane) peuvent piloter
l'émission d'UN matériau sans ré-uploader le modèle : couleur linéaire + mode
d'animation + phase. La modulation est évaluée dans le fragment shader à
partir d'une horloge visuelle globale ; aucun buffer de sommets ni d'instances
n'est touché.

Constantes (sang::gpu_skin, exportées par le package) :
- GPU_GLOW_STEADY = 0u32 : émission fixe ;
- GPU_GLOW_BREATHE = 1u32 : respiration lente sin(t*2.4 + phase) → ×0,70..1,00 ;
- GPU_GLOW_FLOW = 2u32 : flux circulant le long de la position monde
  (pos.y*4.6 + pos.x*1.4 + pos.z*1.0 - t*3.6 + phase, lissage carré) ;
- GPU_GLOW_OVERDRIVE = 3u32 : scintillement rapide sin(t*24 + phase).

| Fonction | Rôle |
|---|---|
| gpu_model_set_material_glow(model_id: u64, material_index: u64, emissive: math.Vec4, mode: u32, phase: f32) -> bool | Remplace l'émissif RGBA linéaire du matériau material_index d'un modèle R2, règle les bits 1..2 de flags (bit 0 double_sided conservé) et stocke phase en milliradians dans pad. Met à jour la copie CPU et, si le modèle est déjà uploadé (gpu_ready), écrit les 48 octets du matériau dans le buffer GPU via wgpuQueueWriteBuffer. Rend faux + gpu_last_error() == 2 (BAD_ARG) si modèle/index inconnu, emissive négatif/non fini, mode > 3 ou phase non finie — aucune mutation partielle. |
| gpu_set_visual_time(t: f32) | Règle l'horloge visuelle globale (secondes, ramenée dans [0, 3600) ; non finie → 0) dans frame.params.z, libre dans les shaders R1/R2. Purement rendu, persistante entre frames, remise à 0 par gpu_reset(). |

Comportement :
- Le shader R2 (fs_main forward et fs_gbuffer deferred, versions texturée et
  non texturée) applique skin_glow_emissive(base, flags, pad, world_pos, time)
  uniquement si le mode est non nul ; mode 0 → base inchangé (chemin neutre
  bit-identique pour tous les matériaux existants, flags/pad à zéro).
- Aucune allocation côté API ; les mises à jour se font à la demande quand
  l'état visuel change, pas obligatoirement à chaque frame. bytes_frame reste
  la formule documentée (les écritures matériaux R11 ne sont pas comptées).
- Limites : R2 uniquement (pas les matériaux R1 ni le chemin cutout R2),
  un seul mode/phase par matériau (pas de gradient par sommet), phase
  quantifiée au milliradian, écritures GPU visibles à la frame suivante.

Tests : sang/gpu_skin_tests.blood — "gpu R11: lueur par matériau — validation,
flags/pad, horloge visuelle" (CPU, 12 mots relus) et "gpu R11: lueur GPU —
émissif mis à jour après upload et rendu par le shader" (skip sans GPU :
vérifie le writeBuffer après upload + la modulation BREATHE par capture
hors écran). Suite sang : 263 tests verts.

## Capture hors écran d'une frame stagée (R10) — `gpu.blood`, `gpu_renderer.c`

Pour les aperçus/portraits mis en cache (texture HUD, vignette), SANG sait
rendre **une frame stagée** dans une petite cible hors écran puis la relire côté
CPU, sans passer par la surface du host :

```blood
// device déjà initialisé par au moins un present depuis gpu_attach.
// 1) stagier la scène exactement comme une frame (gpu_begin_frame,
//    gpu_set_view_proj/eye, hdr*/env*/post*/fx*, matériaux, meshes, instances).
// 2) capturer (synchrone, à réserver aux mises à jour rares — jamais par frame) :
let tex = sang.gpu_offscreen_capture(256u64, 256u64)   // Option<Vec<u8>>
match tex {
    .Some(rgba) => {
        // rgba : 256*256*4 octets RGBA8 sRGB straight-alpha (alpha = 255),
        // prêt pour ui.Window.upload_image / replace_image.
    },
    .None => { /* repli : aucune texture partielle */ },
}
```

- Le chemin est le **même pre-pass HDR/deferred** que le rendu présenté
  (G-buffer, décalques, sprites, post, FXAA), dans une texture temporaire au
  format de la cible host (BGRA8/RGBA8 géré, conversion en RGBA8).
- Retourne `None` (fail-closed) si le device n'est pas prêt (aucun present
  depuis `gpu_attach`), si `w`/`h` sont nuls ou > 4096, ou si la copie/map GPU
  échoue ; `gpu_last_error()` vaut alors 2 (`BAD_ARG`) ou 20
  (`SANG_GPU_ERR_OFFSCREEN`).
- La frame stagée est consommée (comme après un present) ; le compteur
  `frames_rendered` n'est **pas** incrémenté (seules les frames présentées
  comptent) et le prochain present redimensionne automatiquement le G-buffer
  à la surface.
- Côté UI, la texture s'affiche sans nouvelle API : `ui.Window.upload_image` /
  `replace_image` + `View.image` (déjà supportés par vendor/ui, shader image
  linéaire).
- Test : `sang.gpu R10: capture hors écran — scène stagée lisible en RGBA8,
  frames présentées inchangées` (skip sans GPU) + validation des dimensions
  (0 ou > 4096 → `None`).

## Verre dépoli sur la scène — `ui.Style.scene_frost`, Linux/wgpu

Un panneau d'interface laisse voir la scène 3D **floutée** derrière lui.

| Élément | Signature / valeur |
|---|---|
| `ui.Style.scene_frost` | `f32` 0..1, défaut 0 (éteint) : fraction dont le remplissage **propre** de la boîte s'efface au profit de la scène floutée |
| `ui.QUAD_SCENE_FROST` | `128u32`, drapeau du quad encodé (avec `QUAD_FROST`) |
| `ui.engine.scene_frosted` | `(q: QuadInst, frost: f32, opacity: f32) -> QuadInst` |

```blood
let verre = v.style(ui.Style {
    bg: .Some(ui.Color.srgb(14u8, 21u8, 30u8, 0.80f32)), // rendu de remplacement
    scene_frost: 0.6f32,                                  // avec flou : 0,80 × 0,4 de teinte
    glass: ui.Glass.Surface,
    radius: 7.0f32,
})
```

**Contrat.** La couleur déclarée est le rendu **sans** flou. Avec flou, le
remplissage est multiplié par `1 - scene_frost` et la scène floutée est posée
dessous ; liserés, reflets, lueur et enfants gardent leur force. La boîte se
peint exactement comme déclarée quand le flou n'existe pas : pas de pre-pass
armé (`blood_linux_pre_next`, donc pas de renderer 3D), surface de fenêtre sans
usage `TextureBinding`, ou autre backend. L'application éteint l'effet (qualité
basse) en déclarant `scene_frost: 0` : il n'y a pas de réglage global.

**Ce qui est flouté.** Uniquement ce que le pre-pass a dessiné. L'UI située sous
la boîte n'y figure pas : à `scene_frost` élevé, un panneau posé sur un autre
montre la scène, pas le panneau du dessous. Les hautes lumières sont compressées
(`rgb / (1 + 4 × luminance)`) pour qu'un texte clair reste lisible au-dessus d'un
lampadaire ou d'une flamme ; un grain fixe masque l'agrandissement.

**Coût.** Nul si aucun quad de la frame ne porte le drapeau. Sinon, **une seule
fois par frame**, quel que soit le nombre de panneaux : cible → 1/4 → 1/8 → 1/16
→ 1/8 → 1/4 (cinq petites passes, filtrage « dual »), puis un échantillon par
pixel de panneau, dans le quad lui-même. La pyramide du bloom n'est pas
réutilisée : elle ne contient que les hautes lumières HDR seuillées, pas l'image
de la scène, et le bloom est éteint par défaut.

**Sur Mac**, un quad overlay dépoli reçoit le flou `QUAD_FROST` à l'opacité de la
boîte ; la couche de base est inchangée. `scene_frost` n'a pas été compilé ni
vérifié sur Mac et Windows.

Tests : `sang/gpu_backdrop_tests.blood` (encodage des voies ; preuve pixel sur
une pre-pass réelle, et remplacement exact sans pre-pass).

## Touches de la boucle HDR fenêtrée — `hdr_loop.blood`

Transitions **pures** des contrôles du chemin `--hdr-pbr` fenêtré
(`run_hdr_window`, viewer/hdr_demo.blood), testables sans fenêtre
(`hdr_loop_tests.blood`, 9 tests). Codes d'entrée **déjà unifiés par
l'appelant** : `EV_KEY` porte `a` (touches nommées : Échap=27, Espace=32,
flèches, F1..F12), `EV_TEXT` porte `b` (caractère tapé — sous Linux les
lettres sans modificateur n'arrivent **pas** en EV_KEY mais en EV_TEXT,
`key_down_sym_repeat` vendor).

| Item | Signature |
|---|---|
| `HdrLoopKeys` | struct `@derive(Copy)` : quit, paused, clip_index, reset_clock, reset_t |
| `hdr_loop_keys_initial` | `(clip_index: u64) -> HdrLoopKeys` — clip **--clip résolu**, en marche |
| `hdr_loop_request_quit` | `(st) -> st` — EV_QUIT host (fermeture fenêtre, Ctrl+Q) |
| `hdr_loop_apply_key` | `(st, clip_count: u64, code: i32) -> st` — Échap→quit ; Espace→toggle pause (**reprise** : reset_clock pour ne pas rattraper la pause via `fixed_reset`) ; N/P→clip ±1 **wrap** modulo clip_count (+ reset_clock + reset_t) ; `clip_count==0` : N/P sans effet (jamais de modulo par zéro) ; **toute autre touche ignorée** (flèches/A/E/T/R/F/F12 ne sont PAS câblées dans ce chemin) ; les drapeaux reset_* décrivent la touche courante |
| Constantes | `HDR_LOOP_KEY_ESCAPE`=27, `HDR_LOOP_KEY_SPACE`=32, `HDR_LOOP_KEY_N_LOWER/UPPER`=110/78, `HDR_LOOP_KEY_P_LOWER/UPPER`=112/80 |

## Viewer de démonstration — `viewer/` (package `sang_viewer`)

Exécutable **consommateur** de la lib (le `main` n'est pas dans le package
`sang`). Fenêtre native, caméra iso, animation par `advance_fixed` sans chaîne
de timers (`scene.invalidate()` quand l'animation avance hors des messages ui).

```sh
./scripts/blood build sang_viewer.main --release -o out/sang-viewer
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --list-clips
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --clip Idle
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/Fox.glb --clip Run --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --list-clips
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --headless-render out/idle.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --pick-debug 480 300
# Chemin GPU 3D (lot R1) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --gpu-3d
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --clip idle --gpu-3d --headless-render out/cyborg-gpu.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --headless-render out/depth.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --flip-order --headless-render out/depth-flip.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --depth-demo --demo-hud --headless-render out/depth-hud.png --frames 2
# Chemin R2 (skinning GPU + instancing) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 4
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 4 --headless-render out/skin-4.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --gpu-skinning --instances 20 --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --check-skin
env -u LD_LIBRARY_PATH ./out/sang-viewer --srgb-probe
# Chemin R2b (mobs legacy mono-primitives sur le skinning GPU) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --gpu-skinning --instances 4 --headless-render out/skin-goblin-4.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/Fox.glb --gpu-skinning --instances 12 --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/giant.glb --check-skin
# Lineup mixte de preuve (1 Cyborg + N Goblin + N Fox + N Giant, draws = 4 types) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --instances 4 --headless-render out/lineup.png --frames 2
# Chemin R3A (HDR deferred + PBR) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --headless-render out/hdr.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-lights rim_moved --headless-render out/hdr-rim-moved.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-debug depth-ortho --headless-render out/hdr-depth-ortho.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-resize-demo --headless-render out/hdr-resize --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --hdr-pbr --instances 4 --run-ms 3000
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --instances 4 --run-ms 3000
# Chemin R4A (shadow map directionnelle + PCF 3×3, combiné à --hdr-pbr) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --headless-render out/hdr-shadow.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --hdr-lights key_moved --headless-render out/hdr-shadow-moved.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --hdr-debug shadow-vis --headless-render out/hdr-shadow-vis.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-time 0.9 --headless-render out/hdr-shadow-t09.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-resize-demo --shadows --headless-render out/hdr-resize-shadow --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --run-ms 3000
# Chemin R4B (PCSS directionnel + timestamps GPU, flags explicites) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-pcss --headless-render out/hdr-pcss.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --shadows --shadow-pcss --shadow-lab --shadow-lab-height 1.2 --headless-render out/hdr-lab.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --gpu-timings --run-ms 2500
# Chemin R5 (bloom HDR dans le pre-pass, DÉSACTIVÉ par défaut, requiert --hdr-pbr) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --bloom --headless-render out/hdr-bloom.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --bloom --bloom-threshold 0.8 --bloom-intensity 1.5 --headless-render out/hdr-bloom-custom.png --frames 2
# Chemin R6 (textures baseColor embarquées, DÉSACTIVÉ par défaut, requiert un chemin GPU 3D) :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --gpu-skinning --textures --headless-render out/goblin-tex.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/CesiumMan.glb --gpu-skinning --textures --headless-render out/cesium-tex.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --textures --headless-render out/cyborg-hdr-tex.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --lineup-demo --hdr-pbr --textures --headless-render out/lineup-hdr-tex.png --frames 2 --instances 2
# Preuves R6 reproductibles (A/B SHA-256 + pixels indépendants + chemins d'erreur) :
./scripts/verify-r6-textures
# Fix boucle fenêtrée HDR : --clip câblé partout, auto-test des touches, sans --run-ms = boucle jusqu'à Échap :
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --clip walk --headless-render out/hdr-walk.png --frames 2
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --hdr-self-test-keys
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/cyborg-rig.glb --hdr-pbr --clip run
```

**Boucle fenêtrée `--hdr-pbr` (fix « Application ne répond pas »)** :
`run_ms == 0` (défaut, **sans** `--run-ms`) = boucle **jusqu'à Échap ou
fermeture de la fenêtre** — plus aucun budget implicite ; `run_ms > 0` =
budget explicite (verify, `presents == attempts` exigé). Les events host
sont **pollés à chaque itération** (`ui.Window.poll` non bloquant — sans
cela le gestionnaire de fenêtres déclarait l'application « not responding »),
et le clip avance par `sang.fixed_clock`/`advance_fixed` (max 5 ticks
rattrapés, pas de chaîne de timers). **Contrôles câblés dans CE chemin
uniquement** : Échap/fermeture = quitter (sortie 0 « arrêt utilisateur »),
Espace = pause/reprise (reprise sans dette via `fixed_reset`), N/P = clip
suivant/précédent **depuis la sélection `--clip`** (wrap) ; les touches du
chemin classique (flèches, A/E/T/R/F/F12) n'y sont **pas** câblées.
`--clip <nom|index>` est résolu après chargement (`resolve_rigged_clip` +
validation de borne) sur **tous** les chemins HDR (fenêtré, headless,
resize) — nom et index donnent des PNG **byte-à-byte identiques**, un clip
invalide est refusé explicitement (exit 1). `--hdr-self-test-keys` (sans
`--run-ms`) injecte Espace/N/P/'a'/Échap via l'API host existante
`post_event` dans sa propre fenêtre et **assert les transitions de bout en
bout** (chaîne post_event → poll → scanner EV_KEY/EV_TEXT →
`hdr_loop_apply_key`) — preuve reproductible dans `scripts/verify` ; la
validation du clavier OS réel reste à faire interactivement.

Options : `--model <glb>` (requis sauf `--depth-demo`), `--clip <nom|index>` (nom
complet ou suffixe après `|` ; **aussi résolu sur les chemins `--hdr-pbr`**
fenêtré/headless/resize — erreur explicite si introuvable ou hors limites),
`--list-clips` (sans fenêtre), `--run-ms <n>`
(résumé presents/ticks/triangles ; **sans `--run-ms`, la boucle fenêtrée
`--hdr-pbr` tourne jusqu'à Échap/fermeture** — plus de budget implicite), `--headless-render <png>` (rendu PNG sans
fenêtre — CPU historique, ou **passe GPU** avec `--gpu-3d` / `--depth-demo`),
`--frames <n>` (temps d'animation pour headless), `--gpu-3d` (chemin GPU 3D :
passe depth + clipping near de `sang::gpu` composée sous le HUD, fond root
transparent sur ce chemin), `--gpu-skinning` (chemin R2/R2b : skinning GPU +
N instances dans UN draw instancié — scène riggée multi-primitives **ou**
`GlbModel` legacy mono-primitive Goblin/Giant/Fox ; avec `--headless-render`,
capture PNG + compteurs `draw_stats` vérifiés contre la formule exacte),
`--instances <n>` (1..256, avec `--gpu-skinning` :
instances à poses/transforms/teintes différents dans le même draw ; avec
`--lineup-demo` : mobs par type, 1..64), `--lineup-demo` (scène de preuve
mixte : 1 Cyborg armé + N Goblin + N Fox + N Giant normalisés par hauteur,
**draws = 4 types de modèles** — pas un draw par entité ; `--headless-render`
pour la capture PNG, `--run-ms` pour le run natif),
`--check-skin` (équivalence GPU vs CPU par readback compute, plusieurs
clips/temps, max |Δ| imprimé, tolérance 1e-4), `--srgb-probe` (0.5 linéaire →
octet ≈188 sur les chemins R1 et R2, sans modèle requis), `--depth-demo` (géométrie synthétique de preuve :
deux triangles qui se croisent + un triangle traversant le near, rendu headless
via la passe GPU + sondes de pixels sur stdout), `--flip-order` (avec
`--depth-demo` : inverse l'ordre de soumission — les comptes de pixels doivent
rester identiques), `--demo-hud` (avec `--depth-demo` : compose un quad UI jaune
au-dessus de la 3D), `--pick-debug <x> <y>` (affiche curseur écran, rayon monde,
point XZ, direction de dash — sans fenêtre), `--hdr-pbr` (chemin R3A : HDR
offscreen + G-buffer deferred + PBR direct + ACES, ne remplace pas les
chemins forward), `--hdr-lights <preset>` (all|key|key_moved|fill|rim|none|
rim_moved), `--hdr-debug <vue>` (final|normal|albedo|depth|depth-ortho|
emissive|metallic|roughness|shadow-map|shadow-vis), `--hdr-resize-demo`
(recréation G-buffer/hdr_color au resize + stabilité shadow map R4A),
`--shadows` (chemin R4A : shadow map directionnelle + PCF 3×3, **requiert
`--hdr-pbr`** ; échec explicite code non nul si demandées sans
directionnelle), `--shadow-bias <f>` / `--shadow-normal-offset <f>`
(défauts 0.002/0.02 justifiés par le sweep mesuré), `--shadow-size <256..4096>`
(défaut 1024, hors bornes → avertissement + défaut), `--shadow-time <s>`
(pose d'animation figée pour la preuve « l'animation pilote l'ombre »),
`--shadow-extents <f>` (half-extents de la light camera, défaut 4.0),
`--shadow-pcss` (mode PCSS directionnel R4B — le PCF 3×3 R4A reste le défaut ;
8 échantillons disque fixes, qualité non configurable),
`--shadow-softness <f>` / `--shadow-max-radius <f>` (avec `--shadow-pcss` :
tan du demi-angle source, défaut 0.01 ≈ 0.573° ; rayon max en texels),
`--shadow-lab [--shadow-lab-height <f>]` (scène lab synthétique à occluder à
hauteur connue pour mesurer la pénombre contact vs lointain),
`--gpu-timings` (timestamps GPU réels R4B, avec `--hdr-pbr` fenêtré :
supported/period/durées par passe, readback après present qui perturbe la
cadence — documenté ; fail explicite si non supporté),
`--hdr-self-test-keys` (auto-test de bout en bout des touches de la boucle
HDR fenêtrée, sans `--run-ms`),
`--help`. Détection automatique du
mode : statique (pas de skin/anim), riggé legacy (1 mesh), riggé multi-mesh
(`mesh_count > 1`).
## Génération procédurale de terrain — `procgen.blood`

Module pur et déterministe (aucun service, aucune horloge) pour produire un
terrain heightfield indexé, mixable avec les assets GLB de Directive.

```blood
@derive(Copy)
pub struct ProcTerrainConfig {
    pub size: f32 = 200.0f32       // côté du carré centré sur l'origine
    pub cells: u64 = 96u64         // 1..=160
    pub seed: u64 = 1u64
    pub flat_radius: f32 = 18.0f32 // disque central plat à y = base_y
    pub blend: f32 = 24.0f32       // largeur de transition (lisse)
    pub height: f32 = 14.0f32      // relief max au-dessus de base_y
    pub base_y: f32 = 0.0f32
    pub ridge: f32 = 0.5f32        // 0 doux, 1 crêtes
    pub roughness: f32 = 0.5f32
}

@derive(Copy, Eq)
pub enum ProcGenError {
    NonFiniteConfig, BadSize, BadCells, BadBlend, BadHeight,
}

pub const PROC_TERRAIN_MAX_CELLS: u64 = 160u64

pub fn procgen_error_message(err: ProcGenError) -> str
pub fn proc_terrain_validate(cfg: ProcTerrainConfig) -> () fails { ProcGenError }
pub fn proc_terrain_vertex_count(cfg: ProcTerrainConfig) -> u64
pub fn proc_terrain_triangle_count(cfg: ProcTerrainConfig) -> u64

pub fn proc_hash_u64(x: u64) -> u64
pub fn proc_hash_u32(x: u32) -> u32
pub fn proc_value_noise2(seed: u64, x: f32, z: f32) -> f32 // [-1, 1]
pub fn proc_fbm2(seed: u64, x: f32, z: f32, octaves: u64) -> f32 // [-1, 1]

pub fn proc_terrain_height(cfg: ProcTerrainConfig, x: f32, z: f32) -> f32
pub fn proc_terrain_material() -> GlbMaterial
pub fn proc_terrain_scene(cfg: ProcTerrainConfig) -> GlbStaticScene fails { ProcGenError }
```

Exemple d'appel :

```blood
let cfg = sang.ProcTerrainConfig { seed: 42u64, cells: 96u64, size: 200.0f32 }
let y = sang.proc_terrain_height(cfg, 35.0f32, -20.0f32) // même entrée => mêmes bits f32
let scene = sang.proc_terrain_scene(cfg)?
let (lo, hi) = sang.glb_scene_bounds(scene)?
// scene.primitives[0].material.name == "proc_terrain" (base_color claire,
// roughness 0.92, metallic 0, double_sided false) ; UV à zéro au rendu.
```

- **Déterminisme** : hash/grille f32 + `@overflow(wrap)` pour les mélanges
  u64/u32 ; mêmes `cfg` + coordonnées => mêmes bits. `proc_terrain_height`
  vaut exactement `base_y` dans `r <= flat_radius`, monte en douceur sur
  `blend`, puis forme des collines/crêtes croissantes vers le bord (anneau)
  bornées dans `[base_y, base_y + height]`.
- **Scène** : positions monde Y-up, normales lissées par différences finies
  centrales normalisées, indices avec winding sortant (+Y), `GlbInfo` cohérent
  (`indexed = true`, comptes vertex/index/triangle, 1 mesh / 1 primitive /
  1 matériau). Convient à `gpu_submit_static_scene` / `gpu_submit_mesh`.
- **Limites/budgets** : `cells <= 160` (défaut 96 => 9409 sommets, 18432
  triangles) ; `cells = 1` donne 4 sommets / 2 triangles. Validation typée
  refuse size <= 0, flat_radius hors `[0, size/2)`, blend <= 0, height < 0
  et les flottants non finis. Entrées non finies de bruit/hauteur => repli
  sûr (0 ou `base_y`). Aucune texture ; `normals_generated = false` car les
  normales sont explicitement fournies.


## Exemple de boucle de jeu

```blood
namespace mon_jeu

fn frame(mut clock: FixedClock, mut cam: OrthoCamera, now_ns: u64, move input: (f32, f32)) -> (FixedClock, OrthoCamera) {
    let next = advance_fixed(mut clock, now_ns)
    for _ in 0..next.1.steps {
        // game_tick(mut state) : simulation à pas fixe
    }
    let move = ground_input_vector(cam, input.0, input.1)
    // state.position = state.position.add(move.scale(speed * FIXED_DT))
    cam = ortho_follow(cam, state.position)
    // let vp = ortho_view_projection(cam, w, h)
    // let tris = glb_triangles_ortho(skinned, cam, w, h, ModelTransform { position: state.position })
    // view.tris(tris.view_of())
    (next.0, cam)
}
```

## Collisions 2D XZ — `collision.blood`

Module pur CPU (aucune dépendance GPU/UI, aucun service) : collisions
déterministes dans le plan XZ (Y-up) pour le monde statique, les entités en
cercle et les projectiles balayés. Mêmes entrées => mêmes bits ; tout hit
retourne `t` dans `[0, 1]`, plus petit `t` d'abord, égalité départagée par
index croissant puis cercle avant boîte. Les normales pointent de l'obstacle
vers le cercle mobile (direction de poussée). Les overlaps/containment
incluent le contact (bords compris) ; les boîtes inversées sont normalisées
explicitement.

```blood
@derive(Copy)
pub struct CollisionCircle { pub x: f32, pub z: f32, pub radius: f32 }

@derive(Copy)
pub struct CollisionAabb { pub min_x: f32, pub min_z: f32, pub max_x: f32, pub max_z: f32 }

@derive(Copy)
pub struct CollisionHit {
    pub t: f32              // [0, 1] le long du sweep/segment
    pub index: u64          // index stable du collider (0 pour les tests locaux)
    pub is_box: bool
    pub normal_x: f32       // normale de poussée (unitaire)
    pub normal_z: f32
}

@derive(Copy)
pub enum CollisionShape {
    Circle { circle: CollisionCircle }
    Box { box: CollisionAabb }
}

pub struct CollisionWorld { /* grille dense bornée + Vec de colliders */ }

pub const COLLISION_GRID_CELLS: u64 = 128u64
pub const COLLISION_GRID_MAX_CELLS: u64 = 256u64
pub const COLLISION_RESOLVE_ITERATIONS: u64 = 8u64
pub const COLLISION_MOVE_ITERATIONS: u64 = 8u64
pub const COLLISION_TOUCH_EPS: f32 = 0.00001f32

// Constructeurs / normalisation
pub fn collision_circle(x: f32, z: f32, radius: f32) -> CollisionCircle
pub fn collision_aabb(min_x: f32, min_z: f32, max_x: f32, max_z: f32) -> CollisionAabb
pub fn collision_aabb_normalize(box: CollisionAabb) -> CollisionAabb

// Overlaps, containment, closest point, normales
pub fn circles_overlap(a: CollisionCircle, b: CollisionCircle) -> bool
pub fn circle_aabb_overlap(circle: CollisionCircle, box: CollisionAabb) -> bool
pub fn aabb_overlap(a: CollisionAabb, b: CollisionAabb) -> bool
pub fn circle_contains_point(circle: CollisionCircle, x: f32, z: f32) -> bool
pub fn circle_contains_circle(outer: CollisionCircle, inner: CollisionCircle) -> bool
pub fn aabb_contains_point(box: CollisionAabb, x: f32, z: f32) -> bool
pub fn aabb_contains_aabb(outer: CollisionAabb, inner: CollisionAabb) -> bool
pub fn aabb_contains_circle(box: CollisionAabb, circle: CollisionCircle) -> bool
pub fn closest_point_aabb(x: f32, z: f32, box: CollisionAabb) -> (f32, f32)
pub fn circle_circle_normal(moving: CollisionCircle, obstacle: CollisionCircle) -> (f32, f32)
pub fn circle_aabb_normal(circle: CollisionCircle, box: CollisionAabb) -> (f32, f32)

// Sweeps anti-tunneling (t dans [0, 1]) et raycast/segment
pub fn sweep_circle_circle(from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32, obstacle: CollisionCircle) -> Option<CollisionHit>
pub fn sweep_circle_aabb(from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32, box: CollisionAabb) -> Option<CollisionHit>
pub fn ray_circle(origin_x: f32, origin_z: f32, dx: f32, dz: f32, circle: CollisionCircle) -> Option<CollisionHit>
pub fn ray_aabb(origin_x: f32, origin_z: f32, dx: f32, dz: f32, box: CollisionAabb) -> Option<CollisionHit>
pub fn segment_aabb(ax: f32, az: f32, bx: f32, bz: f32, box: CollisionAabb) -> Option<CollisionHit>

// Résolution locale et limites
pub fn resolve_circle_circle(x: f32, z: f32, radius: f32, obstacle: CollisionCircle) -> (f32, f32)
pub fn resolve_circle_aabb(x: f32, z: f32, radius: f32, box: CollisionAabb) -> (f32, f32)
pub fn clamp_circle_to_aabb(x: f32, z: f32, radius: f32, bounds: CollisionAabb) -> (f32, f32)

// Monde statique + grille spatiale dense bornée
pub fn collision_world_new(cell_size: f32) -> CollisionWorld
pub fn collision_world_new_bounds(cell_size: f32, origin_x: f32, origin_z: f32, cells_x: u64, cells_z: u64) -> CollisionWorld
pub fn add_circle(mut world: CollisionWorld, circle: CollisionCircle) -> u64
pub fn add_box(mut world: CollisionWorld, box: CollisionAabb) -> u64
pub fn world_clear(mut world: CollisionWorld) -> ()
pub fn world_count(world: CollisionWorld) -> u64
pub fn collision_world_count(world: CollisionWorld) -> u64
pub fn world_collider(world: CollisionWorld, index: u64) -> Option<CollisionShape>
pub fn world_set_bounds(mut world: CollisionWorld, bounds: CollisionAabb) -> ()
pub fn world_clear_bounds(mut world: CollisionWorld) -> ()
pub fn query_circle(world: CollisionWorld, x: f32, z: f32, radius: f32) -> Vec<u64>
pub fn sweep_circle(world: CollisionWorld, from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32) -> Option<CollisionHit>
pub fn sweep_circle_world(world: CollisionWorld, from_x: f32, from_z: f32, dx: f32, dz: f32, radius: f32) -> Option<CollisionHit>
pub fn raycast(world: CollisionWorld, origin_x: f32, origin_z: f32, dx: f32, dz: f32) -> Option<CollisionHit>
pub fn resolve_circle_world(world: CollisionWorld, x: f32, z: f32, radius: f32) -> (f32, f32)
pub fn move_circle(world: CollisionWorld, x: f32, z: f32, dx: f32, dz: f32, radius: f32) -> (f32, f32, bool)
```

Exemple monde + bâtiments/rochers + déplacement d'entité + projectile balayé :

```blood
let world = sang.collision_world_new(4.0f32) // grille 128×128 centrée, [-256, 256)
sang.world_set_bounds(mut world, sang.collision_aabb(-100.0f32, -100.0f32, 100.0f32, 100.0f32))
let building = sang.add_box(mut world, sang.collision_aabb(10.0f32, -4.0f32, 20.0f32, 4.0f32))
let rock = sang.add_circle(mut world, sang.collision_circle(-6.0f32, 8.0f32, 1.5f32))

// Entité cercle : glisse le long des murs, bornée au monde, anti-tunneling.
let moved = sang.move_circle(world, 0.0f32, 0.0f32, 4.0f32, 1.0f32, 0.5f32)
let next_x = moved.0
let next_z = moved.1
let hit_something = moved.2

// Projectile : premier hit sur tout le déplacement (t dans [0, 1]).
let shot = sang.sweep_circle(world, 0.0f32, 0.0f32, 30.0f32, 0.0f32, 0.25f32)
match shot {
    .Some(h) => {
        // h.t, h.index (building ou rock), h.is_box, h.normal_x/z
        let impact_x = 0.0f32 + 30.0f32 * h.t
        let impact_z = 0.0f32
    },
    .None => (), // aucun obstacle sur le segment
}

// Candidats locaux triés sans doublons pour un rayon/zone de jeu.
let near = sang.query_circle(world, 0.0f32, 0.0f32, 6.0f32)
```

- **Grille** : dense bornée `cells_x × cells_z` (défaut 128×128, max 256×256
  par côté), cellules entières, listes chaînées stockées dans des `Vec`
  (aucun HashMap). `add_circle`/`add_box` insèrent le collider dans toutes
  les cellules recoupées par son AABB (un collider à cheval sur plusieurs
  cellules est donc trouvé partout). Chaque insertion ajoute O(cellules
  couvertes) nœuds, taille mémoire bornée par le nombre de colliders ×
  cellules couvertes. `query_circle` renvoie les index triés croissants sans
  doublons des colliders des cellules recoupées par l'AABB du cercle
  (broad-phase, peut inclure des voisins de cellule, aucun faux négatif).
  Les coordonnées hors grille sont ramenées aux cellules de bord.
- **Déplacement** : `move_circle` dépénètre d'abord via
  `resolve_circle_world` (itératif borné à 8 itérations, clamp aux limites
  si `world_set_bounds`), puis effectue un sweep continu du reste du
  déplacement, retire la composante rentrante le long de la normale (glissement)
  et recommence au plus 8 fois. `move_circle(...).2` vaut `true` s'il y a
  eu contact, dépénétration ou clamp. `resolve_circle_world` pousse aussi hors
  des obstacles mais sans glissement balayé.
- **Cas dégénérés** : rayon <= 0 ou non fini nettoyé à 0 ; box inversée
  normalisée ; `dx = dz = 0` sans overlap => `.None`, avec overlap => `t = 0` ;
  contact initial pénétrant => `t = 0` ; effleurement tangent/fuyant d'un
  sweep => `.None` (le glissement n'est pas bloqué) ; ray/segment avec
  origine dans ou sur la forme => `t = 0`. `circle_aabb_normal` et
  `resolve_circle_aabb` choisissent la face la plus proche avec tie fixe
  min_x, max_x, min_z, max_z.
- **Coûts/limites** : requêtes O(cellules recoupées + colliders candidats)
  au lieu de O(N) ; grille initialisée en O(cells_x × cells_z) (128×128 par
  défaut) ; déplacement borné à 8 itérations de sweep et 8 itérations de
  dépénétration ; pas de rotating box ni de pente Y (XZ pur). Pour un monde
  plus grand que la grille par défaut, utiliser `collision_world_new_bounds`
  avec un `cell_size` adapté.

## Audio procédural, mixeur 32 voix et périphérique — `audio.blood`

Package `sang`, namespace `sang`. Deux chemins complémentaires : le mixeur
Blood `AudioEngine` (table ci-dessous) mixe dans le fil appelant via
`AudioEngine.render` — référence hors ligne pour les dumps (`--audio-dump`)
et les tests, déterministe, sans périphérique. Le chemin temps réel porte le
mixeur en C (`audio_mixer.c`) dans le fil audio dédié d’`audio_device.c` :
le fil principal poste des événements (play, play_cut, boucles par canal,
stop_all) dans une file SPSC sans verrou et soumet la musique dans un anneau
SPSC avec avance (capacité 6 s) ; le fil audio mélange voix + musique,
applique bus/duck/master/limiteur et écrit ALSA `default`, sans allocation
ni verrou. Sans périphérique, `AudioHost.open()` retourne 0 : muet silencieux.
Latence ALSA demandée 25 ms (env `SANG_AUDIO_LATENCY_US`, 5000..60000) ;
latence d’un tir = prise en charge de l’événement (≤ 1 bloc, ~1 ms mesuré)
+ tampon ALSA (26,7 ms max mesuré) + quantum PipeWire (1024 = 21,3 ms).

| Item | Signature / contrat |
|---|---|
| constantes | `AUDIO_SAMPLE_RATE = 48000`, `AUDIO_BLOCK_FRAMES = 512`, `AUDIO_MAX_VOICES = 32`, bus `AUDIO_BUS_EFFECTS/MUSIC/INTERFACE/AMBIENCE`, `AUDIO_THROTTLE_WINDOW_FRAMES = 2880` (60 ms) et `AUDIO_THROTTLE_MAX = 3`, `AUDIO_MAX_VOICES_PER_CLIP = 6` (plafond de voix simultanées par clip), `AUDIO_DUCK_FACTOR = 0.35` |
| `AudioWave` | enum Copy : `Sine Square Saw Triangle Noise` |
| `AudioTone` | struct Copy : `wave, freq_start, freq_end, duration, volume, attack, decay, fm_ratio, fm_index, noise_mix, lowpass, drive, seed` |
| `audio_render_tone(tone) -> Vec<f32>` | synthèse mono 48 kHz : oscillateurs lissés (carré/scie/triangle en séries d'harmoniques bornées, sans saut d'échantillon), FM, bruit déterministe, filtre passe-bas 1 pôle, enveloppe d'attaque C1 (smoothstep) + decay, fondu de bords 5 ms max, drive doux ; début et fin exactement à zéro ; jamais de NaN/infini |
| `audio_mix_into(mut dst, src, offset_frames, gain)` | mixage additif d'un buffer dans un autre |
| `audio_reverb_mono(samples, wet, feedback, delay_ms) -> Vec<f32>` | réverbération courte déterministe (deux peignes) |
| `audio_loop_wrap(samples, fade_frames) -> Vec<f32>` | boucle sans clic par fondu croisé fin→début |
| `audio_limit(x) -> f32` | limiteur doux : transparent sous 0,66, asymptote < 0,82 (crête échantillon < -1,7 dBFS, crête réelle < -1 dBTP), NaN → 0 |
| `AudioClip` | `{ samples: Vec<f32>, looped: bool }` |
| `AudioEngine` | 32 voix + clips + master + 4 bus + ducking + throttling + plafond de voix par clip + variation + écouteur XZ ; `audio_engine_new()` |
| `AudioEngine.add_clip(move clip) -> u64` | identifiant stable 0..n-1 ; `clip_count()` |
| `audio_engine_set_volumes(mut e, master, effects, music, interface, ambience)` | volumes bornés 0..1 ; au démarrage appliqués directement, ensuite lissés sur 50 ms par `render` |
| `audio_engine_set_duck(mut e, ducked)` | cible musique 35 % (rampe 120 ms) ; `duck_active(e)` |
| `audio_engine_set_listener(mut e, x, z, right_x, right_z)` | position et axe droit pour `play_at` |
| `AudioEngine.play_ex(clip, gain, pan, priority, vary) -> u64` | choix voix libre sinon vol de la priorité la plus basse (refus si trop faible), throttling ≤ 3/60 ms, plafond `AUDIO_MAX_VOICES_PER_CLIP` voix simultanées par clip (la plus ancienne s'éteint en fondu de 40 ms), variation ±2,5 % hauteur / ±7 % gain ; handle voix+1 ou 0 |
| `AudioEngine.play(...)` / `play_at(clip, x, z, gain, priority)` | variante standard variée / spatialisée (atténuation 1−d/28 au carré, panoramique projeté) |
| `AudioEngine.play_at_ex(clip, x, z, gain, priority, vary)` | spatialisée à variation contrôlable : `vary=false` joue la prise à l'identique (hauteur 1.0, gain fixe) |
| `AudioEngine.play_cut(clip, gain, pan, priority, fade_frames)` | rafale : rejoue le clip sans variation en coupant la queue de toute voix active sur le même clip par un fondu linéaire de `fade_frames` trames (15 ms = 720 à 48 kHz) |
| `AudioEngine.start_loop(...)` / `set_loop(handle, gain, pan, active)` / `stop_all()` | boucles ambiance/moteur sans throttling, fondu d'entrée 10 ms, arrêt par rampe de gain 40 ms ; `active_voices()`, `voice_at(handle)` |
| `AudioEngine.render(mut e, frames, music: [f32]) -> Vec<f32>` | bloc stéréo entrelacé (frames×2) : voix (voix×gain×bus), musique externe×bus×duck, master, limiteur final ; toutes les rampes gain/pan/bus/master/duck sont lissées par échantillon, voix volées/arrêtées en queue de libération 5 ms ; `music` même format, vide autorisé |
| `audio_wav_bytes(left, right) -> Vec<u8>` | encodeur WAV PCM16 stéréo 48 kHz |
| `AudioHost` | `pub extern service` (symboles `sang_audio_*`) : service temps réel du fil audio dédié — fonctions détaillées dans le contrat ci-dessous |

**Service `AudioHost` (temps réel)** : `open()` ouvre ALSA `default` et
initialise le mixeur sans lancer le fil (0 si aucun périphérique) ;
`start()` verrouille les clips et lance le fil de mixage (à appeler après
l’upload) ; `open_null()` mode « null » déterministe sans périphérique ni fil
(pour les tests) ; `close()`/`opened()` ; `set_clip(id, samples, looped)`
upload un clip mono (copie, refusé après `start`) ; `play(clip, gain, pan,
prio, vary)` poste un one-shot (bus effets) ; `play_cut(..., fade)` rafale
avec coupe de queue ; `loop_set(channel, clip, gain, pan, prio, bus, active)`
boucle par canal 0..7, idempotente (repostée à chaque frame, un refus se
répare au post suivant, changement de clip = crossfade) ; `stop_all()` ;
`set_volumes(master, fx, music, iface, amb)` et `set_duck(ducked)` cibles de
jaugeage atomiques lissées par le fil audio ; `submit_music(samples)`
soumet des frames stéréo entrelacées à l’anneau musique (retourne les frames
acceptées) ; `music_buffered()` frames en avance ; `time_frames()` horloge du
mixeur ; `stats(mut out)` 16 compteurs `[opened, frames_written, xruns,
event_drops, music_buffered, music_gaps, peaks_over_ceil, plays_accepted,
plays_refused, voices_active, plug_delay_max, time_frames, music_submitted,
blocks_rendered, mode, clip_count]` ; `pump(blocks)` mixe N blocs synchrones
en mode null ; `dump_enable(cap)`/`dump_wav(path)` accumulent et écrivent la
sortie mixée en WAV ; `write_wav(path, left, right)` écrit un WAV PCM16 sans
ouvrir de périphérique (dumps headless).

**Tampon adaptatif** : `buffer_ms()` retourne la latence tampon courante en
ms. Le niveau monte d'un cran (+10 ms, max +20 ms au-dessus de la base
`SANG_AUDIO_LATENCY_US`, 25 ms par défaut) après deux manques (`xruns`) dans
une fenêtre de 10 s, et redescend d'un cran après deux minutes sans manque.
La montée est ré-négociée au moment du xrun (tampon vide : aucune coupure
ajoutée) ; la descente passe par un fondu sortant/entrant de 40 ms autour de
la ré-négociation (pas de clic). `adapt_probe(op, arg)` est un hook de test
(op 0 = init(base_us), 1 = xrun(now_ms), 2 = tick(now_ms), 3 = latence_us ;
retourne la latence en µs) qui pilote la machine à états sans périphérique.

**Contrat temps réel** : file d’événements SPSC 512 entrées et anneau musique
SPSC 6 s, sans verrou (atomiques acquire/release) ; événement perdu →
`event_drops`, bloc sans musique → `music_gaps`, échantillon pré-limiteur
au-dessus de 0,82 → `peaks_over_ceil`. Le fil audio n’alloue jamais : blocs
sur pile, clips et anneaux pré-alloués. Politiques de voix portées à
l’identique du mixeur Blood (throttling 3/60 ms, plafond 6 voix/clip, vol par
priorité, releases 5 ms, fondus 24/480 trames, variation ±2,5 %/+7 %).
Tests : `audio_tests.blood` (mixeur Blood) et `audio_rt_tests.blood` (mixeur
C en mode null, comparaison échantillon par échantillon avec la référence
Blood). **Déterministe** : chaque clip dépend uniquement de ses paramètres et
de sa seed ; le mixeur n’utilise pas le RNG de simulation.

## Décodage WAV PCM16 — `wav.blood`

| API | Contrat |
|---|---|
| `wav_decode(bytes) -> AudioClip` | décode un WAV RIFF PCM16 mono ou stéréo 48 kHz en clip mono (stéréo mixée (L+R)/2) ; erreurs typées `WavError` : en-tête ou chunk tronqué, magic/form invalide, taille RIFF incohérente, fmt/data manquant, format non PCM, canaux autres que 1/2, fréquence autre que 48000, profondeur autre que 16, données non alignées ou vides — jamais de silence muet |
| `wav_load_file(path) -> AudioClip` | lit le fichier (`needs { std.sys.Fs }`) puis décode ; erreur `Io` explicite si le fichier est absent |
| `wav_error_message(err) -> str` / `wav_error_code(err) -> u32` | message lisible / code stable (WAV_ERR_*) pour logs et tests |

Tests : `wav_tests.blood` (mono, stéréo, tronqué, format non PCM, vide, magie, fréquence, profondeur, canaux, fichier absent).

## Décodage OGG Vorbis — `ogg.blood` + `ogg_vorbis.c`

Décodage à la volée de fichiers OGG Vorbis (libvorbisfile système, liée via
`package.blood`) en flux stéréo entrelacé f32 48 kHz. Le handle C copie les
octets à l'ouverture (le tampon source peut être libéré après l'appel) ; le
décodage est incrémental par blocs sur le fil appelant et boucle
automatiquement en fin de flux — les assets sont préparés avec un fondu de
boucle cuit (voir `audio_loop_wrap`), le raccord est continu par construction.

| Item | Signature / contrat |
|---|---|
| `OggError` | erreurs typées : `Io { message }`, `Format`, `UnsupportedRate { rate }`, `UnsupportedChannels { count }`, `Empty`, `Decode { code }` ; `ogg_error_code` / `ogg_error_message` |
| `OggHost` | `pub extern service` (symboles `sang_ogg_*`) : `open(data, err)`, `decode(handle, out, max_frames)`, `total_frames`, `channels`, `loops`, `error`, `close` |
| `OggStream` | `{ total_frames, channels }` + handle privé ; `ogg_stream_none()` valeur neutre |
| `ogg_open(bytes)` | ouvre un flux depuis les octets ; 48000 Hz requis, 1 ou 2 canaux (mono dupliqué L=R) ; erreurs typées, jamais de silence muet |
| `ogg_stream_decode(mut s, max_frames)` | décode jusqu'à `max_frames` trames (2 flottants par trame), boucle en fin de flux ; retourne un `Vec<f32>` stéréo entrelacé |
| `ogg_stream_loops(s)` / `ogg_stream_close(mut s)` | compteur de bouclages / fermeture idempotente du handle C |
| `ogg_load_file(path)` | lit le fichier (`needs { std.sys.Fs }`) puis ouvre le flux ; erreur `Io` explicite si absent |
| `ogg_decode_all(bytes)` | décode le flux entier (sans boucler) puis referme : tests et vérification de raccord |

Contrat : aucun décodage dans le fil audio temps réel (appelé par le fil
principal, pompe musique) ; aucune lecture disque pendant le décodage.
Tests : `ogg_tests.blood` (fixtures `assets/ogg/`, erreurs typées,
déterminisme, bouclage, raccord sur échantillons).
## Effets par instance sur modèles statiques — gpu_submit_static_instance_fx (R12)

| Item | Signature |
|---|---|
| gpu_submit_static_instance_fx | (model_id: u64, model: Mat4, tint: ui.Color, fx: Vec<f32>) -> bool — instance statique avec 12 flottants d effet ; gpu_submit_static_instance reste l entrée sans effet (forward C). |

Layout fx (12 flottants = 3 vec4 WGSL dans SangGpuInstance.fx, struct passée de 96 à 144 octets) :

- fx[0..4] = (mode, cut_y, band_w, grid_freq)
- fx[4..8] = (dark_mix, scan_r, scan_g, scan_b)
- fx[8..12] = (edge_r, edge_g, edge_b, k_global)

mode 0 = aucun effet (défaut, memset). mode 1 = reconstruction, appliquée dans
le shader fragment sur la position monde wp (aucune transparence) :

- wp.y < cut_y : rendu normal (bas fini) ;
- cut_y <= wp.y < cut_y + band_w : bande de balayage horizontale, émissif
  scan * (0.5 + 1.7 k²) avec k = 1 - (wp.y - cut_y)/band_w ;
- wp.y >= cut_y + band_w : volume assombri (mix(base, sombre, dark_mix)) +
  grille d aretes émissive edge sur les lignes de la grille 3D de pas
  1/grid_freq, pulsation lente via le temps de frame.

fx[11] (k_global) multiplie l emissif total du dessus — bande de balayage,
grille d aretes et emissif materiau compris : valeur <= 0 = 1.0 (defaut),
sinon la valeur connue. Sert a attenuer le premier plan (ex. grille divisee
par deux sous la barre d action) sans toucher au bas fini ni a l assombrissement.

L effet est câblé dans les 4 variantes fragment R2 (forward/gbuffer,
texturé/non texturé) via apply_instance_fx ; les instances sans fx restent à
zéro (memset) donc inchangées. Preuve GPU : test gpu_fx_instance dans
gpu_skin_tests.blood (readback offscreen, etendu au multiplicateur k_global).

## Anticrénelage spéculaire par variation de normale (R13)

Dans les fragment shaders forward (4 variantes) et les passes deferred
(fs_lighting, fs_lighting_ext), la rugosité effective du spéculaire est
élargie selon la variation de normale à l écran :

    nvar = length(dpdx(n)) + length(dpdy(n))
    rough_aa = clamp(rough + nvar * 0.8, 0, 1)

rough_aa remplace rough dans spec_power/spec (forward), dans les appels
brdf_direct (deferred) et dans le spéculaire IBL (env_radiance /
env_brdf_approx). Sur une surface plane nvar = 0 donc rough_aa = rough :
rendu inchangé (les tests readback existants, ex. gpu_fx_instance,
exercent ces shaders avec des normales constantes). But : adoucir les
highlights aliquotes sur les métaux courbés (bottes, écailles) que FXAA
ne corrige pas. Constante 0.8 écrite dans les shaders (gpu_renderer.c).



## Suréchantillonnage de la scène 3D (R14) — gpu_set_render_scale

gpu_set_render_scale(v) (sang::gpu, needs GpuHost) fixe l echelle de
rendu 3D : 1.0 = natif (chemin inchange, octet pour octet), >1 = la scene
3D entiere est rendue dans une cible intermediaire a (largeur*v, hauteur*v)
puis reduite dans la cible native par une passe plein ecran (triangle
fullscreen, uv interpole par le vertex shader, textureSampleLevel avec
sampler lineaire clamp). L interface (passe UI du host) reste TOUJOURS a
la resolution native. v est borne a [0.5, 3] ; non fini ou <0.5 donne 0.5.
Une echelle <1 rend la scene 3D en dessous de la resolution native puis
l agrandit dans la cible native (meme passe, echantillonnage lineaire) ;
seul un scale dans [0.99, 1.01] court-circuite le wrapper (chemin natif).

- gpu_get_render_scale() : echelle demandee (bornee).
- gpu_last_render_scale() : echelle reellement appliquee au dernier
  pre_pass (1.0 = chemin natif) — preuve de chemin pour les tests.
- Le wrapper sang_gpu_pre_pass (gpu_renderer.c) aiguille : scale <= 1.01
  appelle directement l implementation ; sinon rendu impl dans g_ss_view
  (reutilise, recree si dimensions ou format changent) puis downsample.
- sang_gpu_offscreen_capture(w, h, ...) passe par le meme wrapper : la
  capture reste en w*h natif quelle que soit l echelle.
- Cout : memoire et fill rate croissent en v^2 (gbuffer, HDR, depth a
  resolution v fois) ; a mesurer par scene.
- Test : gpu R14 render scale (gpu_skin_tests.blood) — capture 16x16 de
  memes dimensions a 1x et 2x, chemin SSAA prouve par
  gpu_last_render_scale, champ uniforme conserve par la reduction
  (tolerance 6/255), bornes 9 vers 3, 0.5 desormais valide (voir R17).



## Echelles sous 1.0, agrandissement et taille interne (R17)

- sang_gpu_set_render_scale accepte desormais [0.5, 3] : une echelle <1 rend
  la scene 3D en dessous du natif puis l agrandit dans la cible native.
- sang_gpu_set_upscale_mode(0|1) : 0 = echantillonnage lineaire, 1 = variante
  « nettete » 5 taps (centre 1.36 - voisins 0.09, via textureDimensions,
  aucun uniform supplementaire) — agrandissement de qualite, pas un flou.
- sang_gpu_internal_width/height : taille interne reellement rendue au
  dernier pre_pass (lisible pour un controle d echelle dynamique).
- Cote Blood : gpu_set_upscale_mode, gpu_internal_width/height.
- Test : gpu R17 (gpu_skin_tests.blood) — scale 0.75 -> interne 12x12 pour
  une capture 16x16, mode nettete capturee sans erreur.

## Silhouette masquée XRAY (mode fx 7) — gpu_skin.blood, gpu_renderer.c

Passe de « scan » pour les instances CACHÉES par un décor : seconde passe des
modèles instanciés dans le G-buffer, test de profondeur INVERSÉ (Greater, sans
écriture) et fusion additive sur la seule cible émissive g2 (g0/g1 en
writeMask None). Seuls les fragments derrière un décor passent ; la partie
visible de l'instance reste rendue normalement. Grille stable à l'écran,
contour par Fresnel, balayage lent d'une ligne de scan. Aucun discard dans
le FS (early-z conservé) : le coût fragment se limite aux zones cachées.

- gpu_xray_set_enabled(on: bool) — active la passe (défaut : désactivée).
- gpu_xray_set_params(color: math.Vec3, grid_pitch_px: f32, scan_speed: f32, contour: f32, time: f32) —
  couleur rgb de la trame, pas de grille en pixels écran (divisé par la
  densité par instance), vitesse du balayage en cycles/s, intensité du
  contour, temps courant pour l'animation du scan.
- gpu_xray_fx(opacity: f32, density: f32) -> Vec<f32> — construit les 12
  flottants fx d'une instance : mode 7 en fx[0], opacité bornée 0..1 en fx[1],
  densité (min 0.05) en fx[2], reste à zéro.
- gpu_submit_instance_fx(model_id, model, tint, palette, fx) — soumission
  skinnée avec fx (contrat de gpu_submit_instance + 12 flottants copiés
  dans l'instance).

Exemple (ennemi caché, opacité lissée côté jeu) :

  sang.gpu_xray_set_enabled(true)
  sang.gpu_xray_set_params(math.Vec3.new(1.0f32, 0.18f32, 0.50f32), 7.0f32, 0.10f32, 0.85f32, fx_time)
  let fx = sang.gpu_xray_fx(opacity, if elite { 1.6f32 } else { 1.0f32 })
  let ok = sang.gpu_submit_instance_fx(model_id, sang.model_matrix(tr), tr.tint, pose.joint_palette.view_of(), fx)

L'instance en mode 7 est rendue NORMALEMENT par la passe opaque
(apply_instance_fx retourne inchangé pour ce mode) et en scan par la passe
xray ; une opacité <= 0.004 ne dessine rien dans la passe xray. Coût : un draw
indexé par modèle instancié, fragments limités aux zones cachées. Le mode 7 est
réservé au scan ; les modes 0 (aucun) et 1 (reconstruction) sont inchangés.
Tests : gpu_xray_tests.blood (packing, bornes) ; la preuve GPU vit dans les
captures du jeu.


## Agrandissement bicubique (R18)

- sang_gpu_set_upscale_mode accepte desormais 0 (lineaire), 1 (nettete 5 taps)
  et 2 (bicubique Catmull-Rom 4x4, poids negatifs legers, bords clampes) :
  l agrandissement sous le natif reste lisse sur les lignes fines sans halo
  de nettete ni flou de box.
- Test : gpu R18 (gpu_skin_tests.blood) — mode 2 a scale 0.75, capture 16x16,
  interne 12x12 lisible.


## R21 — Volume de lumiere bakee

Bake au chargement de zone d un volume 3D basse resolution (128 x 128 x 12
couches, RGBA16F, zone 88 x 88 m sur 12 m de haut) contenant par cellule :
- texture W : poids scalaires des 4 groupes de lampes (RGBA) ;
- texture D : direction dominante codee (RGB = dir * 0.5 + 0.5) + poids total.

Le bake lance un rayon de chaque cellule vers chaque lampe ponctuelle et
teste l occlusion contre des AABB 3D du decor (footprints + hauteur).
12 submits (une couche par submit), mesure optionnelle par readback.

Echantillonnage dans fs_lighting / fs_lighting_ext : interpolation
trilinéaire manuelle entre 2 couches du texture array, decalage le long de
la normale (vol_noffset, defaut 0.35 m) contre les fuites, terme wrap
(defaut 0.25), N.L avec la direction dominante. Couleurs et gains des
groupes venant des uniforms (live, pour l onde « pouls »).

API Blood (sang) : gpu_bake_volume(lights, boxes, ox, oy, oz, sx, sy, sz),
gpu_light_point_group(pos, color, intensity, range, group),
gpu_set_vol_group(idx, gain), gpu_set_vol_color(idx, r, g, b),
gpu_set_vol_wrap(w), gpu_set_vol_noffset(m), gpu_set_vol_measure(on),
gpu_vol_last_ms(). Structure GpuBox { bmin: Vec4, bmax: Vec4 }.

Memoire video : 2 x 128 x 128 x 12 x 8 o = 3,1 Mo + buffers lumieres/boites.
Debug : vue composite 10 = contribution du volume seule.
