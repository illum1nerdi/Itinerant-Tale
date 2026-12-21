#!/usr/bin/env python3
"""Procedural app icon set for Itinerant Tale ("iron sigil"). Original art, no game material.

Deterministic: same output every run.  Writes
  assets/app_icon/            desktop PNGs 512..16, itinerant_tale.ico, store_512.png
  assets/app_icon/android/res/  mipmap-*/ic_launcher(.png|_round.png), adaptive icon layers
                               (android/app/build.gradle adds it as a res source dir)
  assets/app_icon/android/ic_launcher-playstore.png
  ps1recomp/ps1Runtime/src/ui/app_icon_64.h   64x64 RGBA for SDL_SetWindowIcon
  assets/MANIFEST.toml        (block between the BEGIN/END markers is regenerated)
and, with --sheet PATH, a contact sheet.

    python -I tools/make_app_icons.py [--sheet C:/tmp/app_icons.png]
"""
import argparse
import io
import math
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "assets" / "app_icon"
ANDROID = OUT / "android"  # binaries must live under assets/; gradle adds this as a res dir
RES = ANDROID / "res"
ANDROID_MAIN = ANDROID
HEADER = REPO / "ps1recomp" / "ps1Runtime" / "src" / "ui" / "app_icon_64.h"
MANIFEST = REPO / "assets" / "MANIFEST.toml"

S = 1024  # supersampled canvas
C = S / 2
IRON_T, IRON_B = (190, 186, 178), (70, 66, 64)
CRIMSON_T, CRIMSON_B = (220, 40, 40), (80, 6, 10)
GOLD_T, GOLD_B = (236, 200, 120), (120, 78, 30)

# ---------------------------------------------------------------- drawing helpers


def mask_poly(pts):
    m = Image.new("L", (S, S), 0)
    ImageDraw.Draw(m).polygon(pts, fill=255)
    return m


def mask_ellipse(box, width=None):
    m = Image.new("L", (S, S), 0)
    d = ImageDraw.Draw(m)
    if width:
        d.ellipse(box, outline=255, width=width)
    else:
        d.ellipse(box, fill=255)
    return m


_GRAD = {}


def grad(top, bot, angle=90):
    key = (top, bot, angle)
    if key not in _GRAD:
        a = math.radians(angle)
        y, x = np.mgrid[0:S, 0:S].astype(np.float32)
        t = np.clip(((x - S / 2) * math.cos(a) + (y - S / 2) * math.sin(a)) / (S * 0.7) + 0.5, 0, 1)
        t0, t1 = np.array(top, np.float32), np.array(bot, np.float32)
        _GRAD[key] = Image.fromarray((t0 + (t1 - t0) * t[..., None]).astype(np.uint8), "RGB")
    return _GRAD[key]


def fill(cv, mask, top, bot, angle=90):
    cv.paste(grad(top, bot, angle), (0, 0), mask)


def outline(cv, mask, px, colour=(12, 10, 10)):
    cv.paste(Image.new("RGB", (S, S), colour), (0, 0), mask.filter(ImageFilter.MaxFilter(px * 2 + 1)))


def bevel(cv, mask, off=10, alpha=70):
    lit = ImageChops.subtract(mask, ImageChops.offset(mask, off, off)).point(lambda v: v * alpha // 255)
    shd = ImageChops.subtract(mask, ImageChops.offset(mask, -off, -off)).point(lambda v: v * alpha // 255)
    cv.paste(Image.new("RGB", (S, S), (255, 240, 210)), (0, 0), lit)
    cv.paste(Image.new("RGB", (S, S), (0, 0, 0)), (0, 0), shd)


# ---------------------------------------------------------------- the sigil


def sigil():
    """Returns (RGBA image, dict of masks).  Iron cross of four flared blades over a
    gold ring, gold hub, crimson heart-stone."""
    cv = Image.new("RGB", (S, S), (0, 0, 0))
    ring = mask_ellipse((C - 300, C - 300, C + 300, C + 300), width=56)
    arms = []
    for k in range(4):
        long = 470 if k == 2 else 400  # longer lower arm: a blade
        a = math.radians(90 * k - 90)
        ux, uy = math.cos(a), math.sin(a)
        vx, vy = -uy, ux
        base_w, flare_w, neck = 54, 120, 0.72

        def p(t, w):
            return (C + ux * t + vx * w, C + uy * t + vy * w)

        arms.append(mask_poly([p(60, base_w), p(long * neck, 70), p(long * 0.93, flare_w),
                               p(long, 0), p(long * 0.93, -flare_w), p(long * neck, -70),
                               p(60, -base_w)]))
    arm_mask = arms[0]
    for m in arms[1:]:
        arm_mask = ImageChops.lighter(arm_mask, m)
    hub = mask_poly([(C, C - 150), (C + 150, C), (C, C + 150), (C - 150, C)])
    gem = mask_poly([(C, C - 92), (C + 92, C), (C, C + 92), (C - 92, C)])
    shape = ImageChops.lighter(ImageChops.lighter(ring, arm_mask), hub)
    outline(cv, shape, 22)
    alpha = shape.filter(ImageFilter.MaxFilter(45))
    fill(cv, ring, GOLD_T, GOLD_B)
    bevel(cv, ring, off=8)
    fill(cv, arm_mask, IRON_T, IRON_B, angle=60)
    bevel(cv, arm_mask, off=10)
    grooves = Image.new("L", (S, S), 0)
    for k in range(4):
        long = 470 if k == 2 else 400
        a = math.radians(90 * k - 90)
        ux, uy = math.cos(a), math.sin(a)
        vx, vy = -uy, ux
        g = mask_poly([(C + ux * 170 + vx * 12, C + uy * 170 + vy * 12),
                       (C + ux * long * 0.8, C + uy * long * 0.8),
                       (C + ux * 170 - vx * 12, C + uy * 170 - vy * 12)])
        grooves = ImageChops.lighter(grooves, g)
    cv.paste(Image.new("RGB", (S, S), (40, 36, 36)), (0, 0), grooves)
    outline(cv, hub, 14)
    fill(cv, hub, GOLD_T, GOLD_B, angle=45)
    bevel(cv, hub, off=8)
    outline(cv, gem, 10)
    fill(cv, gem, CRIMSON_T, CRIMSON_B, angle=45)
    hl = mask_poly([(C - 20, C - 70), (C + 10, C - 40), (C - 40, C - 10), (C - 60, C - 30)])
    cv.paste(Image.new("RGB", (S, S), (255, 170, 160)), (0, 0), hl)
    img = cv.convert("RGBA")
    img.putalpha(alpha)
    return img, dict(ring=ring, arms=arm_mask, hub=hub, gem=gem, grooves=grooves)


def sigil_mono(masks):
    """One-colour silhouette for Android 13 themed icons: white on transparent, with the
    ring separated from the blades, the fullers cut and the gem as a ringed diamond."""
    arms_grown = masks["arms"].filter(ImageFilter.MaxFilter(41))
    ring = ImageChops.subtract(masks["ring"], arms_grown)
    body = ImageChops.lighter(ImageChops.lighter(ring, masks["arms"]), masks["hub"])
    body = ImageChops.subtract(body, masks["grooves"])
    body = ImageChops.subtract(body, masks["gem"].filter(ImageFilter.MaxFilter(21)))
    core = mask_poly([(C, C - 56), (C + 56, C), (C, C + 56), (C - 56, C)])
    body = ImageChops.lighter(body, core)
    img = Image.new("RGBA", (S, S), (255, 255, 255, 0))
    img.putalpha(body)
    return img


# ---------------------------------------------------------------- stone background


def _noise(n, size, rng):
    """Smooth value noise, n x n lattice upsampled to size x size, 0..1."""
    g = (rng.rand(n, n) * 255).astype(np.uint8)
    return np.asarray(Image.fromarray(g).resize((size, size), Image.BICUBIC), np.float32) / 255.0


def stone_background(size=S, seed=7):
    """Dark weathered flagstone: Voronoi blocks with mortar lines, mottling, grain and a
    vignette.  Full-bleed RGB."""
    rng = np.random.RandomState(seed)
    w = 256
    pts = rng.rand(28, 2) * w
    y, x = np.mgrid[0:w, 0:w].astype(np.float32)
    d = np.stack([np.hypot(x - px, y - py) for px, py in pts])
    order = np.sort(d, axis=0)
    edge = order[1] - order[0]                    # ~0 on block borders
    cell = np.argmin(d, axis=0)
    tone = (rng.rand(len(pts)) - 0.5)[cell]       # per-block brightness
    mort = np.clip(1.0 - edge / 3.2, 0, 1)        # mortar line, soft
    big = lambda a: np.asarray(Image.fromarray(a.astype(np.float32), "F").resize(
        (size, size), Image.BICUBIC), np.float32)
    mort, tone = big(mort), big(tone)
    mott = 0.55 * _noise(6, size, rng) + 0.3 * _noise(16, size, rng) + 0.15 * _noise(48, size, rng)
    grain = _noise(size // 2, size, rng)
    base = np.array([58, 55, 60], np.float32)
    lum = 0.62 + 0.55 * (mott - 0.5) + 0.22 * tone + 0.10 * (grain - 0.5)
    lum = lum * (1.0 - 0.62 * np.clip(mort, 0, 1)) + 0.10 * np.clip(np.roll(mort, 3, 0) - mort, 0, 1)
    # cool/warm drift so it is not a flat grey
    warm = (_noise(5, size, rng) - 0.5) * 10
    img = base * lum[..., None] + np.stack([warm, warm * 0.2, -warm], -1)
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    r = np.hypot(xx - size / 2, yy - size / 2) / (size * 0.72)
    vig = 1.0 - 0.55 * np.clip(r, 0, 1) ** 2.2   # subtle vignette
    img = img * vig[..., None]
    return Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), "RGB")


# ---------------------------------------------------------------- compositing helpers


def shape_mask(size, kind, margin=0.0):
    """Anti-aliased mask: 'round', 'squircle', 'rounded' (rounded square) or 'square'."""
    ss = 4
    n = size * ss
    y, x = np.mgrid[0:n, 0:n].astype(np.float32)
    u = (x + 0.5 - n / 2) / (n / 2 * (1 - margin))
    v = (y + 0.5 - n / 2) / (n / 2 * (1 - margin))
    if kind == "round":
        inside = u * u + v * v <= 1
    elif kind == "squircle":
        inside = np.abs(u) ** 4 + np.abs(v) ** 4 <= 1
    elif kind == "rounded":
        r = 0.44
        qx, qy = np.maximum(np.abs(u) - (1 - r), 0), np.maximum(np.abs(v) - (1 - r), 0)
        inside = qx * qx + qy * qy <= r * r
    else:
        inside = np.ones((n, n), bool)
    m = Image.fromarray((inside * 255).astype(np.uint8), "L")
    return m.resize((size, size), Image.BOX)


def with_shadow(img, offset=0.012, blur=0.016, strength=0.38):
    """Soft Material-style shadow under img's alpha (keeps transparency elsewhere)."""
    n = img.width
    a = img.getchannel("A")
    sh = ImageChops.offset(a, 0, int(n * offset)).filter(ImageFilter.GaussianBlur(n * blur))
    sh = sh.point(lambda v: int(v * strength))
    base = Image.new("RGBA", img.size, (0, 0, 0, 0))
    base.putalpha(sh)
    base.alpha_composite(img)
    return base


def sigil_on(bg, sig, frac, shadow=True, dy=0.0):
    """bg (RGB size x size) with the sigil scaled to `frac` of its width, centred."""
    n = bg.width
    out = bg.convert("RGBA")
    s = sig.crop((12, 12, S - 12, S - 12))
    sz = int(n * frac)
    s = s.resize((sz, sz), Image.LANCZOS)
    layer = Image.new("RGBA", out.size, (0, 0, 0, 0))
    layer.alpha_composite(s, ((n - sz) // 2, int((n - sz) / 2 + n * dy)))
    if shadow:
        layer = with_shadow(layer, offset=0.014, blur=0.014, strength=0.6)
    out.alpha_composite(layer)
    return out


def to_size(img, n):
    return img.resize((n, n), Image.LANCZOS)


# ---------------------------------------------------------------- pixel art (16 and 32)

PAL = {
    ".": None, "k": (14, 11, 11), "i": (206, 200, 190), "d": (116, 112, 108),
    "g": (236, 196, 110), "o": (150, 100, 40), "r": (214, 38, 38), "R": (112, 10, 16),
    "h": (255, 168, 160),
}
# 16x16, hand authored: iron cross with a gold hub and a crimson heart-stone (light from
# the upper left).  The ring is dropped at this size; the cross and the gem carry it.
ART16 = [
    ".....kkkkkk.....",
    ".....kiiidk.....",
    "......kidk......",
    "......kidk......",
    "......kidk......",
    "kk...kkkkkk...kk",
    "kikkkkggggkkkikk"[:0] or "kikkk" + "kggggk" + "kkkik",
    "kiiii" + "kghrgk" + "iiiik",
    "kdddd" + "kgrRgk" + "ddddk",
    "kdkkk" + "kooook" + "kkkdk",
    "kk...kkkkkk...kk",
    "......kidk......",
    "......kidk......",
    "......kidk......",
    ".....kiiidk.....",
    ".....kkkkkk.....",
]


def art16():
    img = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    for y, row in enumerate(ART16):
        assert len(row) == 16, (y, row)
        for x, ch in enumerate(row):
            if PAL[ch]:
                img.putpixel((x, y), PAL[ch] + (255,))
    return img


def _hard(mask):
    """Area-average a 1024 mask to 32x32 and threshold to 1 bit."""
    return np.asarray(mask.resize((32, 32), Image.BOX)) >= 110


def art32(masks):
    """32x32: the sigil's regions reduced to hard 1-bit masks, then shaded with a small
    fixed palette: 1 px outline, light edge top-left, dark edge bottom-right."""
    ring, arms, hub, gem = (_hard(masks[k]) for k in ("ring", "arms", "hub", "gem"))
    groove = _hard(masks["grooves"].filter(ImageFilter.MaxFilter(31)))
    shape = ring | arms | hub
    pad = np.pad(shape, 1)
    outl = np.zeros_like(shape)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            outl |= pad[1 + dy:33 + dy, 1 + dx:33 + dx]

    def shifted(m, dy, dx):
        p_ = np.pad(m, 1)
        return p_[1 - dy:33 - dy, 1 - dx:33 - dx]

    def shade(m, light, mid, dark):
        """Highlight where the top-left neighbour is outside m, shadow where the
        bottom-right neighbour is."""
        lit = m & ~shifted(m, 1, 1)      # pixel above-left empty
        shd = m & ~shifted(m, -1, -1)    # pixel below-right empty
        return {"lit": (lit, light), "shd": (shd & ~lit, dark), "mid": (m, mid)}

    img = np.zeros((32, 32, 4), np.uint8)

    def put(m, colour):
        img[m] = colour + (255,)

    put(outl, PAL["k"])
    gold_l, gold_m, gold_d = PAL["g"], (200, 150, 70), PAL["o"]
    iron_l, iron_m, iron_d = PAL["i"], (160, 156, 148), PAL["d"]
    for m, (l, md, dk) in ((ring & ~arms, (gold_l, gold_m, gold_d)),
                           (arms, (iron_l, iron_m, iron_d)),
                           (hub, (gold_l, gold_m, gold_d))):
        sh = shade(m, l, md, dk)
        put(sh["mid"][0], md)
        put(sh["lit"][0], l)
        put(sh["shd"][0], dk)
    put(groove & arms & ~hub, (70, 66, 66))
    # the gem sits on the hub: outline it, then fill
    gpad = np.pad(gem, 1)
    gout = np.zeros_like(gem)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            if dx == 0 or dy == 0:
                gout |= gpad[1 + dy:33 + dy, 1 + dx:33 + dx]
    put(gout & ~gem, PAL["k"])
    put(gem, PAL["r"])
    lo = gem & ~shifted(gem, -1, -1)
    put(lo, PAL["R"])
    hl = gem & ~shifted(gem, 1, 1)
    put(hl, PAL["h"])
    return Image.fromarray(img, "RGBA")


# ---------------------------------------------------------------- writers


def png_bytes(img):
    b = io.BytesIO()
    img.save(b, "PNG", optimize=True)
    return b.getvalue()


def save(img, path):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png_bytes(img))


def write_ico(path, images):
    """Multi-size .ico with PNG-compressed entries (Vista+, what windres/Explorer expect)."""
    blobs = [(im.width, png_bytes(im)) for im in images]
    head = struct.pack("<HHH", 0, 1, len(blobs))
    off = 6 + 16 * len(blobs)
    ent, data = b"", b""
    for w, blob in blobs:
        ent += struct.pack("<BBBBHHII", w % 256, w % 256, 0, 0, 1, 32, len(blob), off + len(data))
        data += blob
    path.write_bytes(head + ent + data)


def write_header(img64):
    raw = img64.convert("RGBA").tobytes()
    lines = ["// Generated by tools/make_app_icons.py -- do not edit.",
             "// 64x64 RGBA window icon (original art), for SDL_SetWindowIcon.",
             "#pragma once", "static const unsigned char kAppIcon64[64 * 64 * 4] = {"]
    for i in range(0, len(raw), 24):
        lines.append("    " + ",".join(str(b) for b in raw[i:i + 24]) + ",")
    lines.append("};")
    HEADER.parent.mkdir(parents=True, exist_ok=True)
    HEADER.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


# ---------------------------------------------------------------- main build


def build(sheet_path):
    sig, masks = sigil()
    mono = sigil_mono(masks)
    stone = stone_background()
    files = []  # (path relative to REPO, description)

    def rec(path, desc, created="2026-12-08"):
        files.append((path.relative_to(REPO).as_posix(), desc, created))

    # --- desktop PNGs
    for n in (512, 256, 128, 64, 48):
        p = OUT / f"icon_{n}.png"
        save(to_size(sig, n), p)
        rec(p, f"Itinerant Tale app icon (iron sigil on transparency), {n}x{n}")
    i32, i16 = art32(masks), art16()
    save(i32, OUT / "icon_32.png")
    rec(OUT / "icon_32.png", "App icon, 32x32 pixel art (small fixed palette, 1-bit alpha)")
    save(i16, OUT / "icon_16.png")
    rec(OUT / "icon_16.png", "App icon, 16x16 hand-authored pixel art (1-bit alpha)")

    # --- .ico: 16 and 32 are the pixel art; 20/24/40 are made from the 16/32 art by
    # nearest-neighbour-free resampling of the big art (they sit between pixel-art sizes)
    ico_imgs = []
    for n in (16, 20, 24, 32, 40, 48, 64, 128, 256):
        ico_imgs.append(i16 if n == 16 else i32 if n == 32 else to_size(sig, n))
    write_ico(OUT / "itinerant_tale.ico", ico_imgs)
    rec(OUT / "itinerant_tale.ico", "Windows icon: 16,20,24,32,40,48,64,128,256 (PNG-compressed entries)")

    # --- store / release 512: full-square stone background, no rounding, no shadow
    store = sigil_on(to_size(stone, 512), sig, 0.78, shadow=True).convert("RGB")
    save(store, OUT / "store_512.png")
    rec(OUT / "store_512.png", "Store/release icon 512x512: iron sigil on weathered stone, full square")

    # --- Android adaptive layers (108dp canvas at xxxhdpi = 432 px)
    A = 432
    fg_frac = 66 / 108 * 0.98  # sigil diameter fits the 66dp safe-zone circle
    fg = Image.new("RGBA", (A, A), (0, 0, 0, 0))
    sz = int(A * fg_frac)
    s = sig.crop((12, 12, S - 12, S - 12)).resize((sz, sz), Image.LANCZOS)
    fg.alpha_composite(s, ((A - sz) // 2, (A - sz) // 2))
    fg = with_shadow(fg, offset=0.012, blur=0.012, strength=0.6)
    save(fg, RES / "drawable-nodpi" / "ic_launcher_foreground.png")
    rec(RES / "drawable-nodpi" / "ic_launcher_foreground.png",
        "Android adaptive icon foreground 432x432: sigil in the 66dp safe zone, soft shadow")
    save(to_size(stone, A), RES / "drawable-nodpi" / "ic_launcher_background.png")
    rec(RES / "drawable-nodpi" / "ic_launcher_background.png",
        "Android adaptive icon background 432x432: full-bleed weathered stone, vignette")
    mo = Image.new("RGBA", (A, A), (0, 0, 0, 0))
    mo.alpha_composite(mono.crop((12, 12, S - 12, S - 12)).resize((sz, sz), Image.LANCZOS),
                       ((A - sz) // 2, (A - sz) // 2))
    save(mo, RES / "drawable-nodpi" / "ic_launcher_monochrome.png")
    rec(RES / "drawable-nodpi" / "ic_launcher_monochrome.png",
        "Android 13 themed-icon monochrome layer 432x432: one-colour sigil silhouette")
    xml = ('<?xml version="1.0" encoding="utf-8"?>\n'
           '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
           '    <background android:drawable="@drawable/ic_launcher_background" />\n'
           '    <foreground android:drawable="@drawable/ic_launcher_foreground" />\n'
           '    <monochrome android:drawable="@drawable/ic_launcher_monochrome" />\n'
           '</adaptive-icon>\n')
    d = RES / "mipmap-anydpi-v26"
    d.mkdir(parents=True, exist_ok=True)
    for name in ("ic_launcher.xml", "ic_launcher_round.xml"):
        (d / name).write_text(xml, encoding="utf-8", newline="\n")
        rec(d / name, "Android adaptive icon definition (background, foreground, monochrome)")

    # --- legacy launcher PNGs: background baked into a shape with ~8% margin + soft shadow
    big_sq = 1024
    stone_big = stone_background(big_sq)
    for dens, n in (("mdpi", 48), ("hdpi", 72), ("xhdpi", 96), ("xxhdpi", 144), ("xxxhdpi", 192)):
        for kind, fname in (("rounded", "ic_launcher.png"), ("round", "ic_launcher_round.png")):
            m = shape_mask(big_sq, kind, margin=0.16)  # 8% each side
            body = sigil_on(stone_big, sig, 0.62 * 0.84, shadow=True)
            body.putalpha(m)
            # a slim light rim so the plate reads on dark launchers
            rim = ImageChops.subtract(m, m.filter(ImageFilter.MinFilter(9)))
            body.paste(Image.new("RGBA", body.size, (255, 240, 210, 40)), (0, 0), rim)
            body = with_shadow(body, offset=0.012, blur=0.012, strength=0.4)
            p = RES / f"mipmap-{dens}" / fname
            save(to_size(body, n), p)
            rec(p, f"Android legacy launcher icon {n}x{n} ({'rounded square' if kind == 'rounded' else 'circle'}, stone background baked in)")
    # --- Android TV home-screen banner (320x180 at xhdpi): sigil on stone, centred
    bw, bh = 320, 180
    side = to_size(stone, bw)  # a square stone, then the banner's middle band
    banner = side.crop((0, (bw - bh) // 2, bw, (bw - bh) // 2 + bh)).convert("RGBA")
    bs = int(bh * 0.84)
    banner.alpha_composite(with_shadow(to_size(sig, bs), offset=0.012, blur=0.012, strength=0.5),
                           ((bw - bs) // 2, (bh - bs) // 2))
    p = RES / "drawable-xhdpi" / "banner.png"
    save(banner.convert("RGB"), p)
    rec(p, "Android TV launcher banner 320x180: iron sigil on weathered stone", "2026-12-12")

    ps = ANDROID_MAIN / "ic_launcher-playstore.png"
    save(store, ps)
    rec(ps, "Google Play listing icon 512x512: full square, no rounding, no shadow")

    write_header(to_size(sig, 64))
    update_manifest(files)

    if sheet_path:
        make_sheet(sheet_path, sig, i32, i16, stone, fg, mo, store, to_size(stone, A))
    print(f"wrote {len(files)} assets")


def update_manifest(files):
    begin, end = "# BEGIN tools/make_app_icons.py\n", "# END tools/make_app_icons.py\n"
    block = begin
    for path, desc, created in files:
        rel = path[len("assets/"):]
        block += ("\n[[asset]]\n"
                  f'path = "{rel}"\n'
                  'origin = "original"\n'
                  'author = "Itinerant-Tale project (procedural, tools/make_app_icons.py)"\n'
                  'license = "GPL-3.0-or-later"\n'
                  f"created = {created}\n"
                  f'description = "{desc}"\n')
    block += end
    txt = MANIFEST.read_text(encoding="utf-8")
    if begin in txt:
        a, b = txt.index(begin), txt.index(end) + len(end)
        txt = txt[:a] + block + txt[b:]
    else:
        txt = txt.rstrip("\n") + "\n\n" + block
    MANIFEST.write_text(txt, encoding="utf-8", newline="\n")


# ---------------------------------------------------------------- contact sheet


def adaptive_masked(bg, fg, mono_layer, kind, n=160):
    """What a launcher shows: the middle 72/108 of the layers under the shape mask."""
    a = bg.width
    comp = bg.convert("RGBA")
    comp.alpha_composite(fg)
    c = int(a * (108 - 72) / 108 / 2)
    comp = comp.crop((c, c, a - c, a - c)).resize((n, n), Image.LANCZOS)
    comp.putalpha(shape_mask(n, kind))
    return comp


def neighbour(n, kind, colour, glyph):
    img = Image.new("RGBA", (n, n), colour + (255,))
    d = ImageDraw.Draw(img)
    if glyph == "circle":
        d.ellipse((n * .3, n * .3, n * .7, n * .7), fill=(255, 255, 255, 235))
    else:
        d.polygon([(n * .5, n * .26), (n * .74, n * .72), (n * .26, n * .72)], fill=(255, 255, 255, 235))
    img.putalpha(shape_mask(n, kind))
    return img


def make_sheet(path, sig, i32, i16, stone, fg, mo, store, bgA):
    W, H = 1180, 980
    sh = Image.new("RGBA", (W, H), (30, 28, 32, 255))
    d = ImageDraw.Draw(sh)
    txt = (225, 215, 195, 255)

    def label(x, y, s):
        d.text((x, y), s, fill=txt)

    # row 1: desktop sizes on dark and light, 1:1 and 4x nearest for the small art
    label(16, 10, "Desktop PNGs on dark / light (512 shown at 256)")
    x = 16
    for n in (512, 128, 64, 48, 32, 16):
        im = to_size(sig, n) if n > 32 else (i32 if n == 32 else i16)
        shown = to_size(im, 256) if n == 512 else im
        for row, bgc in enumerate(((20, 18, 22, 255), (232, 232, 238, 255))):
            tile = Image.new("RGBA", (shown.width + 8, shown.height + 8), bgc)
            tile.alpha_composite(shown, (4, 4))
            sh.alpha_composite(tile, (x, 30 + row * 280))
        x += shown.width + 16
    # pixel-art zoom
    label(16, 592, "16 and 32 px pixel art, 8x / 6x nearest")
    sh.alpha_composite(i16.resize((128, 128), Image.NEAREST), (16, 610))
    sh.alpha_composite(i32.resize((192, 192), Image.NEAREST), (160, 610))
    # taskbar-ish strip at real size
    label(380, 592, "real size: 16 / 32 / 48 on dark and light")
    ix = 380
    for im in (i16, i32, to_size(sig, 48)):
        for row, bgc in enumerate(((20, 18, 22, 255), (232, 232, 238, 255))):
            t = Image.new("RGBA", (im.width + 12, im.height + 12), bgc)
            t.alpha_composite(im, (6, 6))
            sh.alpha_composite(t, (ix, 610 + row * 70))
        ix += im.width + 24
    # layers
    label(560, 592, "adaptive layers: background / foreground / monochrome (on grey)")
    lx = 560
    for im in (bgA, fg, mo):
        t = Image.new("RGBA", (130, 130), (120, 120, 126, 255))
        t.alpha_composite(im.convert("RGBA").resize((130, 130), Image.LANCZOS))
        sh.alpha_composite(t, (lx, 610))
        lx += 138
    # play store
    label(1000, 592, "Play 512")
    sh.alpha_composite(store.convert("RGBA").resize((130, 130), Image.LANCZOS), (1000, 610))

    # launcher masks with neighbours, on a wallpaper-ish gradient
    label(16, 780, "Launcher masks: circle / squircle / rounded square (sigil among plain neighbours)")
    cols = [(52, 120, 200), (60, 160, 90), (200, 120, 40), (150, 70, 170)]
    y0 = 800
    for r, kind in enumerate(("round", "squircle", "rounded")):
        x = 16 + r * 390
        wall = Image.new("RGBA", (380, 170), (70, 90, 120, 255))
        wd = ImageDraw.Draw(wall)
        for i in range(170):
            wd.line([(0, i), (380, i)], fill=(60 + i // 4, 80 + i // 5, 120 - i // 6, 255))
        n = 100
        order = [neighbour(n, kind, cols[0], "circle"), adaptive_masked(bgA, fg, mo, kind, n),
                 neighbour(n, kind, cols[1], "tri")]
        for k, ic in enumerate(order):
            wall.alpha_composite(with_shadow(ic, 0.02, 0.025, 0.35), (10 + k * 122, 28))
        sh.alpha_composite(wall, (x, y0))
    # legacy PNGs
    label(16, 975 - 16, "")
    sh.save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sheet", help="also write a contact sheet PNG here")
    a = ap.parse_args()
    build(a.sheet)


if __name__ == "__main__":
    sys.exit(main())
