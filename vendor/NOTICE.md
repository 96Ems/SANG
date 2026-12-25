# Dépendances Blood vendorées

Les répertoires `abi`, `math`, `ui`, `ui.authority`, `ui.doc`, `ui.handoff`, `ui.render_plan`, `ui.tokens` et `verify` proviennent des packages officiels Blood.

- Source : https://github.com/anomalyco/blood
- Tag : `v0.0.19`
- Commit : `2d107f137191b2c89b36998034017627a48fbf34`
- Licence : MIT, voir `LICENSE`.
- Origine : huit paquets fetched et vérifiés par le `package.lock` initial ; `verify` extrait de l’archive Git du même tag pour satisfaire le `test_deps` de `ui`.

## Adaptations locales

### Compatibilité Blood `0.0.23`

Blood `0.0.23` refuse la lecture directe d’un champ `priv` hors de son package (`sealed_field_read`). Les adaptations minimales suivantes, alignées sur le paquet `pkg/ui` officiel `v0.0.23`, ont été appliquées aux copies `v0.0.19` sans remplacer les paquets ni les patches Linux du host :

- `ui.doc/contract.blood` : ajout de l’accesseur public emprunté `Document.text(doc) -> view str from { doc }` (même API que `v0.0.23`).
- `ui/editor.blood` et `ui/routing/ephemera.blood` : les lectures de `doc.text` / `doc.rev` passent par les fonctions publiques `Document.text()`, `Document.rev()` et `Document.len()`.
- `ui/s_tier_input_tests.blood`, `ui/engine_v2_integration_tests.blood` et `ui/engine_v2_review_tests.blood` : mêmes appels publics dans les assertions, comme dans `pkg/ui` `v0.0.23`.
- `ui/engine_render_tests.blood` : l’assertion sur `Fence.serial` (champ privé de `ui.render_plan` en `0.0.23`) est remplacée par `complete(first) && !complete(first)`, correction identique à celle de `pkg/ui` `v0.0.23`.

Ces changements restent compatibles avec Blood `0.0.19`. Validation effectuée avec `0.0.23` et `0.0.19` : `./scripts/blood check`, `./scripts/blood test --release sang`, `./scripts/blood lint sang` et `./scripts/blood build sang_viewer.main --release -o out/sang-viewer`.

Les neuf `package.blood` vendorés sont **identiques aux manifests officiels** : aucun `batches` personnalisé n’y est déclaré. Les batches par défaut de Blood (sources du package, tests `*_tests.blood` exclus du build) fonctionnent tels quels, y compris quand le package est monté dans un workspace imbriqué ou en submodule (par ex. `consumer/vendor/sang`). Les `c_sources` C du host sont relatifs au package et inchangés. Ne pas réintroduire de chemins propres à une racine de workspace (comme `vendor/ui/*.blood`) dans ces manifests : cela casserait la réutilisation imbriquée.

Le host Linux de `pkg/ui` contient également un patch local de présentation, nécessaire sur cette machine :

- `linux/wgpu_linux.c` : sélection automatique du mode de présent (**mailbox**, puis **immediate**, puis **FIFO**) selon les capacités ; override `UI_LINUX_PRESENT_MODE=auto|fifo|fifo-relaxed|mailbox|immediate` avec fallback sur un mode supporté ; reconfiguration après `WGPUSurfaceGetCurrentTextureStatus_Timeout` ; profiling optionnel via `UI_LINUX_PROFILE=1`.
- `linux/wgpu_linux.c` : budget de triangles porté de 4096 à **65536** pour les scènes multi-entités (Cyborg + mobs) ; tout dépassement reste borné mais produit maintenant un avertissement explicite `triangle budget exceeded` au lieu d’une troncature silencieuse.
- `linux/ui_linux.h`, `linux/shell_linux.h`, `linux/shell_linux.c`, `linux/wayland_linux.c` et `linux/x11_linux.c` : propagation du mode choisi dans `UiSurface`/`LinuxShell` et suppression de l’attente de frame callback Wayland hors FIFO/FIFO-relaxed.
- `linux/ui_linux.h`, `linux/wgpu_linux.c`, `linux/shell_linux.c` : **hook générique pre-pass** `UiLinuxPrePass` / `ui_gpu_pre_next` / `blood_linux_pre_next` (lot R1 SANG). Hook applicatif générique, sans aucune connaissance de SANG : appelé une fois par frame présentée, après l’acquire de la target et la création du command encoder, **avant** la passe de rendu UI, sur le même device/encoder/target view (tous empruntés pour l’appel), avec le format de la target passé en paramètre (`target_format`) pour que le pipeline de l’appelant soit compatible. Tant qu’un pre-pass est armé, la passe UI fait `loadOp Load` au lieu de `Clear` (le contenu du hook reste visible sous l’UI ; le hook possède le clear de ce qu’il dessine). Persistant jusqu’à remplacement (NULL désarme), fonctionne headless **et** fenêtré (contrairement à `UiLinuxPostPass`, headless-only et appelé après l’UI). `blood_ui_adopt` désarme le hook comme le post-pass. Sans hook armé, le comportement est strictement inchangé. Tests host correspondants dans `linux_shell_tests.blood` (test « ui_gpu_pre_next arms a generic pre-pass… » + mock d’adopt étendu).
- `linux/wgpu_linux.c` : **features de timestamps GPU conditionnelles** (lot R4B SANG). Le `WGPUDeviceDescriptor` demande désormais `TimestampQuery` (feature WebGPU standard) + `TimestampQueryInsideEncoders` (feature native wgpu-native requise par `wgpuCommandEncoderWriteTimestamp` en wgpu-native 29) **uniquement quand l'adapter les supporte toutes deux** (`wgpuAdapterHasFeature`) ; sinon le device est créé sans ces features, comportement antérieur strictement préservé. Changement générique de host (aucune connaissance de SANG) : il permet à tout appelant de mesurer des passes GPU via QuerySet/resolve ; les appelants détectent le support via `wgpuDeviceHasFeature` et échouent explicitement si les timestamps sont demandés mais absents. Sans appelant de timestamps, aucun changement de comportement ni de rendu.

La raison est un stall d’acquire FIFO avec le driver NVIDIA 580.178.04, reproduit indépendamment de Blood avec `vkcube` 1.4.370.0 en Wayland et XCB. Mailbox fonctionne en Wayland ; immediate est le fallback XCB. Le détail des mesures est dans `docs/SPIKE.md`.

Ces changements sont locaux au workspace. Le cache `.blood/pkgs` n’a pas été modifié, la sandbox FFI n’a pas été désactivée et l’assembleur inline GNU n’a pas été réactivé.

Validation requise après tout changement du host :

```sh
./scripts/verify         # check + tests release du package sang + lint + assets + viewers
./scripts/verify-host    # 26 tests host Linux plain + 26 avec BLOOD_RT_SCRUB=1
```

## Pourquoi des dépendances locales

Blood (testé en `0.0.19` et `0.0.23`) confine les packages FFI externes à leur propre répertoire et leur ajoute `-fno-gnu-inline-asm`. Le host Linux de `pkg/ui` utilise précisément l’asm ELF `.deplibs` pour déclarer ses bibliothèques optionnelles. Une dépendance externe ne peut donc pas compiler ce host sans contourner la sandbox.

Les mêmes sources sont ici montées comme membres locaux du workspace. Cela conserve les garde-fous pour les vrais packages externes et évite de modifier le cache `.blood/pkgs` ou d’ajouter des drapeaux qui désactiveraient la protection.

Ne pas éditer ces copies pour des changements applicatifs. Pour mettre à jour Blood, remplacer l’ensemble des répertoires depuis le nouveau tag officiel, réappliquer le patch de présentation s’il est encore nécessaire (sans réintroduire de `batches` à chemins racine), mettre à jour cette notice et réexécuter le gate.
