#!/usr/bin/env python3
"""Dump the weapon models on the user's Vagrant Story disc to glTF 2.0.

    python -I tools/dump_models.py "ISO/Vagrant Story (USA).cue"
    python -I tools/dump_models.py DISC.bin --files 10.WEP --out game_assets/model_dump
    python -I tools/dump_models.py DISC.bin --verify          # parse + reload check only

Reads the disc with tools/extract_disc.py's reader and writes, to an ignored
folder (default game_assets/model_dump/; never commit it), for every weapon
(OBJ/*.WEP, and the blade and shield WEPs inside each MAP/*.ZUD):

  <key>.gltf  the mesh (one node, one mesh, a primitive per face kind)
  <key>.bin   its buffer
  <key>.png   its texture, drawn through the file's first material palette
  index.tsv   disc file, byte offset, key, vertices, triangles, what it is

<key> is the weapon texture's runtime key (the same `<tex>` name
tools/dump_textures.py and the runtime's texture dump use), which is also the
key the runtime matches a model pack entry by: a pack's
`models/<key>.gltf` replaces that weapon (docs/texture-packs.md).

Space: glTF's (metres, +Y up, +Z towards the viewer). One game unit is 1 cm,
and the game's model axes map as glTF (x, y, z) = 0.01 * (X, -Y, -Z) (a
half turn about X, so the handedness is kept). The origin is the weapon's
root bone (where the hand holds it); the blade runs along +X.

WEP layout (measured on the disc: every WEP's face list parses to exactly
the texture section's start): "H01\\0", bones u8, groups u8, triangles u16,
quads u16, faces-with-another-mode u16, then at 0x10 a 0x30-byte pad and the
offsets (from 0x10) of the texture section, groups, vertices and faces; the
bones (16 bytes: length s32, parent s8, group s8, ...) start at 0x50. A group
is {bone s16, end vertex u16}; a vertex {x, y, z, pad} s16 in its bone's
space; a bone's origin is its parent's plus (-parent length, 0, 0). A face
is {kind (0x24 triangle, 0x2C quad), size, flags, 0, vertex*4 u16 x 3|4,
u8 UV pairs}; flags bit 0 is drawn from both sides.

--verify parses every weapon, writes the glTF to memory, reloads it and
checks vertex and triangle counts and the bounding box against the source.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import extract_disc  # noqa: E402
import dump_textures as dt  # noqa: E402
import mpd_model  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCALE = 0.01  # metres per game unit


def tri_uvs(uv):
    """A triangle's UV pairs are stored one place ahead of its vertices:
    vertex k takes pair k + 1 (mod 3), as the game's own GP0 packets for
    Ashley and his weapon show. Quads keep file order."""
    return uv[1:] + uv[:1] if len(uv) == 3 else uv


class Wep:
    """A parsed weapon: bones [(length, parent, group)], groups [(bone, end)],
    vertices [(x, y, z, bone)] in bone space, faces [(verts, uvs, flags)]."""

    def __init__(self, d: bytes, base: int = 0):
        if d[base:base + 4] != b"H01\0":
            raise ValueError("not a WEP (no H01 magic)")
        nb, ng = d[base + 4], d[base + 5]
        ntri, nquad, nother = struct.unpack_from("<3H", d, base + 6)
        tex, grp, vtx, fac = (base + 0x10 + v for v in struct.unpack_from("<4I", d, base + 0x40))
        self.bones = []
        for i in range(nb):
            length, parent, group = struct.unpack_from("<ibb", d, base + 0x50 + 16 * i)
            self.bones.append((length, parent, group))
        if base + 0x50 + 16 * nb != grp:
            raise ValueError("bones do not end at the groups")
        self.groups = [struct.unpack_from("<hH", d, grp + 4 * i) for i in range(ng)]
        if grp + 4 * ng != vtx:
            raise ValueError("groups do not end at the vertices")
        self.verts = []
        start = 0
        for bone, end in self.groups:
            for i in range(start, end):
                x, y, z, _ = struct.unpack_from("<4h", d, vtx + 8 * i)
                self.verts.append((x, y, z, bone))
            start = end
        if vtx + 8 * len(self.verts) != fac:
            raise ValueError("vertices do not end at the faces")
        self.faces = []
        p = fac
        while p < tex:
            kind, size, flags = d[p], d[p + 1], d[p + 2]
            n = 3 if kind == 0x24 else 4 if kind == 0x2C else 0
            if not n or size != (16 if n == 3 else 20):
                raise ValueError(f"face kind {kind:#x} size {size} at {p - base:#x}")
            vi = [v // 4 for v in struct.unpack_from(f"<{n}H", d, p + 4)]
            uv = tri_uvs([(d[p + 4 + 2 * n + 2 * k], d[p + 5 + 2 * n + 2 * k]) for k in range(n)])
            if any(v >= len(self.verts) for v in vi):
                raise ValueError("face vertex out of range")
            self.faces.append((vi, uv, flags))
            p += size
        if p != tex:
            raise ValueError("faces do not end at the texture section")
        if len(self.faces) != ntri + nquad + nother:
            # (the header counts every face; kept as a check)
            raise ValueError("face count differs from the header's")
        self.texture = dt.wep_upload(d, base, "weapon")
        if not self.texture:
            raise ValueError("no texture section")

    def origin(self, b: int):
        """Bone b's origin in model space: its parent's plus (-parent length, 0, 0)."""
        x = 0
        seen = 0
        while 0 <= b < len(self.bones) and seen < 64:
            parent = self.bones[b][1]
            if not (0 <= parent < len(self.bones)):
                break
            x -= self.bones[parent][0]
            b = parent
            seen += 1
        return (x, 0, 0)

    def model_verts(self):
        """Vertices in model (root bone) space, game axes."""
        out = []
        for x, y, z, b in self.verts:
            ox, oy, oz = self.origin(b)
            out.append((x + ox, y + oy, z + oz))
        return out


def parse_face(d: bytes, p: int):
    """One face record at `p`: (size, vertex indices, UVs, flags, colours or
    None). Textured faces are {kind (0x24 triangle, 0x2C quad), size (16,
    20), flags, 0, vertex*4 u16 x 3|4, u8 UV pairs}; the coloured ones (some
    SHPs) are 24-byte triangles {v0 v1 v2, uv0, rgb+0x34, rgb+0x18,
    rgb+flags, uv1 uv2} and 32-byte quads {v0..v3, rgb+0x3C, rgb+0x20,
    rgb+flags, rgb+0, uv0..uv3}. None if it is neither."""
    kind, size = d[p], d[p + 1]
    if (kind, size) in ((0x24, 16), (0x2C, 20)):
        n = 3 if kind == 0x24 else 4
        vi = [v // 4 for v in struct.unpack_from(f"<{n}H", d, p + 4)]
        uv = tri_uvs([(d[p + 4 + 2 * n + 2 * k], d[p + 5 + 2 * n + 2 * k]) for k in range(n)])
        return size, vi, uv, d[p + 2], None
    if p + 16 <= len(d) and d[p + 11] == 0x34 and d[p + 15] == 0x18:
        vi = [v // 4 for v in struct.unpack_from("<3H", d, p)]
        uv = tri_uvs([(d[p + 6], d[p + 7]), (d[p + 20], d[p + 21]), (d[p + 22], d[p + 23])])
        col = [tuple(d[p + q:p + q + 3]) for q in (8, 12, 16)]
        return 24, vi, uv, d[p + 19], col
    if p + 16 <= len(d) and d[p + 11] == 0x3C and d[p + 15] == 0x20:
        vi = [v // 4 for v in struct.unpack_from("<4H", d, p)]
        uv = [(d[p + 24 + 2 * k], d[p + 25 + 2 * k]) for k in range(4)]
        col = [tuple(d[p + q:p + q + 3]) for q in (8, 12, 16, 20)]
        return 32, vi, uv, d[p + 19], col
    return None


SHP_SEED = 0x534850  # "SHP": the content key's hash seed (model_replace.cpp)


class Shp:
    """A parsed character model (OBJ/*.SHP, or the one in a MAP/*.ZUD).

    Layout (measured on the disc: every SHP's face list parses to exactly
    the next section): "H01\\0", bones u8, groups u8, triangles u16, quads
    u16, other faces u16, then a 0xE8-byte header (texture overlays,
    animation LBAs, ...) to 0xF4, the offsets (from 0xF8) of the effect
    section (0xF4), and at 0x128 those of the AKAO section, groups,
    vertices and faces; the bones (16 bytes: length s32, parent s8, group
    s8, mount u8, body part u8, ...) start at 0x138. Groups, vertices and
    bone origins as in a WEP. In RAM the game keeps the file from 0xF8 with
    the offsets made pointers, so from 0xF8 it has a WEP block's shape.

    `key` is the content key: the runtime hash (dump_textures.hash_words,
    seed SHP_SEED) of the 16-bit words from the bones to the faces (bones,
    groups and vertices), then each face's vertex fields (index * 4) in
    order. (Not the UVs: the game rewrites them in RAM. Some SHPs share
    their bones and vertices and differ in faces.)"""

    def __init__(self, d: bytes, base: int = 0):
        if d[base:base + 4] != b"H01\0" or base + 0x138 > len(d):
            raise ValueError("not an SHP (no H01 magic)")
        nb, ng = d[base + 4], d[base + 5]
        counts = struct.unpack_from("<3H", d, base + 6)
        akao, grp, vtx, fac = (base + 0xF8 + v for v in struct.unpack_from("<4I", d, base + 0x128))
        if not (base + 0x138 + 16 * nb == grp and grp + 4 * ng == vtx and vtx < fac <= akao <= len(d)):
            raise ValueError("sections out of order")
        self.bones = []
        for i in range(nb):
            length, parent, group, mount, part = struct.unpack_from("<ibbBB", d, base + 0x138 + 16 * i)
            self.bones.append((length, parent, group, mount, part))
        self.groups = [struct.unpack_from("<hH", d, grp + 4 * i) for i in range(ng)]
        self.verts = []
        start = 0
        for bone, end in self.groups:
            if not (0 <= bone < nb) or end < start:
                raise ValueError("bad group")
            for i in range(start, end):
                x, y, z, _ = struct.unpack_from("<4h", d, vtx + 8 * i)
                self.verts.append((x, y, z, bone))
            start = end
        if vtx + 8 * len(self.verts) != fac:
            raise ValueError("vertices do not end at the faces")
        self.faces = []
        p = fac
        while p < akao and len(self.faces) < sum(counts):
            f = parse_face(d, p)
            if not f:
                raise ValueError(f"unknown face at {p - base:#x}")
            size, vi, uv, flags, col = f
            if any(v >= len(self.verts) for v in vi):
                raise ValueError("face vertex out of range")
            self.faces.append((vi, uv, flags, col))
            p += size
        if p != akao or len(self.faces) != sum(counts):
            raise ValueError("faces do not end at the AKAO section")
        words = list(struct.unpack_from(f"<{(fac - base - 0x138) // 2}H", d, base + 0x138))
        self.key = dt.hash_words(words + [v * 4 for f in self.faces for v in f[0]], SHP_SEED)
        # Its texture (None: it uses another model's, as some enemies do).
        self.texture = dt.shp_upload(d, base, "character")

    origin = Wep.origin
    model_verts = Wep.model_verts


def gltf_of(w, key: str, kind: str = "weapon"):
    """(gltf dict, bin bytes) of a Wep or Shp: one mesh, a primitive per
    side mode (and, for an SHP's vertex-coloured faces, one with COLOR_0),
    with positions, UVs and normals; faces wound counter-clockwise from
    outside (the game's are clockwise in its right-handed axes)."""
    mv = w.model_verts()
    tex = w.texture
    # The texture's size in texels (8-bit: 2 per VRAM word, 4-bit: 4).
    tw, th = (tex.w * (2 if tex.depth else 4), tex.h) if tex else (256, 256)
    groups = {}
    for f in w.faces:
        vi, uv, flags = f[0], f[1], f[2]
        col = f[3] if len(f) > 3 else None
        tris = [(0, 2, 1)] if len(vi) == 3 else [(0, 2, 1), (1, 2, 3)]
        g = groups.setdefault((bool(flags & 1), col is not None), [])
        for t in tris:
            g.append([(vi[k], uv[k], col[k] if col else None) for k in t])
    blob = bytearray()
    accessors, views, prims = [], [], []

    def add(data: bytes, target, comp, count, typ, mn=None, mx=None):
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data),
                      **({"target": target} if target else {})})
        blob.extend(data)
        a = {"bufferView": len(views) - 1, "componentType": comp, "count": count, "type": typ}
        if mn is not None:
            a["min"], a["max"] = mn, mx
        accessors.append(a)
        return len(accessors) - 1

    for (two_sided, coloured), tris in sorted(groups.items()):
        # Unshared vertices: each corner its own UV and the face's normal.
        pos, uvs, nrm, jnt, cols = [], [], [], [], []
        for tri in tris:
            ps = [mv[v] for v, _, _ in tri]
            g = [(x * SCALE, -y * SCALE, -z * SCALE) for x, y, z in ps]
            ax, ay, az = (g[1][i] - g[0][i] for i in range(3))
            bx, by, bz = (g[2][i] - g[0][i] for i in range(3))
            n = (ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx)
            ln = (n[0] ** 2 + n[1] ** 2 + n[2] ** 2) ** 0.5 or 1.0
            n = tuple(c / ln for c in n)
            for (v, (u, vv), c), p in zip(tri, g):
                if c:  # (the GPU's colour: 128 is 1.0)
                    cols.append(tuple(min(x / 128.0, 1.0) for x in c) + (1.0,))
                pos.append(p)
                uvs.append((u / tw, vv / th))
                nrm.append(n)
                jnt.append(w.verts[v][3])
        cnt = len(pos)
        mn = [min(p[i] for p in pos) for i in range(3)]
        mx = [max(p[i] for p in pos) for i in range(3)]
        ia = add(struct.pack(f"<{3 * cnt}f", *[c for p in pos for c in p]), 34962, 5126, cnt,
                 "VEC3", mn, mx)
        ina = add(struct.pack(f"<{3 * cnt}f", *[c for p in nrm for c in p]), 34962, 5126, cnt,
                  "VEC3")
        iuv = add(struct.pack(f"<{2 * cnt}f", *[c for p in uvs for c in p]), 34962, 5126, cnt,
                  "VEC2")
        # Each corner on its bone's joint (joint i is bone i), weight 1.
        ij = add(struct.pack(f"<{4 * cnt}B", *[c for j in jnt for c in (j, 0, 0, 0)]), 34962, 5121,
                 cnt, "VEC4")
        iw = add(struct.pack(f"<{4 * cnt}f", *[c for _ in jnt for c in (1.0, 0.0, 0.0, 0.0)]), 34962,
                 5126, cnt, "VEC4")
        attrs = {"POSITION": ia, "NORMAL": ina, "TEXCOORD_0": iuv, "JOINTS_0": ij, "WEIGHTS_0": iw}
        if coloured:
            attrs["COLOR_0"] = add(struct.pack(f"<{4 * cnt}f", *[c for p in cols for c in p]), 34962,
                                   5126, cnt, "VEC4")
        prims.append({"attributes": attrs, "material": 1 if two_sided else 0, "mode": 4})
    # The skeleton: a joint per bone, "bone<N>", at its origin; the bind
    # pose is the model space (each inverse bind matrix undoes the origin).
    nb = len(w.bones)
    org = [tuple(c * k for c, k in zip(w.origin(b), (SCALE, -SCALE, -SCALE))) for b in range(nb)]
    joints = []
    for b in range(nb):
        parent = w.bones[b][1]
        po = org[parent] if 0 <= parent < nb else (0.0, 0.0, 0.0)
        node = {"name": f"bone{b}", "translation": [org[b][i] - po[i] for i in range(3)]}
        if len(w.bones[b]) > 3:  # an SHP bone: what it carries
            node["extras"] = {"length": w.bones[b][0], "mount": w.bones[b][3],
                              "body_part": w.bones[b][4]}
        kids = [1 + c for c in range(nb) if w.bones[c][1] == b and c != b]
        if kids:
            node["children"] = kids
        joints.append(node)
    roots = [1 + b for b in range(nb) if not (0 <= w.bones[b][1] < nb) or w.bones[b][1] == b]
    ibm = []
    for b in range(nb):
        ibm += [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -org[b][0], -org[b][1], -org[b][2], 1]
    iibm = add(struct.pack(f"<{len(ibm)}f", *ibm), None, 5126, nb, "MAT4")
    mat = lambda name, ds: {  # noqa: E731
        "name": name, "doubleSided": ds,
        "pbrMetallicRoughness": {**({"baseColorTexture": {"index": 0}} if tex else {}),
                                 "metallicFactor": 0.0, "roughnessFactor": 1.0},
        "alphaMode": "MASK", "alphaCutoff": 0.5}
    if kind == "weapon":
        extras = {"kind": "weapon", "texture_key": key}
    else:
        extras = {"kind": "character", "content_key": key,
                  "texture_key": f"{tex.tex:016x}" if tex else None,
                  "rest_pose": "the SHP's own: every bone along +X from its parent's end"}
    g = {
        "asset": {"version": "2.0", "generator": "Itinerant-Tale tools/dump_models.py"},
        "scene": 0,
        "scenes": [{"nodes": [0] + roots}],
        "nodes": [{"name": f"{kind}_{key}", "mesh": 0, "skin": 0}] + joints,
        "skins": [{"joints": [1 + b for b in range(nb)], "inverseBindMatrices": iibm,
                   "skeleton": roots[0] if roots else 1}],
        "meshes": [{"name": key, "primitives": prims}],
        "materials": [mat("one_sided", False), mat("two_sided", True)],
        "buffers": [{"uri": f"{key}.bin", "byteLength": len(blob)}],
        "bufferViews": views,
        "accessors": accessors,
        "extras": {"vagrant_story": {**extras, "units_per_metre": round(1 / SCALE),
                                     "axes": "glTF (x,y,z) = 0.01 * game (X,-Y,-Z)"}},
    }
    if tex:
        g["textures"] = [{"source": 0, "sampler": 0}]
        g["samplers"] = [{"magFilter": 9728, "minFilter": 9728, "wrapS": 33071, "wrapT": 33071}]
        g["images"] = [{"uri": f"{key}.png"}]
    return g, bytes(blob)


def reload_check(g: dict, blob: bytes, w) -> str:
    """Reads the glTF back (as a loader would) and compares it with the source:
    triangle count, every corner's position, and the bounding box. '' if equal."""
    tris = sum(1 if len(f[0]) == 3 else 2 for f in w.faces)
    got, pts = 0, []
    for prim in g["meshes"][0]["primitives"]:
        a = g["accessors"][prim["attributes"]["POSITION"]]
        v = g["bufferViews"][a["bufferView"]]
        vals = struct.unpack_from(f"<{3 * a['count']}f", blob, v["byteOffset"])
        got += a["count"] // 3
        pts += [vals[i:i + 3] for i in range(0, len(vals), 3)]
    if got != tris:
        return f"triangles {got} != {tris}"
    used = sorted({v for f in w.faces for v in f[0]})
    mv = w.model_verts()
    src = [(mv[i][0] * SCALE, -mv[i][1] * SCALE, -mv[i][2] * SCALE) for i in used]
    for k in range(3):
        if abs(min(p[k] for p in pts) - min(p[k] for p in src)) > 1e-6 or \
                abs(max(p[k] for p in pts) - max(p[k] for p in src)) > 1e-6:
            return f"bounds differ on axis {k}"
    keyset = {tuple(round(c, 5) for c in p) for p in src}
    if {tuple(round(c, 5) for c in p) for p in pts} != keyset:
        return "corner positions differ"
    return ""


def models(f, listing, names, kinds):
    """(kind, path, offset, bytes) of every weapon and character in the
    chosen files: OBJ/*.WEP, OBJ/*.SHP and each MAP/*.ZUD's model, blade
    and shield."""
    for path, lba, size in listing:
        up = path.upper()
        if not up.endswith((".WEP", ".SHP", ".ZUD")):
            continue
        if names and not any(up.endswith(n.upper()) for n in names):
            continue
        d = extract_disc.read_user(f, lba, (size + 2047) // 2048)[:size]
        if up.endswith(".WEP"):
            if "weapon" in kinds:
                yield "weapon", path, 0, d
        elif up.endswith(".SHP"):
            if "character" in kinds:
                yield "character", path, 0, d
        elif len(d) >= 32:
            for k, kind in ((2, "character"), (4, "weapon"), (6, "weapon")):  # ZudHeader
                off = dt.u32(d, k * 4)
                if kind in kinds and off and off + 0x50 <= len(d) and d[off:off + 4] == b"H01\0":
                    yield kind, path, off, d


def rooms(f, listing, names, sample, out, verify):
    """Dump (or, with `verify`, only round-trip) the rooms of every ZND:
    returns (ok, bad, rows). Each MPD is parsed, written as `rooms/room_<key>.gltf` (the name a pack needs)
    with its textures (`<tex>_<clut>.png`, shared by name), read back and
    compared polygon by polygon."""
    by_lba = {lba: (p, size) for p, lba, size in listing}
    mpds = []
    for path, lba, size in listing:
        if not path.upper().endswith(".ZND") or (names and not any(path.upper().endswith(n.upper()) for n in names)):
            continue
        z = extract_disc.read_user(f, lba, (size + 2047) // 2048)[:size]
        if len(z) < 8:
            continue
        tims = [t for _, t, _ in dt.find_tims(z)]
        mo, ml = dt.u32(z, 0), dt.u32(z, 4)
        for k in range(ml // 8):
            lba_m, size_m = struct.unpack_from("<2I", z, mo + 8 * k)
            if lba_m == 0 or size_m < 48:
                continue  # an empty room slot
            mpds.append((path, tims, by_lba.get(lba_m, (f"LBA{lba_m}", size_m))[0], lba_m, size_m))
    if sample:
        step = max(1, len(mpds) // sample)
        mpds = mpds[::step][:sample]
    ok = bad = 0
    rows, seen = [], set()
    rdir = os.path.join(out, "rooms")
    if not verify:
        os.makedirs(rdir, exist_ok=True)
    stats = {"ident": 0}
    for zpath, tims, mpath, lba_m, size_m in mpds:
        d = extract_disc.read_user(f, lba_m, (size_m + 2047) // 2048)[:size_m]
        try:
            m = mpd_model.Mpd(d)
        except ValueError as e:
            if "no geometry" not in str(e) and "no room" not in str(e):
                print(f"{mpath}: {e}", file=sys.stderr)
                bad += 1
            continue
        key = m.key
        pics = mpd_model.page_pictures(dt.Vram(tims), m.pages())
        g, blob, images = mpd_model.gltf_of(m, key, pics)
        err = mpd_model.reload_check(g, blob, m, pics)
        if err:
            print(f"{mpath} {key}: reload: {err}", file=sys.stderr)
            bad += 1
            continue
        ok += 1
        stats["ident"] += m.non_identity_groups()
        n_poly = len(m.polys())
        rows.append((mpath, 0, key, sum(4 if q.quad else 3 for q in m.polys()), sum(2 if q.quad else 1 for q in m.polys()),
                     f"room in {dt.describe(zpath)}"))
        if verify or key in seen:
            continue
        seen.add(key)
        with open(os.path.join(rdir, f"{mpd_model.pack_stem(key)}.bin"), "wb") as o:
            o.write(blob)
        with open(os.path.join(rdir, f"{mpd_model.pack_stem(key)}.gltf"), "w") as o:
            json.dump(g, o, indent=1)
        for name, (w, h, rgba) in images.items():
            with open(os.path.join(rdir, f"{name}.png"), "wb") as o:
                o.write(dt.png(w, h, rgba))
    print(f"rooms: {ok} parsed and reloaded identically, {bad} failed, "
          f"{stats['ident']} groups with a non-identity matrix", file=sys.stderr)
    return ok, bad, rows


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", help="the disc image (any format the runtime reads)")
    ap.add_argument("--out", default=os.path.join(REPO, "game_assets", "model_dump"))
    ap.add_argument("--files", default="", help="comma list of disc file name endings, e.g. 10.WEP")
    ap.add_argument("--verify", action="store_true", help="parse and reload-check only; write nothing")
    ap.add_argument("--kinds", default="weapon,character,room",
                    help="comma list of weapon, character, room (default: all). Rooms go to <out>/rooms/")
    ap.add_argument("--room-sample", type=int, default=0, metavar="N",
                    help="only N rooms, spread over the disc (with --verify: a quick round trip)")
    args = ap.parse_args(argv)
    names = [n for n in args.files.split(",") if n]
    kinds = set(args.kinds.split(","))
    tmp = tempfile.mkdtemp(prefix="dump_models_")
    n_ok = {"weapon": 0, "character": 0, "room": 0}
    n_bad = 0
    seen = {}
    rows = []
    try:
        image = extract_disc.raw_bin(args.image, tmp)
        with open(image, "rb") as f:
            listing = extract_disc.list_files(f)
            if not args.verify:
                os.makedirs(args.out, exist_ok=True)
            for kind, path, off, d in models(f, listing, names, kinds):
                try:
                    w = Wep(d, off) if kind == "weapon" else Shp(d, off)
                except ValueError as e:
                    print(f"{path}@{off:#x}: {e}", file=sys.stderr)
                    n_bad += 1
                    continue
                # A weapon is named by its texture's key; a character by its
                # content key (characters share textures).
                key = f"{w.texture.tex if kind == 'weapon' else w.key:016x}"
                g, blob = gltf_of(w, key, kind)
                err = reload_check(g, blob, w)
                if err:
                    print(f"{path}@{off:#x} {key}: reload: {err}", file=sys.stderr)
                    n_bad += 1
                    continue
                n_ok[kind] += 1
                geo = (tuple(w.model_verts()), tuple((tuple(f[0]), tuple(f[1])) for f in w.faces))
                if key in seen and seen[key] != geo:
                    print(f"note: {key} ({path}) has the key of a different mesh", file=sys.stderr)
                first = key not in seen
                seen.setdefault(key, geo)
                tris = sum(1 if len(f[0]) == 3 else 2 for f in w.faces)
                what = dt.describe(path) if kind == "weapon" or path.upper().endswith(".SHP") \
                    else f"character model in {dt.describe(path)}"
                rows.append((path, off, key, len(w.verts), tris, what))
                if args.verify or not first:
                    continue
                with open(os.path.join(args.out, f"{key}.bin"), "wb") as o:
                    o.write(blob)
                with open(os.path.join(args.out, f"{key}.gltf"), "w") as o:
                    json.dump(g, o, indent=1)
                if w.texture:
                    name, pw, ph, rgba, _, _ = dt.upload_pictures(w.texture)[0]
                    with open(os.path.join(args.out, f"{key}.png"), "wb") as o:
                        o.write(dt.png(pw, ph, rgba))
            if "room" in kinds:
                r_ok, r_bad, r_rows = rooms(f, listing, names, args.room_sample, args.out, args.verify)
                n_bad += r_bad
                rows += r_rows
                n_ok["room"] = r_ok
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if not args.verify:
        with open(os.path.join(args.out, "index.tsv"), "w") as o:
            o.write("file\toffset\tkey\tvertices\ttriangles\twhat\n")
            for r in rows:
                o.write("\t".join(str(c) for c in r) + "\n")
    print(f"weapons: {n_ok['weapon']}, characters: {n_ok['character']}, rooms: {n_ok['room']} parsed and reloaded "
          f"identically, {n_bad} failed, {len(seen)} distinct keys"
          + ("" if args.verify else f"; written to {args.out}"))
    return 1 if n_bad else 0


if __name__ == "__main__":
    sys.exit(main())
