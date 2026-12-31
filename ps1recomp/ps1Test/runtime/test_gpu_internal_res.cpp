// Internal resolution, increment 1 (docs/notes/hardware-renderer.md):
// polygons are also drawn at N x into a shadow buffer for display, while
// VRAM stays the 1x source of truth.
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/gpu/vram_dump.h"
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <atomic>
#include <random>
#include <thread>
#include <vector>

using namespace ps1::gpu;

namespace {
void drawArea(GPU &gpu, int x, int y, int w, int h) {
  gpu.writeGP0(0xE3000000 | (y << 10) | x);
  gpu.writeGP0(0xE4000000 | ((y + h - 1) << 10) | (x + w - 1));
  gpu.writeGP0(0xE5000000);
}

uint32_t xy(int x, int y) { return (static_cast<uint32_t>(y) << 16) | (x & 0xFFFF); }

void flatTri(GPU &gpu, uint32_t colour, int x0, int y0, int x1, int y1, int x2, int y2,
             bool blend = false) {
  gpu.writeGP0((blend ? 0x22000000u : 0x20000000u) | colour);
  gpu.writeGP0(xy(x0, y0));
  gpu.writeGP0(xy(x1, y1));
  gpu.writeGP0(xy(x2, y2));
}

void gouraudTri(GPU &gpu, uint32_t c0, uint32_t c1, uint32_t c2, int x0, int y0, int x1,
                int y1, int x2, int y2) {
  gpu.writeGP0(0x30000000 | c0);
  gpu.writeGP0(xy(x0, y0));
  gpu.writeGP0(c1);
  gpu.writeGP0(xy(x1, y1));
  gpu.writeGP0(c2);
  gpu.writeGP0(xy(x2, y2));
}

void flatRect(GPU &gpu, uint32_t colour, int x, int y, int w, int h) {
  gpu.writeGP0(0x60000000 | colour);
  gpu.writeGP0(xy(x, y));
  gpu.writeGP0(xy(w, h));
}

// A 15-bit texture page at (512,0) with a 4x4 checker, then a Gouraud-
// textured, semi-transparent quad that samples it.
void texturedScene(GPU &gpu) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(xy(512, 0));
  gpu.writeGP0(xy(4, 4));
  for (int i = 0; i < 8; ++i)
    gpu.writeGP0((i & 1) ? 0x801F03E0u : 0x03E0801Fu);
  const uint32_t tpage = (512 / 64) | (2u << 7) | (1u << 5); // 15-bit, B+F
  gpu.writeGP0(0x3E808080); // Gouraud-textured quad, semi-transparent
  gpu.writeGP0(xy(10, 12));
  gpu.writeGP0(0x00000000);
  gpu.writeGP0(0x00406080);
  gpu.writeGP0(xy(60, 15));
  gpu.writeGP0(tpage << 16 | 0x0003);
  gpu.writeGP0(0x00808020);
  gpu.writeGP0(xy(14, 55));
  gpu.writeGP0(0x00000300);
  gpu.writeGP0(0x00208080);
  gpu.writeGP0(xy(63, 61));
  gpu.writeGP0(0x00000303);
}

// The RGB888 shown for a 15-bit word (the dumps' 5 -> 8 bit scaling).
std::array<uint8_t, 3> rgbOf(uint16_t p) {
  auto x5 = [](uint32_t c) { return static_cast<uint8_t>((c << 3) | (c >> 2)); };
  return {x5(p & 0x1F), x5((p >> 5) & 0x1F), x5((p >> 10) & 0x1F)};
}

std::array<uint8_t, 3> at(const std::vector<uint8_t> &rgb, uint32_t w, int x, int y) {
  const uint8_t *p = rgb.data() + (static_cast<size_t>(y) * w + x) * 3;
  return {p[0], p[1], p[2]};
}
} // namespace

class GpuInternalResTest : public ::testing::Test {
protected:
  GPU gpu;
  void SetUp() override {
    gpu.reset();
    gpu.writeGP0(0xE1000200); // dither on: the shadow pass dithers as 1x does
    drawArea(gpu, 0, 0, 320, 240);
  }
};

TEST_F(GpuInternalResTest, OffByDefault) {
  EXPECT_EQ(gpu.internalRes(), 1);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  EXPECT_FALSE(gpu.composeHiResDisplay(rgb, w, h));
  gpu.snapshotDisplayBuffer();
  EXPECT_FALSE(gpu.copyHiResSnapshot(rgb, w, h));
}

// The point of keeping VRAM authoritative: the shadow pass never changes a
// VRAM word, whatever is drawn.
TEST_F(GpuInternalResTest, VramIsIdenticalWithAndWithoutShadow) {
  GPU plain;
  plain.reset();
  plain.writeGP0(0xE1000200);
  drawArea(plain, 0, 0, 320, 240);
  gpu.setInternalRes(2);
  for (GPU *g : {&plain, &gpu}) {
    flatTri(*g, 0x0000C0, 3, 3, 90, 20, 30, 70);
    gouraudTri(*g, 0xFF0000, 0x00FF00, 0x0000FF, 50, 5, 120, 80, 20, 100);
    flatTri(*g, 0x404040, 0, 0, 100, 40, 40, 100, true);
    flatRect(*g, 0x00FFFF, 70, 70, 9, 5);
    texturedScene(*g);
  }
  EXPECT_EQ(std::memcmp(plain.getVRAM(), gpu.getVRAM(), 1024 * 512 * 2), 0);
}

// Every block is either one 1x pixel blown up, or (on a polygon) holds its
// 1x pixel at the top-left sample. Gouraud colours may differ by one 15-bit
// step: 1x steps them with the console's rounding, this display-only pass
// interpolates exactly. Texture coordinates agree at one texel per pixel (a
// stretched texture's texels start half a texel earlier at 1x).
TEST_F(GpuInternalResTest, LatticeSamplesMatchOneX) {
  gpu.setInternalRes(2);
  gouraudTri(gpu, 0xFF0000, 0x00FF00, 0x0000FF, 50, 5, 120, 80, 20, 100);
  gpu.writeGP0(0xA0000000); // 32 x 32 texels, every one different, some blending
  gpu.writeGP0(xy(512, 0));
  gpu.writeGP0(xy(32, 32));
  for (uint32_t i = 0; i < 512; ++i)
    gpu.writeGP0((2 * i + 1) * 0x25u | ((2 * i + 2) * 0x25u | 0x8000u) << 16);
  gpu.writeGP0(0x3E808080); // Gouraud-textured quad, semi-transparent
  gpu.writeGP0(xy(40, 30));
  gpu.writeGP0(0x00000000);
  gpu.writeGP0(0x00406080);
  gpu.writeGP0(xy(72, 30));
  gpu.writeGP0(((512 / 64) | (2u << 7)) << 16 | 0x0020);
  gpu.writeGP0(0x00808020);
  gpu.writeGP0(xy(40, 62));
  gpu.writeGP0(0x00002000);
  gpu.writeGP0(0x00208080);
  gpu.writeGP0(xy(72, 62));
  gpu.writeGP0(0x00002020);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  ASSERT_EQ(w, 640u);
  ASSERT_EQ(h, 480u);
  for (int y = 0; y < 120; ++y)
    for (int x = 0; x < 130; ++x)
      for (int c = 0; c < 3; ++c)
        ASSERT_NEAR(at(rgb, w, 2 * x, 2 * y)[c],
                    rgbOf(gpu.getVRAM()[y * 1024 + x].raw & 0x7FFF)[c], 9)
            << x << "," << y;
}

// A slanted edge is finer than 1x: some 2x2 blocks along it are split
// between the triangle and what was under it (never black: the block was
// filled with its 1x pixel before the edge was drawn into it).
TEST_F(GpuInternalResTest, EdgesAreFinerAndKeepTheBackground) {
  gpu.setInternalRes(2);
  flatRect(gpu, 0x0000F8, 0, 0, 64, 64); // red background (a sprite: 1x)
  flatTri(gpu, 0x00F800, 0, 0, 63, 20, 5, 63); // green
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  const auto red = rgbOf(0x001F), green = rgbOf(0x03E0);
  int split = 0;
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) {
      bool r = false, g = false;
      for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
          const auto c = at(rgb, w, 2 * x + i, 2 * y + j);
          ASSERT_TRUE(c == red || c == green) << x << "," << y;
          (c == red ? r : g) = true;
        }
      split += r && g;
    }
  EXPECT_GT(split, 40);
}

// Anything but a polygon that writes a pixel drops its block back to 1x.
TEST_F(GpuInternalResTest, SpritesFillsAndUploadsDropTheBlock) {
  gpu.setInternalRes(3);
  flatTri(gpu, 0x00F800, 0, 0, 63, 20, 5, 63);
  flatRect(gpu, 0xF80000, 10, 10, 8, 8); // blue sprite over the triangle
  gpu.writeGP0(0x020000F8);              // red fill at (32,32) 16x4
  gpu.writeGP0(xy(32, 32));
  gpu.writeGP0(xy(16, 4));
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  ASSERT_EQ(w, 960u);
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) {
      const bool sprite = x >= 10 && x < 18 && y >= 10 && y < 18;
      const bool fill = x >= 32 && x < 48 && y >= 32 && y < 36;
      if (!sprite && !fill)
        continue;
      const auto want = rgbOf(gpu.getVRAM()[y * 1024 + x].raw);
      for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
          ASSERT_EQ(at(rgb, w, 3 * x + i, 3 * y + j), want) << x << "," << y;
    }
}

// The snapshot carries the picture to the presenters' side, at N x.
TEST_F(GpuInternalResTest, SnapshotHasTheScaledPicture) {
  gpu.setInternalRes(2);
  gpu.writeGP1(0x03000000); // display on
  flatTri(gpu, 0x00F800, 0, 0, 63, 20, 5, 63);
  std::vector<uint8_t> rgb, live;
  uint32_t w = 0, h = 0, lw = 0, lh = 0;
  gpu.snapshotDisplayBuffer();
  ASSERT_TRUE(gpu.copyHiResSnapshot(rgb, w, h));
  ASSERT_TRUE(gpu.composeHiResDisplay(live, lw, lh));
  EXPECT_EQ(w, lw);
  EXPECT_EQ(h, lh);
  EXPECT_EQ(rgb, live);
  // What a presenter gets: the same picture, with its scale.
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> shown;
  uint32_t sw = 0, sh = 0, scale = 0;
  composePresentSnapshot(gpu, vram, ds, shown, sw, sh, scale);
  EXPECT_EQ(scale, 2u);
  EXPECT_EQ(sw, 640u);
  EXPECT_EQ(sh, 480u);
  EXPECT_EQ(shown, live);
  // A snapshot taken later does not change a frame already handed out.
  std::shared_ptr<const HiResFrame> held;
  std::vector<uint8_t> tc;
  gpu.copyDisplaySnapshot(vram, ds, tc, held);
  ASSERT_TRUE(held);
  const std::vector<uint16_t> before = held->pix;
  flatTri(gpu, 0x0000F8, 0, 0, 63, 63, 0, 63);
  gpu.snapshotDisplayBuffer();
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(held->pix, before);
}

// At 1x a presenter gets the plain picture, scale 1.
TEST_F(GpuInternalResTest, PresentSnapshotAtOneX) {
  gpu.writeGP1(0x03000000);
  flatTri(gpu, 0x00F800, 0, 0, 63, 20, 5, 63);
  gpu.snapshotDisplayBuffer();
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> shown, plain;
  uint32_t w = 0, h = 0, scale = 0, pw = 0, ph = 0;
  composePresentSnapshot(gpu, vram, ds, shown, w, h, scale);
  EXPECT_EQ(scale, 1u);
  composeDisplaySnapshot(gpu, vram, ds, plain, pw, ph);
  EXPECT_EQ(w, pw);
  EXPECT_EQ(h, ph);
  EXPECT_EQ(shown, plain);
}

// Interlaced 480-line, 24-bit and too-wide displays show the 1x picture.
TEST_F(GpuInternalResTest, OtherDisplayModesFallBackToOneX) {
  gpu.setInternalRes(4);
  gpu.writeGP1(0x03000000);
  flatTri(gpu, 0x00F800, 0, 0, 63, 20, 5, 63);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  for (uint32_t mode : {0x08000025u /* 320x480 interlaced */, 0x08000011u /* 24-bit */,
                        0x08000003u /* 640 wide: 2560 > kHiResMaxW */}) {
    gpu.writeGP1(mode);
    gpu.snapshotDisplayBuffer();
    EXPECT_FALSE(gpu.copyHiResSnapshot(rgb, w, h)) << std::hex << mode;
  }
  gpu.writeGP1(0x08000001); // 320x240: back to 4x
  gpu.snapshotDisplayBuffer();
  ASSERT_TRUE(gpu.copyHiResSnapshot(rgb, w, h));
  EXPECT_EQ(w, 1280u);
  EXPECT_EQ(h, 960u);
}

// A display area that wraps at x = 1024 is read in two pieces.
TEST_F(GpuInternalResTest, DisplayAreaWrapsAtTheRightEdge) {
  gpu.setInternalRes(2);
  gpu.writeGP1(0x03000000);
  drawArea(gpu, 0, 0, 1024, 512);
  flatTri(gpu, 0x00F800, 1000, 0, 1023, 30, 990, 40);
  flatTri(gpu, 0x0000F8, 0, 0, 40, 10, 5, 40);
  gpu.writeGP1(0x05000000 | 1000); // display area at (1000,0)
  gpu.snapshotDisplayBuffer();
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.copyHiResSnapshot(rgb, w, h));
  for (int y = 0; y < 48; ++y)
    for (int x = 0; x < 80; ++x)
      ASSERT_EQ(at(rgb, w, 2 * x, 2 * y),
                rgbOf(gpu.getVRAM()[y * 1024 + (1000 + x) % 1024].raw & 0x7FFF))
          << x << "," << y;
}

// High-res dither: the pattern goes by shadow sample, so the picture
// differs from the original pattern's; VRAM never does.
TEST_F(GpuInternalResTest, HighResDitherIsFinerAndLeavesVramAlone) {
  GPU orig;
  orig.reset();
  orig.writeGP0(0xE1000200);
  drawArea(orig, 0, 0, 320, 240);
  orig.setInternalRes(2);
  gpu.setInternalRes(2);
  gpu.setHiResDither(true);
  for (GPU *g : {&orig, &gpu})
    gouraudTri(*g, 0x101010, 0x303030, 0x202020, 0, 0, 120, 10, 10, 100);
  EXPECT_EQ(std::memcmp(orig.getVRAM(), gpu.getVRAM(), 1024 * 512 * 2), 0);
  std::vector<uint8_t> a, b;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(orig.composeHiResDisplay(a, w, h));
  ASSERT_TRUE(gpu.composeHiResDisplay(b, w, h));
  EXPECT_NE(a, b);
  // Inside a PS1 pixel's 2x2 block the original pattern adds one offset to
  // every sample (only the gradient's tiny step can split it); the high-res
  // one adds a different offset to each, so many more blocks are split.
  int splitOrig = 0, splitHigh = 0;
  for (int y = 10; y < 40; ++y)
    for (int x = 10; x < 40; ++x) {
      splitOrig += at(a, w, 2 * x, 2 * y) != at(a, w, 2 * x + 1, 2 * y);
      splitHigh += at(b, w, 2 * x, 2 * y) != at(b, w, 2 * x + 1, 2 * y);
    }
  EXPECT_GT(splitHigh, splitOrig + 100);
}

// The Settings "Dithering" choice over the colour options.
TEST(DitherStyle, NamesAndColourOptions) {
  for (int i = 0; i < static_cast<int>(DitherStyle::Count); ++i) {
    const auto s = static_cast<DitherStyle>(i);
    DitherStyle back;
    ASSERT_TRUE(parseDitherStyle(ditherStyleName(s), back));
    EXPECT_EQ(back, s);
  }
  DitherStyle st;
  EXPECT_TRUE(parseDitherStyle("High-Res", st));
  EXPECT_EQ(st, DitherStyle::HighRes);
  EXPECT_FALSE(parseDitherStyle("auto", st));
  // The retired "true gradient" choice (older settings files) is Original.
  EXPECT_TRUE(parseDitherStyle("true_gradient", st));
  EXPECT_EQ(st, DitherStyle::Original);
  EXPECT_TRUE(parseDitherStyle("True-Gradient", st));
  EXPECT_EQ(st, DitherStyle::Original);
  EXPECT_EQ(static_cast<int>(DitherStyle::Count), 2);

  FilterSettings fs;
  EXPECT_EQ(fs.currentDitherStyle(), DitherStyle::Original);
  // PS1_TRUE_COLOR (debug) still counts as Original; choosing a style clears it.
  fs.trueColor.store(true);
  EXPECT_EQ(fs.currentDitherStyle(), DitherStyle::Original);
  fs.setDitherStyle(DitherStyle::Original);
  EXPECT_FALSE(fs.trueColor.load());
  EXPECT_FALSE(fs.hiResDither.load());
  fs.setDitherStyle(DitherStyle::HighRes);
  EXPECT_FALSE(fs.trueColor.load());
  EXPECT_TRUE(fs.hiResDither.load());
  EXPECT_EQ(fs.currentDither(), DitherMode::Auto);
  EXPECT_EQ(fs.currentDitherStyle(), DitherStyle::HighRes);
}

TEST(DitherStyle, SettingsFileKeys) {
  FilterSettings fs;
  std::vector<std::string> errors;
  // Old files: "true_gradient", true_color and dither keys give Original, no error.
  EXPECT_EQ(applyDisplayToml("[display]\ndithering = \"true_gradient\"\n"
                             "true_color = true\ndither = \"off\"\n"
                             "internal_resolution = 3\n",
                             fs, errors),
            4);
  EXPECT_TRUE(errors.empty());
  EXPECT_EQ(fs.currentDitherStyle(), DitherStyle::Original);
  EXPECT_FALSE(fs.trueColor.load());
  EXPECT_EQ(fs.currentDither(), DitherMode::Auto);
  EXPECT_EQ(applyDisplayToml("[display]\ndithering = \"high-res\"\n", fs, errors), 1);
  EXPECT_EQ(fs.currentDitherStyle(), DitherStyle::HighRes);
  EXPECT_EQ(fs.internalRes.load(), 3);
  EXPECT_EQ(applyDisplayToml("[display]\ndithering = \"auto\"\ninternal_resolution = 8\n",
                             fs, errors),
            0);
  EXPECT_EQ(errors.size(), 2u);
  EXPECT_EQ(fs.internalRes.load(), 3);
  // "dithering" wins over the older keys, whatever the order.
  errors.clear();
  applyDisplayToml("[display]\ndithering = \"original\"\ntrue_color = true\ndither = \"off\"\n",
                   fs, errors);
  EXPECT_FALSE(fs.trueColor.load());
  EXPECT_TRUE(errors.empty());
  EXPECT_EQ(fs.currentDitherStyle(), DitherStyle::Original);
  EXPECT_EQ(fs.currentDither(), DitherMode::Auto);
}

// True colour (debug, PS1_TRUE_COLOR) wins: no shadow picture while it is on.
TEST_F(GpuInternalResTest, TrueColourTakesPrecedence) {
  gpu.setInternalRes(2);
  gpu.setTrueColor(true);
  flatTri(gpu, 0x00F800, 0, 0, 63, 20, 5, 63); // picks the request up
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  EXPECT_FALSE(gpu.composeHiResDisplay(rgb, w, h));
}

// --- The span rasterizer (hardware-renderer.md, "Cost") ---

namespace {
// The shadow pass as increment 1 wrote it, one sample at a time (64-bit
// edge functions and a divide per attribute): the reference the stepped
// span rasterizer must equal sample for sample.
struct RefTri {
  int x[3], y[3], u[3], v[3], r[3], g[3], b[3];
  bool textured, gouraud, raw;
  uint16_t tpage, clut;
};

uint16_t refTexel(const Color16 *vram, int u, int v, uint16_t tpage, uint16_t clut) {
  const uint32_t tpX = (tpage & 0xF) * 64, tpY = ((tpage >> 4) & 1) * 256, depth = (tpage >> 7) & 3;
  const uint32_t clutX = (clut & 0x3F) * 16, clutY = (clut >> 6) & 0x1FF;
  if (depth == 0) {
    const uint16_t block = vram[((tpY + v) % 512) * 1024 + (tpX + u / 4) % 1024].raw;
    return vram[(clutY % 512) * 1024 + (clutX + ((block >> ((u % 4) * 4)) & 0xF)) % 1024].raw;
  }
  if (depth == 1) {
    const uint16_t block = vram[((tpY + v) % 512) * 1024 + (tpX + u / 2) % 1024].raw;
    return vram[(clutY % 512) * 1024 + (clutX + ((block >> ((u % 2) * 8)) & 0xFF)) % 1024].raw;
  }
  return vram[((tpY + v) % 512) * 1024 + (tpX + u) % 1024].raw;
}

// The expected N x picture (RGB) of one triangle over black, with the draw
// area (0,0)-(319,239) and the 1x dither on.
std::vector<uint8_t> refPicture(RefTri t, int n, const Color16 *vram) {
  static constexpr int kDither[4][4] = {
      {-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};
  const int w = 320 * n, h = 240 * n;
  std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3, 0);
  auto e1 = [&](int i, int j, int k) {
    return (t.x[k] - t.x[i]) * (t.y[j] - t.y[i]) - (t.y[k] - t.y[i]) * (t.x[j] - t.x[i]);
  };
  const int a1 = e1(0, 1, 2);
  if (a1 == 0)
    return rgb;
  if (a1 < 0) { // counter-clockwise, as the GPU winds it
    std::swap(t.x[1], t.x[2]);
    std::swap(t.y[1], t.y[2]);
    std::swap(t.u[1], t.u[2]);
    std::swap(t.v[1], t.v[2]);
    std::swap(t.r[1], t.r[2]);
    std::swap(t.g[1], t.g[2]);
    std::swap(t.b[1], t.b[2]);
  }
  struct P {
    int x, y;
  } a{t.x[0] * n, t.y[0] * n}, b{t.x[1] * n, t.y[1] * n}, c{t.x[2] * n, t.y[2] * n};
  const int64_t area =
      int64_t(c.x - a.x) * (b.y - a.y) - int64_t(c.y - a.y) * (b.x - a.x);
  auto edge = [](P p0, P p1, int px, int py) {
    return int64_t(px - p0.x) * (p1.y - p0.y) - int64_t(py - p0.y) * (p1.x - p0.x);
  };
  auto inside = [](int64_t wv, P p0, P p1) {
    const int dx = p1.x - p0.x, dy = p1.y - p0.y;
    return wv > 0 || (wv == 0 && (dy > 0 || (dy == 0 && dx < 0)));
  };
  auto x5 = [](uint32_t v5) { return static_cast<uint8_t>((v5 << 3) | (v5 >> 2)); };
  auto pack = [&](int r, int g, int bl, int x, int y) {
    const int o = kDither[y & 3][x & 3];
    r = std::clamp(r + o, 0, 255);
    g = std::clamp(g + o, 0, 255);
    bl = std::clamp(bl + o, 0, 255);
    return static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((bl >> 3) << 10));
  };
  for (int sy = 0; sy < h; ++sy)
    for (int sx = 0; sx < w; ++sx) {
      const int64_t w0 = edge(b, c, sx, sy), w1 = edge(c, a, sx, sy), w2 = edge(a, b, sx, sy);
      if (!(inside(w0, b, c) && inside(w1, c, a) && inside(w2, a, b)))
        continue;
      auto lerp = [&](const int *q) {
        return static_cast<int>((w0 * q[0] + w1 * q[1] + w2 * q[2]) / area);
      };
      const int x = sx / n, y = sy / n;
      uint16_t out = static_cast<uint16_t>((t.r[0] >> 3) | ((t.g[0] >> 3) << 5) | ((t.b[0] >> 3) << 10));
      if (t.textured) {
        const uint16_t tex = refTexel(vram, lerp(t.u), lerp(t.v), t.tpage, t.clut);
        if (tex == 0)
          continue;
        out = tex;
        if (!t.raw) {
          const int r = t.gouraud ? lerp(t.r) : t.r[0], g = t.gouraud ? lerp(t.g) : t.g[0],
                    bl = t.gouraud ? lerp(t.b) : t.b[0];
          out = pack((((tex & 0x1F) << 3) * r) / 128, ((((tex >> 5) & 0x1F) << 3) * g) / 128,
                     ((((tex >> 10) & 0x1F) << 3) * bl) / 128, x, y);
        }
      } else if (t.gouraud) {
        out = pack(std::clamp(lerp(t.r), 0, 255), std::clamp(lerp(t.g), 0, 255),
                   std::clamp(lerp(t.b), 0, 255), x, y);
      }
      uint8_t *p = rgb.data() + (static_cast<size_t>(sy) * w + sx) * 3;
      p[0] = x5(out & 0x1F);
      p[1] = x5((out >> 5) & 0x1F);
      p[2] = x5((out >> 10) & 0x1F);
    }
  return rgb;
}

uint32_t rgb24(int r, int g, int b) { return uint32_t(r) | uint32_t(g) << 8 | uint32_t(b) << 16; }

void drawRefTri(GPU &gpu, const RefTri &t) {
  auto uv = [&](int i, uint32_t hi) { return (hi << 16) | uint32_t(t.v[i]) << 8 | uint32_t(t.u[i]); };
  const uint32_t c0 = rgb24(t.r[0], t.g[0], t.b[0]);
  if (!t.textured && !t.gouraud) {
    flatTri(gpu, c0, t.x[0], t.y[0], t.x[1], t.y[1], t.x[2], t.y[2]);
  } else if (!t.textured) {
    gouraudTri(gpu, c0, rgb24(t.r[1], t.g[1], t.b[1]), rgb24(t.r[2], t.g[2], t.b[2]), t.x[0],
               t.y[0], t.x[1], t.y[1], t.x[2], t.y[2]);
  } else if (!t.gouraud) {
    gpu.writeGP0((t.raw ? 0x25000000u : 0x24000000u) | c0);
    gpu.writeGP0(xy(t.x[0], t.y[0]));
    gpu.writeGP0(uv(0, t.clut));
    gpu.writeGP0(xy(t.x[1], t.y[1]));
    gpu.writeGP0(uv(1, t.tpage));
    gpu.writeGP0(xy(t.x[2], t.y[2]));
    gpu.writeGP0(uv(2, 0));
  } else {
    gpu.writeGP0((t.raw ? 0x35000000u : 0x34000000u) | c0);
    gpu.writeGP0(xy(t.x[0], t.y[0]));
    gpu.writeGP0(uv(0, t.clut));
    gpu.writeGP0(rgb24(t.r[1], t.g[1], t.b[1]));
    gpu.writeGP0(xy(t.x[1], t.y[1]));
    gpu.writeGP0(uv(1, t.tpage));
    gpu.writeGP0(rgb24(t.r[2], t.g[2], t.b[2]));
    gpu.writeGP0(xy(t.x[2], t.y[2]));
    gpu.writeGP0(uv(2, 0));
  }
}

// Random texels: a 15-bit page at (512,0), a 4-bit one at (640,0) with its
// CLUT at (0,480). Some texels are 0 (transparent).
void uploadRandomTextures(GPU &gpu, std::mt19937 &rng) {
  auto upload = [&](int x, int y, int w, int h, bool clut) {
    gpu.writeGP0(0xA0000000);
    gpu.writeGP0(xy(x, y));
    gpu.writeGP0(xy(w, h));
    for (int i = 0; i < w * h / 2; ++i) {
      uint32_t word = rng();
      if (!clut && rng() % 8 == 0)
        word &= 0xFFFF0000u;
      if (clut && i == 0)
        word &= 0xFFFF0000u; // CLUT entry 0: transparent
      gpu.writeGP0(word);
    }
  };
  upload(512, 0, 64, 64, false);
  upload(640, 0, 16, 64, false);
  upload(0, 480, 16, 1, true);
}

RefTri randomTri(std::mt19937 &rng) {
  RefTri t{};
  auto in = [&](int lo, int hi) { return lo + static_cast<int>(rng() % uint32_t(hi - lo + 1)); };
  const int cx = in(-20, 340), cy = in(-20, 260), span = in(2, 200);
  for (int i = 0; i < 3; ++i) {
    t.x[i] = cx + in(-span, span);
    t.y[i] = cy + in(-span, span);
    t.u[i] = in(0, 63);
    t.v[i] = in(0, 63);
    t.r[i] = in(0, 255);
    t.g[i] = in(0, 255);
    t.b[i] = in(0, 255);
  }
  const int kind = in(0, 5);
  t.textured = kind >= 2;
  t.gouraud = kind == 1 || kind >= 4;
  t.raw = t.textured && in(0, 3) == 0;
  const bool fourBit = in(0, 1) == 1;
  t.tpage = fourBit ? uint16_t(640 / 64) : uint16_t((512 / 64) | (2u << 7));
  t.clut = uint16_t((480u << 6) | 0u);
  return t;
}
} // namespace

// The stepped span rasterizer gives every sample exactly the value the
// per-sample form gave (edges, top-left rule, UV, colour, dither, CLUT).
TEST(GpuInternalResSpan, MatchesThePerSampleReference) {
  std::mt19937 rng(1234);
  size_t drawn = 0; // samples the triangles covered (the test isn't vacuous)
  for (int n : {2, 3, 4}) {
    GPU gpu;
    gpu.writeGP0(0xE1000200);
    drawArea(gpu, 0, 0, 320, 240);
    gpu.setInternalRes(n);
    uploadRandomTextures(gpu, rng);
    for (int i = 0; i < (n == 4 ? 60 : 120); ++i) {
      gpu.writeGP0(0x02000000); // black over the draw area: every block back to 1x
      gpu.writeGP0(xy(0, 0));
      gpu.writeGP0(xy(320, 240));
      const RefTri t = randomTri(rng);
      drawRefTri(gpu, t);
      std::vector<uint8_t> got;
      uint32_t w = 0, h = 0;
      ASSERT_TRUE(gpu.composeHiResDisplay(got, w, h));
      ASSERT_EQ(w, 320u * n);
      const std::vector<uint8_t> want = refPicture(t, n, gpu.getVRAM());
      ASSERT_EQ(got.size(), want.size());
      size_t bad = 0;
      for (size_t k = 0; k < got.size(); k += 3) {
        bad += got[k] != want[k] || got[k + 1] != want[k + 1] || got[k + 2] != want[k + 2];
        drawn += want[k] || want[k + 1] || want[k + 2];
      }
      ASSERT_EQ(bad, 0u) << n << "x, triangle " << i << " (" << t.x[0] << "," << t.y[0] << " "
                         << t.x[1] << "," << t.y[1] << " " << t.x[2] << "," << t.y[2]
                         << ") textured " << t.textured << " gouraud " << t.gouraud;
    }
  }
  EXPECT_GT(drawn, 1000000u);
}

// Live switching (Settings > Video): the request applies at the next GP0
// word, drawn blocks are resampled to the new scale, VRAM is untouched.
TEST_F(GpuInternalResTest, LiveSwitchKeepsDrawnBlocksAndVram) {
  gpu.setInternalRes(2);
  gouraudTri(gpu, 0xFF0000, 0x00FF00, 0x0000FF, 50, 5, 120, 80, 20, 100);
  flatRect(gpu, 0x00FFFF, 200, 150, 30, 20);
  std::vector<uint8_t> before2;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(before2, w, h));
  ASSERT_EQ(w, 640u);
  std::vector<uint16_t> vram(1024 * 512);
  std::memcpy(vram.data(), gpu.getVRAM(), vram.size() * 2);

  gpu.requestInternalRes(4);
  EXPECT_EQ(gpu.internalRes(), 2); // not applied until the game thread draws
  EXPECT_EQ(gpu.wantedInternalRes(), 4);
  gpu.writeGP0(0xE1000200); // any GP0 word
  EXPECT_EQ(gpu.internalRes(), 4);
  EXPECT_EQ(std::memcmp(vram.data(), gpu.getVRAM(), vram.size() * 2), 0);

  std::vector<uint8_t> got4;
  ASSERT_TRUE(gpu.composeHiResDisplay(got4, w, h));
  ASSERT_EQ(w, 1280u);
  ASSERT_EQ(h, 960u);
  // 2x -> 4x is a pixel doubling of what was drawn.
  size_t bad = 0;
  for (int y = 0; y < 960; ++y)
    for (int x = 0; x < 1280; ++x)
      bad += at(got4, 1280, x, y) != at(before2, 640, x / 2, y / 2);
  EXPECT_EQ(bad, 0u);

  // Down to 2x again: the same picture back.
  gpu.requestInternalRes(2);
  gpu.writeGP0(0xE1000200);
  std::vector<uint8_t> back2;
  ASSERT_TRUE(gpu.composeHiResDisplay(back2, w, h));
  EXPECT_EQ(w, 640u);
  EXPECT_EQ(back2, before2);

  // To 1x: no shadow. Up again: blocks show their VRAM word.
  gpu.requestInternalRes(1);
  gpu.writeGP0(0xE1000200);
  EXPECT_EQ(gpu.internalRes(), 1);
  EXPECT_FALSE(gpu.composeHiResDisplay(back2, w, h));
  gpu.requestInternalRes(3);
  gpu.writeGP0(0xE1000200);
  ASSERT_TRUE(gpu.composeHiResDisplay(back2, w, h));
  EXPECT_EQ(w, 960u);
  EXPECT_EQ(at(back2, 960, 3 * 70 + 1, 3 * 50 + 2), rgbOf(gpu.getVRAM()[50 * 1024 + 70].raw));
}

// Drawing after a switch is drawn at the new scale.
TEST_F(GpuInternalResTest, LiveSwitchThenDraw) {
  gpu.requestInternalRes(3);
  flatTri(gpu, 0x0000C0, 3, 3, 90, 20, 30, 70); // the first word applies the switch
  EXPECT_EQ(gpu.internalRes(), 3);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  EXPECT_EQ(w, 960u);
  EXPECT_EQ(h, 720u);
}

// Snapshots overlapping each other (the VBlank thread's and loadState's, on
// the game thread) while switches apply: the switch waits for both.
TEST_F(GpuInternalResTest, SwitchWhileSnapshotsOverlap) {
  gpu.setInternalRes(4);
  gouraudTri(gpu, 0xFF0000, 0x00FF00, 0x0000FF, 50, 5, 120, 80, 20, 100);
  std::atomic<bool> stop{false};
  auto snapper = [&] {
    while (!stop.load())
      gpu.snapshotDisplayBuffer();
  };
  std::thread a(snapper), b(snapper);
  for (int i = 0; i < 300; ++i) {
    gpu.requestInternalRes(1 + i % 4);
    gpu.writeGP0(0xE1000200);
    gpu.snapshotDisplayBuffer(); // the game thread's own, as loadState does
    gouraudTri(gpu, 0xFF0000, 0x00FF00, 0x0000FF, 50, 5, 120, 80, 20, 100);
  }
  stop = true;
  a.join();
  b.join();
  gpu.requestInternalRes(3);
  gpu.writeGP0(0xE1000200);
  EXPECT_EQ(gpu.internalRes(), 3);
}

// Supersampling (the Downsample setting): the N x picture box-averaged back
// to the logical size.
TEST(Downsample, BoxAverageKeepsFlatBlocksAndAveragesEdges) {
  for (uint32_t n = 2; n <= 4; ++n) {
    const uint32_t lw = 5, lh = 3, w = lw * n, h = lh * n;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    // Logical pixel (x, y) is a flat block of its own colour, except pixel
    // (1, 1), whose block is half white / half black (a polygon edge).
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
        const uint32_t lx = x / n, ly = y / n;
        p[0] = static_cast<uint8_t>(lx * 40);
        p[1] = static_cast<uint8_t>(ly * 70);
        p[2] = static_cast<uint8_t>(200);
        if (lx == 1 && ly == 1) {
          const uint8_t c = (x % n) < n / 2 ? 255 : 0;
          p[0] = p[1] = p[2] = c;
        }
      }
    downsampleRgb(rgb, w, h, n);
    ASSERT_EQ(rgb.size(), static_cast<size_t>(lw) * lh * 3) << n;
    for (uint32_t ly = 0; ly < lh; ++ly)
      for (uint32_t lx = 0; lx < lw; ++lx) {
        const uint8_t *p = &rgb[(static_cast<size_t>(ly) * lw + lx) * 3];
        if (lx == 1 && ly == 1) {
          // Half the block lit: the rounded mean, ~128 (n=3: 1/3 lit, 85).
          const int lit = static_cast<int>(n / 2);
          const int want = (255 * lit * static_cast<int>(n) + static_cast<int>(n * n / 2)) /
                           static_cast<int>(n * n);
          EXPECT_EQ(p[0], want) << n;
          EXPECT_EQ(p[1], want) << n;
          EXPECT_EQ(p[2], want) << n;
        } else {
          EXPECT_EQ(p[0], lx * 40) << n;
          EXPECT_EQ(p[1], ly * 70) << n;
          EXPECT_EQ(p[2], 200) << n;
        }
      }
  }
}

TEST(Downsample, OneOrMismatchedSizeIsANoOp) {
  std::vector<uint8_t> rgb(6 * 4 * 3, 7);
  const auto before = rgb;
  downsampleRgb(rgb, 6, 4, 1);
  EXPECT_EQ(rgb, before);
  downsampleRgb(rgb, 6, 4, 4); // 6 is not a multiple of 4
  EXPECT_EQ(rgb, before);
}

TEST(Renderer, SettingsFileKeyDefaultsToTheGpu) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_TRUE(s.gpuRenderer.load());
  EXPECT_EQ(applyDisplayToml("[display]\nrenderer = \"cpu\"\n", s, errors), 1);
  EXPECT_FALSE(s.gpuRenderer.load());
  EXPECT_EQ(applyDisplayToml("[display]\nrenderer = \"gpu\"\n", s, errors), 1);
  EXPECT_TRUE(s.gpuRenderer.load());
  EXPECT_EQ(applyDisplayToml("[display]\nrenderer = true\n", s, errors), 0);
  EXPECT_EQ(errors.size(), 1u);
}

TEST(Downsample, SettingsFileKey) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_FALSE(s.downsample.load());
  EXPECT_EQ(applyDisplayToml("[display]\ndownsample = true\n", s, errors), 1);
  EXPECT_TRUE(s.downsample.load());
  EXPECT_EQ(applyDisplayToml("[display]\ndownsample = \"off\"\n", s, errors), 1);
  EXPECT_FALSE(s.downsample.load());
  EXPECT_EQ(applyDisplayToml("[display]\ndownsample = 2\n", s, errors), 0);
  EXPECT_EQ(errors.size(), 1u);
}
