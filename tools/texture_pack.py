#!/usr/bin/env python3
"""Texture pack tooling (docs/texture-packs.md).

    python -I tools/texture_pack.py index game_assets/texture_dump game_assets/texture_disc_dump
    python -I tools/texture_pack.py validate texture_packs/my-pack --dump game_assets/texture_dump
    python -I tools/texture_pack.py procedural OUT_DIR --dump DIR [--dump DIR] [--scale 4]

index:      what each dumped texture is. Reads runtime dumps (folders of
            <key>.png the game wrote with PS1_TEXTURE_DUMP=1) and disc dumps
            (tools/dump_textures.py's folder with its index.tsv) and writes
            one row per key: key, size, what it is (zone and room, model,
            weapon, as far as the disc dump knows it) and where it was seen.
            Default output: <first dump>/textures.tsv.
validate:   checks a pack folder: every PNG is named <tex>_<clut>.png or
            <tex>.png; its size is the same whole multiple (1x-8x) of its
            texture's size in both directions; its key is in a dump index
            (with --dump; else only names and sizes that can be checked);
            and its alpha is sane (warnings: no opaque pixel at all,
            semi-transparent pixels where the original has none, holes that
            differ from the original's). Exit 1 on any error.
procedural: writes a generated (non-game) replacement for every key in the
            dumps, for tests and load measurements: a two-tone checker in a
            colour taken from the key, at --scale. Write it to an ignored
            folder (texture_packs/ or game_assets/): it is named by keys of
            the user's disc.

Dumps and packs made from the disc stay out of the repo (texture_packs/ and
game_assets/ are ignored).
"""
from __future__ import annotations

import argparse
import os
import re
import sys
from pathlib import Path

try:
    import numpy as np
    from PIL import Image
except ImportError:  # pragma: no cover
    sys.exit("texture_pack.py needs numpy and Pillow: python -m pip install numpy pillow")

KEY_RE = re.compile(r"^([0-9a-fA-F]{16})(?:_([0-9a-fA-F]{8}))?$")


def parse_key(stem: str):
    """(tex, clut or None) for a key file stem, or None."""
    m = KEY_RE.match(stem)
    if not m:
        return None
    return m.group(1).lower(), (m.group(2).lower() if m.group(2) else None)


class Dumps:
    """What the dumps know: key -> (w, h, [what], [where]) and tex -> size."""

    def __init__(self):
        self.keys = {}   # "tex_clut" or "tex" -> dict(size, what:set, where:set, png)
        self.tex = {}    # tex -> (w, h)

    def add(self, key, size, what=None, where=None, png=None):
        e = self.keys.setdefault(key, {"size": size, "what": set(), "where": set(), "png": png})
        if what:
            e["what"].add(what)
        if where:
            e["where"].add(where)
        if png and not e["png"]:
            e["png"] = png
        self.tex.setdefault(key.split("_")[0], size)

    def load(self, folder: Path):
        index = folder / "index.tsv"
        if index.exists():  # a disc dump: its own descriptions
            with open(index, encoding="utf-8") as f:
                head = f.readline().rstrip("\n").split("\t")
                for line in f:
                    row = dict(zip(head, line.rstrip("\n").split("\t")))
                    key = row.get("key", "")
                    if not parse_key(key):
                        continue
                    png = folder / f"{key}.png"
                    size = image_size(png) if png.exists() else None
                    self.add(key, size, row.get("what") or row.get("file"), f"disc {row.get('file', '')}",
                             png if png.exists() else None)
            return
        for png in sorted(folder.glob("*.png")):
            if parse_key(png.stem) and png.stem not in self.keys:
                self.add(png.stem, image_size(png), None, f"runtime dump {folder.name}", png)
            elif parse_key(png.stem):
                self.keys[png.stem]["where"].add(f"dump {folder.name}")

    def describe(self, key):
        """Descriptions for a key: its own, else its texture's (any CLUT)."""
        what = set(self.keys.get(key, {}).get("what", set()))
        if not what:
            if getattr(self, "_byTex", None) is None:
                self._byTex = {}
                for k, e in self.keys.items():
                    self._byTex.setdefault(k.split("_")[0], set()).update(e["what"])
            what = set(self._byTex.get(key.split("_")[0], set()))
        return sorted(what)


def image_size(path: Path):
    with Image.open(path) as im:
        return im.size


def rgba(path: Path):
    with Image.open(path) as im:
        return np.asarray(im.convert("RGBA"))


def cmd_index(args) -> int:
    d = Dumps()
    for folder in args.dumps:
        d.load(Path(folder))
    out = Path(args.out) if args.out else Path(args.dumps[0]) / "textures.tsv"
    rows = []
    for key in sorted(d.keys):
        e = d.keys[key]
        w, h = e["size"] or ("?", "?")
        # Own model files first (OBJ/), then bundles; at most three.
        ws = sorted(d.describe(key), key=lambda s: ("bundle" in s, s))
        what = "; ".join(ws[:3]) + (f" (+{len(ws) - 3} more)" if len(ws) > 3 else "") \
            or "(unknown: seen only at run time)"
        rows.append(f"{key}\t{w}x{h}\t{what}\t{'; '.join(sorted(e['where']))}")
    out.write_text("key\tsize\twhat\tseen\n" + "\n".join(rows) + "\n", encoding="utf-8")
    known = sum(1 for k in d.keys if d.describe(k))
    print(f"{len(d.keys)} keys ({known} described) -> {out}")
    return 0


def cmd_validate(args) -> int:
    d = Dumps()
    for folder in args.dump or []:
        d.load(Path(folder))
    pack = Path(args.pack)
    if not pack.is_dir():
        print(f"error: {pack} is not a folder")
        return 1
    errors = warnings = n = 0
    for png in sorted(pack.rglob("*")):
        if png.is_dir():
            continue
        rel = png.relative_to(pack)
        if png.suffix.lower() != ".png":
            continue
        n += 1
        k = parse_key(png.stem)
        if not k:
            print(f"error: {rel}: not named <tex 16 hex>_<clut 8 hex>.png or <tex>.png")
            errors += 1
            continue
        tex, clut = k
        key = f"{tex}_{clut}" if clut else tex
        size = None
        if key in d.keys and d.keys[key]["size"]:
            size = d.keys[key]["size"]
        elif tex in d.tex and d.tex[tex]:
            size = d.tex[tex]
        if d.keys and size is None:
            print(f"error: {rel}: key not in the dump index (wrong name, or a texture not dumped yet)")
            errors += 1
            continue
        try:
            img = rgba(png)
        except Exception as ex:  # noqa: BLE001
            print(f"error: {rel}: unreadable PNG ({ex})")
            errors += 1
            continue
        h, w = img.shape[:2]
        if size:
            tw, th = size
            if w % tw or h % th or w // tw != h // th or not 1 <= w // tw <= 8:
                print(f"error: {rel}: {w}x{h} is not 1x-8x of the texture's {tw}x{th}")
                errors += 1
                continue
        a = img[:, :, 3]
        if not (a >= 64).any():
            print(f"warning: {rel}: every pixel is transparent (alpha < 64)")
            warnings += 1
        semi = ((a >= 64) & (a < 192)).mean()
        orig = d.keys.get(key, {}).get("png") if d.keys else None
        if orig is None and tex in d.tex:
            orig = next((e["png"] for kk, e in d.keys.items() if kk.split("_")[0] == tex and e["png"]),
                        None)
        if orig is not None and size:
            o = rgba(orig)
            if o.shape[:2] == (size[1], size[0]):
                s = w // size[0]
                small = a[s // 2::s, s // 2::s][:size[1], :size[0]]  # one sample per texel
                ohole, nhole = o[:, :, 3] < 64, small < 64
                diff = (ohole != nhole).mean()
                if diff > args.hole_tolerance:
                    print(f"warning: {rel}: {diff:.0%} of texels change between hole and solid "
                          f"(the original's cut-outs move)")
                    warnings += 1
                osemi = ((o[:, :, 3] >= 64) & (o[:, :, 3] < 192)).mean()
                if semi > 0.01 and osemi == 0:
                    print(f"warning: {rel}: {semi:.0%} semi-transparent pixels (alpha 64-191) where "
                          f"the original has none: they blend where the game draws blended")
                    warnings += 1
    print(f"{n} PNGs: {errors} errors, {warnings} warnings"
          + ("" if d.keys else " (no --dump: keys not checked)"))
    return 1 if errors else 0


def cmd_procedural(args) -> int:
    d = Dumps()
    for folder in args.dump:
        d.load(Path(folder))
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    n = 0
    for key, e in sorted(d.keys.items()):
        if not e["size"]:
            continue
        tw, th = e["size"]
        s = args.scale
        tex = int(key[:16], 16)
        hue = np.array([(tex >> 8) & 255, (tex >> 24) & 255, (tex >> 40) & 255], dtype=np.int32)
        hue = 80 + hue * 175 // 255
        yy, xx = np.mgrid[0:th * s, 0:tw * s]
        cell = max(2, s * 4)
        light = ((xx // cell + yy // cell) & 1).astype(bool)
        img = np.zeros((th * s, tw * s, 4), dtype=np.uint8)
        img[..., :3] = np.where(light[..., None], hue, hue // 3)
        img[..., 3] = 255
        Image.fromarray(img, "RGBA").save(out / f"{key}.png", compress_level=1)
        n += 1
    print(f"{n} procedural replacements at {args.scale}x -> {out}")
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("index", help="key -> description list from dumps")
    p.add_argument("dumps", nargs="+", help="runtime and/or disc dump folders")
    p.add_argument("--out", help="output TSV (default <first dump>/textures.tsv)")
    p = sub.add_parser("validate", help="check a pack folder")
    p.add_argument("pack")
    p.add_argument("--dump", action="append", help="dump folder(s) whose keys the pack may use")
    p.add_argument("--hole-tolerance", type=float, default=0.05,
                   help="fraction of texels whose hole/solid state may change (default 0.05)")
    p = sub.add_parser("procedural", help="generated replacements for every dumped key")
    p.add_argument("out")
    p.add_argument("--dump", action="append", required=True)
    p.add_argument("--scale", type=int, default=4)
    args = ap.parse_args(argv)
    return {"index": cmd_index, "validate": cmd_validate, "procedural": cmd_procedural}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
