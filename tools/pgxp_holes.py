#!/usr/bin/env python3
"""Count cracks in N x pictures (Geometry setting, docs/notes/hardware-renderer.md).

    python -I tools/smoke.py ... --env PS1_INTERNAL_RES=3 --env PS1_PGXP_PROBE=1 --shots 60
    python -I tools/pgxp_holes.py runs/<run>/shots [more dirs...] [--scale 3]

With PS1_PGXP_PROBE=1 the frame clear paints the N x shadow magenta (VRAM is
unchanged), so a sample no polygon covered shows magenta. A crack is a run
of magenta samples no wider than one PS1 pixel (N samples) with other
samples on both ends, across a row or down a column: the clear showing
through closed geometry. Sub-pixel polygons that meet whole-pixel ones leave
such slivers; whole-pixel geometry (Original) shows only the game's own.
Runs whose neighbourhood is mostly background (lines drawn over the open
background) don't count.
Prints, per directory, the hires_* frames read and the mean crack samples
per frame.
"""
import argparse
import pathlib
import sys

import numpy as np
from PIL import Image


def probe(img: np.ndarray) -> np.ndarray:
    r, g, b = img[..., 0].astype(int), img[..., 1].astype(int), img[..., 2].astype(int)
    return (r >= 240) & (b >= 240) & (g <= 8)


def cracks(img: np.ndarray, n: int) -> np.ndarray:
    bg = probe(img)
    hit = np.zeros_like(bg)
    for arr, out in ((bg, hit), (bg.T, hit.T)):
        h, w = arr.shape
        for k in range(1, n + 1):  # runs of exactly k, bounded on both ends
            if w < k + 2:
                continue
            run = ~arr[:, :w - k - 1] & ~arr[:, k + 1:]
            for j in range(k):
                run = run & arr[:, 1 + j:w - k + j]
            for j in range(k):
                out[:, 1 + j:w - k + j] |= run
    # Not a sliver in closed geometry but lines over the open background
    # (the targeting sphere): most of the neighbourhood is background.
    r = 2 * n
    pad = np.pad(bg.astype(np.int32), r)
    c = pad.cumsum(0).cumsum(1)
    c = np.pad(c, ((1, 0), (1, 0)))
    size = 2 * r + 1
    box = c[size:, size:] - c[:-size, size:] - c[size:, :-size] + c[:-size, :-size]
    return hit & (box < 0.4 * size * size)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("dirs", nargs="+")
    ap.add_argument("--scale", type=int, default=3, help="the internal resolution N")
    ap.add_argument("--from-vblank", type=int, default=0, help="skip earlier shots")
    ap.add_argument("--to-vblank", type=int, default=1 << 30, help="skip later shots")
    ap.add_argument("--mark", help="write the last frame with cracks in green here")
    ap.add_argument("--rows", default="36:184",
                    help="PS1 rows counted, first:end (default: between the battle HUD's "
                         "top lines and the message box, whose text over the open "
                         "background would count)")
    a = ap.parse_args()
    for d in a.dirs:
        files = sorted(pathlib.Path(d).glob("hires_*.p[pn][gm]"))
        files = [f for f in files if a.from_vblank <= int(f.stem.split("_")[1]) <= a.to_vblank]
        if not files:
            print(f"{d}: no hires shots")
            continue
        tot = worst = 0
        for f in files:
            img = np.asarray(Image.open(f).convert("RGB"))
            hit = cracks(img, a.scale)
            r0, r1 = (int(v) * a.scale for v in a.rows.split(":"))
            hit[:r0] = False
            hit[r1:] = False
            c = int(hit.sum())
            tot += c
            worst = max(worst, c)
            if a.mark:
                m = img.copy()
                m[hit] = (0, 255, 0)
                Image.fromarray(m).save(a.mark)
        print(f"{d}: {len(files)} frames, {tot / len(files):.1f} crack samples/frame "
              f"(worst {worst})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
