# Text tables — localization data

Pure text tables for game localization (`sang/core/texts/texts.blood`, package
`sang.core.texts`, `caps: []`, no deps): `TextsError`, `TextTable`,
`texts_empty`, `texts_parse`, `texts_keys`, `texts_lookup`, `texts_or`,
`texts_plural`, `texts_format`, `texts_display_len`; tests
`texts_tests.blood` (7 tests). A game that never parses a table pays
nothing. Real user: `waves_cli` (its human texts on stderr go through the
english and french tables of `examples/waves/waves_texts.blood`; machine lines
are never translated). Refs #3 point 20.

## Blob format

One `key=value` entry per line. The key is the text before the first `=`
(trimmed), the value the rest of the line (trimmed). Empty lines and lines
starting with `#` are skipped. `texts_parse` fails with `TextsError` on a line
without `=` (`BadLine`), an empty key (`EmptyKey`) or a duplicate key
(`DuplicateKey`); line numbers are 1-based.

## Lookup and fallback

`texts_lookup(table, key)` answers the value or `.None`.
`texts_or(primary, fallback, key)` answers the primary value, then the
fallback value, then the key itself, so a missing translation stays
visible. `texts_keys(table)` lists the keys in blob order and
`texts_empty()` builds a table with no entry.

## Plurals and parameters

`texts_plural(primary, fallback, key, count)` looks up `<key>.one` when
count is 1 and `<key>.other` otherwise, each through the same fallback
chain, and falls back to the plain key when neither plural key exists.
`texts_format(template, args)` replaces `{0}`, `{1}`, ... with the matching
argument; a placeholder without an argument stays literal and the copy
is UTF-8 safe. `texts_display_len(s)` counts characters (code points)
where `s.len()` counts bytes, so displayed widths can be checked
against byte lengths for accented text.
