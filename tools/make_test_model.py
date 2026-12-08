#!/usr/bin/env python3
"""Generate the original test models (assets/texture_packs/test-checker/models/).

    python -I tools/make_test_model.py

Two models:

- A weapon (below).
- A mannequin for Ashley (character model OBJ/00.SHP): a capsule along
  each of his bones that carries geometry, coloured per bone, bound to the
  SHP's own rest pose (every bone along +X from its parent's end). Its only
  game-derived facts are the skeleton and the key, read from the user's own
  dump (game_assets/model_dump/<key>.gltf, tools/dump_models.py; made from the
  disc in ISO/ if missing). So the mannequin is built into the ignored
  game_assets/texture_packs/test-mannequin/ and never committed
  (`--mannequin` builds only it).

A broadsword built from lathed parts (pommel, grip, crossguard, a
diamond-section blade), about 1000 triangles, with a 256x256 texture atlas
drawn here: steel with the weapon's key printed along the blade in the hand-made
3x5 font of tools/make_test_texture_pack.py, wrapped leather, gold. Nothing
comes from the game: the only game-derived facts are the key (the hash naming
the weapon it replaces, the Wine Cellar's sword, OBJ/10.WEP) and the rough
length and orientation every dumped weapon shares (tools/dump_models.py: blade
along +X from the hand at the origin, 1 game unit = 1 cm).

Also writes this script's block in assets/MANIFEST.toml.
"""

from __future__ import annotations

import argparse
import base64
import json
import math
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import make_test_texture_pack as tp  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "assets" / "texture_packs" / "test-checker" / "models"
KEY = "95860e76b39dec9f"  # the Wine Cellar's sword (OBJ/10.WEP)
TEX = "test_sword.png"
ASHLEY = "df3a17818aa91039"  # Ashley's content key (OBJ/00.SHP)
MTEX = "test_mannequin.png"
DUMP = ROOT / "game_assets" / "model_dump"
BEGIN = "# BEGIN tools/make_test_model.py (generated; do not edit by hand)"
END = "# END tools/make_test_model.py"
W = H = 256


def texture() -> bytearray:
    """The atlas: v 0-64 steel (blade), 64-128 leather (grip), 128-192 gold."""
    img = bytearray(W * H * 3)

    def put(x, y, c):
        img[(y * W + x) * 3:(y * W + x) * 3 + 3] = bytes(c)

    for y in range(H):
        for x in range(W):
            if y < 64:  # steel: a sheen across each face, a darker fuller line
                f = (y % 16) / 15.0
                k = 150 + int(80 * math.sin(f * math.pi))
                c = (k - 10, k, k + 15) if abs((y % 16) - 7.5) > 1 else (90, 95, 110)
            elif y < 128:  # leather with a diagonal wrap
                c = (110, 62, 30) if ((x + y) // 6) % 2 else (70, 38, 18)
            elif y < 192:  # gold, faint checks
                c = (220, 170, 50) if ((x // 16) + (y // 16)) % 2 else (190, 140, 35)
            else:
                c = (40, 40, 40)
            put(x, y, c)
    # The key along each of the blade's four faces, 2x the 3x5 font.
    for row in range(4):
        y0 = row * 16 + 3
        for i, ch in enumerate(KEY):
            for gy, bits in enumerate(tp.FONT[ch]):
                for gx, bit in enumerate(bits):
                    if bit == "1":
                        for sy in range(2):
                            for sx in range(2):
                                put(60 + (i * 4 + gx) * 2 + sx, y0 + gy * 2 + sy, (20, 20, 30))
    return img


def lathe(point, n_s, n_a, uv_band, cap=True):
    """Triangles of a surface of revolution: point(s, a) for s, a in [0, 1]
    gives a position; quads between rings, fans closing both ends. Each
    corner carries (position, uv) with uv in the atlas band (v0, v1)."""
    v0, v1 = uv_band
    rings = [[point(i / n_s, j / n_a) for j in range(n_a + 1)] for i in range(n_s + 1)]
    uv = lambda i, j: (i / n_s, (v0 + (v1 - v0) * j / n_a) / H)  # noqa: E731
    tris = []
    for i in range(n_s):
        for j in range(n_a):
            a, b = (rings[i][j], uv(i, j)), (rings[i + 1][j], uv(i + 1, j))
            c, d = (rings[i + 1][j + 1], uv(i + 1, j + 1)), (rings[i][j + 1], uv(i, j + 1))
            tris += [(a, b, c), (a, c, d)]
    if cap:
        for i in (0, n_s):
            ctr = [sum(p[k] for p in rings[i][:n_a]) / n_a for k in range(3)]
            for j in range(n_a):
                tris.append(((ctr, uv(i, 0)), (rings[i][j], uv(i, j)), (rings[i][j + 1], uv(i, j + 1))))
    return tris


def outward(tris):
    """Winds each triangle counter-clockwise seen from outside (the part is
    convex: outside is away from its centre)."""
    pts = [p for t in tris for p, _ in t]
    c = [sum(p[k] for p in pts) / len(pts) for k in range(3)]
    out = []
    for t in tris:
        (p0, _), (p1, _), (p2, _) = t
        e1 = [p1[k] - p0[k] for k in range(3)]
        e2 = [p2[k] - p0[k] for k in range(3)]
        n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]]
        m = [(p0[k] + p1[k] + p2[k]) / 3 - c[k] for k in range(3)]
        if sum(n[k] * m[k] for k in range(3)) < 0:
            t = (t[0], t[2], t[1])
        out.append(t)
    return out


def sword():
    """[(triangles, bone)]: grip and pommel on the grip's bone (1), guard and
    blade on the blade's (2), as the original's groups are."""
    tau = 2 * math.pi
    parts = []
    # Pommel: a ball at the end of the grip.
    parts.append((lathe(lambda s, a: (-0.50 + 0.10 * s, 0.05 * math.sin(math.pi * s) * math.cos(tau * a),
                                      0.05 * math.sin(math.pi * s) * math.sin(tau * a)), 8, 12, (128, 160)), 1))
    # Grip: a slightly swelling cylinder.
    parts.append((lathe(lambda s, a: (-0.41 + 0.77 * s,
                                      (0.03 + 0.006 * math.sin(math.pi * s)) * math.cos(tau * a),
                                      (0.03 + 0.006 * math.sin(math.pi * s)) * math.sin(tau * a)),
                        16, 12, (64, 128)), 1))
    # Crossguard: along Y at x = 0.37 (just past the blade bone's origin), flaring at the tips.
    parts.append((lathe(lambda s, a: (0.37 + (0.03 + 0.02 * (2 * s - 1) ** 4) * math.cos(tau * a),
                                      -0.34 + 0.68 * s,
                                      (0.025 + 0.015 * (2 * s - 1) ** 4) * math.sin(tau * a)),
                        12, 10, (160, 192)), 2))
    # Blade: a diamond section (edges at +-Y, flats towards +-Z), straight,
    # tapering to a point over its last 0.3 m.
    def blade(s, a):
        x = 0.38 + 1.80 * s
        taper = 1.0 if s < 0.84 else max(0.0, (1.0 - s) / 0.16)
        half_w = (0.10 - 0.02 * s) * taper
        half_t = 0.016 * max(taper, 0.05)
        ang = tau * a
        return (x, half_w * math.cos(ang), half_t * math.sin(ang))
    parts.append((lathe(blade, 24, 4, (0, 64), cap=True), 2))
    return [(t, bone) for p, bone in parts for t in outward(p)]


def gltf(tris):
    pos, nrm, uvs, jnt = [], [], [], []
    for ((p0, t0), (p1, t1), (p2, t2)), bone in tris:
        e1 = [p1[k] - p0[k] for k in range(3)]
        e2 = [p2[k] - p0[k] for k in range(3)]
        n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]]
        ln = math.sqrt(sum(c * c for c in n)) or 1.0
        for p, t in ((p0, t0), (p1, t1), (p2, t2)):
            pos.append(p)
            nrm.append([c / ln for c in n])
            uvs.append(t)
            jnt.append(bone)
    cnt = len(pos)
    # The skeleton tools/dump_models.py writes for this sword: joints
    # bone0..bone2, the blade's (bone2) 0.35 m along X (the grip's length).
    org = [(0.0, 0.0, 0.0), (0.0, 0.0, 0.0), (0.35, 0.0, 0.0)]
    ibm = [c for o in org for c in (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -o[0], -o[1], -o[2], 1)]
    blob = (struct.pack(f"<{3 * cnt}f", *[c for p in pos for c in p])
            + struct.pack(f"<{3 * cnt}f", *[c for p in nrm for c in p])
            + struct.pack(f"<{2 * cnt}f", *[c for p in uvs for c in p])
            + struct.pack(f"<{4 * cnt}B", *[c for j in jnt for c in (j, 0, 0, 0)])
            + struct.pack(f"<{4 * cnt}f", *[c for _ in jnt for c in (1.0, 0.0, 0.0, 0.0)])
            + struct.pack(f"<{len(ibm)}f", *ibm))
    g = {
        "asset": {"version": "2.0", "generator": "Itinerant-Tale tools/make_test_model.py"},
        "scene": 0, "scenes": [{"nodes": [0, 1]}],
        "nodes": [{"name": "test_sword", "mesh": 0, "skin": 0},
                  {"name": "bone0", "children": [2]}, {"name": "bone1", "children": [3]},
                  {"name": "bone2", "translation": [0.35, 0.0, 0.0]}],
        "skins": [{"joints": [1, 2, 3], "inverseBindMatrices": 5, "skeleton": 1}],
        "meshes": [{"name": "test_sword", "primitives": [{
            "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2, "JOINTS_0": 3, "WEIGHTS_0": 4},
            "material": 0, "mode": 4}]}],
        "materials": [{"name": "test_sword", "pbrMetallicRoughness": {
            "baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 1.0}}],
        "textures": [{"source": 0, "sampler": 0}],
        "samplers": [{"magFilter": 9729, "minFilter": 9729}],
        "images": [{"uri": TEX}],
        # (Embedded: .bin is a disc-image extension the repo never takes.)
        "buffers": [{"uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode(),
                     "byteLength": len(blob)}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": 0, "byteLength": 12 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 12 * cnt, "byteLength": 12 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 24 * cnt, "byteLength": 8 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 32 * cnt, "byteLength": 4 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 36 * cnt, "byteLength": 16 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 52 * cnt, "byteLength": 4 * len(ibm)}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": cnt, "type": "VEC3",
             "min": [min(p[k] for p in pos) for k in range(3)],
             "max": [max(p[k] for p in pos) for k in range(3)]},
            {"bufferView": 1, "componentType": 5126, "count": cnt, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": cnt, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5121, "count": cnt, "type": "VEC4"},
            {"bufferView": 4, "componentType": 5126, "count": cnt, "type": "VEC4"},
            {"bufferView": 5, "componentType": 5126, "count": 3, "type": "MAT4"}],
    }
    return g, blob


def mannequin_texture() -> bytearray:
    """8 bands of 32 rows, one colour each (a bone's band is its index mod
    8), with a light grid and, in band 0, the key."""
    cols = [(200, 60, 50), (60, 150, 200), (230, 190, 60), (80, 170, 90),
            (170, 90, 190), (230, 130, 50), (90, 90, 210), (200, 200, 200)]
    img = bytearray(W * H * 3)
    for y in range(H):
        for x in range(W):
            c = cols[y // 32]
            if x % 32 < 2 or y % 32 < 2:
                c = tuple(min(255, k + 50) for k in c)
            img[(y * W + x) * 3:(y * W + x) * 3 + 3] = bytes(c)
    for i, ch in enumerate(ASHLEY):
        for gy, bits in enumerate(tp.FONT[ch]):
            for gx, bit in enumerate(bits):
                if bit == "1":
                    for sy in range(2):
                        for sx in range(2):
                            x, y = 40 + (i * 4 + gx) * 2 + sx, 10 + gy * 2 + sy
                            img[(y * W + x) * 3:(y * W + x) * 3 + 3] = bytes((20, 20, 30))
    return img


def skeleton():
    """[(bone, origin x in metres, length in metres, carries vertices)]
    from the dump of Ashley's model: joint "bone<N>" nodes (translations
    from the parent) and the mesh's JOINTS_0."""
    g = json.loads((DUMP / f"{ASHLEY}.gltf").read_text(encoding="utf-8"))
    blob = (DUMP / f"{ASHLEY}.bin").read_bytes()
    nodes = g["nodes"]
    joints = g["skins"][0]["joints"]
    parent = {c: i for i, n in enumerate(nodes) for c in n.get("children", [])}
    used = set()
    for prim in g["meshes"][0]["primitives"]:
        a = g["accessors"][prim["attributes"]["JOINTS_0"]]
        v = g["bufferViews"][a["bufferView"]]
        used |= set(blob[v["byteOffset"]:v["byteOffset"] + 4 * a["count"]:4])

    def world(i):
        x = 0.0
        while i is not None:
            x += nodes[i].get("translation", [0, 0, 0])[0]
            i = parent.get(i)
        return x
    out = []
    for j, ni in enumerate(joints):
        b = int(nodes[ni]["name"][4:])
        length = -nodes[ni].get("extras", {}).get("length", 0) / 100.0  # (SHP lengths are negative)
        out.append((b, world(ni), length, j in used))
    return out


def mannequin():
    """[(triangles, bone)]: a capsule per bone that carries vertices, from
    its origin along +X over its length (a ball for a short one)."""
    tau = 2 * math.pi
    parts = []
    for b, x0, length, used in skeleton():
        if not used:
            continue
        L = max(length, 0.0)
        R = min(max(0.3 * L, 0.09), 0.2)
        if L < 0.2:  # a ball
            L, x0 = 2 * R, x0 - R + max(length, 0.0) / 2
        band = (32 * (b % 8) + 4, 32 * (b % 8) + 28)

        def cap(s, a, x0=x0, L=L, R=R):
            r = R * max(math.sin(math.pi * s), 0.0) ** 0.5
            return (x0 + L * s, r * math.cos(tau * a), r * math.sin(tau * a))
        parts.append((lathe(cap, 10, 10, band, cap=False), b))
    return [(t, bone) for p, bone in parts for t in outward(p)]


def mannequin_gltf(tris):
    """The mannequin's glTF: skinned to joints bone0.. at the SHP's rest
    pose (each inverse bind matrix undoes its origin), as the dump is."""
    sk = skeleton()
    pos, nrm, uvs, jnt = [], [], [], []
    for ((p0, t0), (p1, t1), (p2, t2)), bone in tris:
        e1 = [p1[k] - p0[k] for k in range(3)]
        e2 = [p2[k] - p0[k] for k in range(3)]
        n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]]
        ln = math.sqrt(sum(c * c for c in n)) or 1.0
        for p, t in ((p0, t0), (p1, t1), (p2, t2)):
            pos.append(p)
            nrm.append([c / ln for c in n])
            uvs.append(t)
            jnt.append(bone)
    cnt = len(pos)
    nb = len(sk)
    ibm = [c for _, x, _, _ in sk for c in (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -x, 0, 0, 1)]
    blob = (struct.pack(f"<{3 * cnt}f", *[c for p in pos for c in p])
            + struct.pack(f"<{3 * cnt}f", *[c for p in nrm for c in p])
            + struct.pack(f"<{2 * cnt}f", *[c for p in uvs for c in p])
            + struct.pack(f"<{4 * cnt}B", *[c for j in jnt for c in (j, 0, 0, 0)])
            + struct.pack(f"<{4 * cnt}f", *[c for _ in jnt for c in (1.0, 0.0, 0.0, 0.0)])
            + struct.pack(f"<{len(ibm)}f", *ibm))
    # Joints as a flat list (each at its rest origin; the hierarchy is the
    # game's, which the runtime reads from RAM).
    nodes = [{"name": "test_mannequin", "mesh": 0, "skin": 0}] + [
        {"name": f"bone{b}", "translation": [x, 0.0, 0.0]} for b, x, _, _ in sk]
    g = {
        "asset": {"version": "2.0", "generator": "Itinerant-Tale tools/make_test_model.py"},
        "scene": 0, "scenes": [{"nodes": list(range(nb + 1))}],
        "nodes": nodes,
        "skins": [{"joints": list(range(1, nb + 1)), "inverseBindMatrices": 5}],
        "meshes": [{"name": "test_mannequin", "primitives": [{
            "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2, "JOINTS_0": 3, "WEIGHTS_0": 4},
            "material": 0, "mode": 4}]}],
        "materials": [{"name": "test_mannequin", "pbrMetallicRoughness": {
            "baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 1.0}}],
        "textures": [{"source": 0, "sampler": 0}],
        "samplers": [{"magFilter": 9728, "minFilter": 9728}],
        "images": [{"uri": MTEX}],
        "buffers": [{"uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode(),
                     "byteLength": len(blob)}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": 0, "byteLength": 12 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 12 * cnt, "byteLength": 12 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 24 * cnt, "byteLength": 8 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 32 * cnt, "byteLength": 4 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 36 * cnt, "byteLength": 16 * cnt, "target": 34962},
            {"buffer": 0, "byteOffset": 52 * cnt, "byteLength": 4 * len(ibm)}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": cnt, "type": "VEC3",
             "min": [min(p[k] for p in pos) for k in range(3)],
             "max": [max(p[k] for p in pos) for k in range(3)]},
            {"bufferView": 1, "componentType": 5126, "count": cnt, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": cnt, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5121, "count": cnt, "type": "VEC4"},
            {"bufferView": 4, "componentType": 5126, "count": cnt, "type": "VEC4"},
            {"bufferView": 5, "componentType": 5126, "count": nb, "type": "MAT4"}],
    }
    return g


def write_manifest(files):
    """This script's block in assets/MANIFEST.toml: make_test_texture_pack.py's
    writer with this script's markers, then this script named as the author."""
    saved = tp.BEGIN, tp.END
    tp.BEGIN, tp.END = BEGIN, END
    try:
        tp.write_manifest(files)
    finally:
        tp.BEGIN, tp.END = saved
    text = tp.MANIFEST.read_text(encoding="utf-8")
    a, b = text.index(BEGIN), text.index(END)
    block = text[a:b].replace("tools/make_test_texture_pack.py)", "tools/make_test_model.py)")
    tp.MANIFEST.write_text(text[:a] + block + text[b:], encoding="utf-8", newline="\n")


MPACK = ROOT / "game_assets" / "texture_packs" / "test-mannequin" / "models"


def ensure_dump() -> bool:
    """The user's dump of Ashley's model, made from the disc if missing."""
    if (DUMP / f"{ASHLEY}.gltf").exists():
        return True
    import glob
    import subprocess
    discs = sorted(glob.glob(str(ROOT / "ISO" / "*(USA).cue")) + glob.glob(str(ROOT / "ISO" / "*(USA).bin")))
    if not discs:
        return False
    subprocess.run([sys.executable, "-I", str(ROOT / "tools" / "dump_models.py"), discs[0],
                    "--files", "00.SHP", "--kinds", "character"], check=False)
    return (DUMP / f"{ASHLEY}.gltf").exists()


def make_mannequin() -> bool:
    """The mannequin pack, built locally into game_assets/ (ignored, never
    committed): its skeleton (bone lengths, which bones carry vertices) is
    read from the user's own disc, so it is not a shipped asset. Pack:
    PS1_TEXTURE_PACKS_DIR=game_assets/texture_packs PS1_TEXTURE_PACK=test-mannequin."""
    if not ensure_dump():
        print("no dump of Ashley's model and no disc image in ISO/: mannequin not made")
        return False
    MPACK.mkdir(parents=True, exist_ok=True)
    mt = mannequin()
    (MPACK / f"{ASHLEY}.gltf").write_text(json.dumps(mannequin_gltf(mt), indent=1) + "\n",
                                          encoding="utf-8", newline="\n")
    (MPACK / MTEX).write_bytes(tp.png(W, H, mannequin_texture()))
    print(f"wrote {MPACK / (ASHLEY + '.gltf')} ({len(mt)} triangles), {MTEX}")
    return True


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--mannequin", action="store_true",
                    help="only build the local mannequin pack (game_assets/texture_packs/test-mannequin)")
    args = ap.parse_args(argv)
    if args.mannequin:
        return 0 if make_mannequin() else 1
    OUT.mkdir(parents=True, exist_ok=True)
    tris = sword()
    g, blob = gltf(tris)
    (OUT / f"{KEY}.bin").unlink(missing_ok=True)
    (OUT / f"{KEY}.gltf").write_text(json.dumps(g, indent=1) + "\n", encoding="utf-8", newline="\n")
    (OUT / TEX).write_bytes(tp.png(W, H, texture()))
    base = "texture_packs/test-checker/models/"
    what = "Test model pack: a procedurally lathed broadsword"
    write_manifest([
        (base + f"{KEY}.gltf", f"{what} (glTF 2.0, {len(tris)} triangles); replaces the Wine Cellar's sword, OBJ/10.WEP"),
        (base + TEX, f"{what}: its texture atlas (steel with the key printed, leather, gold), 256x256"),
    ])
    print(f"wrote {KEY}.gltf ({len(tris)} triangles), {TEX} (buffer embedded)")
    make_mannequin()
    return 0


if __name__ == "__main__":
    sys.exit(main())
