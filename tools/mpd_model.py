#!/usr/bin/env python3
"""MPD room geometry: parse, glTF export, round-trip check (used by
tools/dump_models.py `--kinds room`; docs/notes/model-replacement.md).

An MPD starts with `{room section offset, length}`; the room section starts
with 24 section lengths and the sections follow its 96-byte header in order,
the first being the geometry: `groups u32`, a 64-byte header per group, then
per group `triangles u32, quads u32` and its polygons (32 bytes, quads 40):

  +0   vertex 1, 3 x s16                  (game units)
  +6   vertex 2 - vertex 1, 3 x s8, in units of 8
  +9   vertex 3 - vertex 1, 3 x s8, in units of 8
  +12  colour 0 (rgb) +15 GP0 command (0x34/0x3C family, Gouraud textured)
  +16  colour 1 (rgb) +19 U0   +20 colour 2 (rgb) +23 V0
  +24  U1 V1, +26 CLUT word, +28 U2 V2, +30 texture page word
        (UV pairs by vertex: vertex 0 = +24, vertex 1 = +28, vertex 2 = +19/+23)
  the GP0 command's bit 0 (+15) is the double-sided flag: the game's room emitter
  culls back faces (NCLIP < 0) of the others (docs/notes/model-replacement.md)
  quads: +32 vertex 4 - vertex 1 (3 x s8, units of 8), +35 U3, +36 colour 3 (rgb), +39 V3 (vertex 3's UV)

The offsets' unit of 8 was measured: it makes neighbouring polygons share
vertices (Wine Cellar: 1298 distinct corners of 3900 against 2700-3100 at any
other unit). A group header's bytes 32..49 are a 3 x 3 s16 matrix (4096 = 1.0);
all but 6 of the US disc's groups have the identity, so groups are not
transformed (every header is kept in the glTF node's extras; the 6 are the
runtime plan's open question).

glTF space is the weapon dumper's: metres, 1 game unit = 1 cm, glTF (x, y, z) =
0.01 * game (X, -Y, -Z). Quads are in the GPU's order (0,1,2 and 1,3,2); the
game's faces are clockwise from outside, so glTF takes them reversed.
"""
from __future__ import annotations

import struct

import numpy as np

import dump_textures as dt

SCALE = 0.01
ROOM_SEED = 0x4D5032  # "MP2"


def stable_words(geo: bytes):
    """The 16-bit words the room key hashes: the group count, then per group
    its polygon counts and each polygon's corners (vertex 1 and the offsets,
    bytes 0..11, and a quad's fourth offset, bytes 32..34), as bytes packed
    little-endian (a last odd byte padded with 0). The game rewrites the rest
    in RAM after loading (the CLUT and texture page words, a few polygons'
    scrolling UVs, the group headers' matrices), so a key over the whole
    section would differ between the disc and memory; the corners never do."""
    ng = struct.unpack_from("<I", geo, 0)[0]
    out = bytearray(geo[0:4])
    p = 4 + 64 * ng
    for _ in range(ng):
        nt, nq = struct.unpack_from("<2I", geo, p)
        out += geo[p:p + 8]
        p += 8
        for k in range(nt + nq):
            n = 40 if k >= nt else 32
            out += geo[p:p + 12]
            if n == 40:
                out += geo[p + 32:p + 35]
            p += n
    if len(out) & 1:
        out.append(0)
    return list(struct.unpack(f"<{len(out) // 2}H", bytes(out)))


class Poly:
    __slots__ = ("quad", "v", "col", "uv", "cmd", "clut", "tpage")


class Mpd:
    """A parsed room: `groups` [(header bytes, [Poly])], `geo` (the geometry
    section's bytes, which the key hashes)."""

    def __init__(self, d: bytes):
        if len(d) < 48:
            raise ValueError("too short")
        ro, rl = dt.u32(d, 0), dt.u32(d, 4)
        if ro + 100 > len(d) or rl < 100:
            raise ValueError("no room section")
        g = ro + 96
        end = g + dt.u32(d, ro)
        if end > len(d):
            raise ValueError("geometry section past the file")
        ng = dt.u32(d, g)
        if ng == 0 or g + 4 + 64 * ng > end:
            raise ValueError("no geometry")
        self.geo = d[g:end]
        self.groups = []
        p = g + 4 + 64 * ng
        for gi in range(ng):
            if p + 8 > end:
                raise ValueError("group past the section")
            nt, nq = struct.unpack_from("<2I", d, p)
            p += 8
            polys = []
            for k in range(nt + nq):
                quad = k >= nt
                n = 40 if quad else 32
                if p + n > end or (d[p + 15] & 0xF4) != 0x34:
                    raise ValueError("not the polygon layout we know")
                q = Poly()
                q.quad = quad
                v1 = struct.unpack_from("<3h", d, p)
                offs = [struct.unpack_from("<3b", d, p + o) for o in ((6, 9, 32) if quad else (6, 9))]
                q.v = [v1] + [tuple(a + 8 * b for a, b in zip(v1, o)) for o in offs]
                cs = (12, 16, 20, 36) if quad else (12, 16, 20)
                q.col = [tuple(d[p + c:p + c + 3]) for c in cs]
                # The UV bytes are the GPU packet's words in file order, and the
                # packet's first UV word is at +24: vertex k takes pair k+1 mod 3
                # (the file's first pair, +19/+23, belongs to vertex 2). A quad's
                # fourth pair is vertex 3's. Measured on the Wine Cellar and
                # MAP010: edge-length ratios UV/space agree within a polygon only
                # for this pairing (log-ratio spread 0.10-0.13, against 0.61-0.73
                # for the file order).
                q.uv = [(d[p + 24], d[p + 25]), (d[p + 28], d[p + 29]), (d[p + 19], d[p + 23])]
                if quad:
                    q.uv.append((d[p + 35], d[p + 39]))
                q.cmd = d[p + 15]
                q.clut = struct.unpack_from("<H", d, p + 26)[0]
                q.tpage = struct.unpack_from("<H", d, p + 30)[0]
                polys.append(q)
                p += n
            hdr = d[g + 4 + 64 * gi:g + 4 + 64 * gi + 64]
            self.groups.append((hdr, polys))
        if p != end:
            raise ValueError("polygons do not fill the section")

    @property
    def key(self) -> str:
        return f"{dt.hash_words(stable_words(self.geo), ROOM_SEED):016x}"

    def polys(self):
        return [q for _, ps in self.groups for q in ps]

    def non_identity_groups(self) -> int:
        ident = struct.pack("<9h", 4096, 0, 0, 0, 4096, 0, 0, 0, 4096)
        return sum(1 for h, _ in self.groups if h[32:50] != ident)

    def pages(self):
        """{(tpage, clut): [uLo, uHi, vLo, vHi]} over the textured polygons."""
        out = {}
        for q in self.polys():
            box = out.setdefault((q.tpage, q.clut), [255, 0, 255, 0])
            us, vs = [u for u, _ in q.uv], [v for _, v in q.uv]
            box[0], box[1] = min(box[0], *us), max(box[1], *us)
            box[2], box[3] = min(box[2], *vs), max(box[3], *vs)
        return out


def page_pictures(vram, pages):
    """{(tpage, clut): (name, x, y, w, h, depth, rgba)}: the ZND texels the
    polygons sample, through the ZND's CLUT row (dump_textures.room_pictures,
    which names them `<tex>_<clut>`; w x h are in VRAM words)."""
    out = {}
    for (tpage, clut), (u0, u1, v0, v1) in sorted(pages.items()):
        depth = (tpage >> 7) & 3
        if depth > 1:
            continue
        ppw = 4 if depth == 0 else 2
        tx, ty = (tpage & 15) * 64, ((tpage >> 4) & 1) * 256
        page = vram.holding(tx + u0 // ppw, ty + v0, tx + u1 // ppw, ty + v1)
        n_pal = 16 if depth == 0 else 256
        cx, cy = (clut & 63) * 16, (clut >> 6) & 511
        crect = vram.holding(cx, cy, cx + n_pal - 1, cy)
        if not page or not crect:
            continue
        x, y, w, h, words = page
        rx, ry, rw, _, cwords = crect
        pal = cwords[(cy - ry) * rw + (cx - rx):(cy - ry) * rw + (cx - rx) + n_pal]
        name = f"{dt.tex_key(dt.source_hash(words, w, h), depth):016x}_{dt.clut_key(pal):08x}"
        _, pw, ph, rgba, _, _ = dt.indexed_picture(name, dt.indices(words, w, h, depth), pal)
        out[(tpage, clut)] = (name, x, y, w, h, depth, rgba)
    return out


def double_sided(q) -> bool:
    """The game draws a polygon back face too when bit 0 of its command byte
    (bit 24 of the word at +12) is set: its room emitter (BATTLE 0x80097388)
    culls a triangle whose NCLIP result is negative unless that bit is set,
    and a quad only if both halves are negative."""
    return bool(q.cmd & 1)


def semi_blend(q):
    """None for an opaque polygon; else the GPU's semi-transparency mode (0 B/2+F/2,
    1 B+F, 2 B-F, 3 B+F/4): the texture page's ABR bits (5-6), for a polygon whose
    command byte has bit 1 (semi-transparent) set. Texels with the STP bit
    (alpha 128 in the dumped pictures) are blended, the others drawn opaque."""
    return (q.tpage >> 5) & 3 if q.cmd & 2 else None


def _tris(q):
    return [(0, 2, 1)] if not q.quad else [(0, 2, 1), (1, 2, 3)]


def pack_stem(key: str) -> str:
    """File stem a pack needs for a room: models/room_<key>.gltf (the runtime's name)."""
    return f"room_{key}"


def gltf_of(m: Mpd, key: str, pics: dict):
    """(gltf dict, bin bytes, {png name: (w, h, rgba)}): a node "group<N>" per
    non-empty group (the game hides geometry per group, section 0x11; the
    runtime draws a group only when one of its polygons was submitted), each
    with a mesh with a primitive per (texture page, CLUT); a material per
    (page, CLUT) shared by all; unshared vertices (POSITION, NORMAL,
    TEXCOORD_0, COLOR_0)."""
    blob = bytearray()
    accessors, views, mats, images = [], [], [], {}
    mat_of = {}
    nodes, meshes = [], []

    def add(data: bytes, comp, count, typ, mn=None, mx=None):
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data), "target": 34962})
        blob.extend(data)
        a = {"bufferView": len(views) - 1, "componentType": comp, "count": count, "type": typ}
        if mn is not None:
            a["min"], a["max"] = mn, mx
        accessors.append(a)
        return len(accessors) - 1

    for gi, (_, gpolys) in enumerate(m.groups):
        prims_of = {}
        for q in gpolys:
            prims_of.setdefault((q.tpage, q.clut, double_sided(q), semi_blend(q)), []).extend((q, t) for t in _tris(q))
        prims = []
        for (tpage, clut, ds, sb), items in sorted(prims_of.items(), key=lambda kv: (kv[0][0], kv[0][1], kv[0][2], -1 if kv[0][3] is None else kv[0][3])):
            pic = pics.get((tpage, clut))
            if pic:
                name, px, py, pw, ph, depth, rgba = pic
                ppw = 4 if depth == 0 else 2
                tw, th = pw * ppw, ph
                u_org, v_org = (tpage & 15) * 64 * ppw - px * ppw, ((tpage >> 4) & 1) * 256 - py
                images[name] = (tw, th, rgba)
            pos, uvs, nrm, col = [], [], [], []
            for q, t in items:
                g = [(q.v[k][0] * SCALE, -q.v[k][1] * SCALE, -q.v[k][2] * SCALE) for k in t]
                a = [g[1][i] - g[0][i] for i in range(3)]
                b = [g[2][i] - g[0][i] for i in range(3)]
                n = (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
                ln = sum(c * c for c in n) ** 0.5 or 1.0
                for k, p in zip(t, g):
                    pos.append(p)
                    nrm.append(tuple(c / ln for c in n))
                    u, v = q.uv[k]
                    if pic:
                        uvs.append(((u + u_org) / tw, (v + v_org) / th))
                    else:
                        uvs.append((u / 256.0, v / 256.0))
                    # /128 as the GPU modulates: 128 is neutral (1.0), up to 255 is 1.99
                    # (the lit parts of a room are over-bright; clamping them took the
                    # torchlight's orange away)
                    col.append(tuple(c / 128.0 for c in q.col[k]) + (1.0,))
            cnt = len(pos)
            mn = [min(p[i] for p in pos) for i in range(3)]
            mx = [max(p[i] for p in pos) for i in range(3)]
            attrs = {
                "POSITION": add(struct.pack(f"<{3 * cnt}f", *[c for p in pos for c in p]), 5126, cnt, "VEC3", mn, mx),
                "NORMAL": add(struct.pack(f"<{3 * cnt}f", *[c for p in nrm for c in p]), 5126, cnt, "VEC3"),
                "TEXCOORD_0": add(struct.pack(f"<{2 * cnt}f", *[c for p in uvs for c in p]), 5126, cnt, "VEC2"),
                "COLOR_0": add(struct.pack(f"<{4 * cnt}f", *[c for p in col for c in p]), 5126, cnt, "VEC4"),
            }
            if (tpage, clut, ds, sb) not in mat_of:
                mat = {"name": f"page{tpage:04x}_clut{clut:04x}" + ("_ds" if ds else "") + ("" if sb is None else "_semi"),
                       "doubleSided": ds,
                       "pbrMetallicRoughness": {"metallicFactor": 0.0, "roughnessFactor": 1.0},
                       "alphaMode": "MASK", "alphaCutoff": 0.5,
                       "extras": {"tpage": tpage, "clut": clut, "texture": pic[0] if pic else None}}
                if sb is not None:
                    mat["extras"]["ps1_blend"] = sb  # semi-transparent, GPU mode 0..3 (docs/texture-packs.md)
                if pic:
                    mat["pbrMetallicRoughness"]["baseColorTexture"] = {"index": list(images).index(pic[0])}
                mats.append(mat)
                mat_of[(tpage, clut, ds, sb)] = len(mats) - 1
            prims.append({"attributes": attrs, "material": mat_of[(tpage, clut, ds, sb)], "mode": 4})
        if not prims:
            continue
        meshes.append({"name": f"{key}_group{gi}", "primitives": prims})
        nodes.append({"name": f"group{gi}", "mesh": len(meshes) - 1})
    names = list(images)
    g = {
        "asset": {"version": "2.0", "generator": "Itinerant-Tale tools/dump_models.py"},
        "scene": 0, "scenes": [{"name": f"room_{key}", "nodes": list(range(len(nodes)))}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": mats,
        "buffers": [{"uri": f"{pack_stem(key)}.bin", "byteLength": len(blob)}],
        "bufferViews": views, "accessors": accessors,
        "extras": {"vagrant_story": {"kind": "room", "content_key": key, "units_per_metre": round(1 / SCALE),
                                     "axes": "glTF (x,y,z) = 0.01 * game (X,-Y,-Z)",
                                     "offsets": "vertices 2..4 are s8 offsets in units of 8 from vertex 1",
                                     "groups": "node group<N> = the MPD geometry group N (the game hides geometry per group)",
                                     "group_headers": [h.hex() for h, _ in m.groups],
                                     "group_polygons": [len(ps) for _, ps in m.groups]}},
    }
    if names:
        g["textures"] = [{"source": i, "sampler": 0} for i in range(len(names))]
        g["samplers"] = [{"magFilter": 9728, "minFilter": 9728, "wrapS": 33071, "wrapT": 33071}]
        g["images"] = [{"uri": f"{n}.png"} for n in names]
    return g, bytes(blob), images


def reload_check(g: dict, blob: bytes, m: Mpd, pics: dict) -> str:
    """Reads the glTF back as a loader would and rebuilds every polygon's
    corners, colours and (texel) UVs, per group node; '' if all equal the
    source's, else why not."""
    mats = g["materials"]
    got_n = 0
    want_n = 0
    seen = set()
    for node in g["nodes"]:
        gi = int(node["name"][5:])
        seen.add(gi)
        src = {}
        for q in m.groups[gi][1]:
            src.setdefault((q.tpage, q.clut, double_sided(q), semi_blend(q)), []).extend(
                [(q.v[k], q.col[k], q.uv[k]) for k in t] for t in _tris(q))
        want_n += sum(len(v) for v in src.values())
        prims = g["meshes"][node["mesh"]]["primitives"]
        if len(prims) != len(src):
            return f"group {gi}: primitive count"
        for prim in prims:
            ex = mats[prim["material"]]["extras"]
            key = (ex["tpage"], ex["clut"], mats[prim["material"]]["doubleSided"], ex.get("ps1_blend"))

            def read(attr, n):
                a = g["accessors"][prim["attributes"][attr]]
                v = g["bufferViews"][a["bufferView"]]
                return np.frombuffer(blob, "<f4", a["count"] * n, v["byteOffset"]).reshape(-1, n)

            pos, uv, col = read("POSITION", 3), read("TEXCOORD_0", 2), read("COLOR_0", 4)
            tris = src[key]
            if len(pos) != 3 * len(tris):
                return f"group {gi} page {key}: {len(pos) // 3} triangles != {len(tris)}"
            pic = pics.get(key[:2])
            for i, tri in enumerate(tris):
                for j, (v, c, (u, vv)) in enumerate(tri):
                    k = 3 * i + j
                    p = (round(pos[k][0] / SCALE), round(-pos[k][1] / SCALE), round(-pos[k][2] / SCALE))
                    if p != tuple(v):
                        return f"group {gi} page {key}: corner {p} != {v}"
                    if tuple(round(x * 128.0) for x in col[k][:3]) != tuple(c):
                        return f"group {gi} page {key}: colour differs"
                    if pic:
                        _, px, py, pw, ph, depth, _ = pic
                        ppw = 4 if depth == 0 else 2
                        tu = round(uv[k][0] * pw * ppw) - ((key[0] & 15) * 64 * ppw - px * ppw)
                        tv = round(uv[k][1] * ph) - (((key[0] >> 4) & 1) * 256 - py)
                    else:
                        tu, tv = round(uv[k][0] * 256), round(uv[k][1] * 256)
                    if (tu, tv) != (u, vv):
                        return f"group {gi} page {key}: uv {(tu, tv)} != {(u, vv)}"
            got_n += len(tris)
    if any(ps and gi not in seen for gi, (_, ps) in enumerate(m.groups)):
        return "a group is missing"
    return "" if got_n == want_n else "triangle count"


def floor_faces_up(m: Mpd) -> float:
    """The share of the (area-weighted) flat, lowest-height polygons whose glTF
    normal points up, a check that the winding is right."""
    up = tot = 0.0
    for q in m.polys():
        t = (0, 2, 1)
        g = [(q.v[k][0], -q.v[k][1], -q.v[k][2]) for k in t]
        a = [g[1][i] - g[0][i] for i in range(3)]
        b = [g[2][i] - g[0][i] for i in range(3)]
        n = (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
        ln = sum(c * c for c in n) ** 0.5
        if ln == 0 or len({v[1] for v in g}) != 1:
            continue
        tot += ln
        if n[1] > 0:
            up += ln
    return up / tot if tot else 0.0


def render(m: Mpd, pics: dict, w: int = 640, h: int = 480, yaw: float = 35.0, pitch: float = 38.0):
    """A software view of the room (z-buffered, textured through `pics`, vertex
    colours as the GPU modulates them) as RGBA bytes: for contact sheets."""
    ca, sa, cp, sp = np.cos(np.radians(yaw)), np.sin(np.radians(yaw)), np.cos(np.radians(pitch)), np.sin(np.radians(pitch))
    verts = []
    allp = [(q.v[k][0], -q.v[k][1], -q.v[k][2]) for q in m.polys() for k in range(len(q.v))]
    ctr = np.mean(np.array(allp, float), axis=0)
    ext = float(np.max(np.ptp(np.array(allp, float), axis=0))) or 1.0

    def cam(v):
        x, y, z = v[0] - ctr[0], v[1] - ctr[1], v[2] - ctr[2]
        x, z = x * ca - z * sa, x * sa + z * ca
        y, z = y * cp - z * sp, y * sp + z * cp
        return x, y, z

    scale = 0.5 * min(w, h) / ext * 1.6
    img = np.full((h, w, 4), (24, 24, 32, 255), np.uint8)
    zb = np.full((h, w), 1e30)
    tex = {}
    for key, (name, px, py, pw, ph, depth, rgba) in pics.items():
        tex[key] = (np.frombuffer(rgba, np.uint8).reshape(ph, pw * (4 if depth == 0 else 2), 4), px, py, depth)
    for q in m.polys():
        t_list = [(0, 1, 2)] if not q.quad else [(0, 1, 2), (1, 3, 2)]
        for tri in t_list:
            pts = []
            for k in tri:
                x, y, z = cam((q.v[k][0], -q.v[k][1], -q.v[k][2]))
                pts.append((w / 2 + x * scale, h / 2 - y * scale, z))
            xs, ys = [p[0] for p in pts], [p[1] for p in pts]
            x0, x1 = max(int(min(xs)), 0), min(int(max(xs)) + 1, w - 1)
            y0, y1 = max(int(min(ys)), 0), min(int(max(ys)) + 1, h - 1)
            if x0 > x1 or y0 > y1:
                continue
            (ax, ay, az), (bx, by, bz), (cx, cy, cz) = pts
            den = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
            if abs(den) < 1e-9:
                continue
            gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
            l0 = ((by - cy) * (gx - cx) + (cx - bx) * (gy - cy)) / den
            l1 = ((cy - ay) * (gx - cx) + (ax - cx) * (gy - cy)) / den
            l2 = 1 - l0 - l1
            ins = (l0 >= 0) & (l1 >= 0) & (l2 >= 0)
            if not ins.any():
                continue
            z = l0 * az + l1 * bz + l2 * cz
            ok = ins & (z < zb[y0:y1 + 1, x0:x1 + 1])
            if not ok.any():
                continue
            u = l0 * q.uv[tri[0]][0] + l1 * q.uv[tri[1]][0] + l2 * q.uv[tri[2]][0]
            v = l0 * q.uv[tri[0]][1] + l1 * q.uv[tri[1]][1] + l2 * q.uv[tri[2]][1]
            c = sum(np.array(q.col[k], float)[None, None, :] * l[..., None] for k, l in zip(tri, (l0, l1, l2))) / 128.0
            tt = tex.get((q.tpage, q.clut))
            if tt:
                arr, px, py, depth = tt
                ppw = 4 if depth == 0 else 2
                tu = np.clip(np.floor(u).astype(int) + (q.tpage & 15) * 64 * ppw - px * ppw, 0, arr.shape[1] - 1)
                tv = np.clip(np.floor(v).astype(int) + ((q.tpage >> 4) & 1) * 256 - py, 0, arr.shape[0] - 1)
                px4 = arr[tv, tu].astype(float)
                ok &= px4[..., 3] > 0
                rgb = np.clip(px4[..., :3] * c * 1.0, 0, 255)
            else:
                rgb = np.clip(np.array([160, 160, 160.0]) * c, 0, 255)
            sub = img[y0:y1 + 1, x0:x1 + 1]
            sub[ok, :3] = rgb[ok].astype(np.uint8)
            zb[y0:y1 + 1, x0:x1 + 1][ok] = z[ok]
    return img.tobytes()
