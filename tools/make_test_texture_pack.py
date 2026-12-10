#!/usr/bin/env python3
"""Generate the original test texture packs (assets/texture_packs/test-checker/
and test-checker-b/).

    python -I tools/make_test_texture_pack.py

Each texture is a procedurally drawn checkerboard in one hue, with its key
printed across it in a hand-made 3x5 pixel font, at 3x the texel size of the
texture it replaces. Nothing here comes from the game: the only game-derived
facts are the keys (hashes) and the texture sizes, which say *which* texture
to replace (runtime/gpu/texture_replace.h; docs/notes/texture-replacement.md).

test-checker-b replaces the same textures with the hues rotated (red becomes
blue-ish, ...), so two packs enabled together show which one wins: the pack
order setting (Settings > Video > Texture packs, ROADMAP "Texture and model
replacement") is checked against it (configs/regress.toml).

Also writes this script's block in assets/MANIFEST.toml.
"""

from __future__ import annotations

import argparse
import datetime
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PACK = ROOT / "assets" / "texture_packs" / "test-checker"
MANIFEST = ROOT / "assets" / "MANIFEST.toml"
BEGIN = "# BEGIN tools/make_test_texture_pack.py (generated; do not edit by hand)"
END = "# END tools/make_test_texture_pack.py"
PACK_B = ROOT / "assets" / "texture_packs" / "test-checker-b"
SCALE = 3

# key (file stem), texture size in texels, hue (RGB of the light squares),
# what it is in the Wine Cellar (Entrance to Darkness, zone 9 room 0).
TEXTURES = [
    ("a6019a19472d2862", 256, 256, (230, 80, 60), "a room texture page, any CLUT"),
    ("d8da92e621b6dc26", 256, 256, (70, 200, 90), "a room texture page, any CLUT"),
    ("876afaad5d0844b8_9af5b7c2", 256, 256, (70, 120, 240),
     "a room texture page, one CLUT (exact key)"),
    ("f9cb26653aea4d39", 128, 128, (240, 200, 40), "Ashley's texture, any CLUT"),
]

# 3x5 hex digits and '_', drawn for this script.
FONT = {
    "0": ["111", "101", "101", "101", "111"], "1": ["010", "110", "010", "010", "111"],
    "2": ["111", "001", "111", "100", "111"], "3": ["111", "001", "111", "001", "111"],
    "4": ["101", "101", "111", "001", "001"], "5": ["111", "100", "111", "001", "111"],
    "6": ["111", "100", "111", "101", "111"], "7": ["111", "001", "010", "010", "010"],
    "8": ["111", "101", "111", "101", "111"], "9": ["111", "101", "111", "001", "111"],
    "a": ["010", "101", "111", "101", "101"], "b": ["110", "101", "110", "101", "110"],
    "c": ["011", "100", "100", "100", "011"], "d": ["110", "101", "101", "101", "110"],
    "e": ["111", "100", "110", "100", "111"], "f": ["111", "100", "110", "100", "100"],
    "_": ["000", "000", "000", "000", "111"],
}


def png(w: int, h: int, rgb: bytearray) -> bytes:
    raw = b"".join(b"\0" + bytes(rgb[y * w * 3:(y + 1) * w * 3]) for y in range(h))

    def chunk(t: bytes, d: bytes) -> bytes:
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def draw(key: str, tw: int, th: int, hue) -> tuple[int, int, bytearray]:
    w, h = tw * SCALE, th * SCALE
    light = hue
    dark = tuple(c // 3 for c in hue)
    img = bytearray(w * h * 3)
    cell = 8 * SCALE  # an 8x8-texel square
    for y in range(h):
        for x in range(w):
            c = light if ((x // cell) + (y // cell)) % 2 == 0 else dark
            if x % (cell * 4) == 0 or y % (cell * 4) == 0:  # a grid every 32 texels
                c = (255, 255, 255)
            img[(y * w + x) * 3:(y * w + x) * 3 + 3] = bytes(c)
    # The key, in white on black bands, every 64 texels down the texture.
    px = 2 * SCALE // 3 or 1
    text_w = len(key) * 4 * px
    for band in range(8, th, 64):
        y0 = band * SCALE
        for yy in range(y0 - px, min(y0 + 6 * px, h)):
            for xx in range(0, min(text_w + 2 * px, w)):
                img[(yy * w + xx) * 3:(yy * w + xx) * 3 + 3] = b"\0\0\0"
        for i, ch in enumerate(key):
            for gy, row in enumerate(FONT[ch]):
                for gx, bit in enumerate(row):
                    if bit != "1":
                        continue
                    for sy in range(px):
                        for sx in range(px):
                            x = px + (i * 4 + gx) * px + sx
                            y = y0 + gy * px + sy
                            if x < w and y < h:
                                img[(y * w + x) * 3:(y * w + x) * 3 + 3] = b"\xff\xff\xff"
    return w, h, img


def write_manifest(files: list[tuple[str, str]]) -> None:
    today = datetime.date.today().isoformat()
    created = {}
    path = None
    for line in MANIFEST.read_text(encoding="utf-8").splitlines():
        if line.startswith("path = "):
            path = line.split('"')[1]
        elif line.startswith("created = ") and path:
            created[path] = line.split("=", 1)[1].strip()
            path = None
    out = [BEGIN]
    for p, desc in files:
        out += ["", "[[asset]]", f'path = "{p}"', 'origin = "original"',
                'author = "Itinerant-Tale project (procedural, tools/make_test_texture_pack.py)"',
                'license = "GPL-3.0-or-later"', f"created = {created.get(p, today)}",
                f'description = "{desc}"']
    out.append(END)
    block = "\n".join(out) + "\n"
    text = MANIFEST.read_text(encoding="utf-8")
    if BEGIN in text:
        a = text.index(BEGIN)
        b = text.index(END) + len(END)
        if text[b:b + 1] == "\n":
            b += 1
        text = text[:a] + block + text[b:]
    else:
        text = text.rstrip("\n") + "\n\n" + block
    MANIFEST.write_text(text, encoding="utf-8", newline="\n")


def main(argv=None) -> int:
    argparse.ArgumentParser(description=__doc__,
                            formatter_class=argparse.RawDescriptionHelpFormatter).parse_args(argv)
    files = []
    for pack, name, rot in ((PACK, "test-checker", lambda h: h),
                            (PACK_B, "test-checker-b", lambda h: (h[2], h[0], h[1]))):
        pack.mkdir(parents=True, exist_ok=True)
        for key, tw, th, hue, what in TEXTURES:
            w, h, img = draw(key, tw, th, rot(hue))
            (pack / f"{key}.png").write_bytes(png(w, h, img))
            files.append((f"texture_packs/{name}/{key}.png",
                          f"Test texture pack{' (second, rotated hues)' if rot(hue) != hue else ''}: "
                          f"checkerboard with its key printed, {SCALE}x of {tw}x{th} "
                          f"texels; replaces {what}"))
            print(f"wrote {name}/{key}.png ({w}x{h})")
    write_manifest(files)
    return 0


if __name__ == "__main__":
    sys.exit(main())
