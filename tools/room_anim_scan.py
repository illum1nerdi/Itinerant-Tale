#!/usr/bin/env python3
"""Which room polygons does the game rewrite in RAM while the room is on screen?

    python -I tools/room_anim_scan.py ram_00100.bin ram_00200.bin ...   (PS1_RAM_EVERY dumps)

Finds the MPD geometry section(s) in each RAM dump (the runtime's parseRoom
rule), then compares every polygon's UV bytes, CLUT word and texture page word
between the dumps. Prints, per section, how many polygons changed which field,
and the (page, CLUT) pairs involved. Used to measure how the game animates room
surfaces (docs/notes/model-replacement.md, "Rooms: animated surfaces"); the
dumps are game data and stay outside the repo.
"""
import collections
import struct
import sys

import numpy as np

UV_TRI = (19, 23, 24, 25, 28, 29)
UV_QUAD = UV_TRI + (35, 39)


def sections(ram: bytes):
    """[(addr, groups, [(poly_offset, is_quad)])] for sections that parse."""
    a = np.frombuffer(ram, dtype="<u4")
    cand = np.nonzero((a >= 1) & (a <= 400))[0]
    out = []
    n = len(ram)
    used_end = 0
    for i in cand:
        base = int(i) * 4
        if base < used_end:
            continue
        ng = int(a[i])
        p = base + 4 + 64 * ng
        if p + 8 > n:
            continue
        polys = []
        ok = True
        for _ in range(ng):
            if p + 8 > n:
                ok = False
                break
            nt, nq = struct.unpack_from("<2I", ram, p)
            if nt > 65536 or nq > 65536:
                ok = False
                break
            p += 8
            for k in range(nt + nq):
                sz = 40 if k >= nt else 32
                if p + sz > n or (ram[p + 15] & 0xF4) != 0x34:
                    ok = False
                    break
                polys.append((p, k >= nt))
                p += sz
            if not ok:
                break
        if ok and len(polys) > 20:
            out.append((base, ng, polys))
            used_end = p
    return out


def fields(ram, off, quad):
    uv = bytes(ram[off + o] for o in (UV_QUAD if quad else UV_TRI))
    return uv, bytes(ram[off + 26:off + 28]), bytes(ram[off + 30:off + 32])


def main(paths):
    dumps = [open(p, "rb").read() for p in paths]
    secs = [sections(d) for d in dumps]
    print("sections per dump:", [[(hex(s[0]), len(s[2])) for s in x] for x in secs])
    for base, ng, polys in secs[0]:
        same = [next((s for s in x if s[0] == base and len(s[2]) == len(polys)), None) for x in secs]
        if any(s is None for s in same):
            print(f"section {base:#x}: not at the same place in every dump")
            continue
        chg = collections.Counter()
        pairs = collections.Counter()
        rows = []
        for i, (off, quad) in enumerate(polys):
            fs = [fields(d, off, quad) for d in dumps]
            kinds = []
            if len({f[0] for f in fs}) > 1:
                kinds.append("uv")
            if len({f[1] for f in fs}) > 1:
                kinds.append("clut")
            if len({f[2] for f in fs}) > 1:
                kinds.append("page")
            if kinds:
                chg["+".join(kinds)] += 1
                clut = [struct.unpack("<H", f[1])[0] for f in fs]
                page = [struct.unpack("<H", f[2])[0] for f in fs]
                pairs[(tuple(sorted(set(page))), tuple(sorted(set(clut))))] += 1
                if len(rows) < 12:
                    rows.append((i, kinds, [f[0].hex() for f in fs][:4]))
        print(f"section {base:#x}: {ng} groups, {len(polys)} polygons, changed: {dict(chg)}")
        for (pg, cl), n in pairs.most_common(8):
            print(f"   pages {[hex(x) for x in pg]} cluts {[hex(x) for x in cl]}: {n} polygons")
        for r in rows:
            print("   poly", r)


if __name__ == "__main__":
    main(sys.argv[1:])
