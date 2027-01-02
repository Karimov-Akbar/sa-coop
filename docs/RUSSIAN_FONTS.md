# Russian localisation for sa_modern / GTA SA 1.0 US

This document describes the Russian GXT builder kept in `tools/russian_gxt.py` and the Cyrillic font situation in
sa_modern v0.5.0. The tool stores no game text data; it reads the user's own Russian `american.gxt`.

## What breaks the Russian installation

The Russian installation from the GTA San Andreas CD contains:

- `text/american.gxt` in PC GXT v4/8-bit format (`04 00 08 00`) with the old Russian localisation encoded through
  the Russian `models/fonts.txd` mapping (Volapuk-style Latin letter substitution);
- `models/fonts.txd` with Cyrillic glyphs in the mapped cells.

Copying a sa_modern release over the game replaces `text/*.gxt` with the release's stock English GXT while leaving
the Russian `models/fonts.txd` in place, so English words are drawn through the Russian-mapped font cells
(`ЛОАД`, `ENTEЯ ВЫБОР`, ...). This happened with v0.4.0 and again with the v0.5.0 release archive.

The original Russian GXT also lacks keys added by sa_modern for its new settings/menu rows. The PS2 menu style
(`MenuStyle=1`) additionally injects hard-coded English key labels (`ENTER`, `ESC`, ...) into menu helper strings;
with the Russian mapped font those become mixed Latin/Cyrillic glyphs (`ENTEЯ`).

## What sa_modern v0.5.0 changed

v0.5.0 adds native vector Cyrillic fonts under `fonts/` for all four `CFont` faces:

- SA Gothic Cyrillic for BANK (zone names, Wasted/Busted, menu titles);
- SA Title Cyrillic for HEADING (money, clock, Mission passed, mission titles);
- JostCyrillic with Jost for STANDARD (subtitles, help, menus);
- Yeseva One and Rubik fallbacks for other Cyrillic characters.

This makes UTF-8 Cyrillic text render natively through the game's own text renderer, so a full UTF-8 Cyrillic
translation no longer needs the Russian `fonts.txd` mapping. The release still ships only stock English
`text/*.gxt`; it does not include a Russian localisation or convert the CD's legacy GXT automatically.

## Fix with this repository's tool

`tools/russian_gxt.py` starts from the user's own Russian GXT, keeps its original Russian texts, adds/updates every
key in `tools/russian_gxt_keys.tsv` (137 added keys for v0.5.0: the 51 earlier settings keys plus 86 new v0.5.0
keys, including `@94F91385` hash override), writes the UTF-8 GXT header (`04 00 38 55`), and optionally sets
`MenuStyle=0` in `sa.ini` for the classic PC menu style. Legacy ASCII translit strings keep using the traced Russian
`fonts.txd` glyphs; added UTF-8 Cyrillic strings use sa_modern's vector Cyrillic fonts.

```bat
python tools\russian_gxt.py ^
  --base <path-to-original-russian-american.gxt> ^
  --out  <game-folder>\text\american.gxt ^
  --sa-ini "<user-folder>\GTA San Andreas User Files\sa.ini"
```

Options:

- `--base` — original Russian `american.gxt` (from the user's own Russian installation);
- `--out` — output path (UTF-8 GXT, all 127 tables preserved);
- `--keys` — defaults to `tools/russian_gxt_keys.tsv` (tab-separated `KEY<TAB>Russian text` or `@HASH<TAB>text`);
- `--sa-ini` — optional; sets `MenuStyle=0` in place.

The script verifies its output by parsing it again and checking every key in the TSV is present and matches.

## Verification

- Output parsed independently: 127 tables, 5,565 MAIN keys (all stock v0.5.0 key hashes present), UTF-8 header,
  137 added/translated keys, all Russian texts matched.
- In-game main menu screenshot with the generated GXT and `MenuStyle=0`: `НАЧАТЬ ИГРУ`, `ОПЦИИ`, `ВЫЙТИ ИЗ ИГРЫ`.
- `tools/modern/testrun.py` runtime scenarios still pass with the generated GXT installed.

## Limits

- `MenuStyle=1` (PS2 menu) stays mixed while its key labels are hard-coded in English; use `MenuStyle=0`.
- The existing tool preserves legacy Volapuk-translit Russian strings and the Russian `fonts.txd` pairing. A future
  full conversion to UTF-8 Cyrillic can use v0.5.0's Cyrillic fonts directly and drop the mapped-font dependency.
- Other GXT language slots (`french.gxt`, etc.) remain stock sa_modern files.
- The generated `american.gxt` is game data from the user's own installation and is not committed to this repository.
