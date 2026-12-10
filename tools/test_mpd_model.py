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


class DoubleSided(unittest.TestCase):
    """The command byte's bit 0 is the game's double-sided flag (its room
    emitter culls NCLIP < 0 faces unless it is set): single-sided polygons get
    a single-sided material, the others a double-sided one."""

    def test_material_doubleSided_follows_command_bit_0(self):
        one, two = poly(False, [(1, 2)] * 3), bytearray(poly(False, [(1, 2)] * 3))
        two[15] = 0x35
        m = mpd_model.Mpd(mpd([one, bytes(two)], 2, 0))
        g, blob, _ = mpd_model.gltf_of(m, "k", {})
        self.assertEqual(mpd_model.reload_check(g, blob, m, {}), "")
        prims = g["meshes"][0]["primitives"]
        self.assertEqual(sorted(g["materials"][p["material"]]["doubleSided"] for p in prims), [False, True])
        self.assertEqual(len(prims), 2)

    def test_quad_halves_share_the_flag(self):
        q = bytearray(poly(True, [(1, 2)] * 4))
        q[15] = 0x3D
        m = mpd_model.Mpd(mpd([bytes(q)], 0, 1))
        g, _, _ = mpd_model.gltf_of(m, "k", {})
        self.assertTrue(all(mt["doubleSided"] for mt in g["materials"]))


class DumpName(unittest.TestCase):
    """The dump's file name is the one the runtime loads (models/room_<key>.gltf)."""

    def test_stem_and_buffer_uri_carry_the_room_prefix(self):
        m = mpd_model.Mpd(mpd([poly(False, [(1, 2)] * 3)], 1, 0))
        g, _, _ = mpd_model.gltf_of(m, "abcd", {})
        self.assertEqual(mpd_model.pack_stem("abcd"), "room_abcd")
        self.assertEqual(g["buffers"][0]["uri"], "room_abcd.bin")


class SemiTransparent(unittest.TestCase):
    """Command bit 1 makes a polygon semi-transparent, with the GPU mode from
    the texture page's ABR bits (5-6): its material carries extras ps1_blend;
    an opaque polygon's carries none."""

    def test_material_carries_the_blend_mode(self):
        polys = []
        for cmd, page in ((0x34, 0x0008), (0x36, 0x0008), (0x36, 0x0028), (0x36, 0x0048), (0x36, 0x0068)):
            b = bytearray(poly(False, [(1, 2)] * 3))
            b[15] = cmd
            struct.pack_into("<H", b, 30, page)
            polys.append(bytes(b))
        m = mpd_model.Mpd(mpd(polys, 5, 0))
        g, blob, _ = mpd_model.gltf_of(m, "k", {})
        self.assertEqual(mpd_model.reload_check(g, blob, m, {}), "")
        prims = g["meshes"][0]["primitives"]
        self.assertEqual(len(prims), 5)
        modes = sorted((g["materials"][p["material"]]["extras"].get("ps1_blend", -1)) for p in prims)
        self.assertEqual(modes, [-1, 0, 1, 2, 3])

    def test_same_page_opaque_and_semi_are_split(self):
        a, b = bytearray(poly(False, [(1, 2)] * 3)), bytearray(poly(False, [(1, 2)] * 3))
        b[15] = 0x36
        m = mpd_model.Mpd(mpd([bytes(a), bytes(b)], 2, 0))
        g, _, _ = mpd_model.gltf_of(m, "k", {})
        self.assertEqual(len(g["materials"]), 2)


class VertexColour(unittest.TestCase):
    """The GPU modulates texel * colour / 128: 128 is neutral and the lit
    parts of a room go to 255, so COLOR_0 is colour / 128 unclamped (clamping
    to 1.0 took a room's torchlight away)."""

    def test_over_bright_colours_are_not_clamped(self):
        b = bytearray(poly(False, [(1, 2)] * 3))
        b[12:15] = bytes((255, 128, 32))
        b[16:19] = bytes((64, 200, 128))
        m = mpd_model.Mpd(mpd([bytes(b)], 1, 0))
        g, blob, _ = mpd_model.gltf_of(m, "k", {})
        self.assertEqual(mpd_model.reload_check(g, blob, m, {}), "")
        import numpy as np
        acc = g["accessors"][g["meshes"][0]["primitives"][0]["attributes"]["COLOR_0"]]
        bv = g["bufferViews"][acc["bufferView"]]
        c = np.frombuffer(blob, "<f4", acc["count"] * 4, bv["byteOffset"]).reshape(-1, 4)
        self.assertAlmostEqual(float(c.max()), 255 / 128.0, places=5)
        self.assertAlmostEqual(float(c[:, 0].max()), 255 / 128.0, places=5)
        self.assertAlmostEqual(float(c[:, 1].max()), 200 / 128.0, places=5)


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
