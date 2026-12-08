#!/usr/bin/env python3
"""Dump the textures on the user's Vagrant Story disc to PNG (and raw TIM).

    python -I tools/dump_textures.py "ISO/Vagrant Story (USA).cue"
    python -I tools/dump_textures.py DISC.bin --out game_assets/texture_disc_dump --files ZONE009.ZND
    python -I tools/dump_textures.py DISC.bin --verify 20      # round-trip check only

Reads the disc image with tools/extract_disc.py's reader (any format the
runtime reads), finds every TIM image in the chosen files and writes, to an
ignored folder (default game_assets/texture_disc_dump/; never commit it):

  <key>.tim   the TIM exactly as it is on the disc
  <key>.png   its picture (below)
  index.tsv   disc file, byte offset, key, VRAM rect, depth, what was written

Formats (docs/notes/texture-replacement.md):
- TIM (/BG/*.TIM, DBGFNT.TIM, and TIMs inside other files): a standard PSX
  TIM, 4/8/15-bit, with or without a CLUT. With a CLUT, one PNG per palette
  in it, named <tex>_<clut>; without, one PNG named <tex>.
- ZND (MAP/ZONEnnn.ZND, a zone's textures): its TIM section is a list of
  length-prefixed 15-bit TIMs, each one VRAM upload (texture pages and CLUT
  rows). A texture page holds 4-bit texels whose CLUT is chosen per polygon
  by the room's MPD, so it is written as a grey index picture
  (index * 17), named <tex> for 4-bit sampling.

The names are the runtime's texture keys (runtime/gpu/texture_replace.h:
the hash of the uploaded words, the colour mode and the CLUT words), so a
dumped <tex>.png, edited and scaled up 1x-8x, works in a texture pack as the
replacement for that texture under any CLUT, provided the game uploads the
TIM in one piece (as it does ZND textures).

Round trip: every TIM is decoded and re-encoded and must be byte-identical,
and every picture written must decode back to the TIM's own words (`--verify N`
checks N TIMs and writes nothing).
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
import tempfile
import shutil
import zlib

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


# --- main -------------------------------------------------------------------------------


def wanted(path: str, names) -> bool:
    up = path.upper()
    if names:
        return any(up.endswith(n.upper()) for n in names)
    return up.endswith(".TIM") or up.endswith(".ZND")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", help="the disc image (any format the runtime reads)")
    ap.add_argument("--out", default=os.path.join(REPO, "game_assets", "texture_disc_dump"))
    ap.add_argument("--files", default="", help="comma list of disc file name endings "
                    "(default: every .TIM and .ZND); e.g. ZONE009.ZND,.GIM")
    ap.add_argument("--verify", type=int, default=0, metavar="N",
                    help="only round-trip N TIMs (spread over the files) and report")
    args = ap.parse_args(argv)

    names = [n for n in args.files.split(",") if n]
    tmp = tempfile.mkdtemp(prefix="dump_textures_")
    try:
        image = extract_disc.raw_bin(args.image, tmp)
        with open(image, "rb") as f:
            files = [x for x in extract_disc.list_files(f) if wanted(x[0], names)]
            found = []
            for path, lba, size in files:
                data = extract_disc.read_user(f, lba, (size + 2047) // 2048)[:size]
                for off, tim, ln in find_tims(data):
                    found.append((path, off, tim, data[off:off + ln]))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    sample = found
    if args.verify:
        step = max(1, len(found) // args.verify)
        sample = found[::step][:args.verify]
    bad = 0
    written = set()
    rows = []
    if not args.verify:
        os.makedirs(args.out, exist_ok=True)
    for path, off, tim, raw in sample:
        from_znd = path.upper().endswith(".ZND")
        # Round trip 1: the TIM re-encodes to the disc's bytes.
        if encode_tim(tim) != raw:
            print(f"ROUND TRIP FAILED (TIM): {path} @{off:#x}")
            bad += 1
            continue
        for name, w, h, rgba, back, expect in pictures(tim, from_znd):
            data = png(w, h, rgba)
            # Round trip 2: the PNG decodes to the texels it was made from.
            pw, ph, px = unpng(data)
            if (pw, ph) != (w, h) or back(px) != expect:
                print(f"ROUND TRIP FAILED (PNG): {path} @{off:#x} {name}")
                bad += 1
                continue
            x, y, iw, ih, _ = tim.image
            bits = "4 (grey)" if from_znd else ("4", "8", "15")[tim.depth]
            rows.append(f"{path}\t{off:#x}\t{name}\t{x},{y},{iw}x{ih}\t{bits}")
            if args.verify or name in written:
                continue
            written.add(name)
            with open(os.path.join(args.out, name + ".png"), "wb") as o:
                o.write(data)
            stem = name.split("_")[0]
            if not os.path.exists(os.path.join(args.out, stem + ".tim")):
                with open(os.path.join(args.out, stem + ".tim"), "wb") as o:
                    o.write(raw)
    if not args.verify:
        with open(os.path.join(args.out, "index.tsv"), "w", encoding="utf-8", newline="\n") as o:
            o.write("file\toffset\tkey\tvram\tbits\n" + "\n".join(rows) + "\n")
    what = "checked" if args.verify else "dumped"
    print(f"{len(files)} files, {len(found)} TIMs; {what} {len(sample)}: "
          f"{len(rows)} pictures, {len(written)} written, {bad} round-trip failures"
          + ("" if args.verify else f" -> {args.out}"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
