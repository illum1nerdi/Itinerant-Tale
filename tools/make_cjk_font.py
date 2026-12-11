#!/usr/bin/env python3
"""Converts the M+ BITMAP FONTS 10-dot Japanese font into the text table the
port's menus embed (third_party/fonts/mplus/mplus_j10r.txt).

The source is the PCF of mplus_j10r (JIS X 0208: kana, punctuation and level
1 and 2 kanji), e.g. from Debian/Ubuntu's xfonts-mplus package
(/usr/share/fonts/X11/misc/mplus_j10r.pcf.gz). Licence: "These fonts are free
software. Unlimited permission is granted to use, copy, and distribute it,
with or without modification, either commercially and noncommercially."
(third_party/fonts/mplus/LICENSE). Needs `pip install pcffont`.

Output, one glyph per line after the header comments:
    <unicode hex> <rows as hex, 11 of them, 10 bits each, the leftmost pixel the high bit>
Every glyph is 10 x 11 (ascent 9, descent 2); the menus advance 9 + 1 px.

    python -I tools/make_cjk_font.py [path/to/mplus_j10r.pcf.gz]
"""
import gzip
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "third_party" / "fonts" / "mplus" / "mplus_j10r.txt"
DEFAULT = "/usr/share/fonts/X11/misc/mplus_j10r.pcf.gz"


def main() -> int:
    import pcffont  # noqa: deferred so --help works without it

    src = Path(sys.argv[1] if len(sys.argv) > 1 else DEFAULT)
    data = src.read_bytes()
    if src.suffix == ".gz":
        data = gzip.decompress(data)
    font = pcffont.PcfFont.parse(data)
    glyphs = {}
    for jis, index in font.bdf_encodings.items():
        try:
            ch = bytes([(jis >> 8) | 0x80, (jis & 0xFF) | 0x80]).decode("euc_jp")
        except UnicodeDecodeError:
            continue
        if len(ch) != 1:
            continue
        bitmap = font.bitmaps[index]
        rows = []
        for r in range(11):
            row = bitmap[r] if r < len(bitmap) else []
            v = 0
            for x in range(10):
                v = (v << 1) | (1 if x < len(row) and row[x] else 0)
            rows.append(v)
        glyphs[ord(ch)] = rows
    lines = [
        "# M+ BITMAP FONTS, mplus_j10r (gothic, 10 dot, JIS X 0208), by COZ (Coji Morishita).",
        "# Free software: unlimited permission to use, copy and distribute, with or without",
        "# modification, commercially or not; no warranty. See LICENSE beside this file.",
        "# Converted by tools/make_cjk_font.py: <unicode hex> then 11 rows of 10 bits (hex).",
    ]
    for cp in sorted(glyphs):
        lines.append(f"{cp:04x} " + " ".join(f"{v:03x}" for v in glyphs[cp]))
    OUT.write_text("\n".join(lines) + "\n", encoding="ascii", newline="\n")
    print(f"{OUT.relative_to(REPO)}: {len(glyphs)} glyphs")
    return 0


if __name__ == "__main__":
    sys.exit(main())
