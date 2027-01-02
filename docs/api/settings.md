# Settings — versioned, validated settings file

The per-user settings file of a game (`sang/core/io/settings.blood`, package
`sang.core.io`, `caps: [.Fs]`, dep `sang.core.serialize`): `SETTINGS_HEADER`,
`Settings`, `SettingWarning`, `SettingsLoad`, `settings_default`,
`settings_load`, `settings_save`; tests `settings_tests.blood` (13 tests).
Real user: `waves_cli` (the `--lang` option is saved to
`<save dir>/settings.txt` and reloaded at the next launch; warnings are
printed on stderr in the selected language). Refs #3 point 20.

## File format

The header line `sang-settings 1` (`SETTINGS_HEADER`), then one
`key value` line per field. Today one field exists: `lang`, the language
code of the human texts. `settings_load(path, valid_langs, default_lang)`
validates every field against `valid_langs`.

## Loading

`settings_load` never fails: a missing file answers the defaults without
warnings (first run); an unreadable file (I/O error or non UTF-8 bytes)
answers the defaults with an `Unreadable` warning; a bad header
(`BadHeader`), an unsupported version (`BadVersion`), a malformed line
(`BadLine`), an unknown key (`UnknownKey`), an invalid value
(`InvalidValue`) or a duplicate key (`DuplicateKey`, the last value still
wins) each keep the default for that field with a precise warning carrying
the 1-based line number. Warnings are data
(`SettingWarning`), so the caller formats them in the language it chooses.

## Writing

`settings_save(path, settings)` writes the versioned text atomically
through `std.sys.Fs.write_atomic`: a reader always sees the old or the new
file. An existing file that is unreadable or structurally invalid is never
overwritten without a copy: its raw bytes are first written to
`<path>.bak` through the same atomic write, and if that copy fails the
original stays untouched. A readable file is overwritten directly, with
no backup. The caller creates the parent folder (`save_ensure_dir`).
