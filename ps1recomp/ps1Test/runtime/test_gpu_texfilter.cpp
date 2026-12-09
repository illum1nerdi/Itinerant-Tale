// Texture filtering (Settings "Texture filtering"; GPU::setTextureFilter):
// bilinear taps in the shadow pass on textured 3D polygons. Colour is
// averaged over the opaque taps only (so a hole never darkens an edge), the
// hole/opaque silhouette is the nearest texel's, taps go through the CLUT
// first, and 2D polygons are left alone.
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/gte.h"
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

using namespace ps1::gpu;

namespace {
uint32_t xy(int x, int y) { return (static_cast<uint32_t>(y) << 16) | (x & 0xFFFF); }

void drawArea(GPU &gpu, int x, int y, int w, int h) {
  gpu.writeGP0(0xE3000000 | (y << 10) | x);
  gpu.writeGP0(0xE4000000 | ((y + h - 1) << 10) | (x + w - 1));
  gpu.writeGP0(0xE5000000);
}

// A vertex as the GTE would leave it (whole pixel, fractions, depth).
void project(int x, int y, uint16_t fx, uint16_t fy, uint16_t z) {
  gtetag::Precise p;
  p.fx = p.fox = fx;
  p.fy = fy;
  p.z = z;
  gtetag::record(xy(x, y), x, &p);
}

uint16_t word(const std::vector<uint8_t> &rgb, uint32_t w, int x, int y) {
  const uint8_t *p = rgb.data() + (static_cast<size_t>(y) * w + x) * 3;
  return static_cast<uint16_t>((p[0] >> 3) | ((p[1] >> 3) << 5) | ((p[2] >> 3) << 10));
}

// An 8x8 texture in a 15-bit page at (512,0): the left four texels are `a`,
// the right four `b` (the same on every row).
void splitTexture15(GPU &gpu, uint16_t a, uint16_t b) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(xy(512, 0));
  gpu.writeGP0(xy(8, 8));
  for (int v = 0; v < 8; ++v)
    for (int u = 0; u < 8; u += 2)
      gpu.writeGP0(static_cast<uint32_t>(u < 4 ? a : b) |
                   (static_cast<uint32_t>(u + 1 < 4 ? a : b) << 16));
}

// The same split in a 4-bit page (indices ia, ib) with a CLUT at (0,500).
void splitTexture4(GPU &gpu, int ia, int ib, const uint16_t (&clut)[16]) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(xy(0, 500));
  gpu.writeGP0(xy(16, 1));
  for (int i = 0; i < 16; i += 2)
    gpu.writeGP0(clut[i] | (static_cast<uint32_t>(clut[i + 1]) << 16));
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(xy(512, 0));
  gpu.writeGP0(xy(2, 8)); // two words a row: eight 4-bit texels
  for (int v = 0; v < 8; ++v)
    gpu.writeGP0(static_cast<uint32_t>(ia * 0x1111) | (static_cast<uint32_t>(ib * 0x1111) << 16));
}

// A raw-textured triangle over u 0..8, v 0..8, with projected (3D) vertices
// when `threeD`. depth 0 = 4-bit CLUT page, 2 = 15-bit.
void texTri(GPU &gpu, int depth, bool threeD) {
  if (threeD) {
    project(20, 20, 0x8000, 0x8000, 200);
    project(60, 20, 0x8000, 0x8000, 200);
    project(20, 60, 0x8000, 0x8000, 200);
  }
  const uint32_t tpage = (512 / 64) | (static_cast<uint32_t>(depth) << 7);
  const uint32_t clut = depth == 0 ? (500u << 6) : 0;
  gpu.writeGP0(0x25808080);
  gpu.writeGP0(xy(20, 20));
  gpu.writeGP0(clut << 16 | 0x0000);
  gpu.writeGP0(xy(60, 20));
  gpu.writeGP0(tpage << 16 | 0x0008);
  gpu.writeGP0(xy(20, 60));
  gpu.writeGP0(0x0800);
}

// The 3x picture's row, as 15-bit words.
std::vector<uint16_t> hiRow(GPU &gpu, int y) {
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  EXPECT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  std::vector<uint16_t> out;
  for (uint32_t x = 0; x < w; ++x)
    out.push_back(word(rgb, w, static_cast<int>(x), y));
  return out;
}

void setup(GPU &g) {
  g.reset();
  g.setInternalRes(3); // turns the GTE tags on
  g.setPreciseGeometry(true);
  drawArea(g, 0, 0, 320, 240);
}
} // namespace

class TextureFilterTest : public ::testing::Test {
protected:
  GPU gpu, off; // `off`: the filter-off reference
  void SetUp() override {
    gtetag::clear();
    setup(gpu);
    setup(off);
  }
  void TearDown() override {
    gtetag::setOn(false);
    gtetag::clear();
  }
};

TEST_F(TextureFilterTest, OffByDefault) {
  EXPECT_FALSE(gpu.textureFilter());
  EXPECT_FALSE(FilterSettings().textureFilter.load());
}

// Opaque | hole: every drawn sample is exactly the opaque colour (no dark
// fringe) and the drawn set is the same as with filtering off.
TEST_F(TextureFilterTest, HoleNeverBleedsBlack) {
  const uint16_t green = 0x03E0;
  splitTexture15(gpu, green, 0);
  splitTexture15(off, green, 0);
  gpu.setTextureFilter(true);
  texTri(gpu, 2, true);
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  texTri(off, 2, true);
  const auto on = hiRow(gpu, 22 * 3), nr = hiRow(off, 22 * 3);
  int drawn = 0;
  for (size_t x = 0; x < on.size(); ++x) {
    EXPECT_EQ(on[x] != 0, nr[x] != 0) << "silhouette differs at " << x;
    if (on[x]) {
      ++drawn;
      EXPECT_EQ(on[x], green) << "at " << x;
    }
  }
  EXPECT_GT(drawn, 20);
}

// Two opaque colours meet: filtering gives blended samples at the seam,
// nearest gives none.
TEST_F(TextureFilterTest, BlendsOpaqueNeighbours) {
  const uint16_t red = 0x001F, blue = 0x7C00;
  splitTexture15(gpu, red, blue);
  splitTexture15(off, red, blue);
  gpu.setTextureFilter(true);
  texTri(gpu, 2, true);
  texTri(off, 2, true);
  auto other = [&](const std::vector<uint16_t> &r) {
    int n = 0;
    for (uint16_t p : r)
      n += p != 0 && p != red && p != blue;
    return n;
  };
  EXPECT_EQ(other(hiRow(off, 22 * 3)), 0);
  EXPECT_GT(other(hiRow(gpu, 22 * 3)), 3);
}

// 4-bit texture: index 1 (red) next to index 3 (blue); index 2 is green.
// Filtering after the CLUT lookup gives red-blue mixes and never the green
// that averaging the indices would give.
TEST_F(TextureFilterTest, AfterClutLookup) {
  uint16_t clut[16] = {};
  clut[1] = 0x001F; // red
  clut[2] = 0x03E0; // green
  clut[3] = 0x7C00; // blue
  splitTexture4(gpu, 1, 3, clut);
  gpu.setTextureFilter(true);
  texTri(gpu, 0, true);
  int mixed = 0;
  for (uint16_t p : hiRow(gpu, 22 * 3)) {
    EXPECT_NE(p, 0x03E0);
    mixed += p != 0 && p != 0x001F && p != 0x7C00;
  }
  EXPECT_GT(mixed, 3);
}

// A polygon with no GTE data (2D) is drawn nearest even with the option on.
TEST_F(TextureFilterTest, SkipsTwoDPolygons) {
  const uint16_t red = 0x001F, blue = 0x7C00;
  splitTexture15(gpu, red, blue);
  gpu.setTextureFilter(true);
  texTri(gpu, 2, false);
  for (uint16_t p : hiRow(gpu, 22 * 3))
    EXPECT_TRUE(p == 0 || p == red || p == blue);
}

// VRAM is the same either way.
TEST_F(TextureFilterTest, LeavesVramAlone) {
  splitTexture15(gpu, 0x001F, 0x7C00);
  splitTexture15(off, 0x001F, 0x7C00);
  gpu.setTextureFilter(true);
  texTri(gpu, 2, true);
  texTri(off, 2, true);
  EXPECT_EQ(0, std::memcmp(gpu.getVRAM(), off.getVRAM(), 1024 * 512 * 2));
}

// A 16x8 texture whose columns 0..13 are green, 14 is `c14` and 15 is `c15`;
// the triangle is mapped to u 0..15 (an inclusive extent: the far texel
// 15 is reachable, as Off samples it). The hole/opaque picture must match
// Off whichever of the two last columns is the hole.
static void farEdgeCase(GPU &gpu, uint16_t c14, uint16_t c15) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(xy(512, 0));
  gpu.writeGP0(xy(16, 8));
  for (int v = 0; v < 8; ++v)
    for (int u = 0; u < 16; u += 2) {
      auto col = [&](int x) { return x == 14 ? c14 : x == 15 ? c15 : uint16_t{0x03E0}; };
      gpu.writeGP0(static_cast<uint32_t>(col(u)) | (static_cast<uint32_t>(col(u + 1)) << 16));
    }
  project(20, 20, 0x8000, 0x8000, 200);
  project(60, 20, 0x8000, 0x8000, 200);
  project(20, 60, 0x8000, 0x8000, 200);
  const uint32_t tpage = (512 / 64) | (2u << 7);
  gpu.writeGP0(0x25808080);
  gpu.writeGP0(xy(20, 20));
  gpu.writeGP0(0x0000);
  gpu.writeGP0(xy(60, 20));
  gpu.writeGP0(tpage << 16 | 0x000F);
  gpu.writeGP0(xy(20, 60));
  gpu.writeGP0(0x0800);
}

TEST_F(TextureFilterTest, FarEdgeTexelKeepsTheSilhouette) {
  const uint16_t kHole = 0, kOpaque = 0x7C00;
  for (int rev = 0; rev < 2; ++rev) {
    SetUp();
    gpu.setTextureFilter(true);
    farEdgeCase(gpu, rev ? kHole : kOpaque, rev ? kOpaque : kHole);
    farEdgeCase(off, rev ? kHole : kOpaque, rev ? kOpaque : kHole);
    int differ = 0;
    for (int y = 20 * 3; y < 61 * 3; ++y) {
      const auto on = hiRow(gpu, y), nr = hiRow(off, y);
      for (size_t x = 0; x < on.size(); ++x)
        differ += (on[x] != 0) != (nr[x] != 0);
    }
    EXPECT_EQ(differ, 0) << "reverse " << rev;
  }
}

TEST(TextureFilterSetting, SettingsFileKey) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\ntexture_filtering = \"bilinear\"\n", s, errors), 1);
  EXPECT_TRUE(s.textureFilter.load());
  EXPECT_EQ(applyDisplayToml("[display]\ntexture_filtering = \"off\"\n", s, errors), 1);
  EXPECT_FALSE(s.textureFilter.load());
  EXPECT_EQ(applyDisplayToml("[display]\ntexture_filtering = \"xbr\"\n", s, errors), 0);
  EXPECT_EQ(errors.size(), 1u);
}
