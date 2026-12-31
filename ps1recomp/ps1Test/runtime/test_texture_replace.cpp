// Texture dump and replacement (runtime/gpu/texture_replace.h,
// docs/notes/texture-replacement.md).
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/texture_replace.h"
#include "runtime/gpu/widescreen.h"
#include "runtime/state_io.h"
#include <gtest/gtest.h>

#include <algorithm>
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

// A 16x16-texel 4-bit texture (4 x 16 words) at (wx, 0): index = 1 + the
// texel's 4x4 cell (so never transparent), with a 16-entry CLUT at (0, 500).
void uploadTexture(GPU &gpu, int wx) {
  std::vector<uint16_t> tex(4 * 16);
  for (int y = 0; y < 16; ++y)
    for (int w = 0; w < 4; ++w) {
      uint16_t word = 0;
      for (int k = 0; k < 4; ++k)
        word |= static_cast<uint16_t>((1 + ((w * 4 + k) / 4 + (y / 4) * 4) % 15) << (k * 4));
      tex[y * 4 + w] = word;
    }
  upload(gpu, wx, 0, 4, 16, tex);
  std::vector<uint16_t> clut(16);
  for (int i = 0; i < 16; ++i)
    clut[i] = static_cast<uint16_t>(i == 0 ? 0 : (i * 2) | ((31 - i) << 5) | (8 << 10));
  upload(gpu, 0, 500, 16, 1, clut);
}

constexpr uint16_t kClut = (500 << 6) | 0; // CLUT word for (0, 500)

uint16_t tpage4(int wx) { return static_cast<uint16_t>(wx / 64); } // 4-bit, page at wx

// A textured, raw (unmodulated) quad: 16x16 texels on 16x16 pixels at (x, y).
void quad(GPU &gpu, int wx, int x, int y, int u0 = 0) {
  gpu.writeGP0(0x2D808080); // textured quad, opaque, raw
  gpu.writeGP0(xy(x, y));
  gpu.writeGP0(static_cast<uint32_t>(kClut) << 16 | u0);
  gpu.writeGP0(xy(x + 16, y));
  gpu.writeGP0(static_cast<uint32_t>(tpage4(wx)) << 16 | (u0 + 16));
  gpu.writeGP0(xy(x, y + 16));
  gpu.writeGP0(16u << 8 | u0);
  gpu.writeGP0(xy(x + 16, y + 16));
  gpu.writeGP0(16u << 8 | (u0 + 16));
}

// A textured raw 16x16 sprite.
void sprite(GPU &gpu, int wx, int x, int y) {
  gpu.writeGP0(0xE1000000 | tpage4(wx));
  gpu.writeGP0(0x7D808080); // 16x16 textured sprite, raw
  gpu.writeGP0(xy(x, y));
  gpu.writeGP0(static_cast<uint32_t>(kClut) << 16);
}

std::vector<std::string> pngs(const fs::path &dir) {
  std::vector<std::string> out;
  std::error_code ec;
  for (const auto &e : fs::directory_iterator(dir, ec))
    if (e.path().extension() == ".png")
      out.push_back(e.path().stem().string());
  std::sort(out.begin(), out.end());
  return out;
}

void writeSolid(const fs::path &file, int w, int h, uint8_t r, uint8_t g, uint8_t b,
                uint8_t a = 255) {
  texrep::RgbaImage img;
  img.w = w;
  img.h = h;
  img.rgba.resize(static_cast<size_t>(w) * h * 4);
  for (size_t i = 0; i < img.rgba.size(); i += 4) {
    img.rgba[i] = r;
    img.rgba[i + 1] = g;
    img.rgba[i + 2] = b;
    img.rgba[i + 3] = a;
  }
  const std::vector<uint8_t> png = texrep::encodePng(img);
  std::ofstream(file, std::ios::binary)
      .write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
}

std::array<uint8_t, 3> at(const std::vector<uint8_t> &rgb, uint32_t w, int x, int y) {
  const uint8_t *p = rgb.data() + (static_cast<size_t>(y) * w + x) * 3;
  return {p[0], p[1], p[2]};
}

class TextureReplaceTest : public ::testing::Test {
protected:
  GPU gpu;
  fs::path dir;
  void SetUp() override {
    dir = fs::temp_directory_path() /
          ("ps1_texrep_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir / "dump");
    fs::create_directories(dir / "pack");
    gpu.reset();
    drawArea(gpu, 0, 0, 320, 240);
    texrep::controller().setAsync(false); // decode inside find: deterministic
  }
  void TearDown() override {
    auto &c = texrep::controller();
    c.waitDecoded();
    c.setAsync(true);
    c.flush();
    c.setDump(false);
    c.setPack("");
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  // Dumps what `draw` samples; returns the keys written.
  template <class F> std::vector<std::string> dumpOf(F &&draw) {
    auto &c = texrep::controller();
    const fs::path d = dir / ("dump" + std::to_string(++dumps_));
    fs::create_directories(d);
    c.setDumpDir(d.string());
    c.setDump(true);
    draw();
    c.flush();
    c.setDump(false);
    return pngs(d);
  }
  int dumps_ = 0;
};

} // namespace

TEST(TexrepTracker, NewestContainingSourceAnswers) {
  std::vector<uint16_t> vram(1024 * 512, 0x1234);
  texrep::Tracker t;
  t.add(vram.data(), 640, 0, 64, 256);
  ASSERT_NE(t.find(650, 10, 660, 20), nullptr);
  EXPECT_EQ(t.find(650, 10, 660, 20)->x, 640);
  // A newer source inside: answers for its own region; a region straddling
  // it has no answer; the rest of the page still answers.
  t.add(vram.data(), 650, 100, 8, 8);
  EXPECT_EQ(t.find(651, 101, 652, 102)->x, 650);
  EXPECT_EQ(t.find(648, 98, 652, 102), nullptr);
  EXPECT_EQ(t.find(660, 10, 670, 20)->x, 640);
  // A source covering an older one entirely replaces it.
  t.add(vram.data(), 600, 0, 200, 300);
  EXPECT_EQ(t.size(), 1u);
  // Non-texture writes drop what they touch.
  t.invalidate(700, 10, 1, 1);
  EXPECT_EQ(t.size(), 0u);
  EXPECT_EQ(t.find(650, 10, 660, 20), nullptr);
}

TEST(TexrepTracker, HashIgnoresPosition) {
  std::vector<uint16_t> vram(1024 * 512, 0);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x)
      vram[y * 1024 + 100 + x] = vram[(200 + y) * 1024 + 500 + x] = static_cast<uint16_t>(x * 7 + y);
  texrep::Tracker t;
  t.add(vram.data(), 100, 0, 8, 8);
  const uint64_t a = t.find(100, 0, 107, 7)->hash;
  t.add(vram.data(), 500, 200, 8, 8);
  EXPECT_EQ(t.find(500, 200, 507, 207)->hash, a);
  vram[205 * 1024 + 503] ^= 1;
  t.add(vram.data(), 500, 200, 8, 8);
  EXPECT_NE(t.find(500, 200, 507, 207)->hash, a);
}

TEST(TexrepPng, RoundTripsAndParsesNames) {
  texrep::RgbaImage img;
  img.w = 5;
  img.h = 3;
  for (int i = 0; i < 15 * 4; ++i)
    img.rgba.push_back(static_cast<uint8_t>(i * 37));
  texrep::RgbaImage back;
  std::string err;
  ASSERT_TRUE(texrep::decodePng(texrep::encodePng(img), back, err)) << err;
  EXPECT_EQ(back.w, 5);
  EXPECT_EQ(back.h, 3);
  EXPECT_EQ(back.rgba, img.rgba);
  texrep::Key k;
  bool any = false;
  ASSERT_TRUE(texrep::parseKeyName("0123456789abcdef_00c0ffee", k, any));
  EXPECT_FALSE(any);
  EXPECT_EQ(texrep::keyName(k), "0123456789abcdef_00c0ffee");
  ASSERT_TRUE(texrep::parseKeyName("0123456789abcdef", k, any));
  EXPECT_TRUE(any);
  EXPECT_FALSE(texrep::parseKeyName("texture", k, any));
}

// The key is the texture's content, not where it sits: the same texture
// uploaded elsewhere dumps under the same name, once; a changed CLUT is a
// new key.
TEST_F(TextureReplaceTest, DumpKeyIsStableAcrossPlacement) {
  const auto a = dumpOf([&] {
    uploadTexture(gpu, 640);
    quad(gpu, 640, 10, 10);
  });
  ASSERT_EQ(a.size(), 1u);
  GPU other;
  other.reset();
  drawArea(other, 0, 0, 320, 240);
  const auto b = dumpOf([&] {
    uploadTexture(other, 768);
    quad(other, 768, 40, 40);
  });
  EXPECT_EQ(a, b);
  // The dumped picture: 16x16 texels, opaque.
  texrep::RgbaImage img;
  std::string err;
  std::ifstream f(dir / "dump1" / (a[0] + ".png"), std::ios::binary);
  const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(f), {}};
  ASSERT_TRUE(texrep::decodePng(bytes, img, err)) << err;
  EXPECT_EQ(img.w, 16);
  EXPECT_EQ(img.h, 16);
  EXPECT_EQ(img.rgba[3], 255);
  // A new palette: same texture half of the key, new CLUT half.
  const auto c = dumpOf([&] {
    upload(gpu, 0, 500, 16, 1, std::vector<uint16_t>(16, 0x7FFF));
    quad(gpu, 640, 10, 10);
  });
  ASSERT_EQ(c.size(), 1u);
  EXPECT_EQ(c[0].substr(0, 16), a[0].substr(0, 16));
  EXPECT_NE(c[0], a[0]);
}

// Drawing over a texture, or filling it, means it is no longer the texture
// that was uploaded: no key.
TEST_F(TextureReplaceTest, DrawsAndFillsEndASource) {
  uploadTexture(gpu, 640);
  EXPECT_GE(gpu.textureSourceCount(), 2u);
  const size_t before = gpu.textureSourceCount();
  drawArea(gpu, 640, 0, 64, 64);
  gpu.writeGP0(0x60FFFFFF); // a flat rect over the texture
  gpu.writeGP0(xy(640, 0));
  gpu.writeGP0(xy(2, 2));
  EXPECT_EQ(gpu.textureSourceCount(), before - 1);
  uploadTexture(gpu, 640);
  gpu.writeGP0(0x02000000); // fill over it
  gpu.writeGP0(xy(640, 0));
  gpu.writeGP0(xy(16, 16));
  EXPECT_EQ(gpu.textureSourceCount(), before - 1);
}

// A pack replacement shows in the N x picture, at its own resolution; VRAM
// (the 1x truth) is exactly what it is without a pack.
TEST_F(TextureReplaceTest, ReplacementShowsAtInternalResOnly) {
  const auto keys = dumpOf([&] {
    uploadTexture(gpu, 640);
    quad(gpu, 640, 10, 10);
  });
  ASSERT_EQ(keys.size(), 1u);
  // 2x: the replacement's left half red, right half blue.
  texrep::RgbaImage img;
  img.w = img.h = 32;
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 32; ++x) {
      const bool left = x < 16;
      img.rgba.insert(img.rgba.end(), {uint8_t(left ? 255 : 0), 0, uint8_t(left ? 0 : 255), 255});
    }
  {
    const std::vector<uint8_t> png = texrep::encodePng(img);
    std::ofstream(dir / "pack" / (keys[0] + ".png"), std::ios::binary)
        .write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
  }
  auto draw = [&](GPU &g) {
    g.reset();
    drawArea(g, 0, 0, 320, 240);
    g.setInternalRes(2);
    uploadTexture(g, 640);
    quad(g, 640, 10, 10);
    sprite(g, 640, 40, 10);
  };
  GPU plain;
  draw(plain);
  texrep::controller().setPack((dir / "pack").string());
  draw(gpu);
  EXPECT_GE(gpu.textureReplaced(), 2u);
  // VRAM unchanged.
  for (size_t i = 0; i < 1024 * 512; ++i)
    ASSERT_EQ(gpu.getVRAM()[i].raw, plain.getVRAM()[i].raw) << i;
  std::vector<uint8_t> rgb, base;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  ASSERT_TRUE(plain.composeHiResDisplay(base, w, h));
  // The quad and the sprite: red on the left half, blue on the right, at
  // every sample.
  for (int ox : {10, 40}) {
    EXPECT_EQ(at(rgb, w, ox * 2 + 1, 10 * 2 + 3), (std::array<uint8_t, 3>{255, 0, 0})) << ox;
    EXPECT_EQ(at(rgb, w, ox * 2 + 30, 10 * 2 + 20), (std::array<uint8_t, 3>{0, 0, 255})) << ox;
  }
  // Outside them nothing changed.
  EXPECT_EQ(at(rgb, w, 200, 200), at(base, w, 200, 200));
}

// Pack None (or a pack with no matching texture) draws exactly what no pack
// draws, in the N x picture too.
TEST_F(TextureReplaceTest, NoMatchIsIdentical) {
  writeSolid(dir / "pack" / "0000000000000000.png", 16, 16, 255, 0, 255);
  auto draw = [&](GPU &g) {
    g.reset();
    drawArea(g, 0, 0, 320, 240);
    g.setInternalRes(3);
    uploadTexture(g, 640);
    quad(g, 640, 10, 10);
    quad(g, 640, 50, 30, 0);
    sprite(g, 640, 40, 10);
  };
  GPU plain;
  draw(plain);
  texrep::controller().setPack((dir / "pack").string());
  draw(gpu);
  EXPECT_EQ(gpu.textureReplaced(), 0u);
  std::vector<uint8_t> a, b;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(a, w, h));
  ASSERT_TRUE(plain.composeHiResDisplay(b, w, h));
  EXPECT_EQ(a, b);
}

// A replacement whose size is not a whole multiple of the texture is
// ignored; transparent pixels (alpha < 64) stay holes.
TEST_F(TextureReplaceTest, BadSizeIgnoredAndAlphaIsAHole) {
  const auto keys = dumpOf([&] {
    uploadTexture(gpu, 640);
    quad(gpu, 640, 10, 10);
  });
  ASSERT_EQ(keys.size(), 1u);
  writeSolid(dir / "pack" / (keys[0] + ".png"), 20, 20, 255, 0, 0);
  texrep::controller().setPack((dir / "pack").string());
  gpu.setInternalRes(2);
  uploadTexture(gpu, 640);
  quad(gpu, 640, 10, 10);
  EXPECT_EQ(gpu.textureReplaced(), 0u);

  // Any-CLUT name, fully transparent at 1x: the quad's samples keep what
  // was under them (the cleared VRAM: black).
  fs::remove(dir / "pack" / (keys[0] + ".png"));
  writeSolid(dir / "pack" / (keys[0].substr(0, 16) + ".png"), 16, 16, 255, 255, 255, 0);
  texrep::controller().setPack("");
  texrep::controller().setPack((dir / "pack").string());
  GPU g;
  g.reset();
  drawArea(g, 0, 0, 320, 240);
  g.setInternalRes(2);
  uploadTexture(g, 640);
  quad(g, 640, 10, 10);
  EXPECT_EQ(g.textureReplaced(), 2u); // the quad's two triangles
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(g.composeHiResDisplay(rgb, w, h));
  EXPECT_EQ(at(rgb, w, 25, 25), (std::array<uint8_t, 3>{0, 0, 0}));
}

// Async decoding (the default): the original texture draws until the
// worker has indexed the pack and decoded the file; then the replacement.
TEST_F(TextureReplaceTest, AsyncDecodeDrawsOriginalUntilReady) {
  const auto keys = dumpOf([&] {
    uploadTexture(gpu, 640);
    quad(gpu, 640, 10, 10);
  });
  ASSERT_EQ(keys.size(), 1u);
  writeSolid(dir / "pack" / (keys[0] + ".png"), 32, 32, 255, 0, 0);
  auto &c = texrep::controller();
  c.setAsync(true);
  c.setPack((dir / "pack").string());
  c.holdDecodes(true); // or a quick worker is done before the quad below
  GPU g;
  g.reset();
  drawArea(g, 0, 0, 320, 240);
  g.setInternalRes(2);
  uploadTexture(g, 640); // starts the index
  quad(g, 640, 10, 10);
  c.holdDecodes(false);
  EXPECT_EQ(g.textureHit(), 0u); // still indexing: the original drew
  c.waitDecoded();
  uploadTexture(g, 640); // the index is in: the upload starts the decode
  c.waitDecoded();
  quad(g, 640, 10, 10);
  EXPECT_EQ(g.textureHit(), 2u); // the quad's two triangles
  EXPECT_EQ(g.textureDrawn(), 2u);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(g.composeHiResDisplay(rgb, w, h));
  EXPECT_EQ(at(rgb, w, 25, 25), (std::array<uint8_t, 3>{255, 0, 0}));
}

// Widescreen: sprites in the wide buffer sample the replacement too.
TEST_F(TextureReplaceTest, WideSpritesUseTheReplacement) {
  const auto keys = dumpOf([&] {
    uploadTexture(gpu, 640);
    sprite(gpu, 640, 40, 10);
  });
  ASSERT_EQ(keys.size(), 1u);
  writeSolid(dir / "pack" / (keys[0] + ".png"), 32, 32, 255, 0, 0);
  auto reds = [&](bool pack) {
    texrep::controller().setPack(pack ? (dir / "pack").string() : "");
    GPU g;
    g.reset();
    g.setInternalRes(2);
    g.setWidescreen(428);
    gtetag::clear();
    gtetag::setOn(true);
    g.writeGP1(0x03000000);
    g.writeGP1(0x05000000 | (256 << 10));
    drawArea(g, 0, 0, 320, 224);
    gtetag::record(xy(100, 50), 50); // one 3D triangle: the frame is wide
    gtetag::record(xy(140, 50), 130);
    gtetag::record(xy(100, 90), 50);
    g.writeGP0(0x2000F800); // green
    g.writeGP0(xy(100, 50));
    g.writeGP0(xy(140, 50));
    g.writeGP0(xy(100, 90));
    uploadTexture(g, 640);
    sprite(g, 640, 40, 10);
    g.writeGP1(0x05000000);
    g.snapshotDisplayBuffer();
    std::vector<Color16> vram;
    DisplayState ds;
    std::vector<uint8_t> tc;
    std::shared_ptr<const HiResFrame> f;
    g.copyDisplaySnapshot(vram, ds, tc, f);
    gtetag::setOn(false);
    gtetag::setSqueeze(1, 1);
    gtetag::clear();
    size_t n = 0;
    if (f && f->direct)
      for (const uint16_t p : f->pix)
        n += (p & 0x7FFF) == 0x001F;
    return std::make_pair(f && f->direct, n);
  };
  const auto [wideA, plain] = reds(false);
  const auto [wideB, replaced] = reds(true);
  ASSERT_TRUE(wideA);
  ASSERT_TRUE(wideB);
  EXPECT_EQ(plain, 0u);
  EXPECT_EQ(replaced, 16u * 16 * 4); // the 16x16 sprite at 2x, every sample
}

// A source's key is the hash of the words the game sent: an upload under
// GP0(E6) "set mask bit" (VRAM gets bit 15) keeps the same texture key.
TEST_F(TextureReplaceTest, KeyIgnoresTheMaskBit) {
  const auto plain = dumpOf([&] {
    uploadTexture(gpu, 640);
    quad(gpu, 640, 10, 10);
  });
  GPU g;
  g.reset();
  drawArea(g, 0, 0, 320, 240);
  const auto masked = dumpOf([&] {
    g.writeGP0(0xE6000001); // set the mask bit on writes
    uploadTexture(g, 640);
    g.writeGP0(0xE6000000);
    quad(g, 640, 10, 10);
  });
  ASSERT_EQ(plain.size(), 1u);
  ASSERT_EQ(masked.size(), 1u);
  EXPECT_EQ(plain[0].substr(0, 16), masked[0].substr(0, 16));
}

// Two packs replacing the same texture: the one earlier in setPacks wins, in
// either order; and a higher pack's any-CLUT file beats a lower pack's exact key.
TEST_F(TextureReplaceTest, PackOrderDecidesWhichWins) {
  const auto keys = dumpOf([&] {
    uploadTexture(gpu, 640);
    quad(gpu, 640, 10, 10);
  });
  ASSERT_EQ(keys.size(), 1u);
  const fs::path a = dir / "packA", b = dir / "packB";
  fs::create_directories(a);
  fs::create_directories(b);
  writeSolid(a / (keys[0] + ".png"), 32, 32, 255, 0, 0); // A: red, exact key
  writeSolid(b / (keys[0] + ".png"), 32, 32, 0, 0, 255); // B: blue, exact key
  auto &c = texrep::controller();
  auto centre = [&](const std::vector<std::string> &packs) {
    c.setPacks(packs);
    GPU g;
    g.reset();
    drawArea(g, 0, 0, 320, 240);
    g.setInternalRes(2);
    uploadTexture(g, 640);
    quad(g, 640, 10, 10);
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    EXPECT_TRUE(g.composeHiResDisplay(rgb, w, h));
    return at(rgb, w, 25, 25);
  };
  using Rgb = std::array<uint8_t, 3>;
  EXPECT_EQ(centre({a.string(), b.string()}), (Rgb{255, 0, 0}));
  EXPECT_EQ(centre({b.string(), a.string()}), (Rgb{0, 0, 255}));
  EXPECT_EQ(centre({b.string()}), (Rgb{0, 0, 255}));
  const Rgb plain = centre({});
  EXPECT_NE(plain, (Rgb{255, 0, 0}));
  EXPECT_NE(plain, (Rgb{0, 0, 255}));

  // B's any-CLUT file replaces A's exact one when B is higher, and the other
  // way round.
  fs::remove(b / (keys[0] + ".png"));
  writeSolid(b / (keys[0].substr(0, 16) + ".png"), 32, 32, 0, 0, 255);
  EXPECT_EQ(centre({b.string(), a.string()}), (Rgb{0, 0, 255}));
  EXPECT_EQ(centre({a.string(), b.string()}), (Rgb{255, 0, 0}));
  auto ix = texrep::Controller::indexPacks({b.string(), a.string()});
  ASSERT_TRUE(ix);
  EXPECT_EQ(ix->files.size(), 0u);
  EXPECT_EQ(ix->anyClut.size(), 1u);
  ix = texrep::Controller::indexPacks({a.string(), b.string()});
  ASSERT_TRUE(ix);
  EXPECT_EQ(ix->files.size(), 1u);
  EXPECT_EQ(ix->anyClut.size(), 0u);
  EXPECT_EQ(texrep::Controller::indexPacks({(dir / "missing").string()}), nullptr);
  c.setPacks({a.string(), b.string()});
  EXPECT_EQ(c.packs().size(), 2u);
  EXPECT_EQ(c.pack(), a.string());
}

// Model entries (a weapon's or a character's key, a room's) survive the merge in
// either pack order: a model-only pack under a texture pack, a texture pack
// over a model-only pack, and two packs that both have models. The higher
// pack wins a key both have; every other key stays.
TEST_F(TextureReplaceTest, ModelsSurviveMergingPacks) {
  const fs::path a = dir / "packModelsA", b = dir / "packTexturesB", c = dir / "packModelsC";
  for (const fs::path &p : {a, b, c})
    fs::create_directories(p / "models");
  auto touch = [](const fs::path &p) { std::ofstream(p, std::ios::binary) << "x"; };
  touch(a / "models" / "df3a17818aa91039.gltf");      // a character (SHP key)
  touch(a / "models" / "room_8811e30267632754.gltf"); // a room
  touch(c / "models" / "95860e76b39dec9f.gltf");      // a weapon
  touch(c / "models" / "df3a17818aa91039.gltf");      // the same character again
  writeSolid(b / "0123456789abcdef.png", 8, 8, 1, 2, 3); // textures only
  for (const auto &order : {std::vector<std::string>{a.string(), b.string()},
                            std::vector<std::string>{b.string(), a.string()},
                            std::vector<std::string>{b.string(), c.string(), a.string()}}) {
    const auto ix = texrep::Controller::indexPacks(order);
    ASSERT_TRUE(ix);
    EXPECT_EQ(ix->models.count(0xdf3a17818aa91039ull), 1u);
    EXPECT_EQ(ix->rooms.count(0x8811e30267632754ull), 1u);
    EXPECT_EQ(ix->files.size() + ix->anyClut.size(), 1u);
  }
  const auto cf = texrep::Controller::indexPacks({c.string(), a.string()});
  ASSERT_TRUE(cf);
  EXPECT_EQ(cf->models.size(), 2u);
  EXPECT_EQ(cf->models.at(0xdf3a17818aa91039ull), (c / "models" / "df3a17818aa91039.gltf").string());
  const auto af = texrep::Controller::indexPacks({a.string(), c.string()});
  ASSERT_TRUE(af);
  EXPECT_EQ(af->models.at(0xdf3a17818aa91039ull), (a / "models" / "df3a17818aa91039.gltf").string());
  EXPECT_EQ(af->models.count(0x95860e76b39dec9full), 1u);
}

// Save states carry which VRAM rectangles are which textures, so a pack covers
// the same textures after a load as before it.
TEST(TextureStateTest, SourcesSurviveStateLoad) {
  using ps1::gpu::GPU;
  GPU a;
  std::vector<uint16_t> t1(16 * 8), t2(8 * 8);
  for (size_t i = 0; i < t1.size(); ++i)
    t1[i] = static_cast<uint16_t>(0x1234 + i);
  for (size_t i = 0; i < t2.size(); ++i)
    t2[i] = static_cast<uint16_t>(0x4321 + i * 3);
  a.writeVramWords(320, 0, 16, 8, t1.data());
  a.writeVramWords(640, 64, 8, 8, t2.data());
  ASSERT_EQ(a.textureSources().size(), 2u);

  ps1::state::Writer w;
  a.saveState(w);
  GPU b;
  b.writeVramWords(0, 0, 8, 8, t2.data()); // a stale source that the load must replace
  ps1::state::Reader r(w.data().data(), w.data().size());
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  ASSERT_EQ(b.textureSources().size(), 2u);
  for (size_t i = 0; i < 2; ++i) {
    const auto &x = a.textureSources()[i], &y = b.textureSources()[i];
    EXPECT_EQ(x.x, y.x);
    EXPECT_EQ(x.y, y.y);
    EXPECT_EQ(x.w, y.w);
    EXPECT_EQ(x.h, y.h);
    EXPECT_EQ(x.hash, y.hash);
  }

  // A state written before the list existed (its section ends after the
  // GPU's registers) still loads, with no sources.
  std::vector<uint8_t> old = w.data();
  const size_t tail = 4 + a.textureSources().size() * sizeof(ps1::gpu::texrep::Tracker::Source);
  old.resize(old.size() - tail);
  const uint32_t len = static_cast<uint32_t>(old.size() - 8);
  std::memcpy(old.data() + 4, &len, 4);
  GPU c;
  c.writeVramWords(0, 0, 8, 8, t2.data());
  ps1::state::Reader r2(old.data(), old.size());
  c.loadState(r2);
  ASSERT_TRUE(r2.ok()) << r2.error();
  EXPECT_EQ(c.textureSources().size(), 0u);
}
