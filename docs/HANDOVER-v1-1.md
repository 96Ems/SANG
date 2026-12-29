# Handover V1.1 - pure sang.collision package

Date: 2026-12-29. Branch: v1-packages. Base: develop e819975 (Blood 0.0.26).

## Delivered

- New pure package `sang.collision` in `sang/collision/` (namespace
  `sang.collision`, `caps: []`, dep `math`, test caps `.Clock` and `.Stdio`,
  no FFI/GPU/UI). `collision.blood`, `solids.blood` and their tests
  (`collision_tests`, `collision_mixed_tests`, `collision_bench_tests`,
  `solids_tests`) moved with their contents unchanged except the namespace.
- Workspace members: 37 (added `sang/collision`). `sang/package.blood`
  depends on `sang.collision`; `sang.move.controller` depends on `math` and
  `sang.collision` with `caps: []`.
- All consumers updated to qualified names: remaining `sang/` modules, the
  movement controller adapter, and the affected examples (`physics`,
  `physics_queries`, `proofs`, `spatial`, `scale`, `corpse_proof`,
  `debris_proof`, `weapon_proof`) plus their `package.blood` dependencies.
- `sang_physics` (including `queries` and `grid_sort`) untouched.
- Docs updated: `README.md`, `skills/sang/SKILL.md`, `docs/ARCHITECTURE.md`,
  `docs/PACKAGES.md` (new package map), `docs/CHANGELOG.md`, API pages,
  `AGENTS.md`, `docs/CONTRIBUTING.md`. `scripts/check_docs` scans packages
  recursively and includes `docs/PACKAGES.md`; `scripts/verify` lints the new
  package.

## Contracts

- `sang.collision`: pure CPU static geometry, `caps: []`, dep `math`; no
  rendering, FFI or platform references. Names are qualified as
  `sang.collision.<item>` by consumers.
- No behavior change: formulas, frozen query checksums
  (`40888968`, `2353082`), test names and test bodies are unchanged.

## Proof

- `./scripts/blood check`: ok.
- `./scripts/blood test --release sang --timeout 600`: 628 picked, 628
  passed after merging develop (5e26b47; 569 top-level + 45 collision +
  3 tasks + 11 move controller tests under `sang/`); before the merge of
  textured-static the same command was 624/624.
- `./scripts/blood test --release sang.collision`: 45/45.
- `./scripts/blood test --release sang.move.controller`: 11/11.
- `./scripts/blood test --release physics_queries`: 3/3;
  `./scripts/blood test --release proofs`: 4/4.
- `./scripts/blood lint sang`: ok; `lint sang.collision`: 0 findings;
  `lint sang.move.controller`: 0 findings.
- `./scripts/check_docs`: ok (1414 public items, no French text, no local
  paths).
- `./scripts/verify`: stops on the pre-existing `bytes_static` +16 stale
  assertions (same failure as the base commit). With those assertions
  tolerated locally, all render checks reached passed; the 19 baseline PNGs
  in `out/verify` are byte-identical (SHA-256), and `hdr-all.png` /
  `r4b-pcf.png` match `scripts/reference-hashes` (158365a5... / 49ec6359...).
- `scripts/verify-scenes`: street render 601058 bytes, frozen == render
  (sha256 b5519da0...), 21 broken scenes detected, cine render repeat
  byte-identical.
