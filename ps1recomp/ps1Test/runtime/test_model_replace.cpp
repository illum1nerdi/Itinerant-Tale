// Model replacement (runtime/gpu/model_replace.h,
// docs/notes/model-replacement.md).
#include <cmath>
#include "runtime/emuptr.h"
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/model_replace.h"
#include "runtime/gpu/texture_replace.h"
#include "runtime/state_io.h"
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
  // A picture takes up to 5 VBlanks to build and draw (the game's rate is 12 to
  // 20 pictures a second), and its first polygons were projected at its start.
  // (A room polygon looks back that far; characters and weapons tell their
  // states apart by recency and keep the short default.)
  for (int i = 0; i < 5; ++i)
    modelrep::gtecap::tick();
  EXPECT_FALSE(modelrep::gtecap::lookup(xy(167, 117), h));
  EXPECT_TRUE(modelrep::gtecap::lookup(xy(167, 117), h, modelrep::gtecap::kRoomAge));
  EXPECT_TRUE(modelrep::gtecap::lookupVector(v, h, modelrep::gtecap::kRoomAge));
  for (int i = 0; i < 8; ++i)
    modelrep::gtecap::tick();
  EXPECT_FALSE(modelrep::gtecap::lookup(xy(167, 117), h, modelrep::gtecap::kRoomAge));
  EXPECT_FALSE(modelrep::gtecap::lookupVector(v, h, modelrep::gtecap::kRoomAge));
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
void writeModel(const fs::path &models, const std::string &key,
                std::array<uint8_t, 3> col = {255, 0, 0}, const char *materialExtra = "",
                uint8_t texAlpha = 255) {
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
    img.rgba.insert(img.rgba.end(), {col[0], col[1], col[2], texAlpha});
  const std::vector<uint8_t> png = texrep::encodePng(img);
  std::ofstream(models / ("img_" + key + ".png"), std::ios::binary)
      .write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
  std::string gltf = R"({
 "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
 "nodes": [{"mesh": 0}],
 "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1}, "material": 0}]}],
 "materials": [{"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
 "textures": [{"source": 0}], "images": [{"uri": "IMG"}],
 "buffers": [{"uri": "m.bin", "byteLength": 120}],
 "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 72},
                 {"buffer": 0, "byteOffset": 72, "byteLength": 48}],
 "accessors": [{"bufferView": 0, "componentType": 5126, "count": 6, "type": "VEC3",
                "min": [-0.2, -0.2, 0], "max": [0.2, 0.2, 0]},
               {"bufferView": 1, "componentType": 5126, "count": 6, "type": "VEC2"}]
})";
  gltf.replace(gltf.find("IMG"), 3, "img_" + key + ".png");
  gltf.replace(gltf.find("\"materials\": [{") + 15, 0, materialExtra);
  std::ofstream(models / (key + ".gltf")) << gltf;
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


// A glTF material's alphaMode BLEND (and "ps1_blend") applies to a room's meshes
// only. A weapon's mesh keeps the old rule: a texel with alpha below 128 is a
// hole, whatever the material says (a BLEND weapon or character does not turn
// into a translucent one, and a character's fade stays the game's: the mesh
// rule is off for everything but rooms, `meshBlend` in rasterModel).
TEST_F(ModelReplaceTest, GltfBlendOnAWeaponMeshIsNotApplied) {
  std::vector<uint8_t> blk = wepBlock(0x1000);
  const int16_t corners[4][3] = {{-10, -10, 0}, {10, -10, 0}, {-10, 10, 0}, {10, 10, 0}};
  const uint32_t vo = 0x40 + 3 * 16 + 2 * 4;
  for (int i = 0; i < 4; ++i)
    for (int k = 0; k < 3; ++k)
      put16(blk, vo + 8 * i + 2 * k, corners[i][k]);
  put16(blk, 0x40 + 3 * 16 + 2, 4);
  put16(blk, 0x40 + 3 * 16 + 4, 1);
  put16(blk, 0x40 + 3 * 16 + 6, 4);
  std::copy(blk.begin(), blk.end(), ram.begin() + 0x1000);
  const uint64_t key = texrep::texKey(
      texrep::Tracker::hashRect(weaponTexture().data(), 16, 16, 16), 2);
  char name[17];
  std::snprintf(name, sizeof name, "%016llx", static_cast<unsigned long long>(key));
  auto centre = [&](const char *mat, uint8_t alpha) {
    fs::remove_all(dir / "pack" / "models");
    fs::create_directories(dir / "pack" / "models");
    writeModel(dir / "pack" / "models", name, {255, 0, 0}, mat, alpha);
    texrep::controller().setPack("");
    texrep::controller().setPack((dir / "pack").string());
    GPU g;
    drawArea(g, 0, 0, 320, 240);
    g.setInternalRes(2);
    upload(g, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    g.writeGP0(0x60808080); // grey behind
    g.writeGP0(xy(100, 70));
    g.writeGP0(120u | 100u << 16);
    for (const auto &c : corners)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    g.writeGP0(0x2D808080);
    g.writeGP0(xy(150, 110));
    g.writeGP0(0u << 16 | 0);
    g.writeGP0(xy(170, 110));
    g.writeGP0(static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16 | 15);
    g.writeGP0(xy(150, 130));
    g.writeGP0(15u << 8 | 0);
    g.writeGP0(xy(170, 130));
    g.writeGP0(15u << 8 | 15);
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    EXPECT_TRUE(g.composeHiResDisplay(rgb, w, h));
    return at(rgb, w, 320, 240);
  };
  const auto opaque = centre("", 255);
  EXPECT_GE(opaque[0], 240);
  EXPECT_EQ(opaque[1], 0);
  const std::string blendMat = "\"alphaMode\": \"BLEND\", \"extras\": {\"ps1_blend\": 1}, ";
  EXPECT_EQ(centre(blendMat.c_str(), 255), opaque);
  // alpha 100: a hole (the grey behind shows), BLEND or not, not a 40% red.
  const auto hole = centre("", 100);
  EXPECT_EQ(centre(blendMat.c_str(), 100), hole);
  EXPECT_LT(hole[0], 200);
}

// Clipping a triangle to the near plane keeps the winding, cuts at the plane
// and interpolates the attributes in camera space.
TEST(ModelRepClip, CutsToTheNearPlane) {
  using modelrep::clip::Vert;
  auto vert = [](double x, double y, double z, double u) {
    Vert v{};
    v.c[0] = x;
    v.c[1] = y;
    v.c[2] = z;
    v.a[0] = u;
    return v;
  };
  Vert out[4];
  // All in front: untouched. All behind: gone.
  Vert in[3] = {vert(0, 0, 10, 0), vert(1, 0, 10, 1), vert(0, 1, 10, 2)};
  EXPECT_EQ(modelrep::clip::nearPlane(in, 8, out), 3);
  EXPECT_EQ(out[2].a[0], 2);
  Vert behind[3] = {vert(0, 0, 1, 0), vert(1, 0, 2, 0), vert(0, 1, 3, 0)};
  EXPECT_EQ(modelrep::clip::nearPlane(behind, 8, out), 0);
  // One corner behind: a quad whose two new corners are on the plane.
  Vert one[3] = {vert(0, 0, 4, 0), vert(8, 0, 12, 8), vert(0, 8, 12, 4)};
  ASSERT_EQ(modelrep::clip::nearPlane(one, 8, out), 4);
  int onPlane = 0;
  for (int i = 0; i < 4; ++i) {
    EXPECT_GE(out[i].c[2], 8.0);
    if (out[i].c[2] == 8.0) {
      ++onPlane;
      // halfway along each edge from the corner at z 4: u likewise.
      EXPECT_NEAR(out[i].a[0], out[i].c[0] > 0 ? 4.0 : 2.0, 1e-9);
    }
  }
  EXPECT_EQ(onPlane, 2);
  // Two behind: a triangle.
  Vert two[3] = {vert(0, 0, 4, 0), vert(8, 0, 4, 0), vert(0, 8, 12, 0)};
  EXPECT_EQ(modelrep::clip::nearPlane(two, 8, out), 3);
  // The area's sign (the winding) is kept.
  auto area = [](const Vert *v, int n) {
    double a = 0;
    for (int i = 0; i < n; ++i) {
      const Vert &p = v[i], &q = v[(i + 1) % n];
      a += p.c[0] * q.c[1] - q.c[0] * p.c[1];
    }
    return a;
  };
  ASSERT_EQ(modelrep::clip::nearPlane(one, 8, out), 4);
  EXPECT_GT(area(one, 3) * area(out, 4), 0);
}

TEST(ModelRepDepth, ProjectsAndOrders) {
  gteState(1000);
  modelrep::gtecap::clear();
  const int16_t v[3] = {20, -10, 0};
  modelrep::gtecap::record(xy(180, 110), cop2c, v[0], v[1], v[2], 1, 1);
  modelrep::gtecap::Hit h;
  ASSERT_TRUE(modelrep::gtecap::lookup(xy(180, 110), h));
  double sx, sy, z;
  ASSERT_TRUE(modelrep::depth::project(h.snap, h.v, sx, sy, z));
  EXPECT_NEAR(sx, 180, 1e-9);
  EXPECT_NEAR(sy, 110, 1e-9);
  EXPECT_NEAR(z, 1000, 1e-9);
  EXPECT_TRUE(modelrep::depth::matches(h.snap, h.v, 181, 109, 2.0, z));
  EXPECT_FALSE(modelrep::depth::matches(h.snap, h.v, 190, 110, 2.0, z)); // another vertex's word
  // A plane through three screen vertices gives 1/z everywhere.
  const double x[3] = {0, 10, 0}, y[3] = {0, 0, 10}, iz[3] = {0.001, 0.002, 0.003};
  const auto pl = modelrep::depth::planeOf(x, y, iz);
  ASSERT_TRUE(pl.ok);
  EXPECT_NEAR(pl.at(5, 5), 0.0025, 1e-12);
  const double fx[3] = {0, 5, 10}, fy[3] = {0, 5, 10};
  EXPECT_FALSE(modelrep::depth::planeOf(fx, fy, iz).ok); // flat on screen
  // A primitive is hidden only where the room is nearer (by more than a hair).
  EXPECT_TRUE(modelrep::depth::hidden(1.0f / 1000, 1.0 / 2000));
  EXPECT_FALSE(modelrep::depth::hidden(1.0f / 2000, 1.0 / 1000));
  EXPECT_FALSE(modelrep::depth::hidden(1.0f / 1000, 1.0 / 1001)); // coplanar shadow
  EXPECT_FALSE(modelrep::depth::hidden(0.0f, 1.0 / 1000));        // no room there
  modelrep::depth::Buffer b;
  b.reset(nullptr, 10, 20, 4, 3, 7);
  EXPECT_TRUE(b.has(10, 20));
  EXPECT_FALSE(b.has(14, 20));
  b.at(13, 22) = 0.5f;
  EXPECT_EQ(b.at(13, 22), 0.5f);
  EXPECT_EQ(b.at(10, 20), 0.0f);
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

// The RAM scans find what a byte-by-byte search would, wherever the record
// sits relative to the 16-byte vector loads and the end of RAM.
TEST(ModelRepScan, WepFoundAtEveryWordOffsetAndNearTheEnd) {
  const int16_t want[3] = {52, 3, -4};
  for (size_t base : {size_t(0x4000), size_t(0x4004), size_t(0x4008), size_t(0x400C), size_t(0x4010),
                      size_t(0xFE00)}) {
    std::vector<uint8_t> ram(0x10000, 0);
    const std::vector<uint8_t> inRam = wepBlock(static_cast<int64_t>(base));
    std::copy(inRam.begin(), inRam.end(), ram.begin() + static_cast<std::ptrdiff_t>(base));
    // An unaligned copy of the record first (not a vertex list: skipped).
    put16(ram, 0x103, 52);
    put16(ram, 0x105, 3);
    put16(ram, 0x107, -4);
    modelrep::Wep r;
    ASSERT_TRUE(modelrep::findWep(ram.data(), ram.size(), want, r)) << base;
    EXPECT_EQ(r.addr, base);
  }
}

TEST(ModelRepScan, RoomSlicesFindTheFirstMatchLikeOnePass) {
  const std::vector<uint8_t> g = roomSection();
  modelrep::Room want;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), want));
  std::vector<uint8_t> ram(0x4000, 0);
  std::copy(g.begin(), g.end(), ram.begin() + 0x1230);
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  const std::unordered_set<uint64_t> keys{want.key};
  for (size_t slice : {size_t(0x100), size_t(0x1234 & ~3), size_t(0x4)}) {
    modelrep::RoomScan scan;
    modelrep::Room found;
    int calls = 0;
    modelrep::ScanResult st;
    do {
      st = modelrep::findRoomSlice(ram.data(), ram.size(), keys, found, scan, slice);
      ++calls;
    } while (st == modelrep::ScanResult::More && calls < 100000);
    ASSERT_EQ(st, modelrep::ScanResult::Found) << slice;
    EXPECT_EQ(found.addr, 0x1230u);
    EXPECT_EQ(scan.cursor, 0u); // ready for the next pass
    if (slice <= 0x1000)
      EXPECT_GT(calls, 1);
  }
  // No match: More until the end, then NotFound, and the next pass starts over.
  modelrep::RoomScan scan;
  modelrep::Room found;
  int more = 0;
  modelrep::ScanResult st;
  const std::unordered_set<uint64_t> none{want.key + 1};
  while ((st = modelrep::findRoomSlice(ram.data(), ram.size(), none, found, scan, 0x400)) ==
         modelrep::ScanResult::More)
    ++more;
  EXPECT_EQ(st, modelrep::ScanResult::NotFound);
  EXPECT_EQ(more, 15); // (0x4000 bytes in 0x400 slices)
  EXPECT_EQ(scan.cursor, 0u);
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

// Polygons whose UV bytes the game rewrites every picture (water, flowing
// light) are marked after a few changes; a one-time rewrite (the CLUT and page
// words after loading) is not. The pack's triangles at an animated polygon's
// corners are masked, others are not.
TEST(ModelRepRoom, AnimatedPolygonsAreMarkedByRepeatedRewrites) {
  std::vector<uint8_t> g = roomSection();
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  modelrep::RoomAnim a;
  ASSERT_TRUE(a.init(g.data(), g.size(), r));
  ASSERT_EQ(a.off.size(), 2u);
  const size_t tri = 4 + 64 + 8, quad = tri + 32;
  // A one-time fixup of the CLUT and page words: not animation.
  put16(g, tri + 26, 0x38B0);
  put16(g, tri + 30, 0x0011);
  EXPECT_FALSE(a.sample(g.data(), true));
  EXPECT_FALSE(a.sample(g.data(), true));
  // The quad's V bytes scroll: marked at the third change, not before.
  for (int i = 1; i <= modelrep::RoomAnim::kChanges; ++i) {
    g[quad + 23] = static_cast<uint8_t>(3 * i);
    g[quad + 39] = static_cast<uint8_t>(3 * i);
    EXPECT_EQ(a.sample(g.data(), true), i == modelrep::RoomAnim::kChanges) << i;
  }
  EXPECT_EQ(a.animated, 1u);
  EXPECT_EQ(a.version, 1u);
  EXPECT_EQ(a.corners.size(), 4u); // a quad's four triples
  EXPECT_EQ(a.edges.size(), 6u);
  // A changing field is re-based, not counted, while `count` is false.
  modelrep::RoomAnim b;
  ASSERT_TRUE(b.init(g.data(), g.size(), r));
  for (int i = 0; i < 6; ++i) {
    g[tri + 19] = static_cast<uint8_t>(i + 1);
    EXPECT_FALSE(b.sample(g.data(), false));
  }
  EXPECT_EQ(b.animated, 0u);
  // The mask: the quad's two triangles (the dumper's split 0,1,2 and 1,3,2) and
  // a triangle elsewhere; only the quad's are masked.
  modelrep::Model m;
  modelrep::Mesh me;
  const float p[5][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}, {100, 0, 0}};
  for (const auto &v : p)
    me.pos.insert(me.pos.end(), {v[0], v[1], v[2]});
  me.idx = {0, 1, 2, 1, 3, 2, 4, 1, 2};
  m.meshes.push_back(me);
  const modelrep::TriMask mask = modelrep::roomAnimMask(m, a);
  ASSERT_EQ(mask.size(), 1u);
  EXPECT_EQ(mask[0], (std::vector<uint8_t>{1, 1, 0}));
}

// The same room in the GPU: a quad the game keeps rewriting is replaced until
// it is known to animate (not for the first half second after the room binds),
// then the original draws it; a quad that is not rewritten stays replaced.
TEST_F(ModelReplaceTest, AnimatedRoomPolygonIsLeftToTheOriginal) {
  const std::vector<uint8_t> g = roomSection();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeModel(dir / "pack" / "models", name);
  texrep::controller().setPack((dir / "pack").string());
  const int16_t corners[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const size_t quadAt = 0x2000 + 4 + 64 + 8 + 32;
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  auto run = [&](bool rewrite, int pictures, std::vector<bool> &replaced) {
    GPU gp;
    gp.reset();
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    drawArea(gp, 0, 0, 320, 240);
    for (int p = 1; p <= pictures; ++p) {
      if (rewrite) // the game scrolls the quad's V bytes
        for (const size_t o : {size_t(23), size_t(39)})
          ram[quadAt + o] = static_cast<uint8_t>(3 * p);
      gp.writeGP1(0x05000000u | (static_cast<uint32_t>(p * 16) << 10));
      gp.writeGP0(0x02000000u);
      gp.writeGP0(0);
      gp.writeGP0(240u << 16 | 320);
      gteState(1000);
      for (const auto &c : corners)
        modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
      gp.writeGP0(0x2D808080);
      gp.writeGP0(xy(144, 104));
      gp.writeGP0(0u << 16 | 0);
      gp.writeGP0(xy(176, 104));
      gp.writeGP0(tp | 15);
      gp.writeGP0(xy(144, 136));
      gp.writeGP0(15u << 8 | 0);
      gp.writeGP0(xy(176, 136));
      gp.writeGP0(15u << 8 | 15);
      gp.onVBlank();
      gp.onVBlank();
      gp.writeGP1(0x05000000u);
      std::vector<uint8_t> rgb;
      uint32_t w = 0, h = 0;
      ASSERT_TRUE(gp.composeHiResDisplay(rgb, w, h));
      const auto c = at(rgb, w, 320, 240);
      replaced.push_back(c[0] >= 240 && c[1] == 0);
    }
  };
  std::vector<bool> still, scrolling;
  run(false, 40, still);
  run(true, 40, scrolling);
  ASSERT_EQ(still.size(), 40u);
  for (int i = 0; i < 40; ++i)
    EXPECT_TRUE(still[i]) << "unrewritten quad, picture " << i + 1;
  EXPECT_TRUE(scrolling[2]);   // (settling after the bind: the replacement)
  EXPECT_FALSE(scrolling[39]); // known to scroll by now: the original (grey)
  // It stays with the original once marked.
  int firstOriginal = -1;
  for (int i = 0; i < 40; ++i) {
    if (!scrolling[i] && firstOriginal < 0)
      firstOriginal = i;
    if (firstOriginal >= 0)
      EXPECT_FALSE(scrolling[i]) << i;
  }
  EXPECT_GT(firstOriginal, 10); // not before the settling time (30 VBlanks)
}

// A room polygon is drawn some VBlanks after its corners were projected (the
// game builds a whole picture's lists first, 2 to 5 VBlanks at its frame rate):
// the corners must still be found then, or the polygon is left to the original
// and draws over the replacement (Snowfly Forest 40:0: pale wedges, one picture
// in a few). Not after the capture has long expired.
TEST_F(ModelReplaceTest, RoomPolygonDrawnAfterAPicturesBuildTimeIsStillReplaced) {
  const std::vector<uint8_t> g = roomSection();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  const int16_t corners[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  auto frame = [&](GPU &gp, int ticks) {
    gp.reset();
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    for (const auto &c : corners)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    for (int i = 0; i < ticks; ++i)
      modelrep::gtecap::tick();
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
  texrep::controller().setPack((dir / "pack").string());
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  for (int ticks : {0, 5}) { // (the room is drawn: the replacement's red at the centre)
    GPU gp;
    frame(gp, ticks);
    ASSERT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    const auto c = at(rgb, w, 320, 240);
    EXPECT_GE(c[0], 240) << ticks;
    EXPECT_EQ(c[1], 0) << ticks;
  }
  GPU old; // (a capture 20 VBlanks old is no capture of this picture: the original's grey)
  frame(old, 20);
  ASSERT_TRUE(old.composeHiResDisplay(rgb, w, h));
  const auto c = at(rgb, w, 320, 240);
  EXPECT_EQ(c[0], c[1]);
}

// A corner's screen word that another model projected to the same pixel
// afterwards is skipped, not a reason to leave the polygon to the original
// (Snowfly Forest 40:0: pale wedges drawn over the replacement foliage).
TEST_F(ModelReplaceTest, ARoomCornerWordTakenByAnotherModelDoesNotRefuseThePolygon) {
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
    // A foreign vector lands on a corner's pixel later, with a later state
    // (a character; not a room vertex).
    gteState(1001);
    modelrep::gtecap::record(xy(144, 104), cop2c, 7, 7, 7, 1, 1);
    gp.writeGP0(0x2D808080);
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
  texrep::controller().setPack((dir / "pack").string());
  frame(gpu);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  const auto c = at(rgb, w, 320, 240);
  EXPECT_GE(c[0], 240); // the replacement's red: the polygon was placed
  EXPECT_EQ(c[1], 0);
}

// The other order: a character's corners were projected first, then the room's
// corners landed on two of the same pixels. The older foreign hit may be the
// polygon's own, so the polygon is refused and the original draws it.
TEST_F(ModelReplaceTest, AnOlderForeignCornerStillRefusesTheRoomPolygon) {
  const std::vector<uint8_t> g = roomSection();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  auto frame = [&](GPU &gp) {
    gp.reset();
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(900);
    const int16_t foreign[4][2] = {{144, 104}, {176, 104}, {144, 136}, {176, 136}};
    for (const auto &f : foreign)
      modelrep::gtecap::record(xy(f[0], f[1]), cop2c, 7, 7, 7, 1, 1);
    gteState(1000);
    modelrep::gtecap::record(xy(160 - 16, 120 - 16), cop2c, -16, -16, 0, 1, 1);
    modelrep::gtecap::record(xy(160 + 16, 120 - 16), cop2c, 16, -16, 0, 1, 1);
    gp.writeGP0(0x2D808080);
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
  texrep::controller().setPack((dir / "pack").string());
  frame(gpu);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  const auto c = at(rgb, w, 300, 220); // inside the first half (the polygon refused is the one with the older foreign corner)
  EXPECT_EQ(c[0], c[1]); // the original's grey: the polygon was not placed
}

// The capture table keeps thousands of projected words of one picture (a
// room's corners): a direct-mapped table of 16384 lost about a tenth.
TEST(ModelRepCapture, KeepsAPicturesWorthOfProjectedWords) {
  const bool wasOn = modelrep::gtecap::g_on;
  modelrep::gtecap::g_on = true;
  modelrep::gtecap::clear();
  uint32_t cop2c[32] = {};
  cop2c[0] = 0x1000; // identity rotation
  cop2c[26] = 1000;
  const int n = 9000;
  for (int i = 0; i < n; ++i) {
    const uint32_t word = (static_cast<uint32_t>(i / 90 * 3 + 5) << 16) | static_cast<uint16_t>(i % 90 * 3 + 7);
    modelrep::gtecap::record(word, cop2c, static_cast<int16_t>(i), static_cast<int16_t>(i / 2), 3, 1, 1);
  }
  int found = 0;
  for (int i = 0; i < n; ++i) {
    const uint32_t word = (static_cast<uint32_t>(i / 90 * 3 + 5) << 16) | static_cast<uint16_t>(i % 90 * 3 + 7);
    modelrep::gtecap::Hit hh;
    found += modelrep::gtecap::lookup(word, hh) ? 1 : 0;
  }
  EXPECT_GE(found, n * 95 / 100);
  modelrep::gtecap::clear();
  modelrep::gtecap::g_on = wasOn;
}

// Two groups: group 0 the quad at (-16..16, z 0), group 1 the triangle at (100, 0, 0).
std::vector<uint8_t> roomSection2() {
  std::vector<uint8_t> g(4 + 64 * 2 + 8 + 40 + 8 + 32, 0);
  put32(g, 0, 2);
  size_t p = 4 + 64 * 2;
  auto poly = [&](size_t at, bool quad, int x, int y, int z) {
    put16(g, at, x);
    put16(g, at + 2, y);
    put16(g, at + 4, z);
    g[at + 6] = 4;
    g[at + 10] = 4;
    g[at + 15] = quad ? 0x3C : 0x34;
    if (quad) {
      g[at + 32] = 4;
      g[at + 33] = 4;
    }
  };
  put32(g, p, 0);
  put32(g, p + 4, 1);
  poly(p + 8, true, -16, -16, 0);
  p += 8 + 40;
  put32(g, p, 1);
  put32(g, p + 4, 0);
  poly(p + 8, false, 100, 0, 0);
  return g;
}

// A grouped replacement room: nodes "group0" (a red square at the origin) and
// "group1" (the same, 100 game units to the right), 20 units of half-size.
// `back`: each triangle's winding turned over (clockwise from the front);
// `doubleSided`: the material's glTF flag (omitted: glTF's default, false).
void writeGroupedRoom(const fs::path &models, const std::string &name, bool back = false,
                      const char *doubleSided = "", uint8_t texAlpha = 255, float vcol = -1.0f,
                      std::array<uint8_t, 3> texel = {255, 0, 0}) {
  const float s = 0.20f, ox = 1.0f; // metres
  std::vector<float> pos, uv;
  for (int gi = 0; gi < 2; ++gi) {
    const float x0 = gi ? ox : 0.0f;
    const float sq[6][3] = {{x0 - s, -s, 0}, {x0 + s, -s, 0}, {x0 - s, s, 0},
                            {x0 + s, -s, 0}, {x0 + s, s, 0},  {x0 - s, s, 0}};
    const float tc[6][2] = {{0, 1}, {1, 1}, {0, 0}, {1, 1}, {1, 0}, {0, 0}};
    for (int i = 0; i < 6; ++i) {
      const int k = back ? (i % 3 == 1 ? i + 1 : i % 3 == 2 ? i - 1 : i) : i;
      pos.insert(pos.end(), sq[k], sq[k] + 3);
      uv.insert(uv.end(), tc[k], tc[k] + 2);
    }
  }
  std::vector<float> colv; // COLOR_0 (a room's vertex colour, 1.0 = neutral), if asked
  if (vcol >= 0.0f)
    for (int i = 0; i < 12; ++i)
      colv.insert(colv.end(), {vcol, vcol, vcol});
  std::vector<uint8_t> bin(pos.size() * 4 + uv.size() * 4 + colv.size() * 4);
  std::memcpy(bin.data(), pos.data(), pos.size() * 4);
  std::memcpy(bin.data() + pos.size() * 4, uv.data(), uv.size() * 4);
  if (!colv.empty())
    std::memcpy(bin.data() + pos.size() * 4 + uv.size() * 4, colv.data(), colv.size() * 4);
  std::ofstream(models / "r.bin", std::ios::binary)
      .write(reinterpret_cast<const char *>(bin.data()), static_cast<std::streamsize>(bin.size()));
  texrep::RgbaImage img;
  img.w = img.h = 4;
  for (int i = 0; i < 16; ++i)
    img.rgba.insert(img.rgba.end(), {texel[0], texel[1], texel[2], texAlpha});
  const std::vector<uint8_t> png = texrep::encodePng(img);
  std::ofstream(models / "red.png", std::ios::binary)
      .write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
  const std::string ca0 = colv.empty() ? "" : ", \"COLOR_0\": 4";
  const std::string ca1 = colv.empty() ? "" : ", \"COLOR_0\": 5";
  const std::string cview =
      colv.empty() ? ""
                   : ",\n {\"buffer\": 0, \"byteOffset\": 240, \"byteLength\": 72},\n"
                     " {\"buffer\": 0, \"byteOffset\": 312, \"byteLength\": 72}";
  const std::string cacc =
      colv.empty() ? ""
                   : ",\n {\"bufferView\": 3, \"componentType\": 5126, \"count\": 6, \"type\": \"VEC3\"},\n"
                     " {\"bufferView\": 4, \"componentType\": 5126, \"count\": 6, \"type\": \"VEC3\"}";
  std::ofstream(models / (name + ".gltf")) << R"({
 "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0, 1]}],
 "nodes": [{"name": "group0", "mesh": 0}, {"name": "group1", "mesh": 1}],
 "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 2)" << ca0 << R"(}, "material": 0}]},
            {"primitives": [{"attributes": {"POSITION": 1, "TEXCOORD_0": 3)" << ca1 << R"(}, "material": 0}]}],
 "materials": [{)" << doubleSided << R"("pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
 "textures": [{"source": 0}], "images": [{"uri": "red.png"}],
 "buffers": [{"uri": "r.bin", "byteLength": )" << bin.size() << R"(}],
 "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 72},
                 {"buffer": 0, "byteOffset": 72, "byteLength": 72},
                 {"buffer": 0, "byteOffset": 144, "byteLength": 48})" << cview << R"(],
 "accessors": [{"bufferView": 0, "componentType": 5126, "count": 6, "type": "VEC3",
                "min": [-0.2, -0.2, 0], "max": [0.2, 0.2, 0]},
               {"bufferView": 1, "componentType": 5126, "count": 6, "type": "VEC3",
                "min": [0.8, -0.2, 0], "max": [1.2, 0.2, 0]},
               {"bufferView": 2, "componentType": 5126, "count": 6, "type": "VEC2"},
               {"bufferView": 2, "byteOffset": 0, "componentType": 5126, "count": 6, "type": "VEC2"})" << cacc << R"(]
})";
}

// Each submitted polygon is mapped to its group by its corners (a triangle
// of a quad, or an edge, as well as the whole polygon); the pack's groups
// come from its nodes' names.
TEST(ModelRepRoom, MapsAPolygonToItsGroup) {
  const std::vector<uint8_t> g = roomSection2();
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r, true));
  EXPECT_EQ(r.groups, 2u);
  auto pk = [](int x, int y, int z) {
    const int16_t v[3] = {static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(z)};
    return modelrep::packVec(v);
  };
  std::vector<uint16_t> out;
  const uint64_t q[3] = {pk(-16, -16, 0), pk(16, -16, 0), pk(16, 16, 0)};
  r.groupsFor(q, 3, out);
  EXPECT_EQ(out, (std::vector<uint16_t>{0}));
  const uint64_t qo[3] = {pk(16, 16, 0), pk(-16, -16, 0), pk(-16, 16, 0)};
  r.groupsFor(qo, 3, out); // (order does not matter)
  EXPECT_EQ(out, (std::vector<uint16_t>{0}));
  const uint64_t e[2] = {pk(-16, -16, 0), pk(-16, 16, 0)};
  r.groupsFor(e, 2, out);
  EXPECT_EQ(out, (std::vector<uint16_t>{0}));
  const uint64_t t[3] = {pk(100, 0, 0), pk(132, 0, 0), pk(100, 32, 0)};
  r.groupsFor(t, 3, out);
  EXPECT_EQ(out, (std::vector<uint16_t>{1}));
  // Corners of two different polygons: no group.
  const uint64_t x[3] = {pk(-16, -16, 0), pk(132, 0, 0), pk(100, 32, 0)};
  r.groupsFor(x, 3, out);
  EXPECT_TRUE(out.empty());
  // Without the request the map is not built.
  modelrep::Room plain;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), plain));
  EXPECT_TRUE(plain.groupOf.empty());
  EXPECT_EQ(plain.key, r.key);
}

TEST(ModelRepLoad, ReadsAGroupFromANodeName) {
  const fs::path d = fs::temp_directory_path() / "ps1_modelrep_groups";
  fs::create_directories(d);
  writeGroupedRoom(d, "room_x");
  modelrep::Model m;
  std::string err;
  ASSERT_TRUE(modelrep::loadModel((d / "room_x.gltf").string(), m, err)) << err;
  EXPECT_TRUE(m.hasGroups);
  ASSERT_EQ(m.meshes.size(), 2u);
  EXPECT_EQ(m.meshes[0].group, 0);
  EXPECT_EQ(m.meshes[1].group, 1);
  std::error_code ec;
  fs::remove_all(d, ec);
}

// COLOR_0 is read as it is: a room's over-bright colour (colour / 128 up to
// 1.99) is not clamped to 1.0.
TEST(ModelRepLoad, ReadsVertexColourAboveOneUnclamped) {
  const fs::path d = fs::temp_directory_path() / "ps1_modelrep_vcol";
  fs::create_directories(d);
  writeGroupedRoom(d, "room_x", false, "", 255, 1.75f);
  modelrep::Model m;
  std::string err;
  ASSERT_TRUE(modelrep::loadModel((d / "room_x.gltf").string(), m, err)) << err;
  ASSERT_EQ(m.meshes.size(), 2u);
  for (const auto &me : m.meshes) {
    ASSERT_EQ(me.col.size(), 18u);
    for (float c : me.col)
      EXPECT_FLOAT_EQ(c, 1.75f);
  }
  std::error_code ec;
  fs::remove_all(d, ec);
}

// A pack room with groups draws a group only when a polygon of it was
// submitted this frame: the game hides the rest.
TEST_F(ModelReplaceTest, DrawsOnlyTheRoomGroupsTheGameSubmitted) {
  const std::vector<uint8_t> g = roomSection2();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeGroupedRoom(dir / "pack" / "models", name);
  texrep::controller().setPack((dir / "pack").string());
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const int16_t tri[3][3] = {{100, 0, 0}, {132, 0, 0}, {100, 32, 0}};
  // mode 0: the quad (group 0); 1: the triangle (group 1); 2: both.
  auto frame = [&](GPU &gp, int mode) {
    gp.reset();
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
    if (mode != 1) {
      for (const auto &c : quad)
        modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
      gp.writeGP0(0x2D808080);
      gp.writeGP0(xy(144, 104));
      gp.writeGP0(0u << 16 | 0);
      gp.writeGP0(xy(176, 104));
      gp.writeGP0(tp | 15);
      gp.writeGP0(xy(144, 136));
      gp.writeGP0(15u << 8 | 0);
      gp.writeGP0(xy(176, 136));
      gp.writeGP0(15u << 8 | 15);
    }
    if (mode != 0) {
      for (const auto &c : tri)
        modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
      gp.writeGP0(0x25808080);
      gp.writeGP0(xy(260, 120));
      gp.writeGP0(0u << 16 | 0);
      gp.writeGP0(xy(292, 120));
      gp.writeGP0(tp | 15);
      gp.writeGP0(xy(260, 152));
      gp.writeGP0(15u << 8 | 0);
    }
  };
  auto isRed = [](std::array<uint8_t, 3> c) { return c[0] >= 240 && c[1] == 0; };
  for (int mode = 0; mode < 3; ++mode) {
    GPU gp;
    frame(gp, mode);
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    ASSERT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    // group 0's square is at (160, 120), group 1's at (260, 120), 2x.
    EXPECT_EQ(isRed(at(rgb, w, 320, 240)), mode != 1) << "mode " << mode;
    EXPECT_EQ(isRed(at(rgb, w, 520, 240)), mode != 0) << "mode " << mode;
  }
}

// Back faces: the game's room emitter culls a polygon whose NCLIP is negative
// unless its double-sided bit is set. A pack room's single-sided mesh (glTF
// default) draws front faces only (counter-clockwise from outside, which is
// the dumper's winding); a double-sided one draws both; the original polygon
// is left out either way (a culled face is a hole, not the original).
TEST_F(ModelReplaceTest, RoomCullsBackFacesUnlessDoubleSided) {
  const std::vector<uint8_t> g = roomSection2();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  auto drawn = [&](bool back, const char *ds) {
    fs::remove_all(dir / "pack" / "models");
    fs::create_directories(dir / "pack" / "models");
    writeGroupedRoom(dir / "pack" / "models", name, back, ds);
    texrep::controller().setPack("");
    texrep::controller().setPack((dir / "pack").string());
    GPU gp;
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    for (const auto &c : quad)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2D808080);
    gp.writeGP0(xy(144, 104));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(176, 104));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(144, 136));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(176, 136));
    gp.writeGP0(15u << 8 | 15);
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    EXPECT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    const auto c = at(rgb, w, 320, 240);
    return c[0] >= 240 && c[1] == 0;
  };
  EXPECT_TRUE(drawn(false, ""));                         // front face, single-sided
  EXPECT_FALSE(drawn(true, ""));                         // back face, single-sided: culled
  EXPECT_TRUE(drawn(true, "\"doubleSided\": true, "));   // back face, double-sided
  EXPECT_TRUE(drawn(false, "\"doubleSided\": true, "));  // front face, double-sided
}

// Semi-transparent room meshes: material extras "ps1_blend" 0..3 are the GPU's
// modes, applied to texels with the STP bit (alpha 128..254 in the dumped
// pictures) over what is already drawn; alphaMode BLEND without it is an alpha
// blend; no flag, or an alpha-255 texel, is opaque. The red square (31,0,0 in
// 5 bits) is drawn over a grey (16,16,16) rectangle.
TEST_F(ModelReplaceTest, RoomMeshesBlendWithTheGpuModes) {
  const std::vector<uint8_t> g = roomSection2();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  auto drawn = [&](const char *mat, uint8_t alpha) {
    fs::remove_all(dir / "pack" / "models");
    fs::create_directories(dir / "pack" / "models");
    writeGroupedRoom(dir / "pack" / "models", name, false, mat, alpha);
    texrep::controller().setPack("");
    texrep::controller().setPack((dir / "pack").string());
    GPU gp;
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    gp.writeGP0(0x60808080); // grey rectangle (128 -> 16 in 5 bits) behind the room
    gp.writeGP0(xy(100, 70));
    gp.writeGP0(120u | 100u << 16);
    for (const auto &c : quad)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2D808080);
    gp.writeGP0(xy(144, 104));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(176, 104));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(144, 136));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(176, 136));
    gp.writeGP0(15u << 8 | 15);
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    EXPECT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    return at(rgb, w, 320, 240);
  };
  auto x5 = [](int c) { return (c << 3) | (c >> 2); };
  auto expectRgb = [&](std::array<uint8_t, 3> got, int r5, int g5, int b5, const char *what) {
    EXPECT_NEAR(got[0], x5(r5), 3) << what;
    EXPECT_NEAR(got[1], x5(g5), 3) << what;
    EXPECT_NEAR(got[2], x5(b5), 3) << what;
  };
  expectRgb(drawn("", 128), 31, 0, 0, "no flag: opaque even with an STP texel");
  expectRgb(drawn("\"extras\": {\"ps1_blend\": 0}, ", 255), 31, 0, 0, "flagged, texel without STP: opaque");
  expectRgb(drawn("\"extras\": {\"ps1_blend\": 0}, ", 128), 23, 8, 8, "B/2+F/2");
  expectRgb(drawn("\"extras\": {\"ps1_blend\": 1}, ", 128), 31, 16, 16, "B+F");
  expectRgb(drawn("\"extras\": {\"ps1_blend\": 2}, ", 128), 0, 16, 16, "B-F");
  expectRgb(drawn("\"extras\": {\"ps1_blend\": 3}, ", 128), 23, 16, 16, "B+F/4");
  expectRgb(drawn("\"alphaMode\": \"BLEND\", ", 128), 24, 8, 8, "glTF BLEND: alpha 0.5");
  expectRgb(drawn("\"alphaMode\": \"BLEND\", ", 255), 31, 0, 0, "glTF BLEND, alpha 1");
}

// Vertex colours as the GPU modulates them (texel * colour / 128): a room's
// colour above 128 is over-bright, glTF COLOR_0 up to 1.99 (the dumper writes
// colour / 128 unclamped) must brighten the texel, 1.0 leaves it as it is.
TEST_F(ModelReplaceTest, RoomVertexColourAboveNeutralBrightensTheTexel) {
  const std::vector<uint8_t> g = roomSection2();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  auto drawn = [&](float vcol) {
    fs::remove_all(dir / "pack" / "models");
    fs::create_directories(dir / "pack" / "models");
    writeGroupedRoom(dir / "pack" / "models", name, false, "", 255, vcol, {60, 40, 0});
    texrep::controller().setPack("");
    texrep::controller().setPack((dir / "pack").string());
    GPU gp;
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    for (const auto &c : quad)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2D808080);
    gp.writeGP0(xy(144, 104));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(176, 104));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(144, 136));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(176, 136));
    gp.writeGP0(15u << 8 | 15);
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    EXPECT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    return at(rgb, w, 320, 240);
  };
  const auto none = drawn(-1.0f);        // no COLOR_0: the texel as it is
  const auto neutral = drawn(1.0f);      // 128: the same
  const auto bright = drawn(1.9921875f); // 255: twice the texel
  EXPECT_NEAR(none[0], 60, 8);
  EXPECT_NEAR(neutral[0], 60, 8);
  EXPECT_NEAR(neutral[1], 40, 8);
  EXPECT_NEAR(bright[0], 119, 8);
  EXPECT_NEAR(bright[1], 79, 8);
  EXPECT_EQ(bright[2], 0);
}

// A moving group: the game writes the transform it draws a group with (a libgte
// MATRIX: 3 x 3 s16 at +32 of the 64-byte header, translation 3 x s32 at +52)
// into the room's header in RAM; group 0 is the camera's, group 1 turns about
// the optical axis. The replacement follows the header, the original polygon
// of the group is left out, and a header the GTE state does not match is not
// trusted (the group is not drawn: the original polygon is).
TEST_F(ModelReplaceTest, MovingRoomGroupFollowsItsHeaderMatrix) {
  const std::vector<uint8_t> g = roomSection2();
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeGroupedRoom(dir / "pack" / "models", name);
  texrep::controller().setPack((dir / "pack").string());
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const int16_t tri[3][3] = {{100, 0, 0}, {132, 0, 0}, {100, 32, 0}};
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  const double kPi = 3.14159265358979;
  auto cs = [&](double deg, int &c, int &sn) {
    c = static_cast<int>(std::lround(4096 * std::cos(deg * kPi / 180)));
    sn = static_cast<int>(std::lround(4096 * std::sin(deg * kPi / 180)));
  };
  // The GTE: R = a turn of `deg` about Z (4.12), TR = (0, 0, 1000).
  auto setGte = [&](double deg) {
    int c, sn;
    cs(deg, c, sn);
    gteState(1000);
    cop2c[0] = static_cast<uint16_t>(c) | static_cast<uint32_t>(static_cast<uint16_t>(-sn)) << 16;
    cop2c[1] = static_cast<uint32_t>(static_cast<uint16_t>(sn)) << 16;
    cop2c[2] = static_cast<uint16_t>(c);
  };
  // A group's matrix in the header in RAM.
  auto header = [&](int group, double deg) {
    int c, sn;
    cs(deg, c, sn);
    const int m[9] = {c, -sn, 0, sn, c, 0, 0, 0, 4096};
    const size_t h = 0x2000 + 4 + 64 * static_cast<size_t>(group);
    for (int k = 0; k < 9; ++k)
      put16(ram, h + 32 + 2 * k, m[k]);
    put32(ram, h + 60, 1000); // TR z
  };
  auto red = [](std::array<uint8_t, 3> c) { return c[0] >= 240 && c[1] == 0; };
  // The game draws group 0 with the camera and group 1 turned by `deg`; the
  // header of group 1 says `hdrDeg`.
  auto frame = [&](GPU &gp, double deg, double hdrDeg) {
    std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
    header(0, 0);
    header(1, hdrDeg);
    gp.reset();
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    setGte(0);
    for (const auto &c : quad)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2D808080);
    gp.writeGP0(xy(144, 104));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(176, 104));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(144, 136));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(176, 136));
    gp.writeGP0(15u << 8 | 15);
    // group 1's triangle: where its corners land under the turn
    setGte(deg);
    int px[3], py[3];
    for (int i = 0; i < 3; ++i) {
      const double a = deg * kPi / 180;
      px[i] = 160 + static_cast<int>(std::lround(std::cos(a) * tri[i][0] - std::sin(a) * tri[i][1]));
      py[i] = 120 + static_cast<int>(std::lround(std::sin(a) * tri[i][0] + std::cos(a) * tri[i][1]));
      modelrep::gtecap::record(xy(px[i], py[i]), cop2c, tri[i][0], tri[i][1], tri[i][2], 1, 1);
    }
    gp.writeGP0(0x25808080);
    gp.writeGP0(xy(px[0], py[0]));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(px[1], py[1]));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(px[2], py[2]));
    gp.writeGP0(15u << 8 | 0);
  };
  // Is the replacement's red at this screen position (the display is 2x)?
  auto redAt = [&](double deg, double hdrDeg, double sx, double sy) {
    GPU gp;
    frame(gp, deg, hdrDeg);
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    EXPECT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    return red(at(rgb, w, static_cast<uint32_t>(sx * 2), static_cast<uint32_t>(sy * 2)));
  };
  // At rest (header = camera): group 1's square is at (260, 120).
  EXPECT_TRUE(redAt(0, 0, 160, 120));
  EXPECT_TRUE(redAt(0, 0, 260, 120));
  EXPECT_FALSE(redAt(0, 0, 160, 220));
  // Turned a quarter: its square is at (160, 220), not at rest; group 0 stays.
  EXPECT_TRUE(redAt(90, 90, 160, 120));
  EXPECT_TRUE(redAt(90, 90, 160, 220));
  EXPECT_FALSE(redAt(90, 90, 260, 120));
  // Half a turn: (60, 120).
  EXPECT_TRUE(redAt(180, 180, 60, 120));
  EXPECT_FALSE(redAt(180, 180, 260, 120));
  EXPECT_FALSE(redAt(180, 180, 160, 220));
  // A header that does not say what the GTE did (stale): not trusted, the
  // group is not drawn (the original polygon is).
  EXPECT_TRUE(redAt(90, 45, 160, 120));
  EXPECT_FALSE(redAt(90, 45, 160, 220));
  EXPECT_FALSE(redAt(90, 45, 260, 120));
}

// roomSection2 plus a third group (a triangle far to the left that is never
// submitted): a room with three headers, so two carrying the camera's state
// make the camera the state most headers have.
std::vector<uint8_t> roomSection3() {
  std::vector<uint8_t> g2 = roomSection2();
  std::vector<uint8_t> g;
  g.insert(g.end(), g2.begin(), g2.begin() + 4 + 64 * 2);
  g.insert(g.end(), 64, 0);
  g.insert(g.end(), g2.begin() + 4 + 64 * 2, g2.end());
  put32(g, 0, 3);
  const size_t at = g.size();
  g.resize(at + 8 + 32, 0);
  put32(g, at, 1);
  put32(g, at + 4, 0);
  put16(g, at + 8, -100);
  g[at + 8 + 6] = 4;
  g[at + 8 + 10] = 4;
  g[at + 8 + 15] = 0x34;
  return g;
}

// The first polygon of a picture sets the camera, so it must be a camera
// polygon: a moving group's triangle submitted first (the picture in which a
// lift starts to move, or the first after a long gap) must not become the
// camera and displace the carried static groups. Camera: R = identity, TR
// x = 40 (group 0's quad at screen x 200); group 1 turned 90 degrees with its
// own TR (its square at (160, 220)).
TEST_F(ModelReplaceTest, MovingGroupFirstInAPictureDoesNotBecomeTheCamera) {
  const std::vector<uint8_t> g = roomSection3();
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeGroupedRoom(dir / "pack" / "models", name);
  texrep::controller().setPack((dir / "pack").string());
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const int16_t tri[3][3] = {{100, 0, 0}, {132, 0, 0}, {100, 32, 0}};
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  auto setGte = [&](bool turned) {
    gteState(1000);
    if (turned) { // R = 90 degrees about Z, TR = (0, 0, 1000)
      cop2c[0] = static_cast<uint32_t>(static_cast<uint16_t>(-4096)) << 16;
      cop2c[1] = 4096u << 16;
      cop2c[2] = 0;
    } else {
      cop2c[5] = 40;
    }
  };
  auto header = [&](int group, bool turned) {
    const int m[9] = {turned ? 0 : 4096, turned ? -4096 : 0, 0, turned ? 4096 : 0, turned ? 0 : 4096, 0, 0, 0, 4096};
    const size_t h = 0x2000 + 4 + 64 * static_cast<size_t>(group);
    for (int k = 0; k < 9; ++k)
      put16(ram, h + 32 + 2 * k, m[k]);
    put32(ram, h + 52, turned ? 0 : 40);
    put32(ram, h + 56, 0);
    put32(ram, h + 60, 1000);
  };
  auto submitQuad = [&](GPU &gp) {
    setGte(false);
    for (const auto &c : quad)
      modelrep::gtecap::record(xy(200 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2D808080);
    gp.writeGP0(xy(184, 104));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(216, 104));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(184, 136));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(216, 136));
    gp.writeGP0(15u << 8 | 15);
  };
  auto submitTri = [&](GPU &gp, bool turned) {
    setGte(turned);
    int px[3], py[3];
    for (int i = 0; i < 3; ++i) {
      px[i] = turned ? 160 - tri[i][1] : 200 + tri[i][0];
      py[i] = turned ? 120 + tri[i][0] : 120 + tri[i][1];
      modelrep::gtecap::record(xy(px[i], py[i]), cop2c, tri[i][0], tri[i][1], tri[i][2], 1, 1);
    }
    gp.writeGP0(0x25808080);
    gp.writeGP0(xy(px[0], py[0]));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(px[1], py[1]));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(px[2], py[2]));
    gp.writeGP0(15u << 8 | 0);
  };
  auto red = [](std::array<uint8_t, 3> c) { return c[0] >= 240 && c[1] == 0; };
  for (const int gap : {2, 14}) {
    std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
    header(0, false);
    header(1, false);
    header(2, false);
    GPU gp;
    gp.reset();
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    drawArea(gp, 0, 0, 320, 240);
    auto flip = [&](int k) { gp.writeGP1(0x05000000u | (static_cast<uint32_t>(k * 16) << 10)); };
    for (int p = 1; p <= 3; ++p) { // three still pictures: both groups seen
      flip(p);
      submitQuad(gp);
      submitTri(gp, false);
      for (int i = 0; i < gap; ++i)
        gp.onVBlank();
    }
    if (gap > 10) // (the gap is before the picture in which the lift moves)
      for (int i = 0; i < gap; ++i)
        gp.onVBlank();
    header(1, true); // the lift starts to move
    flip(4);
    submitTri(gp, true); // its polygon comes first
    submitQuad(gp);
    submitTri(gp, true);
    gp.writeGP1(0x05000000u); // (show the drawing area again)
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    ASSERT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    EXPECT_TRUE(red(at(rgb, w, 400, 240))) << "gap " << gap;   // group 0 at the camera's place (200, 120)
    EXPECT_FALSE(red(at(rgb, w, 320, 240))) << "gap " << gap;  // not displaced by the lift's state
    EXPECT_TRUE(red(at(rgb, w, 320, 440))) << "gap " << gap;   // the lift's square follows its header
    EXPECT_FALSE(red(at(rgb, w, 520, 240))) << "gap " << gap;  // not at rest
  }
}

// A room whose headers the game does not write (they hold the disc's identity
// matrix and TR = 0, which is not the camera's): the replacement must go on
// drawing every group with the camera, in the first picture and carried into
// the later ones; the header is trusted only once a polygon's GTE state has
// equalled it.
TEST_F(ModelReplaceTest, UnwrittenRoomHeadersAreNotTrusted) {
  const std::vector<uint8_t> g = roomSection3();
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeGroupedRoom(dir / "pack" / "models", name);
  texrep::controller().setPack((dir / "pack").string());
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  for (int gi = 0; gi < 3; ++gi) { // the disc's header: identity, TR 0
    const size_t h = 0x2000 + 4 + 64 * static_cast<size_t>(gi);
    put16(ram, h + 32, 4096);
    put16(ram, h + 40, 4096);
    put16(ram, h + 48, 4096);
  }
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const int16_t tri[3][3] = {{100, 0, 0}, {132, 0, 0}, {100, 32, 0}};
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  GPU gp;
  gp.reset();
  gp.setInternalRes(2);
  upload(gp, 640, 0, 16, 16, weaponTexture());
  modelrep::gtecap::clear();
  drawArea(gp, 0, 0, 320, 240);
  auto flip = [&](int k) { gp.writeGP1(0x05000000u | (static_cast<uint32_t>(k * 16) << 10)); };
  auto red = [](std::array<uint8_t, 3> c) { return c[0] >= 240 && c[1] == 0; };
  for (int p = 1; p <= 5; ++p) {
    flip(p);
    gp.writeGP0(0x02000000u); // clear the picture (fill 320 x 240 black)
    gp.writeGP0(0);
    gp.writeGP0(240u << 16 | 320);
    gteState(1000);
    cop2c[5] = 40; // the camera: TR x = 40
    if (p != 4) { // (in picture 4 only the triangle is submitted: the quad's group is carried)
      for (const auto &c : quad)
        modelrep::gtecap::record(xy(200 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
      gp.writeGP0(0x2D808080);
      gp.writeGP0(xy(184, 104));
      gp.writeGP0(0u << 16 | 0);
      gp.writeGP0(xy(216, 104));
      gp.writeGP0(tp | 15);
      gp.writeGP0(xy(184, 136));
      gp.writeGP0(15u << 8 | 0);
      gp.writeGP0(xy(216, 136));
      gp.writeGP0(15u << 8 | 15);
    }
    for (const auto &c : tri)
      modelrep::gtecap::record(xy(200 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x25808080);
    gp.writeGP0(xy(300, 120));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(332, 120));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(300, 152));
    gp.writeGP0(15u << 8 | 0);
    gp.onVBlank();
    gp.onVBlank();
    gp.writeGP1(0x05000000u); // (show the drawing area again)
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    ASSERT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    EXPECT_TRUE(red(at(rgb, w, 600, 240))) << "picture " << p;       // the triangle's group at (300, 120)
    EXPECT_TRUE(red(at(rgb, w, 400, 240))) << "picture " << p;       // the quad's group at (200, 120) (carried in 4)
    EXPECT_FALSE(red(at(rgb, w, 320, 240))) << "picture " << p;      // nothing at the identity's place
  }
}

// A group the game submitted in each of the last two pictures is drawn at
// the first room polygon of this one, so a late polygon of it does not paint
// over a primitive (a character) the game drew meanwhile. A picture is the
// game's display flip (GP1 05; one every 2 to 4 VBlanks; a draw-area change
// inside a picture is not one); a picture whose
// lists run past a VBlank is the same picture. A group first seen late does
// paint (one picture of latency).
TEST_F(ModelReplaceTest, RoomGroupsSeenInTheLastTwoPicturesDrawFirst) {
  const std::vector<uint8_t> g = roomSection2();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeGroupedRoom(dir / "pack" / "models", name);
  texrep::controller().setPack((dir / "pack").string());
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const int16_t tri[3][3] = {{100, 0, 0}, {132, 0, 0}, {100, 32, 0}};
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  auto submitQuad = [&](GPU &gp) {
    for (const auto &c : quad)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2D808080);
    gp.writeGP0(xy(144, 104));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(176, 104));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(144, 136));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(176, 136));
    gp.writeGP0(15u << 8 | 15);
  };
  auto submitTri = [&](GPU &gp) {
    for (const auto &c : tri)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x25808080);
    gp.writeGP0(xy(260, 120));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(292, 120));
    gp.writeGP0(tp | 15);
    gp.writeGP0(xy(260, 152));
    gp.writeGP0(15u << 8 | 0);
  };
  auto character = [&](GPU &gp) { // a flat green triangle over group 1's square
    gp.writeGP0(0x2000FF00);
    gp.writeGP0(xy(250, 110));
    gp.writeGP0(xy(300, 110));
    gp.writeGP0(xy(250, 160));
  };
  struct Case {
    int gap;           // VBlanks between pictures
    bool triInP2;      // group 1 submitted in the second picture
    bool straddle;     // the third picture's lists run past a VBlank
  };
  // The third picture: the quad (its first room polygon), the game's
  // character, then group 1's polygon. Returns the pixel in group 1's square.
  auto run = [&](Case c) {
    GPU gp;
    gp.reset();
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    auto vblanks = [&](int n) {
      for (int i = 0; i < n; ++i)
        gp.onVBlank();
    };
    drawArea(gp, 0, 0, 320, 240);
    auto flip = [&](int k) { gp.writeGP1(0x05000000u | (static_cast<uint32_t>(k * 16) << 10)); };
    flip(1); // picture 1
    submitQuad(gp);
    submitTri(gp);
    vblanks(c.gap);
    flip(2); // picture 2
    drawArea(gp, 1, 0, 319, 240); // (a draw-area change inside a picture is not a new one)
    submitQuad(gp);
    drawArea(gp, 0, 0, 320, 240);
    submitQuad(gp);
    if (c.triInP2)
      submitTri(gp);
    vblanks(c.gap);
    flip(3); // picture 3
    submitQuad(gp);
    if (c.straddle) {
      vblanks(1);
      submitQuad(gp); // another room polygon, in the next VBlank of the same picture
    }
    character(gp);
    submitTri(gp);
    gp.writeGP1(0x05000000u); // (show the drawing area again)
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    EXPECT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    return at(rgb, w, 520, 240);
  };
  auto green = [](std::array<uint8_t, 3> p) { return p[0] == 0 && p[1] >= 200; };
  auto red = [](std::array<uint8_t, 3> p) { return p[0] >= 240 && p[1] == 0; };
  EXPECT_TRUE(green(run({2, true, false})));  // carried: the character stays
  EXPECT_TRUE(green(run({4, true, false})));  // 4 VBlanks between pictures (15 fps)
  EXPECT_TRUE(green(run({2, true, true})));   // a straddling picture: no redraw mid-picture
  EXPECT_TRUE(red(run({12, true, false})));   // too long a gap: nothing carried
  EXPECT_TRUE(red(run({2, false, false})));   // seen in one picture only: not carried
  EXPECT_TRUE(green(run({9, true, false})));  // a slowdown (up to 10 VBlanks) still carries
}

// A game that never flips the display (one buffer) still keeps its room: each
// VBlank is a picture once the display start has been still for a few. The
// green primitive is drawn before the quad each VBlank: the room must draw
// again over it (a room drawn once would leave the green).
TEST_F(ModelReplaceTest, RoomKeepsDrawingWithoutDisplayFlips) {
  const std::vector<uint8_t> g = roomSection2();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  const int16_t quad[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const uint32_t tp = static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16;
  for (int grouped = 0; grouped < 2; ++grouped) {
    texrep::controller().setPack("");
    std::error_code ec;
    fs::remove_all(dir / "pack", ec);
    fs::create_directories(dir / "pack" / "models");
    if (grouped)
      writeGroupedRoom(dir / "pack" / "models", name);
    else
      writeModel(dir / "pack" / "models", name); // one red square at the origin, no groups
    texrep::controller().setPack((dir / "pack").string());
    GPU gp;
    gp.reset();
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    for (int i = 0; i < 12; ++i) {
      gp.onVBlank();
      gp.onVBlank();
      gp.writeGP0(0x2000FF00); // a green square over the room's square
      gp.writeGP0(xy(140, 100));
      gp.writeGP0(xy(180, 100));
      gp.writeGP0(xy(140, 140));
      gp.writeGP0(0x2000FF00);
      gp.writeGP0(xy(180, 100));
      gp.writeGP0(xy(180, 140));
      gp.writeGP0(xy(140, 140));
      for (const auto &c : quad)
        modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
      gp.writeGP0(0x2D808080);
      gp.writeGP0(xy(144, 104));
      gp.writeGP0(0u << 16 | 0);
      gp.writeGP0(xy(176, 104));
      gp.writeGP0(tp | 15);
      gp.writeGP0(xy(144, 136));
      gp.writeGP0(15u << 8 | 0);
      gp.writeGP0(xy(176, 136));
      gp.writeGP0(15u << 8 | 15);
    }
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    ASSERT_TRUE(gp.composeHiResDisplay(rgb, w, h));
    const auto c = at(rgb, w, 320, 240);
    EXPECT_GE(c[0], 240) << "grouped " << grouped; // the room's red, over the green
    EXPECT_EQ(c[1], 0) << "grouped " << grouped;
  }
}

// The primitives the game draws after the replacement room are tested
// against its depth: a flat triangle farther than the room's quad is hidden
// there, one nearer shows; 1x VRAM has both either way.
TEST_F(ModelReplaceTest, RoomHidesFartherPrimitivesAndShowsNearerOnes) {
  const std::vector<uint8_t> g = roomSection();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  const int16_t corners[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeModel(dir / "pack" / "models", name);
  texrep::controller().setPack((dir / "pack").string());
  auto frame = [&](GPU &gp, int triZ) {
    gp.reset();
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    modelrep::gtecap::clear();
    gteState(1000);
    for (const auto &c : corners)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2D808080);
    gp.writeGP0(xy(144, 104));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(176, 104));
    gp.writeGP0(static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16 | 15);
    gp.writeGP0(xy(144, 136));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(176, 136));
    gp.writeGP0(15u << 8 | 15);
    // "Ashley": a green triangle projected with its own state, at z triZ.
    gteState(triZ);
    const int16_t t[3][3] = {{-10, -10, 0}, {10, -10, 0}, {0, 10, 0}};
    for (const auto &c : t)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    gp.writeGP0(0x2000FF00);
    gp.writeGP0(xy(150, 110));
    gp.writeGP0(xy(170, 110));
    gp.writeGP0(xy(160, 130));
  };
  std::vector<uint8_t> farImg, nearImg;
  uint32_t w = 0, h = 0;
  GPU farGpu, nearGpu;
  frame(farGpu, 2000);
  frame(nearGpu, 500);
  ASSERT_TRUE(farGpu.composeHiResDisplay(farImg, w, h));
  ASSERT_TRUE(nearGpu.composeHiResDisplay(nearImg, w, h));
  const auto behind = at(farImg, w, 320, 230), front = at(nearImg, w, 320, 230);
  EXPECT_GE(behind[0], 240); // the room's red shows through: the triangle is behind it
  EXPECT_EQ(behind[1], 0);
  EXPECT_GE(front[1], 240); // the triangle is in front
  EXPECT_EQ(front[0], 0);
  // 1x VRAM has the triangle either way (the game's own).
  EXPECT_EQ(farGpu.getVRAM()[115 * 1024 + 160].raw, nearGpu.getVRAM()[115 * 1024 + 160].raw);
  EXPECT_EQ(nearGpu.getVRAM()[115 * 1024 + 160].raw & 0x3E0, 0x3E0u);
}

// A room triangle that reaches behind the camera is cut at the near plane,
// not dropped: a plane through the view axis crossing the camera still draws
// the part in front.
TEST_F(ModelReplaceTest, RoomTriangleCrossingTheNearPlaneIsClipped) {
  const std::vector<uint8_t> g = roomSection();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  const int16_t corners[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeModel(dir / "pack" / "models", name);
  texrep::controller().setPack((dir / "pack").string());
  GPU gp;
  gp.reset();
  drawArea(gp, 0, 0, 320, 240);
  gp.setInternalRes(2);
  upload(gp, 640, 0, 16, 16, weaponTexture());
  modelrep::gtecap::clear();
  // The camera is turned so the model's x axis runs into the screen (the
  // quad's x -20..20 is camera z -20..20: half of it behind the eye), its y
  // axis across, and x also lifts it (camera y = x / 2 + 5).
  gteState(0);
  cop2c[0] = 4096u << 16;           // RT11 = 0, RT12 = 4096 (camera x = y)
  cop2c[1] = 2048u << 16;           // RT13 = 0, RT21 = 2048 (camera y = x / 2 ...)
  cop2c[2] = 0;                     // RT22 = 0, RT23 = 0
  cop2c[3] = 4096;                  // RT31 = 4096 (camera z = x), RT32 = 0
  cop2c[4] = 0;                     // RT33 = 0
  cop2c[6] = 5;                     // TRY
  cop2c[7] = 0;                     // TRZ
  cop2c[26] = 100;                  // H
  for (const auto &c : corners)
    modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
  gp.writeGP0(0x2D808080);
  gp.writeGP0(xy(144, 104));
  gp.writeGP0(0u << 16 | 0);
  gp.writeGP0(xy(176, 104));
  gp.writeGP0(static_cast<uint32_t>((2u << 7) | (640 / 64)) << 16 | 15);
  gp.writeGP0(xy(144, 136));
  gp.writeGP0(15u << 8 | 0);
  gp.writeGP0(xy(176, 136));
  gp.writeGP0(15u << 8 | 15);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gp.composeHiResDisplay(rgb, w, h));
  int red = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const auto c = at(rgb, w, x, y);
      red += c[0] >= 240 && c[1] == 0 && c[2] == 0;
    }
  EXPECT_GT(red, 500);
}

// A replacement character or weapon is tested against the replacement room's
// depth too: the room's red quad at z 1000, a green weapon quad drawn after
// it at z 2000 (behind: hidden where they overlap) or z 500 (in front).
TEST_F(ModelReplaceTest, RoomHidesAFartherReplacementWeapon) {
  const std::vector<uint8_t> g = roomSection();
  std::copy(g.begin(), g.end(), ram.begin() + 0x2000);
  modelrep::Room r;
  ASSERT_TRUE(modelrep::parseRoom(g.data(), g.size(), r));
  std::vector<uint8_t> blk = wepBlock(0x1000);
  const int16_t wc[4][3] = {{-10, -10, 0}, {10, -10, 0}, {-10, 10, 0}, {10, 10, 0}};
  const uint32_t vo = 0x40 + 3 * 16 + 2 * 4;
  for (int i = 0; i < 4; ++i)
    for (int k = 0; k < 3; ++k)
      put16(blk, vo + 8 * i + 2 * k, wc[i][k]);
  put16(blk, 0x40 + 3 * 16 + 2, 4);
  put16(blk, 0x40 + 3 * 16 + 4, 1);
  put16(blk, 0x40 + 3 * 16 + 6, 4);
  std::copy(blk.begin(), blk.end(), ram.begin() + 0x1000);
  const int16_t rc[4][3] = {{-16, -16, 0}, {16, -16, 0}, {-16, 16, 0}, {16, 16, 0}};
  const std::vector<uint16_t> roomTex(16 * 16, 0x2108); // another texture: not the weapon's key
  char name[32];
  std::snprintf(name, sizeof name, "room_%016llx", static_cast<unsigned long long>(r.key));
  writeModel(dir / "pack" / "models", name, {255, 0, 0});
  const uint64_t key =
      texrep::texKey(texrep::Tracker::hashRect(weaponTexture().data(), 16, 16, 16), 2);
  char wname[17];
  std::snprintf(wname, sizeof wname, "%016llx", static_cast<unsigned long long>(key));
  writeModel(dir / "pack" / "models", wname, {0, 255, 0});
  texrep::controller().setPack((dir / "pack").string());
  auto quad = [&](GPU &gp, int x0, int y0, int x1, int y1, int tpx) {
    gp.writeGP0(0x2D808080);
    gp.writeGP0(xy(x0, y0));
    gp.writeGP0(0u << 16 | 0);
    gp.writeGP0(xy(x1, y0));
    gp.writeGP0(static_cast<uint32_t>((2u << 7) | (tpx / 64)) << 16 | 15);
    gp.writeGP0(xy(x0, y1));
    gp.writeGP0(15u << 8 | 0);
    gp.writeGP0(xy(x1, y1));
    gp.writeGP0(15u << 8 | 15);
  };
  auto frame = [&](GPU &gp, int weaponZ, int mode = 0) {
    gp.reset();
    drawArea(gp, 0, 0, 320, 240);
    gp.setInternalRes(2);
    upload(gp, 640, 0, 16, 16, weaponTexture());
    upload(gp, 704, 0, 16, 16, roomTex);
    modelrep::gtecap::clear();
    gteState(1000);
    for (const auto &c : rc)
      modelrep::gtecap::record(xy(160 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    quad(gp, 144, 104, 176, 136, 704);
    if (mode == 1 || mode == 2)
      gp.onVBlank(); // the frame's lists run on past a VBlank
    if (mode == 2) // ... and a room polygon comes after it: the room is drawn again
      quad(gp, 144, 104, 176, 136, 704);
    if (mode == 3) { // a state is loaded: the room drawn before it is gone
      ps1::state::Writer sw;
      gp.saveState(sw);
      ps1::state::Reader sr(sw.data().data(), sw.data().size());
      gp.loadState(sr);
    }
    gteState(weaponZ);
    cop2c[26] = 1000; // the room's camera lens
    cop2c[5] = 15 * weaponZ / 1000; // the weapon is 15 px right of the room
    for (const auto &c : wc)
      modelrep::gtecap::record(xy(175 + c[0], 120 + c[1]), cop2c, c[0], c[1], c[2], 1, 1);
    quad(gp, 165, 110, 185, 130, 640);
  };
  GPU farGpu, nearGpu;
  frame(farGpu, 2000);
  frame(nearGpu, 500);
  std::vector<uint8_t> farImg, nearImg;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(farGpu.composeHiResDisplay(farImg, w, h));
  ASSERT_TRUE(nearGpu.composeHiResDisplay(nearImg, w, h));
  if (const char *dump = std::getenv("PS1_DEPTH_DUMP")) { // contact-sheet pictures (PPM)
    auto ppm = [&](const char *name, const std::vector<uint8_t> &img) {
      if (FILE *f = std::fopen((std::string(dump) + name).c_str(), "wb")) {
        std::fprintf(f, "P6 %u %u 255\n", w, h);
        std::fwrite(img.data(), 1, static_cast<size_t>(w) * h * 3, f);
        std::fclose(f);
      }
    };
    ppm("_far.ppm", farImg);
    ppm("_near.ppm", nearImg);
  }
  const auto behind = at(farImg, w, 340, 240), front = at(nearImg, w, 340, 240);
  EXPECT_GE(behind[0], 240); // the room's red: the weapon is behind it
  EXPECT_EQ(behind[1], 0);
  EXPECT_GE(front[1], 240); // the weapon's green: in front
  EXPECT_EQ(front[0], 0);
  // Beyond the room (it ends at 2x pixel 360) the weapon shows either way (20 units: 20 * 1000 / z px wide).
  EXPECT_GE(at(farImg, w, 365, 240)[1], 240);
  EXPECT_EQ(farGpu.getVRAM()[120 * 1024 + 160].raw, nearGpu.getVRAM()[120 * 1024 + 160].raw);
  // A VBlank between the room and a room polygon that comes after it: the
  // room is drawn again with a fresh buffer, and the weapon after it is tested.
  GPU splitFar, splitNear;
  frame(splitFar, 2000, 2);
  frame(splitNear, 500, 2);
  std::vector<uint8_t> sfImg, snImg;
  ASSERT_TRUE(splitFar.composeHiResDisplay(sfImg, w, h));
  ASSERT_TRUE(splitNear.composeHiResDisplay(snImg, w, h));
  EXPECT_GE(at(sfImg, w, 340, 240)[0], 240);
  EXPECT_EQ(at(sfImg, w, 340, 240)[1], 0);
  EXPECT_GE(at(snImg, w, 340, 240)[1], 240);
  EXPECT_EQ(at(snImg, w, 340, 240)[0], 0);
  // A state loaded after the room: the room drawn before it is void, so the
  // far weapon is not hidden by it (the old buffer must not be used); one drawn without a load is live.
  GPU loaded;
  frame(loaded, 2000, 3);
  EXPECT_FALSE(loaded.roomDepthLive());
  GPU fresh;
  frame(fresh, 2000, 0);
  EXPECT_TRUE(fresh.roomDepthLive());
}

} // namespace
