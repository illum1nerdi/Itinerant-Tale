#!/usr/bin/env python3
"""Dump the textures on the user's Vagrant Story disc to PNG (and raw TIM).

    python -I tools/dump_textures.py "ISO/Vagrant Story (USA).cue"
    python -I tools/dump_textures.py DISC.bin --out game_assets/texture_disc_dump --files ZONE009.ZND
    python -I tools/dump_textures.py DISC.bin --verify 20      # round-trip check only

Reads the disc image with tools/extract_disc.py's reader (any format the
runtime reads), finds every TIM image in the chosen files and writes, to an
ignored folder (default game_assets/texture_disc_dump/; never commit it):

  <key>.tim   the TIM exactly as it is on the disc (TIMs only)
  <key>.png   its picture (below)
  index.tsv   disc file, byte offset, key, VRAM rect, depth, what it is

Formats (docs/notes/texture-replacement.md):
- TIM (/BG/*.TIM, DBGFNT.TIM, and TIMs inside other files): a standard PSX
  TIM, 4/8/15-bit, with or without a CLUT. With a CLUT, one PNG per palette
  in it, named <tex>_<clut>; without, one PNG named <tex>.
- ZND (MAP/ZONEnnn.ZND, a zone's textures): its TIM section is a list of
  length-prefixed 15-bit TIMs, each one VRAM upload (texture pages and CLUT
  rows). A texture page holds 4-bit texels whose CLUT is chosen per polygon
  by the room's MPD, so it is written as a grey index picture
  (index * 17), named <tex> for 4-bit sampling.

- Rooms (each ZND's MPD files, MAP/MAPnnn.MPD): every (texture page,
  CLUT) pair the room's polygons use, as the ZND page decoded through the
  CLUT row the ZND uploads there: exact <tex>_<clut> keys (--no-rooms skips).
- WEP (OBJ/*.WEP, weapons), SHP (OBJ/*.SHP, characters) and ZUD (MAP/*.ZUD:
  an enemy's SHP and its weapon and shield WEPs): the model's one texture
  upload (8-bit for weapons; 4- or 8-bit for characters), drawn through the
  file's first palette and named <tex> (any CLUT: the game builds the CLUT
  row at run time). Weapons have 7 material palettes; the picture uses the
  first.

The names are the runtime's texture keys (runtime/gpu/texture_replace.h:
the hash of the uploaded words, the colour mode and the CLUT words), so a
dumped <tex>.png, edited and scaled up 1x-8x, works in a texture pack as the
replacement for that texture under any CLUT, provided the game uploads the
TIM in one piece (as it does ZND textures).

Round trip: every TIM, and every model's texture section (header, palettes,
texels), is parsed and re-encoded and must be byte-identical to the disc;
every picture written must decode back to the texels it was made from
(`--verify N` checks N items and writes nothing). Needs numpy.
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
import tempfile
import shutil
import zlib

try:
    import numpy as np
except ImportError:  # pragma: no cover
    sys.exit("dump_textures.py needs numpy: python -m pip install numpy")

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import extract_disc  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
M64 = (1 << 64) - 1

# --- the runtime's hash (texture_replace.cpp), bit for bit ---------------------


def mix64(h: int) -> int:
    h ^= h >> 33
    h = (h * 0xFF51AFD7ED558CCD) & M64
    h ^= h >> 33
    h = (h * 0xC4CEB9FE1A85EC53) & M64
    h ^= h >> 33
    return h


def hash_words(words, seed: int) -> int:
    n = len(words)
    h = mix64((seed ^ 0x9E3779B97F4A7C15 ^ n) & M64)
    i = 0
    while i + 4 <= n:
        w = words[i] | words[i + 1] << 16 | words[i + 2] << 32 | words[i + 3] << 48
        h = ((h ^ mix64((w + i) & M64)) * 0x100000001B3) & M64
        i += 4
    while i < n:
        h = ((h ^ ((words[i] + 0x10000 * i) & M64)) * 0x100000001B3) & M64
        i += 1
    return mix64(h)


def source_hash(words, w: int, h: int) -> int:
    """Tracker::add: the size, then each row."""
    hv = hash_words([], (w << 32 | h) & M64)
    for y in range(h):
        hv = hash_words(words[y * w:(y + 1) * w], hv)
    return hv


def tex_key(src_hash: int, depth: int) -> int:
    return mix64((src_hash + 0x51ED270B27 * (depth + 1)) & M64)


def clut_key(words) -> int:
    return hash_words(list(words), 0) & 0xFFFFFFFF


# --- TIM ---------------------------------------------------------------------------


class Tim:
    """A TIM: flags, optional CLUT block and image block (rect + words)."""

    def __init__(self, flags, clut, image):
        self.flags = flags
        self.clut = clut    # None or (x, y, w, h, [words])
        self.image = image  # (x, y, w, h, [words])

    @property
    def depth(self) -> int:
        return self.flags & 3  # 0: 4-bit, 1: 8-bit, 2: 15-bit, 3: 24-bit


def parse_tim(d: bytes, off: int = 0):
    """The TIM at d[off:], and its byte length; None if it is not a valid one."""
    if off + 8 > len(d) or d[off:off + 4] != b"\x10\0\0\0":
        return None
    flags = struct.unpack_from("<I", d, off + 4)[0]
    if flags & ~0xB or (flags & 3) == 3:
        return None
    p = off + 8

    def block():
        nonlocal p
        if p + 12 > len(d):
            return None
        ln, x, y, w, h = struct.unpack_from("<I4H", d, p)
        if w == 0 or h == 0 or x >= 1024 or y >= 512 or ln != 12 + w * h * 2 or p + ln > len(d):
            return None
        words = list(struct.unpack_from(f"<{w * h}H", d, p + 12))
        p += ln
        return (x, y, w, h, words)

    clut = None
    if flags & 8:
        clut = block()
        if clut is None:
            return None
    image = block()
    if image is None:
        return None
    return Tim(flags, clut, image), p - off


def encode_tim(t: Tim) -> bytes:
    out = bytearray(b"\x10\0\0\0" + struct.pack("<I", t.flags))
    for blk in ([t.clut] if t.flags & 8 else []) + [t.image]:
        x, y, w, h, words = blk
        out += struct.pack("<I4H", 12 + w * h * 2, x, y, w, h)
        out += struct.pack(f"<{len(words)}H", *words)
    return bytes(out)


def find_tims(d: bytes):
    """Every valid TIM in a file, word-aligned, not overlapping: (offset, Tim, len)."""
    out = []
    i = 0
    while i + 8 <= len(d):
        if d[i] == 0x10 and d[i + 1:i + 4] == b"\0\0\0":
            r = parse_tim(d, i)
            if r:
                out.append((i, r[0], r[1]))
                i += (r[1] + 3) & ~3
                continue
        i += 4
    return out


# --- pictures ------------------------------------------------------------------------


def x5(c: int) -> int:
    return (c << 3) | (c >> 2)


def rgba_of(word: int):
    """The runtime dump's alpha rule: 0x0000 transparent, STP 128, else 255."""
    a = 0 if word == 0 else (128 if word & 0x8000 else 255)
    return (x5(word & 31), x5((word >> 5) & 31), x5((word >> 10) & 31), a)


def word_of(r, g, b, a) -> int:
    if a == 0:
        return 0
    return (r >> 3) | (g >> 3) << 5 | (b >> 3) << 10 | (0x8000 if a < 192 else 0)


def texels(t: Tim, depth: int):
    """The image's texel indices (4/8-bit) or words (15-bit), row-major, and width."""
    x, y, w, h, words = t.image
    if depth == 0:
        return [(words[r * w + c // 4] >> ((c & 3) * 4)) & 15 for r in range(h) for c in range(w * 4)], w * 4
    if depth == 1:
        return [(words[r * w + c // 2] >> ((c & 1) * 8)) & 255 for r in range(h) for c in range(w * 2)], w * 2
    return list(words), w


def png(w: int, h: int, rgba: bytes) -> bytes:
    raw = b"".join(b"\0" + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def unpng(data: bytes):
    """Decodes the PNGs png() writes (8-bit RGBA, filter 0): (w, h, rgba)."""
    p, idat, w, h = 8, b"", 0, 0
    while p < len(data):
        ln = struct.unpack_from(">I", data, p)[0]
        tag = data[p + 4:p + 8]
        if tag == b"IHDR":
            w, h = struct.unpack_from(">II", data, p + 8)
        elif tag == b"IDAT":
            idat += data[p + 8:p + 8 + ln]
        p += 12 + ln
    raw = zlib.decompress(idat)
    rows = [raw[y * (w * 4 + 1) + 1:(y + 1) * (w * 4 + 1)] for y in range(h)]
    return w, h, b"".join(rows)


def pictures(t: Tim, from_znd: bool):
    """(name, w, h, rgba bytes, decoder) for each picture of a TIM. The
    decoder turns the PNG's pixels back into the texels it was made from."""
    out = []
    x, y, w, h, words = t.image

    def grey(depth):
        # Indices without their CLUT (a ZND page is 4-bit; a CLUT-less TIM).
        idx, tw = texels(t, depth)
        step = 17 if depth == 0 else 1
        key = f"{tex_key(source_hash(words, w, h), depth):016x}"
        rgba = bytes(v for i in idx for v in (i * step, i * step, i * step, 255))
        out.append((key, tw, h, rgba,
                    lambda px, n=len(idx): [px[i * 4] // step for i in range(n)], idx))
        return out

    if from_znd and t.depth == 2:
        return grey(0)
    if t.depth == 2:
        key = f"{tex_key(source_hash(words, w, h), 2):016x}_{0:08x}"
        rgba = bytes(v for wd in words for v in rgba_of(wd))
        out.append((key, w, h, rgba, lambda px, n=len(words): [word_of(*px[i * 4:i * 4 + 4])
                                                             for i in range(n)], list(words)))
        return out
    if not t.clut:
        return grey(t.depth)
    idx, tw = texels(t, t.depth)
    key_t = tex_key(source_hash(words, w, h), t.depth)
    n_pal = 16 if t.depth == 0 else 256
    cw = t.clut[4]
    for k in range(len(cw) // n_pal):
        pal = cw[k * n_pal:(k + 1) * n_pal]
        name = f"{key_t:016x}_{clut_key(pal):08x}"
        rgba = bytes(v for i in idx for v in rgba_of(pal[i]))
        # Back: each pixel's colour to its palette word, then the texel the
        # word came from (first index with that word).
        first = {}
        for i, pw in enumerate(pal):
            first.setdefault(pw, i)
        out.append((name, tw, h, rgba,
                    lambda px, n=len(idx), f=first: [f.get(word_of(*px[i * 4:i * 4 + 4]), -1)
                                                     for i in range(n)],
                    [first[pal[i]] for i in idx]))
    return out


# --- WEP, SHP, ZUD and MPD (models and rooms) ---------------------------------------
#
# Layouts restated from rood-reverse (CC0): BATTLE.PRG's weapon and SHP
# loaders (30DB0.c) upload each model's texture with one LoadImage, and
# ZndHeader / MpdHeader / ZudHeader (146C.c) give the zone and room files'
# sections. The room geometry's polygon records were measured on the disc
# (every MPD's geometry section parses to its exact length).


def u32(d: bytes, p: int) -> int:
    return struct.unpack_from("<I", d, p)[0]


def le_words(b: bytes):
    return list(struct.unpack_from(f"<{len(b) // 2}H", b))


class Upload:
    """One texture the game uploads with one LoadImage: `w` x `h` VRAM words
    (`words`), sampled at `depth` (0: 4-bit, 1: 8-bit), and the palettes it
    is drawn with (lists of 16-bit colours; the first is used for the
    picture). `raw` re-encodes the file's bytes (round trip)."""

    def __init__(self, what, w, h, words, depth, palettes, raw, span):
        self.what, self.w, self.h, self.words, self.depth = what, w, h, words, depth
        self.palettes, self.raw, self.span = palettes, raw, span

    @property
    def tex(self) -> int:
        return tex_key(source_hash(self.words, self.w, self.h), self.depth)


def wep_upload(d: bytes, base: int = 0, what: str = "weapon"):
    """A WEP model's texture: after the model, `size u32, 1, w/2, h/2,
    colours (48 or 96)`, a shared palette part (16 or 32 colours), 7
    material palettes (32 or 64 colours) and the 8-bit texels. The game
    uploads them as (w/2 words) x 32 rows."""
    if d[base:base + 4] != b"H01\0" or base + 16 > len(d):
        return None
    p = base + 16 + u32(d, base + 12)
    if p + 8 > len(d):
        return None
    tw, th, fmt = d[p + 5] * 2, d[p + 6] * 2, d[p + 7]
    if fmt not in (48, 96) or tw == 0 or th != 32:
        return None
    common, per = (16, 32) if fmt == 48 else (32, 64)
    q = p + 8
    shared = le_words(d[q:q + common * 2])
    q += common * 2
    pals = []
    for _ in range(7):
        pals.append(shared + le_words(d[q:q + per * 2]))
        q += per * 2
    n = tw * 32
    if q + n > len(d):
        return None
    words = le_words(d[q:q + n])
    raw = d[p:p + 8] + struct.pack(f"<{common}H", *shared) + b"".join(
        struct.pack(f"<{per}H", *pl[common:]) for pl in pals) + struct.pack(f"<{len(words)}H", *words)
    return Upload(what, tw // 2, 32, words, 1, pals, raw, (p, q + n))


def shp_upload(d: bytes, base: int = 0, what: str = "character"):
    """An SHP model's texture: after the header (0xF4 bytes), the model, an
    animation block and `size u32`: 4 = shares another model's texture;
    else `flags, w/2, h/2, CLUT words/2`, the CLUTs and the texels, uploaded
    as (w/2 words) x h rows, 8-bit if flags bit 0 else 4-bit."""
    if d[base:base + 4] != b"H01\0" or base + 0xF8 > len(d):
        return None
    q = base + 0xF8 + u32(d, base + 0xF4)
    if q + 8 > len(d):
        return None
    q2 = q + 8 + u32(d, q + 4)
    if q2 + 8 > len(d) or u32(d, q2) == 4:
        return None
    r = q2 + 4
    flags, w, h, nc = d[r], d[r + 1] * 2, d[r + 2] * 2, d[r + 3]
    if w == 0 or h == 0:
        return None
    clut = le_words(d[r + 4:r + 4 + nc * 4])
    s = r + 4 + nc * 4
    if s + w * h > len(d):
        return None
    words = le_words(d[s:s + w * h])
    depth = 1 if flags & 1 else 0
    n_pal = 256 if depth else 16
    pals = [clut[i:i + n_pal] for i in range(0, max(len(clut) - n_pal + 1, 1), n_pal)]
    raw = d[r:r + 4] + struct.pack(f"<{len(clut)}H", *clut) + struct.pack(f"<{len(words)}H", *words)
    return Upload(what, w // 2, h, words, depth, pals, raw, (r, s + w * h))


def zud_uploads(d: bytes, name: str):
    """A ZUD bundles an enemy's SHP and its weapon and shield WEPs:
    ZudHeader = {?, ?, model, size, blade, size, shield, size, ...}."""
    out = []
    if len(d) < 32:
        return out
    for k, kind in ((2, "character"), (4, "weapon"), (6, "shield")):
        off = u32(d, k * 4)
        if off and off + 16 <= len(d):
            up = (shp_upload if kind == "character" else wep_upload)(d, off, f"{kind} in {name}")
            if up:
                out.append(up)
    return out


def mpd_faces(d: bytes):
    """The textured polygons of an MPD room: {(tpage, clut): [uLo, uHi, vLo, vHi]}.
    MpdHeader: the room section (offset, length) first; the room section
    starts with 24 section lengths (the geometry's first); the geometry is
    `groups u32`, a 64-byte header per group, then per group `triangles u32,
    quads u32` and its polygons (32 bytes, quads 40): position, colours and
    UVs with the CLUT word at +26 and the texture page at +30."""
    out = {}
    if len(d) < 48:
        return out
    ro, rl = u32(d, 0), u32(d, 4)
    if ro + 100 > len(d) or rl < 100:
        return out
    g = ro + 96
    geo_end = g + u32(d, ro)
    ng = u32(d, g)
    p = g + 4 + 64 * ng
    for _ in range(ng):
        if p + 8 > geo_end:
            return {}
        nt, nq = struct.unpack_from("<2I", d, p)
        p += 8
        for k in range(nt + nq):
            quad = k >= nt
            if p + (40 if quad else 32) > geo_end or (d[p + 15] & 0xF4) != 0x34:
                return {}  # not the layout we know
            us = [d[p + 19], d[p + 24], d[p + 28]] + ([d[p + 35]] if quad else [])
            vs = [d[p + 23], d[p + 25], d[p + 29]] + ([d[p + 39]] if quad else [])
            clut, tpage = struct.unpack_from("<H", d, p + 26)[0], struct.unpack_from("<H", d, p + 30)[0]
            box = out.setdefault((tpage, clut), [255, 0, 255, 0])
            box[0], box[1] = min(box[0], *us), max(box[1], *us)
            box[2], box[3] = min(box[2], *vs), max(box[3], *vs)
            p += 40 if quad else 32
    return out if p == geo_end else {}


def indices(words, w: int, h: int, depth: int):
    """The texel indices of `w` x `h` VRAM words at 4/8 bits, as an (h, W) array."""
    a = np.array(words, dtype=np.uint16).reshape(h, w)
    if depth == 0:
        return np.stack([(a >> s) & 15 for s in (0, 4, 8, 12)], axis=2).reshape(h, w * 4)
    return np.stack([a & 255, a >> 8], axis=2).reshape(h, w * 2)


def rgba_np(words16):
    """The runtime dump's RGBA for an array of 16-bit texel words."""
    t = words16.astype(np.uint32)
    x5n = lambda c: ((c << 3) | (c >> 2)).astype(np.uint8)  # noqa: E731
    a = np.where(t == 0, 0, np.where(t & 0x8000, 128, 255)).astype(np.uint8)
    return np.stack([x5n(t & 31), x5n((t >> 5) & 31), x5n((t >> 10) & 31), a], axis=-1)


def indexed_picture(name, idx, pal):
    """(name, w, h, rgba, back, expect) for indices through a palette;
    indices past the palette's end are transparent. `back` maps the PNG's
    pixels to the first palette index with that colour."""
    pal = list(pal) + [0] * (int(idx.max()) + 1 - len(pal)) if idx.size else list(pal)
    pa = np.array(pal, dtype=np.uint16)
    rgba = rgba_np(pa[idx])
    h, w = idx.shape
    first = {}
    for i, pw in enumerate(pal):
        first.setdefault(pw, i)
    lut = np.array([first[p] for p in pal], dtype=np.int32)
    expect = lut[idx]

    def back(px, h=h, w=w, first=first):
        a = np.frombuffer(px, dtype=np.uint8).reshape(h * w, 4).astype(np.int64)
        word = np.where(a[:, 3] == 0, 0, (a[:, 0] >> 3) | (a[:, 1] >> 3) << 5 | (a[:, 2] >> 3) << 10
                        | np.where(a[:, 3] < 192, 0x8000, 0))
        m = {k: v for k, v in first.items()}
        return np.array([m.get(int(x), -1) for x in word], dtype=np.int32).reshape(h, w)

    return (name, w, h, rgba.tobytes(), back, expect)


def upload_pictures(up: Upload):
    """A model texture: one picture through its first palette, named <tex>
    (any CLUT: the game builds the CLUT row at run time, and an 8-bit CLUT
    key covers 256 words of which the file holds 48-96)."""
    idx = indices(up.words, up.w, up.h, up.depth)
    return [indexed_picture(f"{up.tex:016x}", idx, up.palettes[0] if up.palettes else [])]


class Vram:
    """The rects a zone's ZND uploads, to find what a room's polygon samples."""

    def __init__(self, tims):
        self.rects = [t.image for t in tims]

    def holding(self, x0, y0, x1, y1):
        for r in reversed(self.rects):
            x, y, w, h, _ = r
            if x <= x0 and y <= y0 and x + w > x1 and y + h > y1:
                return r
        return None


def room_pictures(vram: Vram, faces):
    """Exact <tex>_<clut> pictures for a room's (texture page, CLUT) pairs:
    the ZND page holding the polygons' UVs, decoded through the CLUT row the
    ZND uploads where the polygon's CLUT word points."""
    out = []
    for (tpage, clut), (u0, u1, v0, v1) in sorted(faces.items()):
        depth = (tpage >> 7) & 3
        if depth > 1:
            continue
        ppw = 4 if depth == 0 else 2
        tx, ty = (tpage & 15) * 64, ((tpage >> 4) & 1) * 256
        page = vram.holding(tx + u0 // ppw, ty + v0, tx + u1 // ppw, ty + v1)
        n_pal = 16 if depth == 0 else 256
        cx, cy = (clut & 63) * 16, (clut >> 6) & 511
        crect = vram.holding(cx, cy, cx + n_pal - 1, cy)
        if not page or not crect:
            continue
        x, y, w, h, words = page
        rx, ry, rw, _, cwords = crect
        pal = cwords[(cy - ry) * rw + (cx - rx):(cy - ry) * rw + (cx - rx) + n_pal]
        name = f"{tex_key(source_hash(words, w, h), depth):016x}_{clut_key(pal):08x}"
        out.append((name, (x, y, w, h), depth, indexed_picture(name, indices(words, w, h, depth), pal)))
    return out


# Names known from rood-reverse and our own notes (docs/notes/warp.md): the
# runtime dump of Ashley (first fight, Wine Cellar) has the key of 00.SHP;
# zone numbers are ZONEnnn.ZND.
ZONES = {9: "Wine Cellar", 40: "Snowfly Forest"}
MODELS = {0: "Ashley Riot"}


def describe(path: str) -> str:
    """What a disc file holds, for index.tsv's `what` column."""
    base = path.rsplit("/", 1)[-1].upper()
    stem, _, ext = base.partition(".")
    num = int(stem, 16) if ext in ("WEP", "SHP") and all(c in "0123456789ABCDEF" for c in stem) \
        else int("".join(c for c in stem if c.isdigit()) or -1)
    if ext == "WEP":
        return f"weapon model {base} (WEP id {num})"
    if ext == "SHP":
        name = MODELS.get(num)
        return f"character model {base}" + (f": {name}" if name else "")
    if ext == "ZUD":
        return f"enemy bundle {base} (zone {int(stem[1:4]) if stem[1:4].isdigit() else '?'}: model, weapon, shield)"
    if ext == "ZND":
        name = ZONES.get(num)
        return f"zone {num} {base}" + (f": {name}" if name else "")
    if ext == "MPD":
        return f"room {base}"
    return base


# --- main -------------------------------------------------------------------------------

KINDS = (".TIM", ".ZND", ".WEP", ".SHP", ".ZUD")


def wanted(path: str, names) -> bool:
    up = path.upper()
    if names:
        return any(up.endswith(n.upper()) for n in names)
    return up.endswith(KINDS)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", help="the disc image (any format the runtime reads)")
    ap.add_argument("--out", default=os.path.join(REPO, "game_assets", "texture_disc_dump"))
    ap.add_argument("--files", default="", help="comma list of disc file name endings "
                    "(default: every .TIM, .ZND, .WEP, .SHP and .ZUD); e.g. ZONE009.ZND,01.WEP")
    ap.add_argument("--no-rooms", action="store_true",
                    help="skip the rooms (each ZND's MPDs: exact <tex>_<clut> pictures)")
    ap.add_argument("--verify", type=int, default=0, metavar="N",
                    help="only round-trip N items (spread over the files) and report")
    args = ap.parse_args(argv)

    names = [n for n in args.files.split(",") if n]
    items = []  # (path, offset, kind, payload)
    tmp = tempfile.mkdtemp(prefix="dump_textures_")
    try:
        image = extract_disc.raw_bin(args.image, tmp)
        with open(image, "rb") as f:
            listing = extract_disc.list_files(f)
            by_lba = {lba: (p, size) for p, lba, size in listing}

            def read(lba, size):
                return extract_disc.read_user(f, lba, (size + 2047) // 2048)[:size]

            files = [x for x in listing if wanted(x[0], names)]
            for path, lba, size in files:
                data = read(lba, size)
                up = path.upper()
                if up.endswith(".WEP") or up.endswith(".SHP"):
                    mk = wep_upload if up.endswith(".WEP") else shp_upload
                    u = mk(data, 0, describe(path))
                    if u:
                        items.append((path, u.span[0], "model", (u, data)))
                    continue
                if up.endswith(".ZUD"):
                    for u in zud_uploads(data, describe(path)):
                        items.append((path, u.span[0], "model", (u, data)))
                    continue
                tims = find_tims(data)
                for off, tim, ln in tims:
                    items.append((path, off, "tim", (tim, data[off:off + ln])))
                if up.endswith(".ZND") and not args.no_rooms and len(data) >= 8:
                    vram = Vram([t for _, t, _ in tims])
                    mo, ml = u32(data, 0), u32(data, 4)
                    for k in range(ml // 8):
                        lba_m, size_m = struct.unpack_from("<2I", data, mo + 8 * k)
                        mpath = by_lba.get(lba_m, (f"LBA{lba_m}", size_m))[0]
                        faces = mpd_faces(read(lba_m, size_m))
                        for name, rect, depth, pic in room_pictures(vram, faces):
                            items.append((mpath, 0, "room",
                                          (name, rect, depth, pic, f"room {mpath} (zone {path})")))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    sample = items
    if args.verify:
        step = max(1, len(items) // args.verify)
        sample = items[::step][:args.verify]
    bad = 0
    written = set()
    rows = []
    if not args.verify:
        os.makedirs(args.out, exist_ok=True)
    counts = {"tim": 0, "model": 0, "room": 0}
    for path, off, kind, payload in sample:
        counts[kind] += 1
        if kind == "tim":
            tim, raw = payload
            from_znd = path.upper().endswith(".ZND")
            # Round trip 1: the TIM re-encodes to the disc's bytes.
            if encode_tim(tim) != raw:
                print(f"ROUND TRIP FAILED (TIM): {path} @{off:#x}")
                bad += 1
                continue
            x, y, iw, ih, _ = tim.image
            bits = "4 (grey)" if from_znd else ("4", "8", "15")[tim.depth]
            what = ("texture page" if from_znd else "image") + f" in {describe(path)}"
            pics = [(p, f"{x},{y},{iw}x{ih}", bits, what) for p in pictures(tim, from_znd)]
            keep = raw
        elif kind == "model":
            u, data = payload
            # Round trip 1: the parsed texture section re-encodes to the file's bytes.
            if u.raw != data[u.span[0]:u.span[1]]:
                print(f"ROUND TRIP FAILED (model): {path} @{off:#x}")
                bad += 1
                continue
            pics = [(p, f"?,?,{u.w}x{u.h}", ("4", "8")[u.depth], u.what) for p in upload_pictures(u)]
            keep = None
        else:
            name, (x, y, w, h), depth, pic, what = payload
            pics = [(pic, f"{x},{y},{w}x{h}", ("4", "8")[depth], what)]
            keep = None
        for (name, w, h, rgba, back, expect), vram, bits, what in pics:
            data = png(w, h, rgba)
            # Round trip 2: the PNG decodes to the texels it was made from.
            pw, ph, px = unpng(data)
            ok = (pw, ph) == (w, h)
            if ok:
                got = back(px)
                ok = bool(np.array_equal(np.asarray(got), np.asarray(expect)))
            if not ok:
                print(f"ROUND TRIP FAILED (PNG): {path} @{off:#x} {name}")
                bad += 1
                continue
            rows.append(f"{path}\t{off:#x}\t{name}\t{vram}\t{bits}\t{what}")
            if args.verify or name in written:
                continue
            written.add(name)
            with open(os.path.join(args.out, name + ".png"), "wb") as o:
                o.write(data)
            stem = name.split("_")[0]
            if keep is not None and not os.path.exists(os.path.join(args.out, stem + ".tim")):
                with open(os.path.join(args.out, stem + ".tim"), "wb") as o:
                    o.write(keep)
    if not args.verify:
        with open(os.path.join(args.out, "index.tsv"), "w", encoding="utf-8", newline="\n") as o:
            o.write("file\toffset\tkey\tvram\tbits\twhat\n" + "\n".join(rows) + "\n")
    what = "checked" if args.verify else "dumped"
    print(f"{len(files)} files: {counts['tim']} TIMs, {counts['model']} model textures, "
          f"{counts['room']} room textures {what}: {len(rows)} pictures, {len(written)} written, "
          f"{bad} round-trip failures" + ("" if args.verify else f" -> {args.out}"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
