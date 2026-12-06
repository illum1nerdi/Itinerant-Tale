#!/usr/bin/env python3
"""Generate the button-prompt icon set: hand-authored pixel art, no input art.

Every icon is drawn pixel by pixel at the game's native size, on the grids
below: 16x16 face buttons, 16x12 shoulder caps and 12x9 inline text glyphs,
the cell sizes of Vagrant Story's own icons on its font page
(docs/notes/button-icons.md). Nothing is drawn larger and scaled down, and
there is no anti-aliasing. The bases (disc, cap, keycap, pill, d-pad) and the
two pixel fonts (5x7, 3x5) are our own drawings; nothing is traced from the
game or from any console maker's artwork. The output is GPL-3.0-or-later,
like the repo.

Colours: each pixel is a palette index, written as a character.
  - Native icons use the roles of the game's 4-bit icon CLUT (16 entries at
    VRAM (944,223)): '1'..'8' greys from near black up, 'a' light grey, 'c'
    cream, 'd' pale blue, 'e' pink, 'f' green, '9'/'b' reds. The PNG gets
    exactly those colours, so the runtime's quantiser maps them back 1:1.
    The Xbox family's 'e' is yellow: the runtime recolours that CLUT entry
    (configs/vagrant_story.toml `clut_colours`) while it shows Xbox icons.
  - Inline glyphs are text characters to the game, printed through its text
    palettes (grey ramps), so they are monochrome like its own: 'f' bright,
    'a' mid, '6' dim, the entries the game's glyphs use in the white ramp
    at (896,222).

Output (assets/icons/):
    <family>.png      native + inline icons (stored zlib: the runtime reads it)
    <family>@4x.png   the same, each pixel 4x4 (for the UI; no new detail)
    icons.toml        name -> rects in <family>.png
and the generated block in assets/MANIFEST.toml.

Families: xbox, playstation (PS4/PS5 shapes, plus start_ps3/select_ps3),
nintendo, generic (position dots), keyboard (keycaps).

    python -I tools/make_button_icons.py            # write assets/icons/
    python -I tools/make_button_icons.py --preview out.png   # contact sheet too
"""

from __future__ import annotations

import argparse
import struct
import sys
import zlib
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "assets" / "icons"
MANIFEST = ROOT / "assets" / "MANIFEST.toml"
BEGIN = "# BEGIN tools/make_button_icons.py (generated; do not edit by hand)"
END = "# END tools/make_button_icons.py"

INLINE = (12, 9)
HIRES = 4

# --------------------------------------------------------------------------
# Palettes: index character -> RGB.


def _bgr555(v):
    return ((v & 31) << 3, ((v >> 5) & 31) << 3, ((v >> 10) & 31) << 3)


# The roles of the icon CLUT's 15 opaque entries (15-bit BGR).
NATIVE = {k: _bgr555(v) for k, v in zip("123456789abcdef", (
    0x0842, 0x1084, 0x18C6, 0x2108, 0x2529, 0x294A, 0x2D6C, 0x318C,
    0x2D1B, 0x420F, 0x299F, 0x5B39, 0x6AB2, 0x765B, 0x374E))}
XBOX_YELLOW = 0x1EFC  # what `clut_colours` puts in entry 14 ('e') for Xbox
# The white text ramp's entries 6, 10 and 15.
INLINE_RAMP = {"6": (0x50,) * 3, "a": (0x98,) * 3, "f": (0xF8,) * 3}

# --------------------------------------------------------------------------
# Bases, drawn by hand. '.' is transparent.

DISC = [  # 16x16 face button: a shaded disc, light from the top left
    "................",
    ".....11111......",
    "...118886611....",
    "..1a888666661...",
    "..188866666511..",
    ".1888666665551..",
    ".18866666555411.",
    ".18666665554411.",
    ".16666655544411.",
    ".16666555444311.",
    "..1665554443111.",
    "..165554443311..",
    "...11544431111..",
    "....111111111...",
    "......11111.....",
    "................",
]

STICK = [  # 16x16 stick click: the disc with a concave cap
    "................",
    ".....11111......",
    "...118886611....",
    "..1a882226661...",
    "..182244422511..",
    ".1882444448551..",
    ".18244444448411.",
    ".18244444448411.",
    ".16244444448411.",
    ".16624444484311.",
    "..1628444883111.",
    "..165588843311..",
    "...11544431111..",
    "....111111111...",
    "......11111.....",
    "................",
]

DPAD = [  # 16x16 d-pad; one arm is lit by `dpad()`
    "................",
    ".....11111......",
    ".....188611.....",
    ".....186611.....",
    ".....166611.....",
    ".1111666661111..",
    ".18866666555411.",
    ".18666665554411.",
    ".16666655544411.",
    ".11116555411111.",
    "..1111554111111.",
    ".....154411.....",
    ".....144411.....",
    ".....111111.....",
    "......11111.....",
    "................",
]
DPAD_ARMS = {"up": (6, 2), "down": (6, 10), "left": (2, 6), "right": (10, 6)}  # 3x3 lit

CAP = [  # 16x12 shoulder / trigger cap
    ".2222222222222..",
    "2aaaaaaaaaaaa821",
    "2a88888888888621",
    "2a66666666666421",
    "2a66666666666421",
    "2866666666666421",
    "2855555555555421",
    "2655555555555321",
    "2644444444444321",
    "2444444444444321",
    ".222222222222211",
    "..1111111111111.",
]

PILL = [  # 16x12 Start / Select
    "................",
    "................",
    "...222222222....",
    ".22aaaaaaaaa22..",
    "2a8888888888862.",
    "2866666666666421",
    "2655555555555421",
    "2644444444444321",
    ".22444444443221.",
    "...222222222111.",
    "....111111111...",
    "................",
]

KEY = [  # 16x16 keycap
    ".1111111111111..",
    "13aaaaaaaaaaa31.",
    "1386666666665311",
    "1386666666665311",
    "1386666666665311",
    "1386666666665311",
    "1386666666665311",
    "1386666666665311",
    "1385555555554311",
    "1385555555554311",
    "1385555555554311",
    "1385555555554311",
    "1333333333333311",
    "1222222222222211",
    ".111111111111111",
    "................",
]

KEY_SHORT = [  # 16x12 keycap, for the game's 16x12 shoulder slots
    ".1111111111111..",
    "13aaaaaaaaaaa31.",
    "1386666666665311",
    "1386666666665311",
    "1386666666665311",
    "1386666666665311",
    "1385555555554311",
    "1385555555554311",
    "1385555555554311",
    "1222222222222211",
    ".111111111111111",
    "................",
]

# Inline (12x9) bases, text-ramp roles.
I_RING = [
    "...6aaa6....",
    "..a6...6a...",
    ".a6.....6a..",
    ".a.......a..",
    ".a.......a..",
    ".a.......a..",
    ".a6.....6a..",
    "..a6...6a...",
    "...6aaa6....",
]
# 11 wide with a clear column on the right, like the game's own glyphs, so
# a glyph never touches the next character.
I_CAP = [
    ".aaaaaaaaa..",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    ".aaaaaaaaa..",
]
I_KEY = [
    "aaaaaaaaaaa.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a666666666a.",
    "aaaaaaaaaaa.",
]
I_PILL = [
    "..aaaaaaa...",
    ".a.......a..",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    "a.........a.",
    ".a.......a..",
    "..aaaaaaa...",
]
I_DPAD = [
    "....aaa.....",
    "....a.a.....",
    "....a.a.....",
    ".aaa...aaa..",
    ".a.......a..",
    ".aaa...aaa..",
    "....a.a.....",
    "....a.a.....",
    "....aaa.....",
]
I_DPAD_ARMS = {"up": (4, 0), "down": (4, 6), "left": (1, 3), "right": (7, 3)}  # 3x3 lit

# PlayStation symbols, our own drawings: 7x7 on the disc, 9x9 inline.
PS_NATIVE = {
    "triangle": ["...#...", "..#.#..", "..#.#..", ".#...#.", ".#...#.", "#.....#", "#######"],
    "square": ["#######", "#.....#", "#.....#", "#.....#", "#.....#", "#.....#", "#######"],
    "circle": ["..###..", ".#...#.", "#.....#", "#.....#", "#.....#", ".#...#.", "..###.."],
    "cross": ["#.....#", ".#...#.", "..#.#..", "...#...", "..#.#..", ".#...#.", "#.....#"],
}
PS_COLOUR = {"triangle": "f", "square": "e", "circle": "b", "cross": "d"}
PS_INLINE = {
    "triangle": [".....f......", "....afa.....", "....f.f.....", "...af.fa....", "...f...f....",
                 "..af...fa...", "..f.....f...", ".af.....fa..", ".fffffffff.."],
    "square": [".fffffffff..", ".f.......f..", ".f.......f..", ".f.......f..", ".f.......f..",
               ".f.......f..", ".f.......f..", ".f.......f..", ".fffffffff.."],
    "circle": ["...afffa....", "..fa...af...", ".fa.....af..", ".f.......f..", ".f.......f..",
               ".f.......f..", ".fa.....af..", "..fa...af...", "...afffa...."],
    "cross": [".fa.....af..", "..fa...af...", "...fa.af....", "....faf.....", ".....f......",
              "....faf.....", "...fa.af....", "..fa...af...", ".fa.....af.."],
}

# --------------------------------------------------------------------------
# Pixel fonts, our own: 5x7 for face letters and keycaps, 3x5 for labels.

F5 = {
    "A": [".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "B": ["####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."],
    "C": [".###.", "#...#", "#....", "#....", "#....", "#...#", ".###."],
    "D": ["####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."],
    "E": ["#####", "#....", "#....", "####.", "#....", "#....", "#####"],
    "F": ["#####", "#....", "#....", "####.", "#....", "#....", "#...."],
    "G": [".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".####"],
    "H": ["#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "I": [".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."],
    "J": ["..###", "...#.", "...#.", "...#.", "#..#.", "#..#.", ".##.."],
    "K": ["#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"],
    "L": ["#....", "#....", "#....", "#....", "#....", "#....", "#####"],
    "M": ["#...#", "##.##", "#.#.#", "#.#.#", "#...#", "#...#", "#...#"],
    "N": ["#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#", "#...#"],
    "O": [".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "P": ["####.", "#...#", "#...#", "####.", "#....", "#....", "#...."],
    "Q": [".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"],
    "R": ["####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"],
    "S": [".####", "#....", "#....", ".###.", "....#", "....#", "####."],
    "T": ["#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."],
    "U": ["#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "V": ["#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."],
    "W": ["#...#", "#...#", "#...#", "#.#.#", "#.#.#", "##.##", "#...#"],
    "X": ["#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"],
    "Y": ["#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."],
    "Z": ["#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"],
    "0": [".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###."],
    "1": ["..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."],
    "2": [".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"],
    "3": ["####.", "....#", "....#", ".###.", "....#", "....#", "####."],
    "4": ["...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."],
    "5": ["#####", "#....", "####.", "....#", "....#", "#...#", ".###."],
    "6": [".###.", "#....", "#....", "####.", "#...#", "#...#", ".###."],
    "7": ["#####", "....#", "...#.", "..#..", "..#..", "..#..", "..#.."],
    "8": [".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."],
    "9": [".###.", "#...#", "#...#", ".####", "....#", "....#", ".###."],
    "up": ["..#..", ".###.", "#.#.#", "..#..", "..#..", "..#..", "..#.."],
    "down": ["..#..", "..#..", "..#..", "..#..", "#.#.#", ".###.", "..#.."],
    "left": [".....", "..#..", ".#...", "#####", ".#...", "..#..", "....."],
    "right": [".....", "..#..", "...#.", "#####", "...#.", "..#..", "....."],
    "enter": ["....#", "....#", "..#.#", ".#..#", "#####", ".#...", "..#.."],
    "shift": ["..#..", ".#.#.", "#...#", "##.##", ".#.#.", ".#.#.", ".###."],
    "backspace": [".....", "..###", ".#..#", "#...#", ".#..#", "..###", "....."],
    "tab": [".....", "#.#..", "#..#.", "#####", "#..#.", "#.#..", "....."],
    "space": [".....", ".....", ".....", ".....", "#...#", "#####", "....."],
}

F3 = {
    "A": [".#.", "#.#", "###", "#.#", "#.#"],
    "B": ["##.", "#.#", "##.", "#.#", "##."],
    "C": [".##", "#..", "#..", "#..", ".##"],
    "D": ["##.", "#.#", "#.#", "#.#", "##."],
    "E": ["###", "#..", "##.", "#..", "###"],
    "F": ["###", "#..", "##.", "#..", "#.."],
    "G": [".##", "#..", "#.#", "#.#", ".##"],
    "H": ["#.#", "#.#", "###", "#.#", "#.#"],
    "I": ["###", ".#.", ".#.", ".#.", "###"],
    "J": ["..#", "..#", "..#", "#.#", ".#."],
    "K": ["#.#", "#.#", "##.", "#.#", "#.#"],
    "L": ["#..", "#..", "#..", "#..", "###"],
    "M": ["#.#", "###", "###", "#.#", "#.#"],
    "N": ["##.", "#.#", "#.#", "#.#", "#.#"],
    "O": [".#.", "#.#", "#.#", "#.#", ".#."],
    "P": ["##.", "#.#", "##.", "#..", "#.."],
    "Q": [".#.", "#.#", "#.#", "##.", ".##"],
    "R": ["##.", "#.#", "##.", "#.#", "#.#"],
    "S": [".##", "#..", ".#.", "..#", "##."],
    "T": ["###", ".#.", ".#.", ".#.", ".#."],
    "U": ["#.#", "#.#", "#.#", "#.#", "###"],
    "V": ["#.#", "#.#", "#.#", "#.#", ".#."],
    "W": ["#.#", "#.#", "###", "###", "#.#"],
    "X": ["#.#", "#.#", ".#.", "#.#", "#.#"],
    "Y": ["#.#", "#.#", ".#.", ".#.", ".#."],
    "Z": ["###", "..#", ".#.", "#..", "###"],
    "0": ["###", "#.#", "#.#", "#.#", "###"],
    "1": [".#.", "##.", ".#.", ".#.", "###"],
    "2": ["##.", "..#", ".#.", "#..", "###"],
    "3": ["##.", "..#", ".#.", "..#", "##."],
    "4": ["#.#", "#.#", "###", "..#", "..#"],
    "5": ["###", "#..", "##.", "..#", "##."],
    "6": [".##", "#..", "###", "#.#", "###"],
    "7": ["###", "..#", ".#.", ".#.", ".#."],
    "8": ["###", "#.#", "###", "#.#", "###"],
    "9": ["###", "#.#", "###", "..#", "##."],
    "+": ["...", ".#.", "###", ".#.", "..."],
    "-": ["...", "...", "###", "...", "..."],
    # 5x5 symbols for inline keycaps.
    "up": ["..#..", ".###.", "#.#.#", "..#..", "..#.."],
    "down": ["..#..", "..#..", "#.#.#", ".###.", "..#.."],
    "left": ["..#..", ".#...", "#####", ".#...", "..#.."],
    "right": ["..#..", "...#.", "#####", "...#.", "..#.."],
    "enter": ["....#", "..#.#", ".#..#", "#####", ".#..."],
    "shift": ["..#..", ".#.#.", "##.##", ".#.#.", ".###."],
    "backspace": ["..###", ".#..#", "#...#", ".#..#", "..###"],
    "tab": ["#.#..", "#..#.", "#####", "#..#.", "#.#.."],
    "space": [".....", ".....", "#...#", "#####", "....."],
}

# Start / Select symbols (drawn on the pill; '#' is the symbol).
SYM = {
    "lines": ["#####", ".....", "#####", ".....", "#####"],
    "view": ["####...", "#..####", "#..#..#", "####..#", "...####"],
    "spark": ["..#..", "#.#.#", ".###.", "#.#.#", "..#.."],
    "play": ["#...", "##..", "###.", "##..", "#..."],
    "block": ["#####", "#####", "#####"],
}

# --------------------------------------------------------------------------
# Composition: every step places whole pixels.


def grid(rows):
    return [list(r) for r in rows]


def stamp(g, glyph, x, y, colour, shadow=None):
    """Glyph '#' pixels in `colour`; with `shadow`, a drop shadow one pixel
    down-right wherever that lands on the base and not on the glyph."""
    on = {(x + i, y + j) for j, row in enumerate(glyph) for i, c in enumerate(row) if c != "."}
    if shadow:
        for px, py in on:
            sx, sy = px + 1, py + 1
            if (sx, sy) not in on and 0 <= sy < len(g) and 0 <= sx < len(g[0]) and g[sy][sx] != ".":
                g[sy][sx] = shadow
    for j, row in enumerate(glyph):
        for i, c in enumerate(row):
            if c != ".":
                g[y + j][x + i] = colour if c == "#" else c
    return g


def label(font, text_, gap=1):
    """Glyphs side by side as one glyph."""
    tokens = [text_] if text_ in font else list(text_)
    h = len(font[tokens[0]])
    rows = [""] * h
    for k, t in enumerate(tokens):
        for j in range(h):
            rows[j] += ("." * gap if k else "") + font[t][j]
    return rows


def centred(g, glyph, cx, cy):
    """Top-left for `glyph` centred on pixel centre (cx, cy) (halves round down)."""
    return cx - len(glyph[0]) // 2, cy - len(glyph) // 2


def put(g, glyph, cx, cy, colour, shadow=None):
    x, y = centred(g, glyph, cx, cy)
    return stamp(g, glyph, x, y, colour, shadow)


class Icon:
    def __init__(self, native, inline, short=None, palette=None):
        self.native = native    # rows of index chars (16x16 or 16x12)
        self.inline = inline    # 12x9 rows of text-ramp chars
        self.short = short      # optional 16x12 variant (keycaps in L1/R1 slots)
        self.palette = palette or NATIVE
        self.w, self.h = len(native[0]), len(native)


def face_ps(kind):
    g = put(grid(DISC), PS_NATIVE[kind], 7, 7, PS_COLOUR[kind], "1")
    return Icon(g, grid(PS_INLINE[kind]))


def face_letter(letter, colour, palette=None):
    g = put(grid(DISC), F5[letter], 7, 7, colour, "1")
    i = put(grid(I_RING), F3[letter], 5, 4, "f")
    return Icon(g, i, palette=palette)


def face_dots(which):
    """Generic pad: four dots in a diamond, the button's own one lit."""
    pos = {"top": (7, 4), "bottom": (7, 10), "left": (4, 7), "right": (10, 7)}
    ipos = {"top": (5, 2), "bottom": (5, 6), "left": (3, 4), "right": (7, 4)}
    g, i = grid(DISC), grid(I_RING)
    for name, (x, y) in pos.items():
        if name == which:
            stamp(g, [".#.", "###", ".#."], x - 1, y - 1, "c", "1")
        else:
            stamp(g, ["#"], x, y, "2")
    for name, (x, y) in ipos.items():
        i[y][x] = "f" if name == which else "6"
    return Icon(g, i)


def shoulder(text_):
    g = put(grid(CAP), label(F3, text_), 7, 5, "c", "3")
    i = put(grid(I_CAP), label(F3, text_), 5, 4, "f")
    return Icon(g, i)


def stick(text_):
    g = put(grid(STICK), label(F3, text_), 7, 7, "c", "2")
    i = put(grid(I_PILL), label(F3, text_), 5, 4, "f")
    return Icon(g, i)


def pill(sym, isym=None):
    g = put(grid(PILL), sym, 7, 6, "c", "3")
    i = put(grid(I_PILL), isym or sym, 5, 4, "f")
    return Icon(g, i)


def dpad(arm):
    g, i = grid(DPAD), grid(I_DPAD)
    ax, ay = DPAD_ARMS[arm]
    for y in range(ay, ay + 3):
        for x in range(ax, ax + 3):
            g[y][x] = "c"
    ax, ay = I_DPAD_ARMS[arm]  # the whole arm, outline and inside, lit
    for y in range(ay, ay + 3):
        for x in range(ax, ax + 3):
            i[y][x] = "f"
    return Icon(g, i)


def keycap(key):
    big = F5.get(key)
    small = F3.get(key)
    if key == "esc":
        big = label(F3, "ESC")
        small = label(F3, "ESC", gap=0)
    g = put(grid(KEY), big, 7, 6, "c", "3")
    s = put(grid(KEY_SHORT), big, 7, 5, "c", "3")
    i = put(grid(I_KEY), small, 5, 3, "f")
    return Icon(g, i, s)


def pad_common(family_icons):
    for arm in ("up", "down", "left", "right"):
        family_icons["dpad_" + arm] = dpad(arm)
    return family_icons


def families():
    fam = {}
    fam["playstation"] = pad_common({
        "face_bottom": face_ps("cross"), "face_right": face_ps("circle"),
        "face_left": face_ps("square"), "face_top": face_ps("triangle"),
        "l1": shoulder("L1"), "r1": shoulder("R1"), "l2": shoulder("L2"), "r2": shoulder("R2"),
        "l3": stick("L3"), "r3": stick("R3"),
        "start": pill(SYM["lines"]), "select": pill(SYM["spark"]),
        "start_ps3": pill(SYM["play"]), "select_ps3": pill(SYM["block"]),
    })
    xpal = dict(NATIVE, e=_bgr555(XBOX_YELLOW))
    fam["xbox"] = pad_common({
        "face_bottom": face_letter("A", "f", xpal), "face_right": face_letter("B", "b", xpal),
        "face_left": face_letter("X", "d", xpal), "face_top": face_letter("Y", "e", xpal),
        "l1": shoulder("LB"), "r1": shoulder("RB"), "l2": shoulder("LT"), "r2": shoulder("RT"),
        "l3": stick("LS"), "r3": stick("RS"),
        "start": pill(SYM["lines"]), "select": pill(SYM["view"]),
    })
    for icon in fam["xbox"].values():
        icon.palette = xpal
    # Nintendo layout by position: B bottom, A right, Y left, X top.
    fam["nintendo"] = pad_common({
        "face_bottom": face_letter("B", "c"), "face_right": face_letter("A", "c"),
        "face_left": face_letter("Y", "c"), "face_top": face_letter("X", "c"),
        "l1": shoulder("L"), "r1": shoulder("R"), "l2": shoulder("ZL"), "r2": shoulder("ZR"),
        "l3": stick("L"), "r3": stick("R"),
        "start": pill(F3["+"]), "select": pill(F3["-"]),
    })
    fam["generic"] = pad_common({
        "face_bottom": face_dots("bottom"), "face_right": face_dots("right"),
        "face_left": face_dots("left"), "face_top": face_dots("top"),
        "l1": shoulder("L1"), "r1": shoulder("R1"), "l2": shoulder("L2"), "r2": shoulder("R2"),
        "l3": stick("L3"), "r3": stick("R3"),
        "start": pill(SYM["lines"]), "select": pill(SYM["block"]),
    })
    keys = {}
    for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789":
        keys["key_" + c.lower()] = keycap(c)
    for sym in ("up", "down", "left", "right", "enter", "shift", "backspace", "tab", "space", "esc"):
        keys["key_" + sym] = keycap(sym)
    fam["keyboard"] = keys
    return fam


# --------------------------------------------------------------------------
# Rendering and PNG output.


def to_rgba(rows, palette):
    return [[(0, 0, 0, 0) if c == "." else (*palette[c], 255) for c in row] for row in rows]


def check(name, rows, w, h):
    assert len(rows) == h and all(len(r) == w for r in rows), f"{name}: not {w}x{h}"


def write_png(path, pixels, level=9):
    """RGBA PNG. level=0 writes stored (uncompressed) zlib blocks: still a
    normal PNG, and the runtime's icon swap reads it without a zlib."""
    h, w = len(pixels), len(pixels[0])
    raw = b"".join(b"\0" + bytes(c for p in row for c in p) for row in pixels)

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(raw, level)) + chunk(b"IEND", b""))
    path.write_bytes(png)


def blit(dst, src, x, y):
    for j, row in enumerate(src):
        dst[y + j][x:x + len(row)] = row


def upscale(px, k):
    return [[p for p in row for _ in range(k)] for row in px for _ in range(k)]


def layout(icons, cols=8):
    """Native cells (16x16 grid) first, then inline cells (12x9 grid), then
    the 16x12 short variants of the icons that have one."""
    names = list(icons)
    rows = (len(names) + cols - 1) // cols
    rects = {}
    for k, n in enumerate(names):
        ic = icons[n]
        rects[n] = {"native": (k % cols * 16, k // cols * 16, ic.w, ic.h),
                    "inline": (k % cols * INLINE[0], rows * 16 + k // cols * INLINE[1], *INLINE)}
    top = rows * 16 + rows * INLINE[1]
    shorts = [n for n in names if icons[n].short is not None]
    for k, n in enumerate(shorts):
        rects[n]["short"] = (k % cols * 16, top + k // cols * 12, 16, 12)
    size = (cols * 16, top + (len(shorts) + cols - 1) // cols * 12)
    return rects, size


def build(fam_name, icons):
    rects, (w, h) = layout(icons)
    sheet = [[(0, 0, 0, 0)] * w for _ in range(h)]
    for n, ic in icons.items():
        x, y, iw, ih = rects[n]["native"]
        check(f"{fam_name}/{n}", ic.native, iw, ih)
        blit(sheet, to_rgba(ic.native, ic.palette), x, y)
        x, y, iw, ih = rects[n]["inline"]
        check(f"{fam_name}/{n} inline", ic.inline, iw, ih)
        blit(sheet, to_rgba(ic.inline, INLINE_RAMP), x, y)
        if "short" in rects[n]:
            x, y, iw, ih = rects[n]["short"]
            check(f"{fam_name}/{n} short", ic.short, iw, ih)
            blit(sheet, to_rgba(ic.short, ic.palette), x, y)
    return sheet, rects


def existing_dates():
    """path -> created, from the current generated block (so re-runs don't churn)."""
    dates, path = {}, None
    for line in MANIFEST.read_text(encoding="utf-8").splitlines():
        if line.startswith("path = "):
            path = line.split('"')[1]
        elif line.startswith("created = ") and path:
            dates[path] = line.split("=", 1)[1].strip()
    return dates


def manifest_block(files):
    today = date.today().isoformat()
    dates = existing_dates()
    out = [BEGIN]
    for path, desc in files:
        out += ["", "[[asset]]", f'path = "{path}"', 'origin = "original"',
                'author = "Itinerant-Tale project (hand-authored pixel art in tools/make_button_icons.py)"',
                'license = "GPL-3.0-or-later"', f"created = {dates.get(path, today)}",
                f'description = "{desc}"']
    out.append(END)
    return "\n".join(out) + "\n"


def update_manifest(block):
    text_ = MANIFEST.read_text(encoding="utf-8")
    if BEGIN in text_:
        a = text_.index(BEGIN)
        b = text_.index(END) + len(END)
        if text_[b:b + 1] == "\n":
            b += 1
        text_ = text_[:a] + block + text_[b:]
    else:
        text_ = text_.rstrip("\n") + "\n\n" + block
    MANIFEST.write_text(text_, encoding="utf-8", newline="\n")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--preview", type=Path, help="also write a 4x contact sheet of every family here")
    ap.add_argument("--only", help="render one family (no manifest/index update)")
    args = ap.parse_args(argv)

    fams = families()
    if args.only:
        fams = {args.only: fams[args.only]}
    OUT.mkdir(parents=True, exist_ok=True)
    index = ["# Button-prompt icons: rects in <family>.png (x, y, w, h).",
             f"# <family>@{HIRES}x.png has the same layout, every number times {HIRES}.",
             "# Generated by tools/make_button_icons.py; do not edit.", ""]
    files = []
    previews = []
    for fam, icons in fams.items():
        sheet, rects = build(fam, icons)
        write_png(OUT / f"{fam}.png", sheet, level=0)  # the runtime reads this one
        hi = upscale(sheet, HIRES)
        write_png(OUT / f"{fam}@{HIRES}x.png", hi)
        previews.append(hi)
        files += [(f"icons/{fam}.png",
                   f"Button-prompt icons, {fam} family: native 16x16 / 16x12 and 12x9 inline pixel art"),
                  (f"icons/{fam}@{HIRES}x.png",
                   f"Button-prompt icons, {fam} family, each pixel shown 4x4 (no new detail)")]
        index.append(f"[{fam}]")
        for n, r in rects.items():
            short = f", short = {list(r['short'])}" if "short" in r else ""
            index.append(f"{n} = {{ native = {list(r['native'])}, inline = {list(r['inline'])}{short} }}")
        index.append("")
        print(f"{fam}: {len(icons)} icons")
    if not args.only:
        (OUT / "icons.toml").write_text("\n".join(index), encoding="utf-8", newline="\n")
        files.append(("icons/icons.toml", "Index of the button-prompt icon atlases"))
        update_manifest(manifest_block(files))
    if args.preview:
        w = max(len(p[0]) for p in previews)
        sheet = []
        for p in previews:
            for row in p:
                sheet.append([(24, 28, 60, 255) if a == 0 else (r, g, b, 255)
                              for r, g, b, a in row] + [(24, 28, 60, 255)] * (w - len(row)))
            sheet += [[(90, 90, 96, 255)] * w for _ in range(4)]
        write_png(args.preview, sheet)
    return 0


if __name__ == "__main__":
    sys.exit(main())
