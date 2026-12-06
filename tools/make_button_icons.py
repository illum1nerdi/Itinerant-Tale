#!/usr/bin/env python3
"""Generate the button-prompt icon set: original vector shapes, no input art.

Every icon is a stack of signed-distance shapes (circles, rounded boxes,
polygons, stroked lines and a small stroke font defined below), rendered with
analytic anti-aliasing. Nothing is traced or sampled from any game or vendor
artwork, so the output is our own work (GPL-3.0-or-later, like the repo).

Each icon has a design box in "units" (16x16 face buttons, 16x12 shoulders).
It is rendered four ways:
    native   1 px per unit             (the game's 16x16 / 16x12 icon size)
    inline   fitted into 12x9          (the game's inline text glyph size)
    and both again at 4x for the hardware renderer and the UI.

Output (assets/icons/):
    <family>.png      native + inline icons
    <family>@4x.png   the same layout at 4x (every rect times 4)
    icons.toml        name -> rects in <family>.png
and the generated block in assets/MANIFEST.toml.

Families: xbox, playstation (PS4/PS5 shapes, plus start_ps3/select_ps3),
nintendo, generic (position dots), keyboard (keycaps).

    python -I tools/make_button_icons.py            # write assets/icons/
    python -I tools/make_button_icons.py --preview out.png   # contact sheet too
"""

from __future__ import annotations

import argparse
import math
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
# Signed distance functions (negative inside), in design units.


def sd_circle(cx, cy, r):
    return lambda x, y: math.hypot(x - cx, y - cy) - r


def sd_box(cx, cy, hw, hh, r=0.0):
    def f(x, y):
        qx = abs(x - cx) - hw + r
        qy = abs(y - cy) - hh + r
        return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - r
    return f


def sd_segment(ax, ay, bx, by, r):
    dx, dy = bx - ax, by - ay
    ll = dx * dx + dy * dy or 1e-9

    def f(x, y):
        t = max(0.0, min(1.0, ((x - ax) * dx + (y - ay) * dy) / ll))
        return math.hypot(x - ax - t * dx, y - ay - t * dy) - r
    return f


def sd_polygon(pts):
    n = len(pts)

    def f(x, y):
        d = float("inf")
        inside = False
        for i in range(n):
            ax, ay = pts[i]
            bx, by = pts[(i + 1) % n]
            ex, ey = bx - ax, by - ay
            wx, wy = x - ax, y - ay
            t = max(0.0, min(1.0, (wx * ex + wy * ey) / (ex * ex + ey * ey)))
            d = min(d, math.hypot(wx - t * ex, wy - t * ey))
            if (ay > y) != (by > y) and x < ax + (y - ay) * ex / ey:
                inside = not inside
        return -d if inside else d
    return f


def union(*fs):
    return lambda x, y: min(f(x, y) for f in fs)


def ring(f, t):
    """The outline of shape `f`, `t` units thick, centred on its edge."""
    return lambda x, y: abs(f(x, y)) - t / 2


def polyline(pts, r):
    return union(*(sd_segment(*pts[i], *pts[i + 1], r) for i in range(len(pts) - 1)))


# --------------------------------------------------------------------------
# Stroke font: glyphs on a 4 x 6 grid (y down), as polylines.

O = [(1, 0), (3, 0), (4, 1), (4, 5), (3, 6), (1, 6), (0, 5), (0, 1), (1, 0)]
P = [(0, 6), (0, 0), (3, 0), (4, 1), (4, 2), (3, 3), (0, 3)]
GLYPHS = {
    "A": [[(0, 6), (0, 2), (2, 0), (4, 2), (4, 6)], [(0, 4), (4, 4)]],
    "B": [[(0, 3), (0, 0), (3, 0), (4, 1), (4, 2), (3, 3), (0, 3), (0, 6), (3, 6), (4, 5), (4, 4), (3, 3)]],
    "C": [[(4, 1), (3, 0), (1, 0), (0, 1), (0, 5), (1, 6), (3, 6), (4, 5)]],
    "D": [[(0, 0), (0, 6), (2, 6), (4, 4), (4, 2), (2, 0), (0, 0)]],
    "E": [[(4, 0), (0, 0), (0, 6), (4, 6)], [(0, 3), (3, 3)]],
    "F": [[(4, 0), (0, 0), (0, 6)], [(0, 3), (3, 3)]],
    "G": [[(4, 1), (3, 0), (1, 0), (0, 1), (0, 5), (1, 6), (3, 6), (4, 5), (4, 3), (2, 3)]],
    "H": [[(0, 0), (0, 6)], [(4, 0), (4, 6)], [(0, 3), (4, 3)]],
    "I": [[(1, 0), (3, 0)], [(2, 0), (2, 6)], [(1, 6), (3, 6)]],
    "J": [[(4, 0), (4, 5), (3, 6), (1, 6), (0, 5)]],
    "K": [[(0, 0), (0, 6)], [(4, 0), (0, 4)], [(1, 3), (4, 6)]],
    "L": [[(0, 0), (0, 6), (4, 6)]],
    "M": [[(0, 6), (0, 0), (2, 3), (4, 0), (4, 6)]],
    "N": [[(0, 6), (0, 0), (4, 6), (4, 0)]],
    "O": [O],
    "P": [P],
    "Q": [O, [(2, 4), (4, 6)]],
    "R": [P, [(2, 3), (4, 6)]],
    "S": [[(4, 1), (3, 0), (1, 0), (0, 1), (0, 2), (1, 3), (3, 3), (4, 4), (4, 5), (3, 6), (1, 6), (0, 5)]],
    "T": [[(0, 0), (4, 0)], [(2, 0), (2, 6)]],
    "U": [[(0, 0), (0, 5), (1, 6), (3, 6), (4, 5), (4, 0)]],
    "V": [[(0, 0), (2, 6), (4, 0)]],
    "W": [[(0, 0), (1, 6), (2, 3), (3, 6), (4, 0)]],
    "X": [[(0, 0), (4, 6)], [(4, 0), (0, 6)]],
    "Y": [[(0, 0), (2, 3), (4, 0)], [(2, 3), (2, 6)]],
    "Z": [[(0, 0), (4, 0), (0, 6), (4, 6)]],
    "0": [O, [(4, 1), (0, 5)]],
    "1": [[(1, 1), (2, 0), (2, 6)], [(1, 6), (3, 6)]],
    "2": [[(0, 1), (1, 0), (3, 0), (4, 1), (4, 2), (0, 6), (4, 6)]],
    "3": [[(0, 0), (4, 0), (2, 2), (3, 2), (4, 3), (4, 5), (3, 6), (1, 6), (0, 5)]],
    "4": [[(3, 6), (3, 0), (0, 4), (4, 4)]],
    "5": [[(4, 0), (0, 0), (0, 3), (3, 3), (4, 4), (4, 5), (3, 6), (0, 6)]],
    "6": [[(3, 0), (1, 0), (0, 1), (0, 5), (1, 6), (3, 6), (4, 5), (4, 4), (3, 3), (0, 3)]],
    "7": [[(0, 0), (4, 0), (1, 6)]],
    "8": [[(1, 3), (0, 2), (0, 1), (1, 0), (3, 0), (4, 1), (4, 2), (3, 3), (1, 3), (0, 4), (0, 5), (1, 6), (3, 6), (4, 5), (4, 4), (3, 3)]],
    "9": [[(4, 3), (1, 3), (0, 2), (0, 1), (1, 0), (3, 0), (4, 1), (4, 5), (3, 6), (1, 6)]],
    "+": [[(0, 3), (4, 3)], [(2, 1), (2, 5)]],
    "-": [[(0, 3), (4, 3)]],
    # Symbols, named in braces inside a label: "{up}".
    "up": [[(2, 6), (2, 0)], [(0, 2), (2, 0), (4, 2)]],
    "down": [[(2, 0), (2, 6)], [(0, 4), (2, 6), (4, 4)]],
    "left": [[(4, 3), (0, 3)], [(2, 1), (0, 3), (2, 5)]],
    "right": [[(0, 3), (4, 3)], [(2, 1), (4, 3), (2, 5)]],
    "enter": [[(4, 0), (4, 4), (0, 4)], [(1.5, 2.5), (0, 4), (1.5, 5.5)]],
    "shift": [[(2, 0), (4, 3), (3, 3), (3, 6), (1, 6), (1, 3), (0, 3), (2, 0)]],
    "backspace": [[(4, 3), (0, 3)], [(2, 1), (0, 3), (2, 5)], [(4, 1), (4, 5)]],
    "tab": [[(0, 3), (3.4, 3)], [(1.6, 1.2), (3.4, 3), (1.6, 4.8)], [(4, 0.5), (4, 5.5)]],
    "space": [[(0, 3.5), (0, 5.5), (4, 5.5), (4, 3.5)]],
}


def tokens(label):
    out, i = [], 0
    while i < len(label):
        if label[i] == "{":
            j = label.index("}", i)
            out.append(label[i + 1:j])
            i = j + 1
        else:
            out.append(label[i].upper())
            i += 1
    return out


def text(label, cx, cy, h, t):
    """`label` centred on (cx, cy), cap height `h`, stroke `t` thick."""
    toks = tokens(label)
    s = h / 6
    gap = 1.4
    width = (len(toks) * 4 + (len(toks) - 1) * gap) * s
    x0, y0 = cx - width / 2, cy - h / 2
    parts = []
    for k, tok in enumerate(toks):
        ox = x0 + k * (4 + gap) * s
        for line in GLYPHS[tok]:
            parts.append(polyline([(ox + px * s, y0 + py * s) for px, py in line], t / 2))
    return union(*parts)


# --------------------------------------------------------------------------
# Palette: muted, close to the game's dark UI.

BODY = (0x26, 0x25, 0x2B, 255)
EDGE = (0x9A, 0x96, 0x8C, 255)
INK = (0xEE, 0xEA, 0xDE, 255)
DIM = (0x60, 0x5E, 0x5A, 255)
CAP = (0x3C, 0x3A, 0x40, 255)
CAP_LIP = (0x1A, 0x19, 0x1E, 255)

PS = {"cross": (0x86, 0xA8, 0xE7, 255), "circle": (0xE5, 0x6B, 0x6B, 255),
      "square": (0xD9, 0x8E, 0xC6, 255), "triangle": (0x5F, 0xC9, 0xA4, 255)}
XB = {"A": (0x7C, 0xC1, 0x4E, 255), "B": (0xE0, 0x55, 0x4E, 255),
      "X": (0x4C, 0x8F, 0xE0, 255), "Y": (0xE6, 0xBF, 0x3C, 255)}


class Icon:
    def __init__(self, w, h, layers, short=None):
        self.w, self.h, self.layers = w, h, layers  # layers: [(sdf, rgba)], bottom first
        # Optional 16x12 variant, for slots of that size (the game's L1/R1/L2/R2
        # caps) when this icon stands in for one -- keyboard keys bound to them.
        self.short = short


def face(symbol_layers):
    base = sd_circle(8, 8, 7.0)
    return Icon(16, 16, [(base, BODY), (ring(base, 1.0), EDGE)] + symbol_layers)


def face_ps(kind):
    c, t = PS[kind], 1.3
    if kind == "cross":
        f = union(sd_segment(5.4, 5.4, 10.6, 10.6, t / 2), sd_segment(10.6, 5.4, 5.4, 10.6, t / 2))
    elif kind == "circle":
        f = ring(sd_circle(8, 8, 3.0), t)
    elif kind == "square":
        f = ring(sd_box(8, 8, 2.7, 2.7), t)
    else:
        f = ring(sd_polygon([(8, 4.6), (11.3, 10.3), (4.7, 10.3)]), t)
    return face([(f, c)])


def face_letter(letter, colour):
    return face([(text(letter, 8, 8, 7.0, 1.5), colour)])


def face_dots(which):
    """Generic pad: four dots in a diamond, the button's own one filled."""
    pos = {"bottom": (8, 11.2), "right": (11.2, 8), "left": (4.8, 8), "top": (8, 4.8)}
    layers = []
    for name, (x, y) in pos.items():
        dot = sd_circle(x, y, 1.6)
        layers.append((dot, INK) if name == which else (ring(dot, 0.9), DIM))
    return face(layers)


def shoulder(label, trigger):
    r = 5.0 if trigger else 2.5
    base = sd_box(8, 6, 7.5, 5.5, r)
    return Icon(16, 12, [(base, BODY), (ring(base, 1.0), EDGE), (text(label, 8, 6.2, 5.6, 1.3), INK)])


def stick(label):
    outer = sd_circle(8, 8, 7.0)
    inner = sd_circle(8, 8, 5.6)
    return Icon(16, 16, [(outer, BODY), (ring(outer, 1.0), EDGE), (inner, CAP),
                         (text(label, 8, 8, 5.4, 1.25), INK)])


def pill_base():
    base = sd_box(8, 6, 7.5, 4.5, 4.5)
    return [(base, BODY), (ring(base, 1.0), EDGE)]


def pill(symbol, colour=INK):
    return Icon(16, 12, pill_base() + [(symbol, colour)])


def lines3(t=1.0):
    # On pixel rows (centres at .5) with a clear row between, so the native
    # 16x12 icon stays three lines instead of a grey block.
    return union(*(sd_box(8, y, 2.5, t / 2) for y in (3.5, 5.5, 7.5)))


def view_glyph():
    back = ring(sd_box(7.0, 5.2, 2.4, 1.8, 0.4), 0.9)
    front = sd_box(9.0, 6.9, 2.4, 1.8, 0.4)
    return [(back, INK), (front, BODY), (ring(front, 0.9), INK)]


def create_glyph():
    """Three separate rays, a spark (PS5 Create / PS4 Share stand-in)."""
    return union(sd_segment(8, 7.4, 8, 3.2, 0.55), sd_segment(6.6, 8.0, 4.6, 5.4, 0.55),
                 sd_segment(9.4, 8.0, 11.4, 5.4, 0.55))


def dpad(arm):
    v = sd_box(8, 8, 2.6, 7.0, 1.0)
    h = sd_box(8, 8, 7.0, 2.6, 1.0)
    cross = union(v, h)
    arms = {"up": sd_box(8, 3.4, 2.6, 2.4, 1.0), "down": sd_box(8, 12.6, 2.6, 2.4, 1.0),
            "left": sd_box(3.4, 8, 2.4, 2.6, 1.0), "right": sd_box(12.6, 8, 2.4, 2.6, 1.0)}
    return Icon(16, 16, [(cross, BODY), (ring(cross, 1.0), EDGE), (arms[arm], INK)])


def keycap(label, h=7.0, t=1.4):
    base = sd_box(8, 8, 7.2, 7.2, 2.2)
    top = sd_box(8, 7.2, 6.0, 5.8, 1.6)
    sbase = sd_box(8, 6, 7.2, 5.4, 2.0)
    stop = sd_box(8, 5.4, 6.0, 4.2, 1.4)
    short = Icon(16, 12, [(sbase, CAP_LIP), (stop, CAP), (ring(sbase, 0.9), EDGE),
                          (text(label, 8, 5.6, h * 0.95, t * 0.8), INK)])
    return Icon(16, 16, [(base, CAP_LIP), (top, CAP), (ring(base, 0.9), EDGE),
                         (text(label, 8, 7.2, h, t), INK)], short)


def pad_common(family_icons):
    for arm in ("up", "down", "left", "right"):
        family_icons["dpad_" + arm] = dpad(arm)
    return family_icons


def families():
    fam = {}
    fam["playstation"] = pad_common({
        "face_bottom": face_ps("cross"), "face_right": face_ps("circle"),
        "face_left": face_ps("square"), "face_top": face_ps("triangle"),
        "l1": shoulder("L1", False), "r1": shoulder("R1", False),
        "l2": shoulder("L2", True), "r2": shoulder("R2", True),
        "l3": stick("L3"), "r3": stick("R3"),
        "start": pill(lines3()), "select": pill(create_glyph()),
        "start_ps3": pill(sd_polygon([(6.3, 3.3), (10.8, 6), (6.3, 8.7)])),
        "select_ps3": pill(sd_box(8, 6, 2.6, 1.6, 0.3)),
    })
    fam["xbox"] = pad_common({
        "face_bottom": face_letter("A", XB["A"]), "face_right": face_letter("B", XB["B"]),
        "face_left": face_letter("X", XB["X"]), "face_top": face_letter("Y", XB["Y"]),
        "l1": shoulder("LB", False), "r1": shoulder("RB", False),
        "l2": shoulder("LT", True), "r2": shoulder("RT", True),
        "l3": stick("LS"), "r3": stick("RS"),
        "start": pill(lines3()), "select": Icon(16, 12, pill_base() + view_glyph()),
    })
    # Nintendo layout by position: B bottom, A right, Y left, X top.
    fam["nintendo"] = pad_common({
        "face_bottom": face_letter("B", INK), "face_right": face_letter("A", INK),
        "face_left": face_letter("Y", INK), "face_top": face_letter("X", INK),
        "l1": shoulder("L", False), "r1": shoulder("R", False),
        "l2": shoulder("ZL", True), "r2": shoulder("ZR", True),
        "l3": stick("L"), "r3": stick("R"),
        "start": pill(text("+", 8, 6, 5.0, 1.3)), "select": pill(text("-", 8, 6, 5.0, 1.3)),
    })
    fam["generic"] = pad_common({
        "face_bottom": face_dots("bottom"), "face_right": face_dots("right"),
        "face_left": face_dots("left"), "face_top": face_dots("top"),
        "l1": shoulder("L1", False), "r1": shoulder("R1", False),
        "l2": shoulder("L2", True), "r2": shoulder("R2", True),
        "l3": stick("L3"), "r3": stick("R3"),
        "start": pill(lines3()), "select": pill(sd_box(8, 6, 2.6, 1.6, 0.3)),
    })
    keys = {}
    for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789":
        keys["key_" + c.lower()] = keycap(c)
    for sym in ("up", "down", "left", "right", "enter", "shift", "backspace", "tab", "space"):
        keys["key_" + sym] = keycap("{" + sym + "}")
    keys["key_esc"] = keycap("ESC", 3.6, 0.95)
    fam["keyboard"] = keys
    return fam


# --------------------------------------------------------------------------
# Rendering and PNG output.


def render(icon, out_w, out_h):
    """RGBA rows for `icon` scaled uniformly into out_w x out_h, centred."""
    s = min(out_w / icon.w, out_h / icon.h)
    ox = (out_w - icon.w * s) / 2
    oy = (out_h - icon.h * s) / 2
    px = []
    for j in range(out_h):
        row = []
        for i in range(out_w):
            x = (i + 0.5 - ox) / s
            y = (j + 0.5 - oy) / s
            r = g = b = a = 0.0  # premultiplied
            for f, (cr, cg, cb, ca) in icon.layers:
                cov = max(0.0, min(1.0, 0.5 - f(x, y) * s)) * ca / 255
                if cov:
                    r = cr * cov + r * (1 - cov)
                    g = cg * cov + g * (1 - cov)
                    b = cb * cov + b * (1 - cov)
                    a = cov + a * (1 - cov)
            if a > 0:
                row.append((round(r / a), round(g / a), round(b / a), round(a * 255)))
            else:
                row.append((0, 0, 0, 0))
        px.append(row)
    return px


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


def build(fam_name, icons, scale):
    rects, (w, h) = layout(icons)
    sheet = [[(0, 0, 0, 0)] * (w * scale) for _ in range(h * scale)]
    for n, ic in icons.items():
        x, y, iw, ih = rects[n]["native"]
        blit(sheet, render(ic, iw * scale, ih * scale), x * scale, y * scale)
        x, y, iw, ih = rects[n]["inline"]
        blit(sheet, render(ic, iw * scale, ih * scale), x * scale, y * scale)
        if "short" in rects[n]:
            x, y, iw, ih = rects[n]["short"]
            blit(sheet, render(ic.short, iw * scale, ih * scale), x * scale, y * scale)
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
                'author = "Itinerant-Tale project (generated by tools/make_button_icons.py)"',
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
        sheet, rects = build(fam, icons, 1)
        write_png(OUT / f"{fam}.png", sheet, level=0)  # the runtime reads this one
        hi, _ = build(fam, icons, HIRES)
        write_png(OUT / f"{fam}@{HIRES}x.png", hi)
        previews.append(hi)
        files += [(f"icons/{fam}.png", f"Button-prompt icons, {fam} family, native 16 px and 12x9 inline"),
                  (f"icons/{fam}@{HIRES}x.png", f"Button-prompt icons, {fam} family, {HIRES}x")]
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
                sheet.append([(40, 40, 44, 255) if a == 0 else (r, g, b, 255)
                              for r, g, b, a in row] + [(40, 40, 44, 255)] * (w - len(row)))
            sheet += [[(90, 90, 96, 255)] * w for _ in range(4)]
        write_png(args.preview, sheet)
    return 0


if __name__ == "__main__":
    sys.exit(main())
