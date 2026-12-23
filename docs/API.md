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

## Viewer de démonstration — `viewer/` (package `sang_viewer`)

Exécutable **consommateur** de la lib (le `main` n'est pas dans le package
`sang`). Fenêtre native, caméra iso, animation par `advance_fixed` sans chaîne
de timers (`scene.invalidate()` quand l'animation avance hors des messages ui).

```sh
./scripts/blood build sang_viewer.main --release -o out/sang-viewer
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --list-clips
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/goblin.glb --clip Idle
env -u LD_LIBRARY_PATH ./out/sang-viewer --model assets/models/Fox.glb --clip Run --run-ms 3000
```

Options : `--model <glb>` (requis), `--clip <nom|index>` (nom complet ou
suffixe après `|`), `--list-clips` (sans fenêtre), `--run-ms <n>` (résumé
presents/ticks/triangles), `--help`. Dans le code consommateur, les items de la
lib se qualifient `sang.xxx`.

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
