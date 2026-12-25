# AGENTS.md — workspace SANG (Blood)

Ce dépôt est un **workspace Blood** : `workspace.blood` à la racine, package
bibliothèque `sang/` (`package.blood` + fichiers `.blood`, namespace `sang`,
**sans entry**), package viewer `viewer/` (namespace `sang_viewer`, entry
`sang_viewer.main` — consommateur de démo de la lib, avec le `main` et la boucle
hors de la lib), dépendances vendorées dans `vendor/` montées comme membres.

**Blood est pré-alpha (0.0.23).** Ce workspace Linux (Wayland/Vulkan,
wgpu-native dans `~/.local/wgpu-native`) est **celui validé** sur cette machine.

## Aucune rétrocompatibilité

Le projet ne garantit aucune compatibilité avec une ancienne version de
Blood ni avec une ancienne API de SANG. Remplacer franchement, supprimer
l'ancien chemin et ses tests, sans migration ni repli.

## Références officielles

- https://blood-lang.org/llms.txt
- https://github.com/anomalyco/blood
- `blood guide style|packages|ownership|effects` (aussi `overview`, `std`,
  `language`, `testing`, `bytes`, `traps` — `blood guide list` pour tout).

## Les 5 lois de Blood

1. **Ownership** : les paramètres empruntent par défaut ; `mut x: T` /
   `move x: T` dans la signature, et `f(mut x)` / `f(move x)` **au site d'appel**.
   `let` est mutable par défaut (pas de `let mut`).
2. **Length** : `.len()` pas `.len`.
3. **Failures** : `fn f() -> T needs { S } fails { E }` ; `?` propage, `??`
   défaut, `try { f()? } catch { E { .. } => .. }`. Les tests omettent `fails`.
4. **Effects** : `provide { std.sys.Host } { .. }` à la racine (tests :
   `provide { std.sys.SystemFs }` explicite).
5. **Syntaxe** : `@derive(Copy)`, `pub`/`priv`, `.` pas `::`, `if x is .Some(v)`,
   `"$x ${e}"`, retours en queue.

## Ownership / mut / move (rappel pratique)

- Paramètre simple = emprunt lecture ; `v[i]`, `for x in v` prêtent jusqu'à
  dernière utilisation ; `.clone()` duplique un possédé (copie profonde).
- `mut p: T` = emprunt mutable (l'appelant écrit `f(mut x)`) ; `move p: T` =
  transfert de propriété (l'appelant écrit `f(move x)`).
- Une fonction qui transforme un état suit le pattern
  `fn tick(mut s: EngineState) -> EngineState` appelé `s = tick(mut s)`.
- Vues : `view str`, `[T]`, `from { ... }` ; un emprunt ne doit jamais survivre
  à son prêteur (`view_escapes`).

## needs / fails / provide

- `needs { .. }` déclare les services utilisés (jamais de layer/valeur) ;
  `fails { .. }` déclare les types d'erreur ; un `fail` non déclaré est
  `unhandled_failure`.
- `provide { ... }` câble les services à la racine (main, tests) ; dans les
  tests, écrire le `provide` explicitement (ex. `provide { std.sys.SystemFs }`).
- `assert` dans un helper hors test exige `needs { std.test.Asserts }`.

## Style officiel

Suivre `blood guide style` : `let` simple, suffixes numériques quand ambigus
(`0u8`), variantes nommées dans les `match`, `.clone()` visible pour les copies,
`m.get_view(k)` pour emprunter. Tests dans `*_tests.blood`. **Chaque fichier
`sang/*.blood` (sources et tests) déclare explicitement `namespace sang`** — un
fichier sans namespace n'expose rien au package consommateur.

## Commandes (toujours en release, toujours ciblé)

```sh
./scripts/blood check                      # workspace
./scripts/blood test --release sang        # tests du package sang UNIQUEMENT
./scripts/blood lint sang
./scripts/verify                           # gate complet (check + tests + lint + assets)
```

- **Jamais de build/test dev** : erreur TLS Blood connue sur cette machine.
- **Jamais de test workspace non ciblé** : des milliers de tests vendorés.
- Après édition, `blood check` et `blood test` resynchronisent le disque
  automatiquement.

## Contraintes du dépôt

- Ne pas modifier `.blood/pkgs` ; ne pas désactiver la sandbox FFI ; ne pas
  réactiver l'assembleur inline GNU.
- Ne pas éditer `vendor/` pour des changements applicatifs (le patch de
  présentation du host Linux est documenté dans `vendor/NOTICE.md`) ; les
  manifests vendorés n'ont volontairement **pas** de `batches` à chemins racine
  (réutilisation en workspace imbriqué) — ne pas en réintroduire.
- Ne pas mettre de `main`, de CLI applicatif ou de colle d'état de jeu dans le
  package `sang` : c'est une bibliothèque. Le viewer de démo vit dans le package
  séparé `viewer/` (`./scripts/blood build sang_viewer.main --release -o out/sang-viewer`).
- Dans un package consommateur (ex. `viewer/`), les items de la lib se qualifient
  `sang.xxx` (namespace explicite) ; un fichier sans `namespace` n'expose rien.
- La boucle du viewer n'utilise **aucune chaîne de timers** : boucle explicite +
  `sang.advance_fixed` + `scene.invalidate()` quand l'animation avance hors du
  système de messages ui.
- Contrats de métriques : le FPS ne compte que les `present()` acceptés
  (retour > 0), jamais les draw calls ni les ticks ; `same_state` compare des
  bits, pas des flottants arrondis.
- Les tests « dogfood » (`glb_dogfood_tests.blood`) vérifient les fichiers
  réels de `/tmp` s'ils existent ; `scripts/verify` exige leur présence sur ce
  workspace et compare leurs SHA-256 aux copies de `assets/models/`.
