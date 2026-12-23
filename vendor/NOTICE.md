# Dépendances Blood vendorées

Les répertoires `abi`, `math`, `ui`, `ui.authority`, `ui.doc`, `ui.handoff`, `ui.render_plan`, `ui.tokens` et `verify` proviennent des packages officiels Blood.

- Source : https://github.com/anomalyco/blood
- Tag : `v0.0.19`
- Commit : `2d107f137191b2c89b36998034017627a48fbf34`
- Licence : MIT, voir `LICENSE`.
- Origine : huit paquets fetched et vérifiés par le `package.lock` initial ; `verify` extrait de l’archive Git du même tag pour satisfaire le `test_deps` de `ui`.

## Adaptations locales

Les neuf `package.blood` vendorés sont **identiques aux manifests officiels** : aucun `batches` personnalisé n’y est déclaré. Les batches par défaut de Blood (sources du package, tests `*_tests.blood` exclus du build) fonctionnent tels quels, y compris quand le package est monté dans un workspace imbriqué ou en submodule (par ex. `consumer/vendor/sang`). Les `c_sources` C du host sont relatifs au package et inchangés. Ne pas réintroduire de chemins propres à une racine de workspace (comme `vendor/ui/*.blood`) dans ces manifests : cela casserait la réutilisation imbriquée.

Le host Linux de `pkg/ui` contient également un patch local de présentation, nécessaire sur cette machine :

- `linux/wgpu_linux.c` : sélection automatique du mode de présent (**mailbox**, puis **immediate**, puis **FIFO**) selon les capacités ; override `UI_LINUX_PRESENT_MODE=auto|fifo|fifo-relaxed|mailbox|immediate` avec fallback sur un mode supporté ; reconfiguration après `WGPUSurfaceGetCurrentTextureStatus_Timeout` ; profiling optionnel via `UI_LINUX_PROFILE=1`.
- `linux/ui_linux.h`, `linux/shell_linux.h`, `linux/shell_linux.c`, `linux/wayland_linux.c` et `linux/x11_linux.c` : propagation du mode choisi dans `UiSurface`/`LinuxShell` et suppression de l’attente de frame callback Wayland hors FIFO/FIFO-relaxed.

La raison est un stall d’acquire FIFO avec le driver NVIDIA 580.178.04, reproduit indépendamment de Blood avec `vkcube` 1.4.370.0 en Wayland et XCB. Mailbox fonctionne en Wayland ; immediate est le fallback XCB. Le détail des mesures est dans `docs/SPIKE.md`.

Ces changements sont locaux au workspace. Le cache `.blood/pkgs` n’a pas été modifié, la sandbox FFI n’a pas été désactivée et l’assembleur inline GNU n’a pas été réactivé.

Validation requise après tout changement du host :

```sh
./scripts/verify         # check + tests release du package sang + lint + assets
```

## Pourquoi des dépendances locales

Blood `0.0.19` confine les packages FFI externes à leur propre répertoire et leur ajoute `-fno-gnu-inline-asm`. Le host Linux de `pkg/ui` utilise précisément l’asm ELF `.deplibs` pour déclarer ses bibliothèques optionnelles. Une dépendance externe ne peut donc pas compiler ce host sans contourner la sandbox.

Les mêmes sources sont ici montées comme membres locaux du workspace. Cela conserve les garde-fous pour les vrais packages externes et évite de modifier le cache `.blood/pkgs` ou d’ajouter des drapeaux qui désactiveraient la protection.

Ne pas éditer ces copies pour des changements applicatifs. Pour mettre à jour Blood, remplacer l’ensemble des répertoires depuis le nouveau tag officiel, réappliquer le patch de présentation s’il est encore nécessaire (sans réintroduire de `batches` à chemins racine), mettre à jour cette notice et réexécuter le gate.
