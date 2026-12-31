// The colour options (gpu.h, DitherMode / setTrueColor): the default output
// stays the hardware-accurate one, bit for bit; dither "off" is the plain
// truncation; true colour keeps 8 bits per channel for shading and blending
// and shows it, while VRAM keeps real 15-bit words.
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/vram_dump.h"
#include "test_env.h"
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <set>
#include <vector>

using namespace ps1::gpu;

namespace {

// A deterministic stream of every drawing command with random parameters:
// polygons (flat/Gouraud, textured/raw, semi-transparent), lines and
// poly-lines, rectangles, fills, copies, uploads, and the E1-E6 state
// (blend mode, dither bit, texture window, draw area/offset, mask bits),
// over VRAM filled with random words (textures and CLUTs).
struct Lcg {
  uint32_t s;
  uint32_t next() {
    s = s * 1664525u + 1013904223u;
    return s >> 8;
  }
  int range(int lo, int hi) { return lo + static_cast<int>(next() % static_cast<uint32_t>(hi - lo + 1)); }
};

uint32_t xy(int x, int y) {
  return (static_cast<uint32_t>(y) & 0xFFFF) << 16 | (static_cast<uint32_t>(x) & 0xFFFF);
}

void fuzzDraw(GPU &gpu, uint32_t seed, int commands) {
  Lcg r{seed};
  // Random VRAM: textures, CLUTs and backgrounds.
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(0);
  gpu.writeGP0(xy(1024, 512));
  for (int i = 0; i < 1024 * 512 / 2; ++i)
    gpu.writeGP0(r.next() << 8 ^ r.next());
  gpu.writeGP0(0xE3000000);
  gpu.writeGP0(0xE4000000 | (511 << 10) | 1023);
  for (int n = 0; n < commands; ++n) {
    const int kind = r.range(0, 99);
    const int cx = r.range(0, 1023), cy = r.range(0, 511);
    const int span = r.range(0, 9) == 0 ? 160 : 24;
    auto vtx = [&] { return xy(cx + r.range(-span, span), cy + r.range(-span, span)); };
    auto colour = [&] { return r.next() & 0xFFFFFF; };
    if (kind < 8) { // E1: texpage, blend mode, dither bit
      gpu.writeGP0(0xE1000000 | (r.next() & 0x7FF));
    } else if (kind < 10) { // E2 texture window (often none)
      gpu.writeGP0(0xE2000000 | (r.range(0, 2) ? 0 : (r.next() & 0xFFFFF)));
    } else if (kind < 12) { // E3/E4 draw area, E5 offset
      const int x1 = r.range(0, 900), y1 = r.range(0, 400);
      gpu.writeGP0(0xE3000000 | (y1 << 10) | x1);
      gpu.writeGP0(0xE4000000 | (std::min(511, y1 + r.range(16, 300)) << 10) |
                   std::min(1023, x1 + r.range(16, 600)));
      gpu.writeGP0(0xE5000000 | ((r.range(-64, 64) & 0x7FF) << 11) | (r.range(-64, 64) & 0x7FF));
    } else if (kind < 14) { // E6 mask bits
      gpu.writeGP0(0xE6000000 | (r.next() & 3));
    } else if (kind < 60) { // polygons
      const uint32_t op = 0x20 | (r.next() & 0x1F);
      const bool gouraud = op & 0x10, quad = op & 0x08, tex = op & 0x04;
      const int nv = quad ? 4 : 3;
      gpu.writeGP0(op << 24 | colour());
      for (int i = 0; i < nv; ++i) {
        if (gouraud && i > 0)
          gpu.writeGP0(colour());
        gpu.writeGP0(vtx());
        if (tex)
          gpu.writeGP0((r.next() & 0xFFFF) | (i == 0 ? (r.next() & 0xFFFF) << 16
                                                     : i == 1 ? (r.next() & 0x09FF) << 16 : 0));
      }
    } else if (kind < 70) { // lines and poly-lines
      const uint32_t op = 0x40 | (r.next() & 0x1A);
      const bool gouraud = op & 0x10, poly = op & 0x08;
      const int nv = poly ? r.range(2, 5) : 2;
      gpu.writeGP0(op << 24 | colour());
      for (int i = 0; i < nv; ++i) {
        if (gouraud && i > 0)
          gpu.writeGP0(colour());
        gpu.writeGP0(vtx());
      }
      if (poly)
        gpu.writeGP0(0x55555555);
    } else if (kind < 88) { // rectangles
      const uint32_t op = 0x60 | (r.next() & 0x1F);
      const bool tex = op & 0x04;
      gpu.writeGP0(op << 24 | colour());
      gpu.writeGP0(vtx());
      if (tex)
        gpu.writeGP0(r.next());
      if (((op >> 3) & 3) == 0)
        gpu.writeGP0(xy(r.range(0, 64), r.range(0, 64)));
    } else if (kind < 92) { // fill
      gpu.writeGP0(0x02000000 | colour());
      gpu.writeGP0(xy(cx & 0x3F0, cy));
      gpu.writeGP0(xy(r.range(0, 96), r.range(0, 96)));
    } else if (kind < 97) { // VRAM-to-VRAM copy
      gpu.writeGP0(0x80000000);
      gpu.writeGP0(xy(r.range(0, 1023), r.range(0, 511)));
      gpu.writeGP0(xy(cx, cy));
      gpu.writeGP0(xy(r.range(1, 64), r.range(1, 64)));
    } else { // a small upload
      const int w = r.range(1, 16), h = r.range(1, 16);
      gpu.writeGP0(0xA0000000);
      gpu.writeGP0(xy(cx, cy));
      gpu.writeGP0(xy(w, h));
      for (int i = 0; i < (w * h + 1) / 2; ++i)
        gpu.writeGP0(r.next() << 8 ^ r.next());
    }
  }
}

uint64_t vramHash(const GPU &gpu) {
  uint64_t h = 1469598103934665603ull; // FNV-1a
  const Color16 *v = gpu.getVRAM();
  for (uint32_t i = 0; i < GPU::VRAM_WIDTH * GPU::VRAM_HEIGHT; ++i) {
    h = (h ^ (v[i].raw & 0xFF)) * 1099511628211ull;
    h = (h ^ (v[i].raw >> 8)) * 1099511628211ull;
  }
  return h;
}

} // namespace

// VRAM after fuzzDraw(seed 1, 20000 commands): the default, and with dither
// off. Pinned when the colour options were added (equal then to the old
// rasteriser of 2682ed3, and to its F2 "dedither" switch), then once on
// purpose: flat-textured polygons now modulate with the full 8-bit colour
// instead of cutting it to 5 bits first (before: 0x5ba402aa6964c23d and
// 0x91189602df4f5253). With those polygons' colours rounded down to
// multiples of 8, the stream still gives the old 0x5ba402aa6964c23d: that
// fix is the only change. Re-pinned again when polygon vertices became
// 11-bit signed (psx-spx): fuzzDraw's x up to 1183 now wraps negative
// (before: 0x220580a3eae26d04 and 0xba22f35aaf63882e). And once more when
// Gouraud polygons took the console's rounding (before: 0x476d8572b79985c3
// and 0xbb89025ad0b0db2a), then lines the console's walk and dithering
// (before: 0x61ae4d3a585ea29c and 0x65b26a4ae5bd4e5e), then texture coordinates
// its rounding (before: 0x8ccb7e05bf2d9a2a and 0x9e4eaf20c2aff3f4).
constexpr uint64_t kDefaultHash = 0xf92bd218c481cd95ull;
constexpr uint64_t kUnditheredHash = 0x6ccf27fe01cc159dull;

TEST(GpuTrueColour, DefaultOutputIsUnchanged) {
  GPU gpu;
  fuzzDraw(gpu, 1, 20000);
  EXPECT_EQ(vramHash(gpu), kDefaultHash);
}

TEST(GpuTrueColour, DitherOnIsTheDefaultIn15BitColour) {
  GPU gpu;
  gpu.setDither(DitherMode::On);
  fuzzDraw(gpu, 1, 20000);
  EXPECT_EQ(vramHash(gpu), kDefaultHash);
}

TEST(GpuTrueColour, SwitchingTrueColourOffRestoresTheDefault) {
  GPU gpu;
  gpu.setTrueColor(true);
  fuzzDraw(gpu, 7, 300);
  gpu.setTrueColor(false);
  gpu.reset();
  fuzzDraw(gpu, 1, 20000);
  EXPECT_EQ(vramHash(gpu), kDefaultHash);
}

TEST(GpuTrueColour, DitherOffIsThePlainTruncation) {
  GPU gpu;
  gpu.setDither(DitherMode::Off);
  fuzzDraw(gpu, 1, 20000);
  EXPECT_EQ(vramHash(gpu), kUnditheredHash);
}

namespace {

constexpr int kRampW = 256;

// A Gouraud quad over x 0..255, y 0..31: grey `left` at x 0 to `right` at
// x 256, dithered if the game's E1 bit is set.
void drawRamp(GPU &gpu, int left, int right, int y = 0) {
  auto grey = [](int v) { return static_cast<uint32_t>(v * 0x010101); };
  gpu.writeGP0(0x38000000 | grey(left));
  gpu.writeGP0(xy(0, y));
  gpu.writeGP0(grey(right));
  gpu.writeGP0(xy(kRampW, y));
  gpu.writeGP0(grey(left));
  gpu.writeGP0(xy(0, y + 32));
  gpu.writeGP0(grey(right));
  gpu.writeGP0(xy(kRampW, y + 32));
}

// The red channel of row `y`, x 0..255, of what the window would show.
std::vector<int> shownRow(GPU &gpu, int y) {
  gpu.snapshotDisplayBuffer();
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  composeDisplaySnapshot(gpu, vram, ds, rgb, w, h);
  std::vector<int> row;
  for (int x = 0; x < kRampW; ++x)
    row.push_back(rgb[(static_cast<size_t>(y) * w + x) * 3]);
  return row;
}

int distinct(const std::vector<int> &row) { return static_cast<int>(std::set<int>(row.begin(), row.end()).size()); }

int maxStep(const std::vector<int> &row) {
  int m = 0;
  for (size_t i = 1; i < row.size(); ++i)
    m = std::max(m, std::abs(row[i] - row[i - 1]));
  return m;
}

bool rising(const std::vector<int> &row) {
  for (size_t i = 1; i < row.size(); ++i)
    if (row[i] < row[i - 1])
      return false;
  return true;
}

} // namespace

TEST(GpuTrueColour, DitherOffShadesWithTheCutTo15Bits) {
  GPU gpu;
  gpu.setDither(DitherMode::Off);
  gpu.writeGP0(0xE1000200); // the game asks for dithering
  drawRamp(gpu, 0, 64);
  // 0..64 over 256 pixels, rounded to the nearest level as the console does:
  // level v >> 3 for every pixel, no pattern.
  for (int x = 0; x < kRampW; ++x)
    EXPECT_EQ(gpu.getVRAM()[4 * GPU::VRAM_WIDTH + x].raw, (((x + 2) / 4) >> 3) * 0x421) << x;
}

TEST(GpuTrueColour, GouraudRampIsSmooth) {
  GPU accurate;
  accurate.setDither(DitherMode::Off);
  drawRamp(accurate, 0, 64);
  const auto banded = shownRow(accurate, 4);
  EXPECT_EQ(distinct(banded), 9) << "15-bit colour: eight bands and the last pixels";
  EXPECT_GE(maxStep(banded), 8);

  GPU smooth;
  smooth.setTrueColor(true);
  smooth.writeGP0(0xE1000200); // dithered by the game; off in true colour (auto)
  drawRamp(smooth, 0, 64);
  const auto row = shownRow(smooth, 4);
  EXPECT_EQ(distinct(row), 65) << "every 8-bit level shows";
  EXPECT_LE(maxStep(row), 2);
  EXPECT_TRUE(rising(row));
  EXPECT_EQ(row.front(), 0);
  EXPECT_EQ(row.back(), 66) << "64 on the display's scale";
  // VRAM keeps the 15-bit words: the same as 15-bit colour without dither.
  for (int x = 0; x < kRampW; ++x)
    EXPECT_EQ(smooth.getVRAM()[4 * GPU::VRAM_WIDTH + x].raw,
              accurate.getVRAM()[4 * GPU::VRAM_WIDTH + x].raw)
        << x;
}

TEST(GpuTrueColour, SubtractiveBlendIsSmooth) {
  // A ramp 64..192, then a flat grey 16 subtracted twice (B - F, mode 2).
  auto draw = [](GPU &gpu) {
    drawRamp(gpu, 64, 192);
    gpu.writeGP0(0xE1000040); // semi-transparency mode 2
    for (int i = 0; i < 2; ++i) {
      gpu.writeGP0(0x62101010); // semi-transparent rectangle, grey 16
      gpu.writeGP0(xy(0, 0));
      gpu.writeGP0(xy(kRampW, 32));
    }
  };
  GPU accurate;
  draw(accurate);
  const auto banded = shownRow(accurate, 4);
  EXPECT_LE(distinct(banded), 17);
  GPU smooth;
  smooth.setTrueColor(true);
  draw(smooth);
  const auto row = shownRow(smooth, 4);
  EXPECT_GE(distinct(row), 120);
  EXPECT_LE(maxStep(row), 2);
  EXPECT_TRUE(rising(row));
  EXPECT_EQ(row.front(), 33) << "64 - 32 on the display's scale";
}

TEST(GpuTrueColour, SwitchingOnShowsTheSamePictureUntilDrawn) {
  GPU gpu;
  gpu.writeGP0(0xE1000200);
  drawRamp(gpu, 0, 200);
  const auto before = shownRow(gpu, 4);
  gpu.setTrueColor(true);
  gpu.writeGP0(0); // the game thread picks the switch up at its next GP0 word
  EXPECT_EQ(shownRow(gpu, 4), before);
  gpu.setTrueColor(false);
  gpu.writeGP0(0);
  EXPECT_EQ(shownRow(gpu, 4), before);
}

TEST(GpuTrueColour, UploadsAndFillsReplaceTheTrueColour) {
  GPU gpu;
  gpu.setTrueColor(true);
  drawRamp(gpu, 0, 64);
  gpu.writeGP0(0xA0000000); // two red pixels at (100,4)
  gpu.writeGP0(xy(100, 4));
  gpu.writeGP0(xy(2, 1));
  gpu.writeGP0(0x001F001F);
  gpu.writeGP0(0x02000080); // fill (16,4) 16x1 with red 0x80
  gpu.writeGP0(xy(16, 4));
  gpu.writeGP0(xy(16, 1));
  const auto row = shownRow(gpu, 4);
  EXPECT_EQ(row[100], 255);
  EXPECT_EQ(row[101], 255);
  EXPECT_EQ(row[20], 132) << "the fill colour (0x80 on the display's scale)";
  EXPECT_EQ(row[99], shownRow(gpu, 5)[99]) << "neighbours keep their colour";
}

// An upload or host write of the very word drawn there still replaces the
// 8-bit colour (the tag alone can't tell).
TEST(GpuTrueColour, RewritingTheSameWordDropsTheTrueColour) {
  GPU gpu;
  gpu.setTrueColor(true);
  drawRamp(gpu, 0, 64);
  const uint16_t w = gpu.getVRAM()[4 * GPU::VRAM_WIDTH + 13].raw; // 13/4 = 3: level 0
  const uint16_t w2 = gpu.getVRAM()[4 * GPU::VRAM_WIDTH + 29].raw; // 7: level 0
  ASSERT_EQ(w, w2);
  EXPECT_NE(shownRow(gpu, 4)[13], shownRow(gpu, 4)[29]) << "two shades of one 15-bit word";
  gpu.writeGP0(0xA0000000); // re-upload x 12..13 with their own words
  gpu.writeGP0(xy(12, 4));
  gpu.writeGP0(xy(2, 1));
  gpu.writeGP0(static_cast<uint32_t>(w) << 16 | w);
  const uint16_t words[1] = {w2};
  gpu.writeVramWords(29, 4, 1, 1, words);
  const auto row = shownRow(gpu, 4);
  EXPECT_EQ(row[13], 0) << "the upload's colour (level 0)";
  EXPECT_EQ(row[29], 0) << "the host write's colour";
  EXPECT_EQ(row[30], shownRow(gpu, 5)[30]) << "the rest keep theirs";
  std::vector<uint8_t> vram(GPU::VRAM_WIDTH * GPU::VRAM_HEIGHT * 2);
  std::memcpy(vram.data(), gpu.getVRAM(), vram.size());
  gpu.loadVram(vram.data());
  EXPECT_EQ(distinct(shownRow(gpu, 4)), 9) << "a whole-VRAM load leaves 15-bit colours";
}

TEST(GpuTrueColour, LiveDisplayDumpShowsTheTrueColour) {
  GPU gpu;
  gpu.setTrueColor(true);
  drawRamp(gpu, 0, 64);
  std::vector<uint8_t> live;
  ASSERT_TRUE(gpu.composeTrueColorDisplay(live));
  gpu.snapshotDisplayBuffer();
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> snap;
  gpu.copyDisplaySnapshot(vram, ds, snap);
  EXPECT_EQ(live, snap);
  GPU plain;
  EXPECT_FALSE(plain.composeTrueColorDisplay(live));
}

TEST(GpuTrueColour, RecordingsStartWithTheMagic) {
  const std::string path = ::testing::TempDir() + "gpu_record_test.gpurec";
  setenv("PS1_GPU_RECORD", path.c_str(), 1);
  {
    GPU gpu;
    gpu.writeGP0(0xE1000000);
  }
  unsetenv("PS1_GPU_RECORD");
  std::FILE *f = std::fopen(path.c_str(), "rb");
  ASSERT_NE(f, nullptr);
  char head[16] = {};
  const size_t n = std::fread(head, 1, sizeof(head), f);
  std::fclose(f);
  std::remove(path.c_str());
  ASSERT_EQ(n, sizeof(kGpuRecordMagic) - 1 + 5);
  EXPECT_EQ(std::string(head, sizeof(kGpuRecordMagic) - 1), kGpuRecordMagic);
  EXPECT_EQ(head[sizeof(kGpuRecordMagic) - 1], 'P');
}

TEST(GpuTrueColour, CopiesKeepTheTrueColour) {
  GPU gpu;
  gpu.setTrueColor(true);
  drawRamp(gpu, 0, 64);
  gpu.writeGP0(0x80000000); // copy row 4 to row 100
  gpu.writeGP0(xy(0, 4));
  gpu.writeGP0(xy(0, 100));
  gpu.writeGP0(xy(kRampW, 1));
  EXPECT_EQ(shownRow(gpu, 100), shownRow(gpu, 4));
  EXPECT_EQ(distinct(shownRow(gpu, 100)), 65);
}

TEST(GpuTrueColour, TwentyFourBitDisplayIsUntouched) {
  GPU gpu;
  gpu.setTrueColor(true);
  drawRamp(gpu, 0, 64);
  gpu.writeGP1(0x08000011); // 320 wide, 24-bit colour (MDEC movies)
  gpu.snapshotDisplayBuffer();
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> tc, rgb, ref;
  gpu.copyDisplaySnapshot(vram, ds, tc);
  EXPECT_TRUE(tc.empty());
  uint32_t w = 0, h = 0, rw = 0, rh = 0;
  composeDisplaySnapshot(gpu, vram, ds, rgb, w, h);
  composeDisplay(ds, vram.data(), ref, rw, rh);
  EXPECT_EQ(rgb, ref);
}

TEST(GpuTrueColour, MaskBitsStillApply) {
  GPU gpu;
  gpu.setTrueColor(true);
  gpu.writeGP0(0xE6000001); // set bit 15 on everything drawn
  drawRamp(gpu, 0, 64);
  EXPECT_TRUE(gpu.getVRAM()[4 * GPU::VRAM_WIDTH + 10].raw & 0x8000);
  gpu.writeGP0(0xE6000002); // don't draw over bit-15 pixels
  drawRamp(gpu, 200, 200);
  EXPECT_EQ(distinct(shownRow(gpu, 4)), 65) << "the ramp is still there";
}
