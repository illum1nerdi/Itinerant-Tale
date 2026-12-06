# Vagrant Story's button icons in VRAM (verified)

Verified on our own runs (Loop 18) from raw VRAM dumps (`PS1_VRAM_EVERY=<n>`
writes `vram_<vblank>.bin` next to the shots; game data, never commit).
Facts first came from vagrantstory_recomp (ideas only, see
docs/references.md); these numbers are ours.

All icons live in the 4-bit font page whose texture page starts at VRAM word
x=768, y=0. One CLUT serves the whole page: 16 entries at (944,223).
Coordinates below are **texels** from x=768 (a 16-bit VRAM word holds 4
texels, low nibble first), so word x = 768 + texel_x / 4.

| Icons | Texel rect (x, y, w, h) per icon | Order (left to right) |
|---|---|---|
| Face buttons, round | x = 0, 16, 32, 48; y = 128; 16x16 | triangle, square, circle, cross |
| Shoulder caps | x = 0, 16, 32, 48; y = 145; 16x12 | L1, R1, L2, R2 |
| Inline text glyphs | x = 328, 340, 352, 364; y = 98; 12x9 | triangle, square, circle, cross |

Also on the page, not mapped yet: a d-pad (~texel 194,161, 19x19), two pill
buttons (~185,170 and ~216,169; probably Start/Select), and arrow and shape
glyphs in the small font around texel (330..460, 70..80).

CLUT (15-bit BGR): `0000 0842 1084 18c6 2108 2529 294a 2d6c 318c 2d1b 420f
299f 5b39 6ab2 765b 374e`. Index 0 is transparent. It's mostly greys, plus
red, green, pale blue and pink for the PlayStation symbols. There is no yellow
or saturated blue, so repainted icons must be quantised to these 16 colours,
or use a CLUT of our own if one fits somewhere unused.

**Yellow (2026-12-06):** while Xbox icons are shown, the runtime recolours
entry 14 (pink) to yellow `0x1EFC`, and puts the stock entry back for any
other family (`clut_colours`, guarded by the stock CLUT's CRC `clut_crc`).
Every GP0 dump from boot through the first fight, the COMMAND menu and the
Quick Manual draws with CLUT (944,223) only from the icon cells, and the
other art near them (d-pad, pills, the MENU8 "OK" plate) uses no entry 14.

## The inline glyphs are text characters (2026-12-06, mips-analyst)

- They are characters **0xAE △, 0xAF □, 0xB0 ○, 0xB1 ✕** of the
  variable-width dialogue font (font table 0), not escape codes. A known
  string: MENU2's ability help "…to the ○, △, and □ buttons."
- BATTLE 0x800C70F8 `vs_battle_printVariableWidthFontChar(id, x, y, ot)`
  draws each character as a 12x12 sprite, draw mode 0xE100002D (texture page
  x=832, 4-bit), u = (id%21)*12, v = (id/21)*12, id = byte + `fontTable`*189.
  Ids 174..177 are the cells at u = 72..108, v = 96; the art is the 12x9 at
  v=98 above.
- **CLUT = (832 + 16*c, 222)**, c = the text colour byte at 0x800F4CB8
  (box style, control code `FB n`, `vs_battle_setFontStyle` 0x800C7210). The
  row-222 CLUTs are grey (or tinted) ramps, so the glyphs follow the text
  colour and can't carry colour. The stock glyphs use entries 6, 10 and 15
  of the white ramp (896,222): 0x50, 0x98, 0xF8.
- So the inline slots are quantised against (896,222), and our inline art is
  monochrome in those three entries.

**Stable:** the face, shoulder and inline rects and the CLUT hash the same in
every dump from VBlank 1500 (boot) to 34500 (in the first area,
`runs/20261206-011937-vram-icons`). The font page is uploaded once at boot.
The swap should still re-check its hashes, in case a later module reloads it.

## Where the game draws them

Found with `PS1_TEX_WATCH=768,128,16,29;850,98,12,9`, which logs textured
sprites sampling those VRAM rects. In the title, the opening, the first fight
and the COMMAND menu, nothing samples them.

- **Holding L2 during play** shows the shortcut panel: a d-pad with "ITEMS"
  on the left, and the four face icons in a diamond on the right (16x16
  sprites, CLUT (944,223)).
  - BATTLE `vs_battle_exec` sets the byte flag 0x800EBC78 (`func_800C9F88`)
    while bit 0 (L2) of the held-buttons word 0x8005E1C0 is set.
  - `func_800C9FE8` slides the panel in (counter 0x800EBCE8; 10 = hidden) and
    draws the four icons from u = 48, 32, 16, 0 at v = 128, at positions from
    the table at 0x800EBC88.
  - Verified with our Xbox set: `runs/20261206-031207-l2panel`,
    `disp_22600.png`. Y quantises to red, since the palette has no yellow.

## Every other place that draws them

All of these use CLUT 0x37FB and the same font-page cells. The runtime's VRAM repaint (`IconSwap`) therefore reaches them with no code patches. Names come from rood-reverse (CC0), and the analysis is from Loop 21.

- **MAINMENU 0x800FFC68 `vs_mainmenu_renderButton(id, x, y, ot)`.**
  - Shared helper: every menu overlay draws its button icons through it.
  - Draws a 16x16 sprite at u = (id&3)*16, v = 128 + (id&4)*4.
  - Ids 0–7 are △ □ ○ ✕ L1 R1 L2 R2.
  - The shoulder caps are sampled as 16x16 from v=144, a box that contains the 16x12 cap at v=145.
  - Builds the sprite with BATTLE 0x800C0224, whose word +16 is CLUT<<16 | v<<8 | u.
  - About 30 callers: the status page, abilities (MENU2), MENU3/4/5, MENU9 enemy details, MENUB/D/E.
- **MENU8 0x80103FD8, weapon rename screen.**
  - ✕ / □ / △ label Back / Delete / Insert.
  - The "OK" row draws cell (176,112) directly. That cell is a grey arrow plate, not a button, so it isn't remapped.
  - Reached only through a script request (menu id 8), not from Options.
- **MENUF 0x801064D4, the "PRESS ○ BUTTON" prompt.**
  - Drawn at (214,187) on the Congratulations and cube-puzzle start/end/quit screens.
  - A POLY_FT4 with UV 32..48 by 128..144.
  - Which screen shows it is chosen by game-flag byte 0xB6.
