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
- `vs_battle_printf` (increment 3): swaps the template (a1) before the game
  expands its `{int:N}`/`{hex:N}`/`{str:N}` codes into a buffer (status
  screens, battle messages, "X learned Y", target info, item stats). Name
  arguments go through the same hook via printf's `{str:N}` recursion. The
  game's buffers are fixed (96 bytes for some menu rows, 112 for a scene
  message), so a translation longer than its original is **kept in the
  original language** and reported on stderr; `text_wrap.py check` lists them.
  Keep a template's codes.
- `vs_mainmenu_setInformationMessage` (MAINMENU 0x800FFC04, increment 3): the
  menus' information line. The game copies 96 bytes of the message behind a
  two-byte prefix and calls `setTextBox(7, buffer)`; the hook notes the key and
  the box hook builds prefix + translation in host memory (any length).
  The scroll lists (config, equip, manual, chest and other submenus) reach it
  every frame through MAINMENU's list driver (0x80100A5C): the list builder
  (0x801005E0) copies each row into a 128-byte record (label, 26 bytes; then
  an `F8 00` header and the description, 92 bytes), and the driver passes the
  record's header, so the key is also tried after `F8 00`, which is kept.
  Item descriptions in the chest and bag lists come through the same path.
- The memory-card screens (title LOAD and the in-game save, both built from
  rood-reverse `memcard.h`, so one static copy in TITLE.PRG and one in
  MENU7.PRG): `printString(text, x, y, clut)` (TITLE 0x8006B364, MENU7
  0x801052D0) draws messages and slot text from the pointer every frame, so
  a0 is swapped (any length); `initFileMenuElement(id, xy, wh, text)` (TITLE
  0x8006AE70, MENU7 0x80104DB8) copies a label into a 32-byte field, so a3 is
  swapped only when the translation is at most 31 bytes (longer ones stay in
  the original and are reported).

Strings are matched by content (the fnv key), so a pack needs only the `@`
header and the `>` line. Translated strings live in host memory mapped at the
PS1's Expansion Region 1 (physical 0x1F000000), so they can be any length and
RAM stays untouched. Entries whose `>` text equals the `<` line are skipped.
Without the variable nothing is loaded and the game is unchanged.

## Test pack

    python -I tools/make_test_text_pack.py     # -> game_assets/text_packs/test/

Dialogue becomes `[n] Tést line n`, item names `Item n`. Contains no game
text (ids, keys, generated lines), but is written under `game_assets/`.

## Width checks and automatic wrapping (increment 2)

A balloon is `charsPerLine * 12` px wide (script ops 0x10/0x13 set the width in
characters, 0x11 prints string N in a box) and the game breaks lines only at
`{br}`. The measuring model is rood-reverse's `printVariableWidthFont`: a glyph
advances by `vs_battle_characterWidths[glyph + 0xBD * fontTable]` (table 1,
proportional, for dialogue; `{font:5}`/`{font:6}` switch), a space is 6,
`{space:N}` advances N (240 and up step back). The widths are game data: read
from the user's disc (or `extracted/BATTLE/BATTLE.PRG`) by the tool, from guest
RAM by the runtime; never committed. Sanity check on the US disc: 1371
dialogue strings have a known balloon; the widest line of 95% of the originals
fits it (64 do not, mostly strings with centred text or inline numbers).

Checker (`tools/text_wrap.py`):

    python -I tools/text_wrap.py check game_assets/text_packs/mine "ISO/Vagrant Story (USA).cue"
    python -I tools/text_wrap.py wrap  game_assets/text_packs/mine IMAGE --out game_assets/text_packs/mine_wrapped

`check` walks every event script's opcodes (lengths from BATTLE.PRG's
`opcodeLengths`) to learn each string's balloon, then flags translations whose
widest line is over it, and wrapped ones that would need more lines than the
balloon has. It exits 1 if anything is flagged. Menu and item strings have no
balloon and are skipped (`--all` holds them to their original's widest line, a
rough guide). `wrap` writes a pre-wrapped copy of the pack.

Runtime auto-wrap: `PS1_TEXT_WRAP=1`, or a line `#autowrap` in any pack file
(`PS1_TEXT_WRAP=0` forces it off). When `vs_battle_setTextBox` is handed a pack
string, the hook reads the balloon's `charsPerLine` (and box type: 2 and 4 use
the fixed-width table) from `vs_battle_textBoxes` in guest RAM and the width
table, re-flows the string at word boundaries (plain spaces and the dialogue
`{space:6}`; a continuation line repeats the line's `{space:N}` indent; a word
wider than the box is left whole), and appends the result to the host-text
region (1 MB reserved for this), cached per string and box width. It logs
`[text] auto-wrap: ...` once, and warns on stderr (first five) when the result
needs more lines than the balloon holds. Lines are never added as pages.
Caveat: wrapped copies are placed in order of first use, so a save state taken
while such a balloon is open should only be loaded in the same process.

Test pack with over-long lines:

    python -I tools/make_test_text_pack.py --long-lines   # -> game_assets/text_packs/test-wrap/

Unit tests: `ps1Test/runtime/test_vs_text_wrap.cpp` (made-up width table).
Python and C++ implementations are twins; change both together.

## Coverage (increment 3)

    python -I tools/make_test_text_pack.py --all      # -> game_assets/text_packs/test-all/
    PS1_TEXT_PACK=game_assets/text_packs/test-all PS1_TEXT_COVERAGE=runs/cov.txt  (run the game)

`--all` turns every string into a short tag, `#<letter><n>` (D dialogue, I
items, E enemies, H help, P maps, S skills, B battle, M menus), keeping
leading position codes and format codes and never longer than the original.
English left on screen is a path packs don't reach. `PS1_TEXT_COVERAGE`
appends one `<hook> <id>` line per pack string the moment a hook first swaps
it (`box`, `menu`, `printf`, `info`, `card`), flushed, because smoke and
regress runs end by killing the game; a clean exit rewrites the file sorted
(hooks joined with `+`) with a header and every id never seen. A value that
is a folder or ends in a slash gets one `text-coverage-<pid>.txt` per
process, so a parallel regress keeps them apart:

    python -I tools/regress.py -j 6 --env PS1_TEXT_PACK=game_assets/text_packs/test-all ^
        --env PS1_TEXT_COVERAGE=C:/path/runs/textcov/ every-submenu save-overwrite ...
    python -I tools/text_coverage.py game_assets/text_packs/test-all runs/textcov/ [--unseen] [--out merged.txt]

`text_coverage.py` merges the files against the pack and prints seen/total,
the count per hook and per pack section (ids only, no game text). Most
regress checkpoints keep no screenshots (`shots = 0`); to look at the screens,
run them from a copy of `configs/regress.toml` with `shots = 30` (`--config`).

What a coverage run on the menus, chest, save/load and first fight still
shows in English (2026-12-11):

- Small uppercase labels drawn by `vs_battle_renderTextRawColor`
  (BATTLE 0x800C6540) from plain ASCII strings, which the dumper doesn't read:
  STATUS, INFORMATION, CAUTION, PLAY TIME, CHEST: NORMAL, GADGET BAG,
  CONTAINER/WEAPON/BLADE/.../MISC column heads, STRENGTH/INTELLIGENCE/AGILITY,
  R.ARM ... GOOD, ORG/EQP, SWITCH/CANCEL/END, MAP/SAVE/CLEAR/TIME on save
  slots. Covering them needs an ASCII dump category and a hook on that
  function; its font has A-Z, digits and punctuation only (no lowercase, no
  accents).
- Texture art, not text: NOW LOADING, NO DATA/NEW DATA, BATTLE MODE, the title
  menu, HP/MP/RISK on the HUD (an image-pack job).

## Not done yet

A pack font for glyphs outside the game's Latin set, adding `{page}` breaks
when wrapping needs more lines than the balloon holds, menu/item string widths,
the ASCII labels and paths a coverage run has not visited yet (see above), formatted
templates longer than their original, and a translation pack for languages other than the dump's.

## Executors

The hooks are ordinary entry hooks (configs/entry_hooks.txt, mirrored in
generated/vagrant_story_recomp.toml), so they work on the interpreter,
the only CPU; nothing in the loader depends on how the guest code runs.
