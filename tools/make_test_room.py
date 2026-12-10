#!/usr/bin/env python3
"""Generate the original test room pack (assets/texture_packs/test-room/).

    python -I tools/make_test_room.py

One procedural room, `models/room_<key>.gltf`, that replaces the Wine Cellar's
Entrance to Darkness (ZONE009.ZND room 0, MAP009.MPD) when the pack is on
(`PS1_TEXTURE_PACK=test-room`): a floor of tiles alternately yellow and cyan, a
low magenta wall around it and a few pillars, one 64x64 checkerboard texture
(drawn here, with the key printed on it in tools/make_test_texture_pack.py's
hand-made 3x5 font). The room is drawn instead of the game's own polygons; the
game keeps its collision and logic.

Nothing here comes from the game's art or geometry. The game-derived facts are
the room's key (a hash, naming which room to replace) and a rough footprint
(the bounding box of the floor in game units, 1 unit = 1 cm, measured from
tools/dump_models.py's dump of that room, so the replacement sits where the
room is). The glTF buffer is embedded (a data URI), because `.bin` is a
disc-image extension the repo never takes.

Also writes this script's block in assets/MANIFEST.toml.
"""

from __future__ import annotations

import argparse
import base64
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import make_test_texture_pack as tp  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
PACK = ROOT / "assets" / "texture_packs" / "test-room" / "models"
KEY = "8811e30267632754"  # the room's geometry key (tools/mpd_model.py Mpd.key), MAP009.MPD
TEX = "test_room.png"
# Footprint in game units (X right, Y down, Z): the floor box and its height.
X0, X1, Z0, Z1, FLOOR_Y = -256, 1024, -128, 2432, 0
TILE = 128
BEGIN = "# BEGIN tools/make_test_room.py (generated; do not edit by hand)"
END = "# END tools/make_test_room.py"
YELLOW, CYAN, MAGENTA, GREY = (1.0, 0.85, 0.2), (0.25, 0.9, 1.0), (1.0, 0.3, 0.8), (0.75, 0.75, 0.8)


def quad(tris, p, col, uvs=((0, 0), (1, 0), (0, 1), (1, 1))):
    """p: four corners in the GPU's order (0,1,2 and 1,3,2)."""
    for t in ((0, 1, 2), (1, 3, 2)):
        for k in t:
            tris.append((p[k], uvs[k], col))


def box(tris, x0, x1, y0, y1, z0, z1, col):
    """An axis-aligned box (game units, y0 < y1); the bottom is left out."""
    c = lambda x, y, z: (x, y, z)  # noqa: E731
    quad(tris, [c(x0, y0, z0), c(x1, y0, z0), c(x0, y0, z1), c(x1, y0, z1)], col)  # top
    quad(tris, [c(x0, y0, z0), c(x1, y0, z0), c(x0, y1, z0), c(x1, y1, z0)], col)
    quad(tris, [c(x0, y0, z1), c(x1, y0, z1), c(x0, y1, z1), c(x1, y1, z1)], col)
    quad(tris, [c(x0, y0, z0), c(x0, y0, z1), c(x0, y1, z0), c(x0, y1, z1)], col)
    quad(tris, [c(x1, y0, z0), c(x1, y0, z1), c(x1, y1, z0), c(x1, y1, z1)], col)


# MPD group ids of the original room (tools/mpd_model.py): the floor, the
# pillar-height props and a group the game hides from this view; the runtime
# draws a group only when the game submitted one of the original's polygons.
G_FLOOR, G_PROPS, G_HIDDEN = 31, 23, 20


def room():
    """{group id: triangles}"""
    tris = []
    groups = {G_FLOOR: tris, G_PROPS: [], G_HIDDEN: []}
    nx, nz = max((X1 - X0) // TILE, 1), max((Z1 - Z0) // TILE, 1)
    for i in range(nx):
        for k in range(nz):
            x0, z0 = X0 + i * TILE, Z0 + k * TILE
            quad(tris, [(x0, FLOOR_Y, z0), (x0 + TILE, FLOOR_Y, z0),
                        (x0, FLOOR_Y, z0 + TILE), (x0 + TILE, FLOOR_Y, z0 + TILE)],
                 YELLOW if (i + k) % 2 == 0 else CYAN)
    wall, t = 150, 48  # a low wall (game Y is down: it rises to FLOOR_Y - wall)
    top = FLOOR_Y - wall
    hid = groups[G_HIDDEN]
    box(hid, X0 - t, X1 + t, top, FLOOR_Y, Z0 - t, Z0, MAGENTA)
    box(hid, X0 - t, X1 + t, top, FLOOR_Y, Z1, Z1 + t, MAGENTA)
    box(hid, X0 - t, X0, top, FLOOR_Y, Z0, Z1, MAGENTA)
    box(hid, X1, X1 + t, top, FLOOR_Y, Z0, Z1, MAGENTA)
    box(hid, X0 - t, X1 + t, -780, -760, Z0 - t, Z1 + t, MAGENTA)  # a ceiling
    for fx in (0.25, 0.5, 0.75):
        for fz in (0.3, 0.7):
            cx, cz = int(X0 + fx * (X1 - X0)), int(Z0 + fz * (Z1 - Z0))
            box(groups[G_PROPS], cx - 40, cx + 40, FLOOR_Y - 420, FLOOR_Y, cz - 40, cz + 40, GREY)
    return groups


def gltf(groups):
    """glTF space: 0.01 x (X, -Y, -Z) of the game's. A node "group<N>" per
    group (the runtime draws a group when the game drew one of the original's)."""
    blob = bytearray()
    views, accessors, meshes, nodes = [], [], [], []
    for gid, tris in sorted(groups.items()):
        pos, nrm, uvs, col = [], [], [], []
        for i in range(0, len(tris), 3):
            g = [(p[0] * 0.01, -p[1] * 0.01, -p[2] * 0.01) for p, _, _ in tris[i:i + 3]]
            e1 = [g[1][k] - g[0][k] for k in range(3)]
            e2 = [g[2][k] - g[0][k] for k in range(3)]
            n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]]
            ln = sum(c * c for c in n) ** 0.5 or 1.0
            for (_, uv, c), p in zip(tris[i:i + 3], g):
                pos.append(p)
                nrm.append([c2 / ln for c2 in n])
                uvs.append(uv)
                col.append(c + (1.0,))
        cnt = len(pos)
        first = len(accessors)
        for data, typ, n in ((pos, "VEC3", 3), (nrm, "VEC3", 3), (uvs, "VEC2", 2), (col, "VEC4", 4)):
            raw = struct.pack(f"<{n * cnt}f", *[c for p in data for c in p])
            views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(raw), "target": 34962})
            blob.extend(raw)
            a = {"bufferView": len(views) - 1, "componentType": 5126, "count": cnt, "type": typ}
            if data is pos:
                a["min"] = [min(p[k] for p in pos) for k in range(3)]
                a["max"] = [max(p[k] for p in pos) for k in range(3)]
            accessors.append(a)
        meshes.append({"name": f"test_room_group{gid}", "primitives": [{
            "attributes": {"POSITION": first, "NORMAL": first + 1, "TEXCOORD_0": first + 2, "COLOR_0": first + 3},
            "material": 0, "mode": 4}]})
        nodes.append({"name": f"group{gid}", "mesh": len(meshes) - 1})
    g = {
        "asset": {"version": "2.0", "generator": "Itinerant-Tale tools/make_test_room.py"},
        "scene": 0, "scenes": [{"nodes": list(range(len(nodes)))}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": [{"name": "test_room", "doubleSided": True, "pbrMetallicRoughness": {
            "baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 1.0}}],
        "textures": [{"source": 0, "sampler": 0}],
        "samplers": [{"magFilter": 9728, "minFilter": 9728, "wrapS": 10497, "wrapT": 10497}],
        "images": [{"uri": TEX}],
        "buffers": [{"uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(blob)).decode(),
                     "byteLength": len(blob)}],
        "bufferViews": views, "accessors": accessors,
        "extras": {"vagrant_story": {"kind": "room", "content_key": KEY}},
    }
    return g


def write_manifest(files):
    text = tp.MANIFEST.read_text(encoding="utf-8")
    today = __import__("datetime").date.today().isoformat()
    created = {}
    path = None
    for line in text.splitlines():
        if line.startswith("path = "):
            path = line.split('"')[1]
        elif line.startswith("created = ") and path:
            created[path] = line.split("=", 1)[1].strip()
            path = None
    out = [BEGIN]
    for p, desc in files:
        out += ["", "[[asset]]", f'path = "{p}"', 'origin = "original"',
                'author = "Itinerant-Tale project (procedural, tools/make_test_room.py)"',
                'license = "GPL-3.0-or-later"', f"created = {created.get(p, today)}",
                f'description = "{desc}"']
    out.append(END)
    block = "\n".join(out) + "\n"
    if BEGIN in text:
        a = text.index(BEGIN)
        b = text.index(END) + len(END)
        if text[b:b + 1] == "\n":
            b += 1
        text = text[:a] + block + text[b:]
    else:
        text = text.rstrip("\n") + "\n\n" + block
    tp.MANIFEST.write_text(text, encoding="utf-8", newline="\n")


def main(argv=None) -> int:
    argparse.ArgumentParser(description=__doc__,
                            formatter_class=argparse.RawDescriptionHelpFormatter).parse_args(argv)
    PACK.mkdir(parents=True, exist_ok=True)
    groups = room()
    tris = [t for ts in groups.values() for t in ts]
    g = gltf(groups)
    (PACK / f"room_{KEY}.gltf").write_text(json.dumps(g, indent=1) + "\n", encoding="utf-8", newline="\n")
    w, h, img = tp.draw(KEY, 64, 64, (255, 255, 255))
    (PACK / TEX).write_bytes(tp.png(w, h, img))
    base = "texture_packs/test-room/models/"
    what = "Test room pack: a procedural room (yellow and cyan floor tiles, a low magenta wall, pillars)"
    write_manifest([
        (base + f"room_{KEY}.gltf", f"{what}, glTF 2.0, {len(tris) // 3} triangles; replaces the Wine Cellar's "
                                    "Entrance to Darkness (MAP009.MPD)"),
        (base + TEX, f"{what}: its texture, a white checkerboard with the room key printed on it, {w}x{h}"),
    ])
    print(f"wrote room_{KEY}.gltf ({len(tris) // 3} triangles), {TEX} ({w}x{h})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
