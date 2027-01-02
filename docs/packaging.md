# Packaging a standalone game

`scripts/package-game` ships a game built on SANG as one self-contained
archive, in one command:

```sh
scripts/package-game courier      # Linux: out/courier-linux-x86_64.tar.gz
scripts/package-game waves_cli    # Linux: out/waves_cli-linux-x86_64.tar.gz
scripts/package-game <game> --platform windows   # Windows: out/<game>-windows-x86_64.zip
```

Each run builds the game in release (or packages a prebuilt binary with
`--binary`), stages it, runs every control below, writes the archive,
re-verifies it after extraction (`verify`) and smoke-tests the extracted
game outside the repository (`smoke`). `scripts/package-courier` is kept
as a thin alias of `scripts/package-game courier`. See also
[the CI page](CI.md).

## What the archive contains

- the program, in a top-level directory named after the description's
  `root`;
- `engine-version.txt`, stamped `sang@<commit>` (12 hex characters),
  read first by `sang.proofs.crash_engine_version()` so crash reports
  carry the engine build even outside a checkout;
- `HELP.txt`, the output of the game's `help_args`;
- `LICENSE` (SANG) and `licenses/`: `vendor/` (vendored Blood
  packages), `blood/` (the Blood SDK license files), plus one entry per
  asset and per bundled native library declared in the description — a
  missing license file is an error;
- the assets and native libraries the description declares (native
  libraries go to `lib/` on Linux, next to the program on Windows);
- `manifest.json`: `game`, `version`, `commit`, `blood_version`,
  `engine_version`, `platform`, `arch`, and for every file its
  `path` (relative, forward-slash separators), `size` and `sha256`.

## Game descriptions

One short file per game in `scripts/games/<game>.json`:

| field | meaning |
|---|---|
| `name`, `entry`, `binary`, `root` | game name, Blood build target, program file name, top-level directory in the archive |
| `version` | game version written to the manifest |
| `save_app` | per-user save folder name (protocol `waves`) |
| `help_args` | arguments that print the help text stored in `HELP.txt` |
| `protocol`, `args`, `expect` | smoke protocol (`courier` or `waves`), its argument lists and expected outputs |
| `assets` | `{source, dest, license}` files actually used by the game |
| `native_libs` | `{source, dest, license}` native libraries to bundle; `source` may use `$ENV` variables |
| `licenses` | extra `{source, dest}` license files |

`assets`, `native_libs` and `licenses` accept either a list (all
platforms) or a mapping with `linux` / `windows` keys. Courier declares
`wgpu_native.dll` and its license for Windows only.

## Controls (each one fails the command)

1. **No local path**: every staged file, text or binary, is scanned for
   build-machine paths (user home directories, the repository, build, SDK
   and temporary directories, drive-letter paths on Windows). The Linux
   build uses a generated compiler wrapper whose runpath is
   `$ORIGIN/lib`, so the program embeds no build-machine path and finds
   bundled libraries next to itself.
2. **Native library whitelist**: `objdump -p` (NEEDED entries) and
   `ldd` on Linux, `objdump -p` (DLL Name) on Windows when available.
   Every needed library must be in the explicit system whitelist in
   `scripts/package-game` or bundled and declared; anything else fails.
3. **Licenses**: every shipped component has its license file in the
   archive; a missing one is an error.
4. **Archive safety**: no absolute path, no drive letter, no parent
   segment, no backslash, no link entry (outgoing or not).
5. **Manifest verification**: `scripts/package-game verify <archive>`
   extracts the archive and recomputes every size and SHA-256; a
   modified, added or removed file fails.
6. **Reproducibility**: entries are sorted by name with fixed mtime
   (1980-01-01), uid/gid 0, empty owner names and fixed modes; the gzip
   header carries no name and mtime 0; zip entries use a fixed date,
   `create_system` and permissions, and a fixed deflate level. Two
   builds from two different directories give the same archive SHA-256 on
   the same toolchain.

## Out-of-repository smoke test

The archive is extracted into a temporary directory outside the
repository and the game runs with a minimal environment (no Blood on
`PATH`, a temporary home). When user namespaces are available,
`unshare` bind-mounts an empty directory over the repository, the Blood
SDK and the wgpu-native directory (extra paths via `PACKAGE_GAME_MASK`),
so the game provably runs without them; otherwise a note is printed and
the minimal environment still applies. Protocols:

- `courier`: play the declared moves, check the JSON status and turn,
  relaunch and require byte-identical output;
- `waves`: play and save, relaunch and resume (`load=tagged`, tick
  advances), simulate a brutal end (dead-pid session marker), check the crash
  report carries `engine_version=` equal to the stamped
  `engine-version.txt`, then replay the report (`status=crash_same`).

Saves land in the per-user data folder of the temporary home
(`save_app`), never in the repository.

## Windows

`--platform windows` writes a reproducible `zip`. Text files generated
by the packager (`engine-version.txt`, `HELP.txt`, `manifest.json`)
use CRLF line endings; copied files keep their original bytes; manifest
paths and zip entry names always use forward slashes. The `package-games`
job in `.github/workflows/windows.yml` is prepared for the orchestrator:
install Blood and wgpu-native (SHA-256 verified), build the game
binaries, package with `--binary`, verify both archives, extract them
and run the launch/play/save/resume smoke.

## Limits

- Bit-identical archives require the same zlib version (deflate bytes);
  reproducibility is proven on one toolchain, across build directories.
- On Windows without `objdump`, the DLL whitelist is skipped with a
  note; the smoke launch (a missing DLL fails to start) and the
  declared-DLL license control remain.
- Courier is stateless (no save file): save/resume is proven on
  `waves_cli`.
- The packager does not install the game system-wide and does not sign
  binaries; clean-machine installation is tracked separately (ticket #46).
- The smoke masks the repository and SDK only when user namespaces are
  available.
