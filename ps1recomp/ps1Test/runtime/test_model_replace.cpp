// Model replacement (runtime/gpu/model_replace.h,
// docs/notes/model-replacement.md).
#include "runtime/emuptr.h"
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/model_replace.h"
#include "runtime/gpu/texture_replace.h"
#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace ps1::gpu;
namespace fs = std::filesystem;

namespace {

uint32_t xy(int x, int y) { return (static_cast<uint32_t>(y) << 16) | (x & 0xFFFF); }

void put32(std::vector<uint8_t> &d, size_t at, uint32_t v) {
  for (int k = 0; k < 4; ++k)
    d[at + k] = static_cast<uint8_t>(v >> (8 * k));
}
void put16(std::vector<uint8_t> &d, size_t at, int v) {
  d[at] = static_cast<uint8_t>(v);
  d[at + 1] = static_cast<uint8_t>(v >> 8);
}

// A WEP block (the file from 0x10, as the game keeps it): 3 bones (root;
// grip, length -35; blade, its child), a group per geometry bone with two
// vertices each. `ptrBase` >= 0: the section fields as KSEG0 pointers for a
// block at that RAM offset (what the game does after loading).
std::vector<uint8_t> wepBlock(int64_t ptrBase = -1) {
  std::vector<uint8_t> b(0x200, 0);
  const uint32_t go = 0x40 + 3 * 16, vo = go + 2 * 4, po = vo + 4 * 8, to = po + 16;
  auto field = [&](uint32_t off) { return ptrBase >= 0 ? 0x80000000u | uint32_t(ptrBase + off) : off; };
  put32(b, 0x30, field(to));
  put32(b, 0x34, field(go));
  put32(b, 0x38, field(vo));
  put32(b, 0x3C, field(po));
  // bones: length, parent
  put32(b, 0x40, 0);
  b[0x44] = 47; // no parent (a mount id)
  put32(b, 0x50, static_cast<uint32_t>(-35));
  b[0x54] = 0;
  put32(b, 0x60, static_cast<uint32_t>(-188));
  b[0x64] = 1;
  // groups: bone, end vertex
  put16(b, go, 1);
  put16(b, go + 2, 2);
  put16(b, go + 4, 2);
  put16(b, go + 6, 4);
  const int16_t v[4][3] = {{-40, 5, 0}, {21, -4, 6}, {52, 3, -4}, {188, 0, 0}};
  for (int i = 0; i < 4; ++i)
    for (int k = 0; k < 3; ++k)
      put16(b, vo + 8 * i + 2 * k, v[i][k]);
  return b;
}

TEST(ModelRepWep, ParsesFileAndRamForms) {
  std::vector<uint8_t> file(0x10, 0);
  std::memcpy(file.data(), "H01\0", 4);
  file[4] = 3;
  const std::vector<uint8_t> blk = wepBlock();
  file.insert(file.end(), blk.begin(), blk.end());
  modelrep::Wep w;
  ASSERT_TRUE(modelrep::parseWep(file.data(), file.size(), w));
  ASSERT_EQ(w.verts.size(), 4u);
  EXPECT_EQ(w.verts[1], (std::array<int16_t, 4>{21, -4, 6, 1}));
  EXPECT_EQ(w.verts[3], (std::array<int16_t, 4>{188, 0, 0, 2}));
  ASSERT_EQ(w.origin.size(), 3u);
  EXPECT_EQ(w.origin[1][0], 0);  // the root has length 0
  EXPECT_EQ(w.origin[2][0], 35); // the grip's -length
  file[4] = 4; // the header's bone count must agree
  EXPECT_FALSE(modelrep::parseWep(file.data(), file.size(), w));

  // In RAM: pointers instead of offsets, found by a vertex; a decoy record
  // of the same vertex elsewhere is skipped.
  std::vector<uint8_t> ram(0x10000, 0);
  const std::vector<uint8_t> inRam = wepBlock(0x4000);
  std::copy(inRam.begin(), inRam.end(), ram.begin() + 0x4000);
  const int16_t want[3] = {52, 3, -4};
  put16(ram, 0x100, 52);
  put16(ram, 0x102, 3);
  put16(ram, 0x104, -4);
  modelrep::Wep r;
  ASSERT_TRUE(modelrep::findWep(ram.data(), ram.size(), want, r));
  EXPECT_EQ(r.addr, 0x4000u);
  EXPECT_EQ(r.verts, w.verts);
  const int16_t none[3] = {1, 2, 3};
  EXPECT_FALSE(modelrep::findWep(ram.data(), ram.size(), none, r));
}

// An SHP block: wepBlock's shape with one textured triangle (vertices 0, 2,
// 3) at the faces, which end at the AKAO section (0x30).
std::vector<uint8_t> shpBlock(int64_t ptrBase = -1, int faceV = 3) {
  std::vector<uint8_t> b = wepBlock(ptrBase);
  const uint32_t po = 0x40 + 3 * 16 + 2 * 4 + 4 * 8;
  b[po] = 0x24;
  b[po + 1] = 16;
  put16(b, po + 4, 0);
  put16(b, po + 6, 2 * 4);
  put16(b, po + 8, faceV * 4);
  return b;
}

TEST(ModelRepShp, KeyFollowsTheFacesAndBlockParsesInRam) {
  const std::vector<uint8_t> a = shpBlock(), b = shpBlock(-1, 2);
  modelrep::Shp sa, sb;
  ASSERT_TRUE(modelrep::parseShpBlock(a.data(), a.size(), sa));
  ASSERT_TRUE(modelrep::parseShpBlock(b.data(), b.size(), sb));
  EXPECT_NE(sa.key, sb.key); // a face's vertex index is in the key
  ASSERT_EQ(sa.parent.size(), 3u);
  EXPECT_EQ(sa.parent[2], 1);
  EXPECT_EQ(sa.parent[1], 0);
  EXPECT_EQ(sa.parent[0], -1); // 47 is a mount id, not a bone
  EXPECT_EQ(sa.boneHasVerts, (std::vector<uint8_t>{0, 1, 1}));

  // Pointers (the game's form) give the same key; a wrong face kind fails.
  const std::vector<uint8_t> inRam = shpBlock(0x4000);
  modelrep::Shp sr;
  ASSERT_TRUE(modelrep::parseShpBlock(inRam.data(), inRam.size(), sr, 0x4000));
  EXPECT_EQ(sr.key, sa.key);
  std::vector<uint8_t> bad = a;
  bad[0x40 + 3 * 16 + 2 * 4 + 4 * 8] = 0x55;
  EXPECT_FALSE(modelrep::parseShpBlock(bad.data(), bad.size(), sr));

  std::vector<uint8_t> ram(0x10000, 0);
  std::copy(inRam.begin(), inRam.end(), ram.begin() + 0x4000);
  const int16_t want[3] = {52, 3, -4};
  modelrep::Shp f;
  ASSERT_TRUE(modelrep::findShp(ram.data(), ram.size(), want, f));
  EXPECT_EQ(f.geo.addr, 0x4000u);
  EXPECT_EQ(f.key, sa.key);
}

uint32_t cop2c[32];
void gteState(int tz) {
  std::memset(cop2c, 0, sizeof cop2c);
  cop2c[0] = 4096;      // RT11, RT12 = 0
  cop2c[2] = 4096;      // RT22, RT23 = 0
  cop2c[4] = 4096;      // RT33
  cop2c[7] = static_cast<uint32_t>(tz);
  cop2c[24] = 160u << 16; // OFX
  cop2c[25] = 120u << 16; // OFY
  cop2c[26] = static_cast<uint32_t>(tz); // H = TZ: a vertex at z 0 lands 1:1
}

TEST(ModelRepGtecap, RemembersWordsAndVectorsForAFewVBlanks) {
  modelrep::gtecap::clear();
  gteState(1000);
  const int16_t v[3] = {7, -3, 0};
  modelrep::gtecap::record(xy(167, 117), cop2c, v[0], v[1], v[2], 1, 1);
  modelrep::gtecap::Hit h;
  ASSERT_TRUE(modelrep::gtecap::lookup(xy(167, 117), h));
  EXPECT_EQ(h.v[0], 7);
  EXPECT_EQ(h.snap.tr[2], 1000);
  EXPECT_EQ(h.snap.r[0], 4096);
  ASSERT_TRUE(modelrep::gtecap::lookupVector(v, h));
  EXPECT_EQ(h.snap.h, 1000);
  EXPECT_FALSE(modelrep::gtecap::lookup(xy(1, 1), h));
  for (int i = 0; i < 4; ++i)
    modelrep::gtecap::tick();
  EXPECT_FALSE(modelrep::gtecap::lookup(xy(167, 117), h));
  EXPECT_FALSE(modelrep::gtecap::lookupVector(v, h));
}

void drawArea(GPU &gpu, int x, int y, int w, int h) {
  gpu.writeGP0(0xE3000000 | (y << 10) | x);
  gpu.writeGP0(0xE4000000 | ((y + h - 1) << 10) | (x + w - 1));
  gpu.writeGP0(0xE5000000);
}

void upload(GPU &gpu, int x, int y, int w, int h, const std::vector<uint16_t> &words) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(xy(x, y));
  gpu.writeGP0(xy(w, h));
  for (size_t i = 0; i < words.size(); i += 2)
    gpu.writeGP0(words[i] | (i + 1 < words.size() ? uint32_t(words[i + 1]) << 16 : 0));
}

std::array<uint8_t, 3> at(const std::vector<uint8_t> &rgb, uint32_t w, int x, int y) {
  const uint8_t *p = rgb.data() + (static_cast<size_t>(y) * w + x) * 3;
  return {p[0], p[1], p[2]};
}

class ModelReplaceTest : public ::testing::Test {
protected:
  GPU gpu;
  fs::path dir;
  std::vector<uint8_t> ram = std::vector<uint8_t>(0x200000, 0);
  uint8_t *savedRam = nullptr;
  void SetUp() override {
    dir = fs::temp_directory_path() /
          ("ps1_modelrep_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir / "pack" / "models");
    savedRam = ps1::detail::g_emuptr_ram;
    ps1::emuptr_set_ram(ram.data());
    texrep::controller().setAsync(false);
    modelrep::gtecap::clear();
  }
  void TearDown() override {
    auto &c = texrep::controller();
    c.waitDecoded();
    c.setAsync(true);
    c.setPack("");
    ps1::detail::g_emuptr_ram = savedRam;
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

// The weapon's 16x16 15-bit texture (grey) and its key.
std::vector<uint16_t> weaponTexture() { return std::vector<uint16_t>(16 * 16, 0x4210); }

// A replacement: a square -20..20 (game units) at z 0, two triangles, a red
// 4x4 texture, in a .gltf with its .bin beside it.
void writeModel(const fs::path &models, const std::string &key) {
  const float s = 0.20f; // glTF metres; game = 100 * (x, -y, -z)
  const float pos[6][3] = {{-s, -s, 0}, {s, -s, 0}, {-s, s, 0}, {s, -s, 0}, {s, s, 0}, {-s, s, 0}};
  const float uv[6][2] = {{0, 1}, {1, 1}, {0, 0}, {1, 1}, {1, 0}, {0, 0}};
  std::vector<uint8_t> bin(sizeof pos + sizeof uv);
  std::memcpy(bin.data(), pos, sizeof pos);
  std::memcpy(bin.data() + sizeof pos, uv, sizeof uv);
  std::ofstream(models / "m.bin", std::ios::binary)
      .write(reinterpret_cast<const char *>(bin.data()), static_cast<std::streamsize>(bin.size()));
  texrep::RgbaImage img;
  img.w = img.h = 4;
  for (int i = 0; i < 16; ++i)
    img.rgba.insert(img.rgba.end(), {255, 0, 0, 255});
  const std::vector<uint8_t> png = texrep::encodePng(img);
  std::ofstream(models / "red.png", std::ios::binary)
      .write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
  std::ofstream(models / (key + ".gltf")) << R"({
 "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
 "nodes": [{"mesh": 0}],
 "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1}, "material": 0}]}],
 "materials": [{"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
 "textures": [{"source": 0}], "images": [{"uri": "red.png"}],
 "buffers": [{"uri": "m.bin", "byteLength": 120}],
 "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 72},
                 {"buffer": 0, "byteOffset": 72, "byteLength": 48}],
 "accessors": [{"bufferView": 0, "componentType": 5126, "count": 6, "type": "VEC3",
                "min": [-0.2, -0.2, 0], "max": [0.2, 0.2, 0]},
               {"bufferView": 1, "componentType": 5126, "count": 6, "type": "VEC2"}]
})";
}

TEST(ModelRepLoad, ReadsMeshesInGameSpace) {
  const fs::path d = fs::temp_directory_path() / "ps1_modelrep_load";
  fs::create_directories(d);
  writeModel(d, "0123456789abcdef");
  modelrep::Model m;
  std::string err;
  ASSERT_TRUE(modelrep::loadModel((d / "0123456789abcdef.gltf").string(), m, err)) << err;
  EXPECT_TRUE(err.empty()) << err;
  ASSERT_EQ(m.meshes.size(), 1u);
  EXPECT_EQ(m.triangles, 2u);
  ASSERT_EQ(m.images.size(), 1u);
  EXPECT_EQ(m.images[0].w, 4);
  // glTF y up -> the game's y down.
  EXPECT_FLOAT_EQ(m.meshes[0].pos[1], 20.0f);
  EXPECT_FLOAT_EQ(m.lo[0], -20.0f);
  EXPECT_FLOAT_EQ(m.hi[1], 20.0f);
  std::error_code ec;
  fs::remove_all(d, ec);
}

// The weapon's polygon (a 20x20 quad) is left out of the 2x picture and the
// 40x40 replacement drawn where the GTE put the weapon; 1x VRAM is exactly
// what the game drew; with no pack the picture is unchanged.
TEST_F(ModelReplaceTest, DrawsTheReplacementInsteadOfTheWeapon) {
  // The WEP block in RAM: bone 1 (the grip, origin 0) has the quad's four
  // corners as its vertices.
  std::vector<uint8_t> blk = wepBlock(0x1000);
  const int16_t corners[4][3] = {{-10, -10, 0}, {10, -10, 0}, {-10, 10, 0}, {10, 10, 0}};
  const uint32_t vo = 0x40 + 3 * 16 + 2 * 4;
  for (int i = 0; i < 4; ++i)
    for (int k = 0; k < 3; ++k)
      put16(blk, vo + 8 * i + 2 * k, corners[i][k]);
  put16(blk, 0x40 + 3 * 16 + 2, 4); // group 0 (bone 1): all four
  put16(blk, 0x40 + 3 * 16 + 4, 1);
  put16(blk, 0x40 + 3 * 16 + 6, 4); // group 1 (bone 2): none
  std::copy(blk.begin(), blk.end(), ram.begin() + 0x1000);

  // The texture's key, from a dump-free lookup: upload it and ask the pack.
  auto frame = [&](GPU &g) {
    g.reset();
    drawArea(g, 0, 0, 320, 240);
    g.setInternalRes(2);
    upload(g, 640, 0, 16, 16, weaponTexture());
    // The GTE projected the four corners (identity rotation, z 1000).
    modelrep::gtecap::clear();
    gteState(1000);
    for (const auto &c : corners)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    g.writeGP0(0x2D808080); // textured quad, raw
    g.writeGP0(xy(150, 110));
    g.writeGP0(0u << 16 | 0);
    g.writeGP0(xy(170, 110));
    g.writeGP0(static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16 | 15);
    g.writeGP0(xy(150, 130));
    g.writeGP0(15u << 8 | 0);
    g.writeGP0(xy(170, 130));
    g.writeGP0(15u << 8 | 15);
  };
  // The key: 15-bit source hash, depth 2.
  const uint64_t key = texrep::texKey(
      texrep::Tracker::hashRect(weaponTexture().data(), 16, 16, 16), 2);
  char name[17];
  std::snprintf(name, sizeof name, "%016llx", static_cast<unsigned long long>(key));
  writeModel(dir / "pack" / "models", name);

  GPU plain;
  frame(plain);
  texrep::controller().setPack((dir / "pack").string());
  frame(gpu);
  for (size_t i = 0; i < 1024 * 512; ++i)
    ASSERT_EQ(gpu.getVRAM()[i].raw, plain.getVRAM()[i].raw) << i;
  std::vector<uint8_t> rgb, base;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  ASSERT_TRUE(plain.composeHiResDisplay(base, w, h));
  // The original's grey inside the quad without the pack; red with it, and
  // red beyond the quad too (the replacement is twice as wide).
  EXPECT_EQ(at(base, w, 320, 240)[0], at(base, w, 320, 240)[1]);
  for (auto p : {std::array<int, 2>{320, 240}, {300 + 1, 222 + 1}, {286, 206}, {352, 272}}) {
    const auto c = at(rgb, w, p[0], p[1]);
    EXPECT_GE(c[0], 240) << p[0] << "," << p[1];
    EXPECT_EQ(c[1], 0) << p[0] << "," << p[1];
  }
  // Outside the replacement: unchanged.
  EXPECT_EQ(at(rgb, w, 250, 240), at(base, w, 250, 240));
  EXPECT_EQ(at(rgb, w, 380, 240), at(base, w, 380, 240));

  // Pack none: identical to no pack.
  texrep::controller().setPack("");
  GPU again;
  frame(again);
  std::vector<uint8_t> none;
  ASSERT_TRUE(again.composeHiResDisplay(none, w, h));
  EXPECT_EQ(none, base);
}


// A room geometry section: one group, a triangle and a quad (the layout
// tools/mpd_model.py documents). Corners are multiples of 8 apart.
std::vector<uint8_t> roomSection() {
  std::vector<uint8_t> g(4 + 64 + 8 + 32 + 40, 0);
  put32(g, 0, 1);
  put32(g, 4 + 64, 1);
  put32(g, 4 + 64 + 4, 1);
  auto poly = [&](size_t at, bool quad, int x, int y, int z) {
    put16(g, at, x);
    put16(g, at + 2, y);
    put16(g, at + 4, z);
    g[at + 6] = 4; // vertex 2 = v1 + (32, 0, 0)
    g[at + 10] = 4; // vertex 3 = v1 + (0, 32, 0)
    g[at + 15] = quad ? 0x3C : 0x34;
    if (quad) {
      g[at + 32] = 4; // vertex 4 = v1 + (32, 32, 0)
      g[at + 33] = 4;
    }
  };
  poly(4 + 64 + 8, false, 100, 0, 0);
  poly(4 + 64 + 8 + 32, true, -16, -16, 0);
  return g;
}

TEST(ModelRepRoom, ParsesTheSectionAndFindsItInRam) {
  const std::vector<uint8_t> g = roomSection();
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  EXPECT_EQ(r.polys, 2u);
  EXPECT_EQ(r.size, g.size());
  const int16_t c[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  for (const auto &v : c)
    EXPECT_TRUE(r.verts.count(modelrep::packVec(v)));
  const int16_t tri2[3] = {132, 0, 0};
  EXPECT_TRUE(r.verts.count(modelrep::packVec(tri2)));
  // Cut short, or a polygon without the GPU command: not a section.
  EXPECT_FALSE(modelrep::parseRoom(g.data(), g.size() - 4, r));
  std::vector<uint8_t> bad = g;
  bad[4 + 64 + 8 + 15] = 0;
  EXPECT_FALSE(modelrep::parseRoom(bad.data(), bad.size(), r));
  // In RAM at an aligned offset, found by its key.
  modelrep::Room want;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), want));
  std::vector<uint8_t> ram(0x4000, 0);
  std::copy(g.begin(), g.end(), ram.begin() + 0x1230);
  modelrep::Room found;
  EXPECT_FALSE(modelrep::findRoom(ram.data(), ram.size(), {want.key + 1}, found));
  ASSERT_TRUE(modelrep::findRoom(ram.data(), ram.size(), {want.key}, found));
  EXPECT_EQ(found.addr, 0x1230u);
  EXPECT_EQ(found.key, want.key);
}

// A room's polygons (the quad's four corners are vertices of the room in
// RAM) are left out of the 2x picture and the pack's room drawn where the
// camera's GTE state puts it; 1x VRAM is what the game drew; with no pack
// nothing changes.
TEST_F(ModelReplaceTest, DrawsTheReplacementRoomInsteadOfItsPolygons) {
  const std::vector<uint8_t> g = roomSection();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  const int16_t corners[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  auto frame = [&](GPU &gp) {
    gp.reset();
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    for (const auto &c : corners)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2D808080); // textured quad, raw
    gp.writeGP0(xy(144, 104));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(176, 104));
    gp.writeGP0(static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16 | 15);
    gp.writeGP0(xy(144, 136));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(176, 136));
    gp.writeGP0(15u << 8 | 15);
  };
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeModel(dir / "pack" / "models", name);
  GPU plain;
  frame(plain);
  texrep::controller().setPack((dir / "pack").string());
  frame(gpu);
  for (size_t i = 0; i < 1024 * 512; ++i)
    ASSERT_EQ(gpu.getVRAM()[i].raw, plain.getVRAM()[i].raw) << i;
  std::vector<uint8_t> rgb, base;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  ASSERT_TRUE(plain.composeHiResDisplay(base, w, h));
  EXPECT_EQ(at(base, w, 320, 240)[0], at(base, w, 320, 240)[1]); // the original's grey
  const auto c = at(rgb, w, 320, 240);
  EXPECT_GE(c[0], 240); // the replacement's red
  EXPECT_EQ(c[1], 0);
  EXPECT_EQ(at(rgb, w, 250, 240), at(base, w, 250, 240));

  // A room whose section is not in RAM: the original draws.
  std::fill(ram.begin() + 0x2000, ram.begin() + 0x2000 + g.size(), 0);
  GPU gone;
  frame(gone);
  std::vector<uint8_t> noRoom;
  ASSERT_TRUE(gone.composeHiResDisplay(noRoom, w, h));
  EXPECT_EQ(noRoom, base);
}

} // namespace
