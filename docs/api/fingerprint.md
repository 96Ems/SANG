# Fingerprint — shared content fingerprints of files

Content fingerprints of files (roadmap point 14, issue #3). Source:
`sang/core/resources/fingerprint.blood`, tests:
`sang/core/resources/fingerprint_tests.blood` (1 test, real temporary
directory, no repo asset). BLAKE3 of the ENTIRE file content, streamed in
64 KiB chunks through `std.sys.Fs`; dates are never read, so identical
contents always share a fingerprint whatever their names or modification
times.

## API

- `fingerprint_file_digest(path) -> Option<[u8; 32]>`: the full BLAKE3
  digest, or `.None` when the file cannot be read right now (missing,
  mid-write).
- `fingerprint_file_u64(path) -> Option<u64>`: the first 8 digest bytes,
  little endian — the historical hot-reload hash. `rl_fingerprint`
  (reload.blood) delegates to it, so hot reload keeps its exact behavior.
- `fingerprint_file_hex(path) -> Option<str>`: the full digest as 64
  lowercase hex characters, used for manifest rows and cache keys.

## Users

- Hot reload (`reload.blood`) through `rl_fingerprint`.
- The `sang` CLI (`cli/assets.blood`) uses `fingerprint_file_hex` for the
  model manifest rows and the content-addressed import cache keys
  (`sang assets manifest`, `sang assets import`).
