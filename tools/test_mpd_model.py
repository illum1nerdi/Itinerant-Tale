"""Unit test for tools/mpd_model.py's UV pairing, on a synthetic room (no disc).

A triangle's file order of UV pairs is (+19/+23, +24/+25, +28/+29) and vertex k
takes pair k+1 mod 3; a quad's fourth pair (+35/+39) is vertex 3's.

    python -I -m unittest tools.test_mpd_model      (or pytest)
"""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mpd_model  # noqa: E402


def poly(quad, pairs):
    """A 32/40-byte polygon record; `pairs` = the UV pairs in file order."""
    b = bytearray(40 if quad else 32)
    struct.pack_into("<3h", b, 0, 0, 0, 0)
    struct.pack_into("<3b", b, 6, 8, 0, 0)    # vertex 2: +64 in x
    struct.pack_into("<3b", b, 9, 0, 0, 8)    # vertex 3: +64 in z
    b[15] = 0x3C if quad else 0x34
    b[19], b[23] = pairs[0]
    b[24], b[25] = pairs[1]
    b[28], b[29] = pairs[2]
    struct.pack_into("<H", b, 26, 0x7800)
    struct.pack_into("<H", b, 30, 0x0008)
    if quad:
        struct.pack_into("<3b", b, 32, 8, 0, 8)
        b[35], b[39] = pairs[3]
    return bytes(b)


def mpd(polys, ntri, nquad):
    geo = struct.pack("<I", 1) + bytes(64) + struct.pack("<2I", ntri, nquad) + b"".join(polys)
    sec = struct.pack("<I", len(geo)) + bytes(92)
    return struct.pack("<2I", 8, len(sec) + len(geo)) + sec + geo


class UvPairing(unittest.TestCase):
    def test_triangle_vertex_k_takes_pair_k_plus_1(self):
        pairs = [(10, 11), (20, 21), (30, 31)]
        m = mpd_model.Mpd(mpd([poly(False, pairs)], 1, 0))
        self.assertEqual(m.polys()[0].uv, [pairs[1], pairs[2], pairs[0]])

    def test_quad_keeps_fourth_pair_on_vertex_3(self):
        pairs = [(10, 11), (20, 21), (30, 31), (40, 41)]
        m = mpd_model.Mpd(mpd([poly(True, pairs)], 0, 1))
        self.assertEqual(m.polys()[0].uv, [pairs[1], pairs[2], pairs[0], pairs[3]])

    def test_gltf_uvs_follow_vertices(self):
        pairs = [(10, 11), (20, 21), (30, 31), (40, 41)]
        m = mpd_model.Mpd(mpd([poly(True, pairs)], 0, 1))
        g, blob, _ = mpd_model.gltf_of(m, "k", {})
        self.assertEqual(mpd_model.reload_check(g, blob, m, {}), "")
        a = g["accessors"][g["meshes"][0]["primitives"][0]["attributes"]["TEXCOORD_0"]]
        import numpy as np
        uv = np.frombuffer(blob, "<f4", 12, g["bufferViews"][a["bufferView"]]["byteOffset"]).reshape(-1, 2)
        # triangles (0,2,1) and (1,2,3): vertex 0 has pair 1, 1 has 2, 2 has 0, 3 has 3
        want = [pairs[1], pairs[0], pairs[2], pairs[2], pairs[0], pairs[3]]
        self.assertEqual([tuple(round(float(c) * 256) for c in p) for p in uv], want)


if __name__ == "__main__":
    unittest.main()
