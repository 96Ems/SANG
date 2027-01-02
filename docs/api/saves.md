# Saves — versioned, atomic save files

Versioned save files with atomic writes, a backup copy, corruption
detection, a game tag, explicit chained migration between game versions,
guarded writes and the per-user save folder on Linux and Windows. The
envelope codec lives in the pure package `sang.core.serialize`
(`sang/core/serialize/saves.blood`, `caps: []`, no deps: `SAVE_FORMAT`,
`SAVE_MAX_BYTES`, `SaveError`, `SaveData`, `SaveStep`, `save_encode`,
`save_decode`, `save_migrate_chain`); tests `saves_codec_tests.blood`
(6 tests). Atomic file I/O and save folders live in `sang.core.io`
(`sang/core/io/saves_io.blood`, `caps: [.Fs]`, dep
`sang.core.serialize`: `SaveRead`, `SaveLocation`, `save_read_file`,
`save_read`, `save_write`, `save_write_checked`, `save_location`,
`SaveLocation.path`, `save_ensure_dir`); tests `saves_tests.blood`
(9 tests). A game that never calls these functions pays nothing. Real user:
`waves_cli` (commands `S`/`L` in `waves_cli_main`, save format version 2 with a
version 1 -> 2 migration). The legacy envelope format 1 (no game id) is
still read, so files written by older releases are not lost.

## File format

| Offset | Size | Content |
|--------|------|---------|
| 0 | 8 | magic "SANGSAVE" |
| 8 | 4 | envelope format version (SAVE_FORMAT = 2), little endian |
| 12 | 4 | game id, little endian |
| 16 | 4 | game version of the payload, little endian |
| 20 | 8 | payload length in bytes, little endian |
| 28 | 8 | FNV-1a 64 checksum of the payload, little endian |
| 36 | rest | payload |

The legacy format 1, still read by save_decode, has no game id:

| Offset | Size | Content |
|--------|------|---------|
| 0 | 8 | magic "SANGSAVE" |
| 8 | 4 | envelope format version (1), little endian |
| 12 | 4 | game version of the payload, little endian |
| 16 | 8 | payload length in bytes, little endian |
| 24 | 8 | FNV-1a 64 checksum of the payload, little endian |
| 32 | rest | payload |

## Writing

save_write(path, game, version, payload) encodes the envelope, copies the
current file (if any) to <path>.bak through the same atomic staging, then
stages the new bytes in an exclusive sibling temporary file, flushes them
to stable storage, and renames the staging file over path. A reader always
sees the old version or the new one, never a mix; an interruption at any
point leaves a readable version (the tests cut the write at every single
byte and check it). SAVE_MAX_BYTES bounds reads (64 MiB).

save_write_checked(path, game, version, payload, current, migrate) writes
like save_write, but only when the existing file at path (if any) decodes
with the game's own reading context. An existing file that is corrupt,
truncated, from another game (SaveError.WrongGame), from a future version
(SaveError.FutureVersion) or without a migration path
(SaveError.NoMigration) is never overwritten: the typed error is raised
and the original bytes stay untouched. A valid legacy format 1 file is
accepted: the write rewrites it as format 2 and the old bytes are kept in
<path>.bak.

## Reading

save_read(path, game, current, migrate) reads and decodes path; when the
main file is missing or unreadable it falls back to <path>.bak and reports
recovered = true. When both fail, the main file error is raised.
save_read_file reads exactly one path with no fallback. save_decode decodes
an in-memory envelope, including the legacy format 1 (no game id): the
absent game id is reported as SaveData.game = .None (SaveRead.game for
save_read), so the caller knows the file could not be verified against its
own game. Decoding refuses bad magic, truncation, length lies, checksum
mismatches (SaveError.Corrupt), unknown envelope formats
(SaveError.BadFormat), another game id (SaveError.WrongGame, format 2 only)
and a stored version in the future (SaveError.FutureVersion, raised before
any migration runs).

## Migration

The envelope stores the game id and the game version of the payload. When
the stored version differs from current, migrate — a plain
fn(u32, [u8]) -> Option<Vec<u8>> — is called with the stored version and
the payload and must answer the payload for current, or .None to refuse
with SaveError.NoMigration. It is not called when the versions match.

save_migrate_chain(steps, from, to, payload, apply) walks a pure chain of
edges (SaveStep { from, to }) from game version from to game version to,
calling apply(from, to, payload) for each edge in order. It answers .None
when from is in the future, when no edge leaves the current version, when
an edge does not advance, or when an edge refuses; looping, repeated or
stalled steps are refused without hanging (verified by tests); from == to
answers the payload unchanged. A game typically defines its edges once and passes a
callback that calls save_migrate_chain, as examples/waves does for its
version 1 -> 2 payload migration.

## Save folder

save_location(app) answers the per-user folder: the APPDATA directory plus
the app name when APPDATA is set (Windows), else XDG_DATA_HOME plus the app
name, else HOME plus /.local/share plus the app name, or .None when none is
set. Accents and spaces are kept verbatim. SaveLocation.path(loc, slot)
builds the slot file name inside the folder (backslash separator when
loc.windows). save_ensure_dir(loc) creates the folder like mkdir -p.

## Example

```blood
// Dep { name: "sang.core.serialize" }, Dep { name: "sang.core.io", caps: [.Fs] }
priv const MY_GAME: u32 = 0x4d594747u32
priv const MY_VERSION: u32 = 2u32

fn my_edge(from: u32, to: u32, payload: [u8]) -> Option<Vec<u8>> {
    if from != 1u32 || to != 2u32 {
        return .None
    }
    let b = std.bytes.Bytes.new()
    b.push_bytes(payload)
    .Some(b.into_vec())
}

fn my_migrate(from: u32, payload: [u8]) -> Option<Vec<u8>> {
    let steps: Vec<sang.core.serialize.SaveStep> = []
    steps.push(sang.core.serialize.SaveStep { from: 1u32, to: 2u32 })
    sang.core.serialize.save_migrate_chain(steps.view_of(), from, MY_VERSION, payload, my_edge)
}

// once at startup:
let loc = sang.core.io.save_location("My Game")
if loc is .Some {
    let l = loc ?? sang.core.io.SaveLocation { dir: "", windows: false }
    sang.core.io.save_ensure_dir(l)?
    let path = l.path("slot1")
    sang.core.io.save_write_checked(path, MY_GAME, MY_VERSION, state.view_of(), MY_VERSION, my_migrate)?
    let r = sang.core.io.save_read(path, MY_GAME, MY_VERSION, my_migrate)?
    // r.payload, r.version, r.recovered, r.game (.None for legacy format 1)
}
```

## API

- SAVE_FORMAT — envelope format version written by save_encode and required by save_decode (currently 2).
- SAVE_MAX_BYTES — reads refuse files larger than this many bytes (64 MiB).
- SaveError — BadMagic, Truncated, BadLength { declared, actual }, Corrupt, BadFormat { found }, WrongGame { found, expected }, FutureVersion { found, current }, NoMigration { from, to }.
- SaveData — decoded file: version found in the envelope, payload (migrated to the requested current version when they differed), game id found in the envelope (.None for a legacy format 1 file).
- SaveStep — one pure migration edge: from, to.
- SaveRead — result of save_read: payload, version, recovered (the backup was used), game (.None for a legacy format 1 file).
- SaveLocation — per-user save folder: dir, windows.
- save_encode(game, version, payload) -> Vec<u8> — encode an envelope.
- save_decode(bytes, game, current, migrate) -> SaveData — decode an in-memory envelope (format 2 and legacy format 1); fails { SaveError }.
- save_migrate_chain(steps, from, to, payload, apply) -> Option<Vec<u8>> — walk a pure migration chain.
- save_read_file(path, game, current, migrate) -> SaveData — read and decode exactly path; needs { std.sys.Fs }, fails { std.sys.IoError, SaveError }.
- save_read(path, game, current, migrate) -> SaveRead — read with the <path>.bak fallback; needs { std.sys.Fs }, fails { std.sys.IoError, SaveError }.
- save_write(path, game, version, payload) — atomic write with backup copy; needs { std.sys.Fs }, fails { std.sys.IoError }.
- save_write_checked(path, game, version, payload, current, migrate) — guarded write that never overwrites an unreadable original (a valid legacy format 1 original is accepted and rewritten as format 2); needs { std.sys.Fs }, fails { std.sys.IoError, SaveError }.
- save_location(app) -> Option<SaveLocation> — per-user folder; needs { std.sys.Env }.
- SaveLocation.path(loc, slot) -> str — save file path of a slot inside the folder.
- save_ensure_dir(loc) — create the folder and missing parents; needs { std.sys.Fs }, fails { std.sys.IoError }.
