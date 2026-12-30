# AGENTS.md — SANG workspace (Blood)

This repository is a **Blood workspace**: `workspace.blood` at the root lists
the members. There is **no root `sang` package**: the engine is split into
packages under `sang/` (each folder has its own `package.blood`, its namespace
matches its path, e.g. `sang.collision` in `sang/collision/`, and it has
**no entry point**), the standalone physics packages `sang_physics/` and
`sang_physics/queries/`, four executable packages — `viewer/` (namespace
`sang_viewer`, entry `sang_viewer.main`), `cli/` (`sang_cli`, `sang_cli.main`),
`editor/` (`sang_editor`, `sang_editor.main`) and `mcp/` (`sang_mcp`,
`sang_mcp.main`, stdio agent boundary around the scene APIs) — the examples
under `examples/`, and the vendored dependencies under `vendor/` mounted as
members.

**Blood is pre-alpha (0.0.26).** This Linux workspace (Wayland/Vulkan,
wgpu-native) is the validated configuration.

## No backward compatibility

The project guarantees no compatibility with an older Blood version or an
older SANG API. Replace cleanly, remove the old path and its tests, without
migration or fallback.

## Official references

- https://blood-lang.org/llms.txt
- https://github.com/anomalyco/blood
- `blood guide style|packages|ownership|effects` (also `overview`, `std`,
  `language`, `testing`, `bytes`, `traps` — `blood guide list` for all).

## The 5 laws of Blood

1. **Ownership**: parameters borrow by default; `mut x: T` / `move x: T` in
   the signature, and `f(mut x)` / `f(move x)` **at the call site**.
   `let` is mutable by default (no `let mut`).
2. **Length**: `.len()` not `.len`.
3. **Failures**: `fn f() -> T needs { S } fails { E }`; `?` propagates, `??`
   defaults, `try { f()? } catch { E { .. } => .. }`. Tests omit `fails`.
4. **Effects**: `provide { std.sys.Host } { .. }` at the root (tests:
   explicit `provide { std.sys.SystemFs }`).
5. **Syntax**: `@derive(Copy)`, `pub`/`priv`, `.` not `::`, `if x is .Some(v)`,
   string interpolation, tail returns.

## Ownership / mut / move (practical reminder)

- A simple parameter = read borrow; `v[i]`, `for x in v` borrow until last
  use; `.clone()` duplicates an owned value (deep copy).
- `mut p: T` = mutable borrow (caller writes `f(mut x)`); `move p: T` =
  ownership transfer (caller writes `f(move x)`).
- A function that transforms state follows the pattern
  `fn tick(mut s: EngineState) -> EngineState` called as `s = tick(mut s)`.
- Views: `view str`, `[T]`, `from { ... }`; a borrow must never outlive its
  lender (`view_escapes`).

## needs / fails / provide

- `needs { .. }` declares used services (never layers/values); `fails { .. }`
  declares error types; an undeclared `fail` is `unhandled_failure`.
- `provide { ... }` wires services at the root (main, tests); in tests,
  write the `provide` explicitly (e.g. `provide { std.sys.SystemFs }`).
- `assert` in a helper outside tests requires `needs { std.test.Asserts }`.

## Official style

Follow `blood guide style`: simple `let`, numeric suffixes when ambiguous
(`0u8`), named variants in `match`, visible `.clone()` for copies,
`m.get_view(k)` for borrowing. Tests in `*_tests.blood`. **Every
source and test file explicitly declares the namespace of its package (for
example `namespace sang.collision` in `sang/collision/`, `namespace
sang_physics` in `sang_physics/`, `namespace sang_mcp` in `mcp/`)** — a file
without a namespace exposes nothing to the consumer package.

## Commands (always release, always targeted)

```sh
./scripts/blood check                      # workspace
./scripts/blood test --release sang        # all tests under sang/ (628)
./scripts/blood test --release sang.collision  # one extracted package
./scripts/blood test --release sang_editor   # editor package tests ONLY (22)
./scripts/blood test --release sang_mcp      # MCP package tests ONLY (14)
./scripts/blood test --release sang_cli      # CLI package tests ONLY (3)
./scripts/blood lint sang
./scripts/blood lint sang_editor
./scripts/blood lint sang_mcp
./scripts/verify                           # full gate (check + tests + lint + assets)
```

- **Never dev build/test**: known Blood TLS error on this machine.
- **Never untargeted workspace test**: thousands of vendored tests.
- After editing, `blood check` and `blood test` resync the disk
  automatically.

## Documentation is part of every feature

A feature is not finished until its documentation is. In the SAME branch as
the code, for every feature, new limit, removed limit or platform change:

1. `README.md`: add or correct the line in "What it does", and correct
   "Platforms tested" and "Known limits". This is the public front page.
2. `skills/sang/SKILL.md`: how an agent uses the feature (short example,
   traps), and its `description` when the feature should trigger the skill.
3. `docs/api/<module>.md`, `docs/api/index.md`, `docs/CHANGELOG.md`, and
   `docs/ARCHITECTURE.md` when a module or a system layer changes.

Search the README and the skill for sentences the change makes false ("not
supported", "only", version numbers), not just for a place to add a line.
Write what is proven, and say what is not. An internal fix with no visible
effect needs only the changelog.

## Repository constraints

- Do not modify `.blood/pkgs`; do not disable the FFI sandbox; do not
  re-enable GNU inline assembly.
- Do not edit `vendor/` for application changes (the Linux host
  presentation patch is documented in `vendor/NOTICE.md`); vendored
  manifests intentionally have **no** root-path `batches` (nested
  workspace reuse) — do not reintroduce them.
- Do not put a `main`, application CLI, or game state glue in a library
  package under `sang/`: they are libraries. The demo viewer lives in the
  separate `viewer/` package (`./scripts/blood build sang_viewer.main --release -o out/sang-viewer`).
- In a consumer package (e.g. `viewer/`), library items are qualified by
  package namespace (`sang.render.xxx`, `sang.collision.xxx`) and every
  package used needs a `Dep { name: "..." }` entry in `package.blood`
  (FFI-capable packages also need `allow_ffi: true` on the dependency).
  A file without `namespace` exposes nothing.
- The viewer loop uses **no timer chain**: explicit loop +
  `sang.core.time.advance_fixed` + `scene.invalidate()` when animation advances
  outside the ui message system.
- Metrics contracts: FPS counts only accepted `present()` calls
  (return > 0), never draw calls or ticks; `same_state` compares bits,
  not rounded floats.
- "Dogfood" tests (`glb_dogfood_tests.blood`) verify real files from
  the temporary directory if they exist; `scripts/verify` requires
  their presence on this workspace and compares their SHA-256 against
  the copies in `assets/models/`.
