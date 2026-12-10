#!/usr/bin/env python3
"""Review tool for the Japanese disc's text-code -> character table (configs/jp_text_codes.txt).

The Japanese release (SLPS-02377) draws text from its own 12x11 font in
BATTLE/SYSTEM.DAT section 7, in the game's own glyph order (digits, A-Z,
punctuation, its own kana order, kanji roughly by stroke count). No JIS or
Unicode table exists on the disc, so this tool recognises each glyph: it
renders every JIS X 0208 character with a Japanese system font (MS Gothic)
and keeps the best match per glyph (blurred correlation, +-1 px shifts).

The output holds only numbers and characters (code, code point, score), no
glyph pixels, so it may be committed. The runtime reads the glyph pixels from
the user's own disc (runtime/ui/jp_disc_font.h).

    python -I tools/make_jp_font_map.py ["ISO/Vagrant Story (Japan, Asia).bin"]
        [--font C:/Windows/Fonts/msgothic.ttc] [--sheet out.png] [--only-chars file]

--sheet writes a review contact sheet (disc glyph next to the chosen
character) to a path outside the repo: it shows the disc's glyphs, so never
commit it.
"""
import argparse
import os
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import extract_disc  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(REPO, "configs", "jp_text_codes.txt")
GW, GH = 12, 11

# Code space: 6 blocks of 512 (block = VRAM page * 2 + 2bpp plane); usable
# cells per block (BATTLE's upload heights; MENU8's mapper 0x80103EC0).
BLOCKS = [(0, 420), (0, 420), (0, 420), (0, 420), (126, 420), (126, 420)]

# Kana and punctuation, transcribed by hand from the disc font's order
# (codes 0x024-0x0E4; 0x08F is the space). Everything else is kanji.
KANA = {
    0x024: "、", 0x025: "！", 0x026: "。", 0x027: "―", 0x028: "…", 0x029: "？",
}
for _start, _text in (
    (0x03E, "あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめ"
            "もらりるれろやゆよわをがぎぐげござじずぜぞだぢづでどばびぶべぼぱ"
            "ぴぷぺぽぁぃぅぇぉっゃゅょゎん"),
    (0x090, "アイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミ"
            "ムメモラリルレロヤユヨワヲガギグゲゴザジズゼゾダヂヅデドバビブベ"
            "ボパピプペポァィゥェォッャュョヮンヴヵヶー"),
):
    for _i, _c in enumerate(_text):
        KANA[_start + _i] = _c


def all_codes():
    for blk, (lo, hi) in enumerate(BLOCKS):
        for cell in range(lo, hi):
            yield blk * 512 + cell


def glyph12(sysdat, code):
    off = struct.unpack_from("<I", sysdat, 28)[0]
    page, rem = divmod(code, 1024)
    plane, cell = divmod(rem, 512)
    row, col = divmod(cell, 21)
    y0 = [0, 224, 448 - 66][page] + row * 11
    g = np.zeros((GH, GW), np.float32)
    for y in range(GH):
        base = off + (y0 + y) * 128
        for x in range(GW):
            px = col * GW + x
            b = sysdat[base + px // 2]
            n = (b >> 4) if px & 1 else (b & 15)
            g[y, x] = ((n >> (2 * plane)) & 3) / 3.0
    return g


def read_system_dat(image):
    with open(image, "rb") as f:
        files = extract_disc.list_files(f)
        for name, lba, size in files:
            if name.upper().lstrip("/") == "BATTLE/SYSTEM.DAT":
                return extract_disc.read_user(f, lba, (size + 2047) // 2048)[:size]
    raise SystemExit("BATTLE/SYSTEM.DAT not found: is this the Japanese disc?")


def jis_chars():
    out = []
    for hi in range(0xA1, 0xF5):
        for lo in range(0xA1, 0xFF):
            try:
                c = bytes([hi, lo]).decode("euc_jp")
            except UnicodeDecodeError:
                continue
            if len(c) == 1 and 0x4E00 <= ord(c) <= 0x9FFF:
                out.append(c)  # kanji only: kana come from KANA
    return out


def blur(a):
    k = np.array([1, 2, 1], np.float32) / 4
    a = np.apply_along_axis(lambda r: np.convolve(r, k, "same"), -1, a)
    return np.apply_along_axis(lambda r: np.convolve(r, k, "same"), -2, a)


def norm(v):
    v = v - v.mean(axis=-1, keepdims=True)
    n = np.linalg.norm(v, axis=-1, keepdims=True)
    return v / np.maximum(n, 1e-6)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("image", nargs="?", default=os.path.join(REPO, "ISO", "Vagrant Story (Japan, Asia).bin"))
    ap.add_argument("--font", default="C:/Windows/Fonts/msgothic.ttc")
    ap.add_argument("--size", type=int, default=12)
    ap.add_argument("--propose", metavar="OUT", help="write the matcher's guesses here")
    ap.add_argument("--sheet", help="review sheet PNG (outside the repo; never commit)")
    ap.add_argument("--only-chars", help="UTF-8 file: put just these characters on the sheet")
    ap.add_argument("--review", metavar="PREFIX",
                    help="for each kanji of --only-chars, draw its 6 best disc glyphs "
                         "(PREFIX_<n>.png + PREFIX.tsv, outside the repo; never commit) "
                         "and stop")
    args = ap.parse_args()

    image = args.image
    if image.lower().endswith(".cue"):
        image = extract_disc.single_bin_of_cue(image)
    sysdat = read_system_dat(image)

    chars = jis_chars()
    F = 20  # comparison field

    def centred(a):
        """a placed in an FxF field with its ink's bounding-box centre in the middle."""
        ys, xs = np.nonzero(a > 0.2)
        out = np.zeros((F, F), np.float32)
        if len(ys) == 0:
            return out
        cy = (ys.min() + ys.max()) / 2
        cx = (xs.min() + xs.max()) / 2
        oy, ox = int(round(F / 2 - cy)), int(round(F / 2 - cx))
        h, w = a.shape
        y0, x0 = max(0, oy), max(0, ox)
        y1, x1 = min(F, oy + h), min(F, ox + w)
        out[y0:y1, x0:x1] = a[y0 - oy:y1 - oy, x0 - ox:x1 - ox]
        return out

    codes = [c for c in all_codes()]
    glyphs = np.stack([glyph12(sysdat, c) for c in codes])
    ink = glyphs.sum(axis=(1, 2))
    gv = norm(blur(np.stack([centred(g) for g in glyphs])).reshape(len(codes), -1))

    score = None
    for size in range(args.size - 1, args.size + 3):
        fnt = ImageFont.truetype(args.font, size)
        cand = []
        for c in chars:
            im = Image.new("L", (24, 24), 0)
            ImageDraw.Draw(im).text((2, 2), c, font=fnt, fill=255)
            cand.append(centred(np.asarray(im, np.float32) / 255.0))
        cv = norm(blur(np.stack(cand)).reshape(len(chars), -1))
        sc = gv @ cv.T
        score = sc if score is None else np.maximum(score, sc)
    best = score.argmax(axis=1)
    top = np.sort(score, axis=1)[:, -2:]

    if args.review:
        want = [c for c in dict.fromkeys(open(args.only_chars, encoding="utf-8").read())
                if 0x4E00 <= ord(c) <= 0x9FFF and c in chars]
        kanji_rows = [i for i, c in enumerate(codes)
                      if ink[i] >= 1.0 and c >= 0x02A and not (0x03E <= c <= 0x0E4)]
        big = ImageFont.truetype(args.font, 30)
        lab = ImageFont.truetype(args.font, 10)
        per = 25
        tsv = open(args.review + ".tsv", "w", encoding="utf-8")
        for page in range(0, len(want), per):
            chunk = want[page:page + per]
            im = Image.new("L", (40 + 7 * 60, len(chunk) * 44), 30)
            dr = ImageDraw.Draw(im)
            for r, ch in enumerate(chunk):
                j = chars.index(ch)
                col = score[kanji_rows, j]
                order = np.argsort(-col)[:6]
                y0 = r * 44
                dr.text((4, y0 + 4), ch, font=big, fill=255)
                cands = []
                for n, o in enumerate(order):
                    i = kanji_rows[o]
                    cands.append(f"{codes[i]:03X}")
                    g = glyph12(sysdat, codes[i])
                    x0 = 50 + n * 60
                    dr.text((x0, y0 + 30), f"{n + 1}", font=lab, fill=160)
                    for y in range(GH):
                        for x in range(GW):
                            v = int(g[y, x] * 255)
                            if v:
                                dr.rectangle([x0 + 10 + x * 3, y0 + 2 + y * 3,
                                              x0 + 12 + x * 3, y0 + 4 + y * 3], fill=v)
                tsv.write(ch + "\t" + " ".join(cands) + "\n")
            out = f"{args.review}_{page // per}.png"
            im.save(out)
            print(out)
        return 0

    # One character per glyph and one glyph per character: take the best
    # (glyph, character) pairs first, among each glyph's 30 best candidates.
    rows = [(code, KANA[code], 1.0, 1.0) for code in codes if code in KANA]
    taken = {r[1] for r in rows}
    pairs = []
    k = min(30, len(chars))
    topk = np.argpartition(-score, k - 1, axis=1)[:, :k]
    for i, code in enumerate(codes):
        if code in KANA or ink[i] < 1.0 or code < 0x02A or 0x03E <= code <= 0x0E4:
            continue  # kana (by hand), empty cell, or Latin
        for j in topk[i]:
            pairs.append((float(score[i, j]), i, int(j)))
    pairs.sort(reverse=True)
    done = set()
    for sc, i, j in pairs:
        if i in done or chars[j] in taken:
            continue
        done.add(i)
        taken.add(chars[j])
        rows.append((codes[i], chars[j], sc, sc - float(top[i, 0])))
    final = sorted(rows)

    if args.propose:
        with open(args.propose, "w", encoding="utf-8", newline="\n") as f:
            f.write("# Font-matcher guesses (tools/make_jp_font_map.py --propose):\n")
            f.write("# <code hex> <character> <match score> <margin to the runner-up>\n")
            for code, ch, s, m in final:
                f.write(f"{code:03X} {ch} {s:.3f} {m:.3f}\n")
        print(f"{len(final)} guesses -> {args.propose}")

    if args.sheet:  # the committed table, not the guesses
        final = []
        for line in open(OUT, encoding="utf-8"):
            if line.strip() and not line.startswith("#"):
                c, ch = line.split()[:2]
                final.append((int(c, 16), ch, 1.0, 1.0))
    if args.sheet:
        only = None
        if args.only_chars:
            only = set(open(args.only_chars, encoding="utf-8").read())
        items = [r for r in final if only is None or r[1] in only]
        per = 24
        cw, chh = 13 * 3 + 30, 12 * 3 + 6
        im = Image.new("L", (per * cw, ((len(items) + per - 1) // per) * chh), 30)
        dr = ImageDraw.Draw(im)
        big = ImageFont.truetype(args.font, 24)
        for k, (code, ch, s, m) in enumerate(items):
            x0, y0 = (k % per) * cw, (k // per) * chh
            g = glyph12(sysdat, code)
            for y in range(GH):
                for x in range(GW):
                    v = int(g[y, x] * 255)
                    if v:
                        dr.rectangle([x0 + x * 3, y0 + y * 3, x0 + x * 3 + 2, y0 + y * 3 + 2], fill=v)
            dr.text((x0 + 38, y0 + 4), ch, font=big, fill=255 if m > 0.03 else 120)
        im.save(args.sheet)
        print(f"sheet: {args.sheet} ({len(items)} glyphs)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
