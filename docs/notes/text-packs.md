# Text packs (translations)

First increment of the "Text dumper/rebuilder and translations" ROADMAP item.
The disc image is never modified; everything derived from it stays local.

## Dump

    python -I tools/dump_text.py "ISO/Vagrant Story (USA).cue"          # -> game_assets/text_dump/USA/
    python -I tools/dump_text.py IMAGE --verify                          # decode/encode round trip only
    python -I tools/dump_text.py IMAGE --reimport game_assets/text_dump/USA   # rebuild blocks, compare bytes

The dump (about 5800 strings in 202 blocks: dialogue, items, enemies, help,
maps, menus, skills, battle) is Square Enix's text: it lives in the ignored
`game_assets/` and is never committed. One entry per string:

    @MAP001.MPD:script:3 fnv=0123456789abcdef sp=6
    <original text with {tags}
    >translation (edit this line)

`fnv` is FNV-1a 64 of the original's encoded bytes (without the 0xE7
terminator). `sp=6` means a plain space stands for the `{space:6}` gap that
dialogue puts between words. Unknown bytes are kept as `{xNN}`, so
decode/encode is exact. Encoding and table: rood-reverse (CC0).

State on the US disc: 0 string round-trip failures, all 202 blocks rebuild
byte-identically from the dump.

## Load

`PS1_TEXT_PACK=<folder or name>` (a name is looked up as `translations/<name>`).
The loader (`ps1Runtime/src/psyq/vs_text.cpp`) reads every `*.txt` in it and
hooks two game functions (configs/entry_hooks.txt):

- `vs_battle_setTextBox` (balloons, room names): swaps the string pointer.
- `vs_battle_setMenuItem` (menu rows, item names): swaps the 6th argument.

Strings are matched by content (the fnv key), so a pack needs only the `@`
header and the `>` line. Translated strings live in host memory mapped at the
PS1's Expansion Region 1 (physical 0x1F000000), so they can be any length and
RAM stays untouched. Entries whose `>` text equals the `<` line are skipped.
Without the variable nothing is loaded and the game is unchanged.

## Test pack

    python -I tools/make_test_text_pack.py     # -> game_assets/text_packs/test/

Dialogue becomes `[n] Tést line n`, item names `Item n`. Contains no game
text (ids, keys, generated lines), but is written under `game_assets/`.

## Not done yet

Per-box width checks and automatic wrapping, a pack font for glyphs outside
the game's Latin set, text printed through other paths (status screens, some
battle text), and a translation pack for languages other than the dump's.

## Executors

The two hooks are ordinary entry hooks (configs/entry_hooks.txt, mirrored in
generated/vagrant_story_recomp.toml), so they work on the interpreter
(`PS1_CPU=interp`, the supported path) and on the recompiled build alike;
nothing in the loader is recompiler-specific.
