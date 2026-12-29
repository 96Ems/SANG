# Saves — versioned, atomic save files

Versioned save files with atomic writes, a backup copy, corruption
detection, explicit migration between game versions, and the per-user save
folder on Linux and Windows. The envelope codec lives in the pure package
`sang.core.serialize` (`sang/core/serialize/saves.blood`, `caps: []`, no deps:
`SAVE_FORMAT`, `SAVE_MAX_BYTES`, `SaveError`, `SaveData`, `save_encode`, `save_decode`);
tests `saves_codec_tests.blood` (3 tests). Atomic file I/O and save folders
live in `sang.core.io` (`sang/core/io/saves_io.blood`, `caps: [.Fs]`, dep
`sang.core.serialize`: `SaveRead`, `SaveLocation`, `save_read_file`, `save_read`,
`save_write`, `save_location`, `SaveLocation.path`, `save_ensure_dir`); tests
`saves_tests.blood` (7 tests). A game that never calls these functions pays
nothing.

## File format

| Offset | Size | Content |
|--------|------|---------|
| 0 | 8 | magic "SANGSAVE" |
| 8 | 4 | envelope format version (SAVE_FORMAT), little endian |
| 12 | 4 | game version of the payload, little endian |
| 16 | 8 | payload length in bytes, little endian |
| 24 | 8 | FNV-1a 64 checksum of the payload, little endian |
| 32 | rest | payload |

## Writing

save_write(path, version, payload) encodes the envelope, copies the current
file (if any) to <path>.bak through the same atomic staging, then stages
the new bytes in an exclusive sibling temporary file, flushes them to
stable storage, and renames the staging file over path. A reader always
sees the old version or the new one, never a mix; an interruption at any
point leaves a readable version (the tests cut the write at every single
byte and check it). SAVE_MAX_BYTES bounds reads (64 MiB).

## Reading

save_read(path, current, migrate) reads and decodes path; when the main
file is missing or unreadable it falls back to <path>.bak and reports
recovered = true. When both fail, the main file error is raised.
save_read_file reads exactly one path with no fallback. save_decode decodes
an in-memory envelope. Decoding refuses bad magic, truncation, length lies,
checksum mismatches (SaveError.Corrupt) and unknown envelope formats
(SaveError.BadFormat).

## Migration

The envelope stores the game version of the payload. When it differs from
current, migrate — a plain fn(u32, [u8]) -> Option<Vec<u8>> — is called
with the stored version and the payload and must answer the payload for
current, or .None to refuse with SaveError.NoMigration. It is not called
when the versions match.

## Save folder

save_location(app) answers the per-user folder: the APPDATA directory plus
the app name when APPDATA is set (Windows), else XDG_DATA_HOME plus the app
name, else HOME plus /.local/share plus the app name, or .None when none is
set. Accents and spaces are kept verbatim. SaveLocation.path(loc, slot)
builds the slot file name inside the folder (backslash separator when
loc.windows). save_ensure_dir(loc) creates the folder like mkdir -p.

## Example

```blood
// Dep { name: "sang.core.serialize" }, Dep { name: "sang.core.io" } (and "sang" for its dependents)
fn migrate_save(from: u32, payload: [u8]) -> Option<Vec<u8>> {
    if from != 2u32 {
        return .None
    }
    let b = std.bytes.Bytes.new()
    b.push_bytes(payload)
    .Some(b.into_vec())
}

// once at startup:
let loc = sang.core.io.save_location("My Game")
if loc is .Some {
    let l = loc ?? sang.core.io.SaveLocation { dir: "", windows: false }
    sang.core.io.save_ensure_dir(l)?
    let path = l.path("slot1")
    save_write(path, 3u32, state.view_of())?
    let r = save_read(path, 3u32, migrate_save)?
    // r.payload, r.version, r.recovered
}
```

## API

- SAVE_FORMAT — envelope format version written by save_encode and required by save_decode (currently 1).
- SAVE_MAX_BYTES — reads refuse files larger than this many bytes (64 MiB).
- SaveError — BadMagic, Truncated, BadLength { declared, actual }, Corrupt, BadFormat { found }, NoMigration { from, to }.
- SaveData — decoded file: version found in the envelope, payload (migrated to the requested current version when they differed).
- SaveRead — result of save_read: payload, version, recovered (the backup was used).
- SaveLocation — per-user save folder: dir, windows.
- save_encode(version, payload) -> Vec<u8> — encode an envelope.
- save_decode(bytes, current, migrate) -> SaveData — decode an in-memory envelope; fails { SaveError }.
- save_read_file(path, current, migrate) -> SaveData — read and decode exactly path; needs { std.sys.Fs }, fails { std.sys.IoError, SaveError }.
- save_read(path, current, migrate) -> SaveRead — read with the <path>.bak fallback; needs { std.sys.Fs }, fails { std.sys.IoError, SaveError }.
- save_write(path, version, payload) — atomic write with backup copy; needs { std.sys.Fs }, fails { std.sys.IoError }.
- save_location(app) -> Option<SaveLocation> — per-user folder; needs { std.sys.Env }.
- SaveLocation.path(loc, slot) -> str — save file path of a slot inside the folder.
- save_ensure_dir(loc) — create the folder and missing parents; needs { std.sys.Fs }, fails { std.sys.IoError }.
