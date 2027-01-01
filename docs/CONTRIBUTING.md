# Contributing to SANG

## No backward compatibility before 1.0

SANG tracks the pre-alpha Blood language (0.0.30). **No compatibility
with any earlier version is guaranteed** — neither with an older Blood
release nor with an older SANG API. When changing an API, replace it
cleanly: remove the old path and its tests. Do not write migrations
or compatibility shims.

## Rules

1. **Blood style**: follow `blood guide style`, `blood guide naming`,
   and `blood guide ownership`. Key points:
   - Parameters borrow by default; write `f(mut x)` or `f(move x)` at
     call sites.
   - `let` is already mutable — never write `let mut`.
   - `.len()` with parentheses, not `.len`.
   - Typed errors with `needs`/`fails` and `?`/`try`/`catch`.
   - Name all variants in a `match`; no catch-all that swallows errors.
   - `pub` for exports, `priv` for internal details.
2. **Tests**: every module has a sibling `*_tests.blood` file. New
   functions come with tests. Run them before submitting:
   ```sh
   ./scripts/blood test --release sang
   ```
3. **Determinism**: simulation code must be deterministic. Same seed
   and same inputs must produce the same final state. If you change
   simulation behavior voluntarily, update reference hash values and
   explain why in the commit message.
4. **No sandbox bypass**: do not disable the FFI sandbox, do not
   modify `.blood/pkgs`, do not re-enable GNU inline assembly to
   circumvent restrictions.
5. **Assets**: new 3D models go through the project's asset pipeline
   (AssestFactory). Do not hand-model or generate GLB files directly
   in this repository. Copy canonical GLBs byte-for-byte into
   `assets/models/` and document source, SHA-256, usage, and license
   in `assets/models/README.md`.

## Building and testing

```sh
./scripts/blood check                      # type-check
./scripts/blood test --release sang        # run library tests
./scripts/blood lint sang                  # lint
./scripts/blood build sang_viewer.main --release -o out/viewer
```

Always use `--release`: dev builds may fail on some machines.
Always target a package for tests: an untargeted command also selects
thousands of dependency tests. `blood test --release sang` selects the 628
tests under `sang/` (including extracted packages inside it); use
`blood test --release sang.collision` for one extracted package.

## Documentation

Every feature, limit or platform change updates `README.md` and
`skills/sang/SKILL.md` in the same pull request, and corrects the sentences it
makes false. Public API changes also require updating `docs/api/index.md` (and the matching module page). Run the
documentation checker to verify coverage:

```sh
./scripts/check_docs
```

## License

By contributing, you agree that your contributions are licensed under
the MIT License (see [LICENSE](../LICENSE)).