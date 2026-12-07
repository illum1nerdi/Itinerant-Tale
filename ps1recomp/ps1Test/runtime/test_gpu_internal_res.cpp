// Internal resolution, increment 1 (docs/notes/hardware-renderer.md):
// polygons are also drawn at N x into a shadow buffer for display, while
// VRAM stays the 1x source of truth.
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/gpu/vram_dump.h"
#include <gtest/gtest.h>

#include <array>
#include <cstring>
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
// 1x pixel at the top-left sample: the lattice samples are exactly the 1x
// rasterizer's.
TEST_F(GpuInternalResTest, LatticeSamplesMatchOneX) {
  gpu.setInternalRes(2);
  gouraudTri(gpu, 0xFF0000, 0x00FF00, 0x0000FF, 50, 5, 120, 80, 20, 100);
  texturedScene(gpu);
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
  ASSERT_EQ(w, 640u);
  ASSERT_EQ(h, 480u);
  for (int y = 0; y < 120; ++y)
    for (int x = 0; x < 130; ++x)
      ASSERT_EQ(at(rgb, w, 2 * x, 2 * y), rgbOf(gpu.getVRAM()[y * 1024 + x].raw & 0x7FFF))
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
