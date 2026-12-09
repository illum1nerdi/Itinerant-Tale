// Geometry precision (ROADMAP "Geometry precision"; GPU::setPreciseGeometry):
// the GTE keeps each projected vertex's sub-pixel position and depth under
// its SXY word (gtetag::Precise), and in Clean mode the display-only passes
// draw polygons whose every vertex has them with sub-pixel edges and
// perspective-correct UV. VRAM is the same in both modes.
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/gpu/widescreen.h"
#include "runtime/gte.h"
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

using namespace ps1::gpu;

namespace {
uint32_t xy(int x, int y) { return (static_cast<uint32_t>(y) << 16) | (x & 0xFFFF); }

void drawArea(GPU &gpu, int x, int y, int w, int h) {
  gpu.writeGP0(0xE3000000 | (y << 10) | x);
  gpu.writeGP0(0xE4000000 | ((y + h - 1) << 10) | (x + w - 1));
  gpu.writeGP0(0xE5000000);
}

// A vertex as the GTE would leave it: whole pixel (x, y), fractions in
// 1/65536 pixel and depth z.
void project(int x, int y, uint16_t fx, uint16_t fy, uint16_t z) {
  gtetag::Precise p;
  p.fx = p.fox = fx;
  p.fy = fy;
  p.z = z;
  gtetag::record(xy(x, y), x, &p);
}

void flatQuad(GPU &gpu, uint32_t colour, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3) {
  gpu.writeGP0(0x28000000u | colour);
  gpu.writeGP0(v0);
  gpu.writeGP0(v1);
  gpu.writeGP0(v2);
  gpu.writeGP0(v3);
}

// A 15-bit texture page at (512,0): texel (u, v) is the word u (as colour),
// so a sample's colour tells the u it was mapped from.
void uRamp(GPU &gpu) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(xy(512, 0));
  gpu.writeGP0(xy(64, 64));
  for (int v = 0; v < 64; ++v)
    for (int u = 0; u < 64; u += 2)
      gpu.writeGP0(static_cast<uint32_t>(u + 1) | (static_cast<uint32_t>(u + 2) << 16));
}

// A raw-textured triangle over the ramp (texel u shows as u + 1: 0 is clear).
void rampTri(GPU &gpu, uint32_t v0, int u0, uint32_t v1, int u1, uint32_t v2, int u2) {
  const uint32_t tpage = (512 / 64) | (2u << 7); // 15-bit
  gpu.writeGP0(0x25808080);
  gpu.writeGP0(v0);
  gpu.writeGP0(static_cast<uint32_t>(u0));
  gpu.writeGP0(v1);
  gpu.writeGP0(tpage << 16 | static_cast<uint32_t>(u1));
  gpu.writeGP0(v2);
  gpu.writeGP0(static_cast<uint32_t>(u2));
}

uint16_t word(const std::vector<uint8_t> &rgb, uint32_t w, int x, int y) {
  const uint8_t *p = rgb.data() + (static_cast<size_t>(y) * w + x) * 3;
  return static_cast<uint16_t>((p[0] >> 3) | ((p[1] >> 3) << 5) | ((p[2] >> 3) << 10));
}
} // namespace

class GpuPgxpTest : public ::testing::Test {
protected:
  GPU gpu;
  void SetUp() override {
    gtetag::clear();
    gpu.reset();
    gpu.setInternalRes(3); // turns the GTE tags on
    gpu.setPreciseGeometry(true);
    drawArea(gpu, 0, 0, 320, 240);
  }
  void TearDown() override {
    gtetag::setOn(false);
    gtetag::clear();
  }
  std::vector<uint8_t> picture() {
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    EXPECT_TRUE(gpu.composeHiResDisplay(rgb, w, h));
    EXPECT_EQ(w, 960u);
    return rgb;
  }
};

// Resets the global tags whatever a test's ASSERTs do.
class GteTagsPrecise : public ::testing::Test {
protected:
  void SetUp() override {
    gtetag::clear();
    gtetag::setOn(true);
  }
  void TearDown() override {
    gtetag::setOn(false);
    gtetag::clear();
  }
};

TEST_F(GteTagsPrecise, KeptWithTheWord) {
  int32_t ox = 0;
  gtetag::Precise p;
  project(10, 20, 0x8000, 0x4000, 300);
  ASSERT_TRUE(gtetag::lookupPrecise(xy(10, 20), ox, p));
  EXPECT_EQ(p.fx, 0x8000);
  EXPECT_EQ(p.fy, 0x4000);
  EXPECT_EQ(p.z, 300);
  gtetag::record(xy(11, 20), 11); // no sub-pixel data: still a 3D tag
  EXPECT_TRUE(gtetag::lookup(xy(11, 20), ox));
  EXPECT_FALSE(gtetag::lookupPrecise(xy(11, 20), ox, p));
}

// Two different points on one whole pixel in the same VBlank are ambiguous
// (no sub-pixel data: whole-pixel fallback); the same point again is not,
// and a later VBlank's projection replaces them.
TEST_F(GteTagsPrecise, CollisionsInOneVBlankAreAmbiguous) {
  int32_t ox = 0;
  gtetag::Precise p;
  project(30, 40, 0x1000, 0x1000, 4000);
  project(30, 40, 0x1000, 0x1000, 4000);
  EXPECT_TRUE(gtetag::lookupPrecise(xy(30, 40), ox, p));
  project(30, 40, 0xF000, 0x8000, 3900); // the same surface: latest wins
  ASSERT_TRUE(gtetag::lookupPrecise(xy(30, 40), ox, p));
  EXPECT_EQ(p.fx, 0xF000);
  project(30, 40, 0xF000, 0x8000, 200); // a near point: ambiguous
  EXPECT_FALSE(gtetag::lookupPrecise(xy(30, 40), ox, p));
  EXPECT_TRUE(gtetag::lookup(xy(30, 40), ox)); // still a 3D tag
  project(30, 40, 0x1000, 0x1000, 4000);
  EXPECT_FALSE(gtetag::lookupPrecise(xy(30, 40), ox, p));
  gtetag::tick();
  project(30, 40, 0x2000, 0x1000, 900);
  ASSERT_TRUE(gtetag::lookupPrecise(xy(30, 40), ox, p));
  EXPECT_EQ(p.z, 900);
}

// RTPS keeps the fraction its SXY word drops: whole part + fraction is the
// GTE's own 16.16 screen position.
TEST_F(GteTagsPrecise, RtpsRecordsTheFraction) {
  ps1::CPUContext ctx{};
  ctx.cop2c[0] = 0x1000;                  // R11 = 1.0
  ctx.cop2c[2] = 0x1000;                  // R22
  ctx.cop2c[4] = 0x1000;                  // R33
  ctx.cop2c[24] = 160 << 16;              // OFX
  ctx.cop2c[25] = 120 << 16;              // OFY
  ctx.cop2c[26] = 200;                    // H
  ctx.cop2d[0] = (7u << 16) | 13u;        // VXY0 = (13, 7)
  ctx.cop2d[1] = 300;                     // VZ0
  ps1::GTE::RTPS(&ctx, true, false);
  const uint32_t sxy = ctx.cop2d[14];
  int32_t ox = 0;
  gtetag::Precise p;
  ASSERT_TRUE(gtetag::lookupPrecise(sxy, ox, p));
  const double sx = static_cast<int16_t>(sxy & 0xFFFF) + p.fx / 65536.0;
  const double sy = static_cast<int16_t>(sxy >> 16) + p.fy / 65536.0;
  EXPECT_NEAR(sx, 160 + 13.0 * 200 / 300, 0.01);
  EXPECT_NEAR(sy, 120 + 7.0 * 200 / 300, 0.01);
  EXPECT_EQ(p.z, 300);
}

// Clean or Original, VRAM gets exactly the game's own commands.
TEST_F(GpuPgxpTest, VramIsIdenticalInBothModes) {
  GPU orig;
  orig.reset();
  orig.setInternalRes(3);
  orig.setPreciseGeometry(false);
  drawArea(orig, 0, 0, 320, 240);
  project(10, 10, 0xC000, 0x2000, 100);
  project(90, 12, 0x1000, 0xF000, 400);
  project(12, 80, 0x8000, 0x8000, 150);
  project(95, 85, 0x4000, 0x4000, 600);
  for (GPU *g : {&orig, &gpu}) {
    uRamp(*g);
    flatQuad(*g, 0x00F800, xy(10, 10), xy(90, 12), xy(12, 80), xy(95, 85));
    rampTri(*g, xy(10, 10), 0, xy(90, 12), 60, xy(12, 80), 0);
  }
  EXPECT_TRUE(gpu.lastPrimitiveWasPrecise());
  EXPECT_FALSE(orig.lastPrimitiveWasPrecise());
  EXPECT_EQ(std::memcmp(orig.getVRAM(), gpu.getVRAM(), 1024 * 512 * 2), 0);
}

// The edge sits at its sub-pixel position: a vertical edge at x = 20.75
// (drawn half a pixel up-left: 20.25) covers the first sample of pixel 20
// at 3x, where Original's edge at x = 20 covers all three; one at x = 20.0
// (19.5) reaches into pixel 19.
TEST_F(GpuPgxpTest, EdgesAtSubPixelPositions) {
  project(20, 10, 0xC000, 0, 100);
  project(60, 10, 0, 0, 100);
  project(20, 50, 0xC000, 0, 100);
  project(60, 50, 0, 0, 100);
  flatQuad(gpu, 0x00F800, xy(20, 10), xy(60, 10), xy(20, 50), xy(60, 50));
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  auto rgb = picture();
  const int y = 30 * 3;
  EXPECT_NE(word(rgb, 960, 60, y), 0x03E0); // sample 20.0: outside (20.25)
  EXPECT_EQ(word(rgb, 960, 61, y), 0x03E0); // 20.33: inside
  EXPECT_EQ(word(rgb, 960, 62, y), 0x03E0);
}

// A polygon with a vertex the GTE projected without sub-pixel data (an
// ambiguous or saturated word) keeps that vertex on its whole pixel and the
// others sub-pixel, so every polygon puts a vertex word at the same place.
// One that isn't a GTE output at all is drawn whole-pixel, as Original.
TEST_F(GpuPgxpTest, VertexWithoutDataStaysOnItsWholePixel) {
  project(20, 10, 0xC000, 0, 100);
  project(20, 50, 0xC000, 0, 100);
  gtetag::record(xy(60, 10), 60); // no sub-pixel data
  gtetag::record(xy(60, 50), 60);
  flatQuad(gpu, 0x00F800, xy(20, 10), xy(60, 10), xy(20, 50), xy(60, 50));
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  auto rgb = picture();
  const int y = 30 * 3;
  EXPECT_NE(word(rgb, 960, 60, y), 0x03E0); // the left edge at 20.25
  EXPECT_EQ(word(rgb, 960, 61, y), 0x03E0);
  EXPECT_EQ(word(rgb, 960, 179, y), 0x03E0); // the right edge whole: 60.0
  EXPECT_NE(word(rgb, 960, 180, y), 0x03E0);

  GPU orig;
  orig.reset();
  orig.setInternalRes(3);
  drawArea(orig, 0, 0, 320, 240);
  drawArea(gpu, 0, 0, 320, 240);
  for (GPU *g : {&orig, &gpu})
    flatQuad(*g, 0x001F, xy(120, 10), xy(160, 10), xy(120, 50), xy(160, 51)); // not GTE output
  EXPECT_FALSE(gpu.lastPrimitiveWasPrecise());
  std::vector<uint8_t> a, b;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(orig.composeHiResDisplay(a, w, h));
  ASSERT_TRUE(gpu.composeHiResDisplay(b, w, h));
  for (int sy = 30; sy < 150; ++sy)
    for (int sx = 360; sx < 480; ++sx)
      ASSERT_EQ(word(a, 960, sx, sy), word(b, 960, sx, sy)) << sx << "," << sy;
}

// Neighbours, one with every vertex's data and one with a vertex without:
// their shared edge is drawn at the same place, so no sample between them
// shows the background.
TEST_F(GpuPgxpTest, NoCrackNextToAPartlyPrecisePolygon) {
  gpu.writeGP0(0x02000000 | 0x0000F8); // red fill: the background (1x)
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(256, 128));
  project(10, 11, 0x9999, 0x1234, 100);
  project(100, 13, 0x4321, 0xEEEE, 300);
  project(14, 97, 0x0101, 0x7777, 120);
  project(103, 99, 0xFFFF, 0x0001, 500);
  gtetag::record(xy(190, 12), 190); // no data: ambiguous
  project(195, 96, 0x7000, 0xC000, 200);
  flatQuad(gpu, 0x00F800, xy(10, 11), xy(100, 13), xy(14, 97), xy(103, 99));
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  flatQuad(gpu, 0x00F800, xy(100, 13), xy(190, 12), xy(103, 99), xy(195, 96));
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  auto rgb = picture();
  for (int sy = 16 * 3; sy < 94 * 3; ++sy)
    for (int sx = 17 * 3; sx < 185 * 3; ++sx)
      ASSERT_EQ(word(rgb, 960, sx, sy), 0x03E0) << sx << "," << sy;
}

// Two triangles of a quad share their diagonal's sub-pixel vertices: no
// sample inside the quad is left showing the background.
TEST_F(GpuPgxpTest, NoCracksAlongSharedEdges) {
  gpu.writeGP0(0x02000000 | 0x0000F8); // red fill: the background (1x)
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(128, 128));
  project(10, 11, 0x9999, 0x1234, 100);
  project(100, 13, 0x4321, 0xEEEE, 300);
  project(14, 97, 0x0101, 0x7777, 120);
  project(103, 99, 0xFFFF, 0x0001, 500);
  flatQuad(gpu, 0x00F800, xy(10, 11), xy(100, 13), xy(14, 97), xy(103, 99));
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  auto rgb = picture();
  // Inside the quad with a margin of a pixel from every edge.
  for (int sy = 16 * 3; sy < 94 * 3; ++sy)
    for (int sx = 17 * 3; sx < 98 * 3; ++sx)
      ASSERT_EQ(word(rgb, 960, sx, sy), 0x03E0) << sx << "," << sy;
}

// Perspective: along an edge from depth 100 to depth 400, the screen
// midpoint maps to t = (0.5/400) / (0.5/100 + 0.5/400) = 0.2 of the way in
// texture space; Original maps it affinely, to 0.5.
TEST_F(GpuPgxpTest, PerspectiveCorrectUV) {
  uRamp(gpu);
  project(20, 20, 0x8000, 0x8000, 100);
  project(80, 20, 0x8000, 0x8000, 400);
  project(20, 80, 0x8000, 0x8000, 100);
  rampTri(gpu, xy(20, 20), 0, xy(80, 20), 60, xy(20, 80), 0);
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  auto rgb = picture();
  const int u = word(rgb, 960, 50 * 3, 21 * 3) - 1;
  EXPECT_NEAR(u, 12, 1); // 0.2 * 60

  GPU orig;
  orig.reset();
  orig.setInternalRes(3);
  drawArea(orig, 0, 0, 320, 240);
  uRamp(orig);
  rampTri(orig, xy(20, 20), 0, xy(80, 20), 60, xy(20, 80), 0);
  std::vector<uint8_t> a;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(orig.composeHiResDisplay(a, w, h));
  EXPECT_NEAR(word(a, 960, 50 * 3, 21 * 3) - 1, 30, 1);
}

// Switching to Original is immediate and gives the whole-pixel picture.
TEST_F(GpuPgxpTest, OriginalModeIgnoresTheSubPixelData) {
  GPU orig;
  orig.reset();
  orig.setInternalRes(3);
  drawArea(orig, 0, 0, 320, 240);
  gpu.setPreciseGeometry(false);
  project(20, 10, 0xC000, 0x3000, 100);
  project(60, 10, 0x1000, 0, 100);
  project(20, 50, 0xC000, 0x7000, 100);
  project(61, 52, 0x1000, 0, 100);
  for (GPU *g : {&orig, &gpu})
    flatQuad(*g, 0x00F800, xy(20, 10), xy(60, 10), xy(20, 50), xy(61, 52));
  EXPECT_FALSE(gpu.lastPrimitiveWasPrecise());
  std::vector<uint8_t> a, b;
  uint32_t w = 0, h = 0;
  ASSERT_TRUE(orig.composeHiResDisplay(a, w, h));
  ASSERT_TRUE(gpu.composeHiResDisplay(b, w, h));
  EXPECT_EQ(a, b);
}

TEST(Geometry, SettingsFileKey) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_TRUE(s.preciseGeometry.load());
  EXPECT_EQ(applyDisplayToml("[display]\ngeometry = \"original\"\n", s, errors), 1);
  EXPECT_FALSE(s.preciseGeometry.load());
  EXPECT_EQ(applyDisplayToml("[display]\ngeometry = \"clean\"\n", s, errors), 1);
  EXPECT_TRUE(s.preciseGeometry.load());
  EXPECT_EQ(applyDisplayToml("[display]\ngeometry = \"wobbly\"\n", s, errors), 0);
  EXPECT_EQ(errors.size(), 1u);
}

// An ambiguous word keeps its two points (a far and a near surface on the
// same whole pixel); a third gives up.
TEST_F(GteTagsPrecise, TwoCandidatesThenNone) {
  int32_t ox[2] = {};
  gtetag::Precise c[2];
  project(30, 40, 0x1000, 0x1000, 4000);
  EXPECT_EQ(gtetag::lookupCandidates(xy(30, 40), ox, c), 1);
  project(30, 40, 0xC000, 0x8000, 200);
  ASSERT_EQ(gtetag::lookupCandidates(xy(30, 40), ox, c), 2);
  EXPECT_EQ(c[0].z, 4000);
  EXPECT_EQ(c[1].z, 200);
  project(30, 40, 0xD000, 0x8000, 205); // the near surface again
  ASSERT_EQ(gtetag::lookupCandidates(xy(30, 40), ox, c), 2);
  EXPECT_EQ(c[1].fx, 0xD000);
  project(30, 40, 0x1000, 0x1000, 1000); // a third: none
  EXPECT_EQ(gtetag::lookupCandidates(xy(30, 40), ox, c), 0);
  gtetag::tick();
  project(30, 40, 0x2000, 0x1000, 900);
  EXPECT_EQ(gtetag::lookupCandidates(xy(30, 40), ox, c), 1);
}

// A vertex nearer than H/2 overflows the divide: the console draws it at
// the saturated quotient, and it keeps that position's fraction with the
// depth that projects it there (H / quotient), not its own.
TEST_F(GteTagsPrecise, RtpsDivideOverflowKeepsTheDrawnPosition) {
  ps1::CPUContext ctx{};
  ctx.cop2c[0] = 0x1000;
  ctx.cop2c[2] = 0x1000;
  ctx.cop2c[4] = 0x1000;
  ctx.cop2c[24] = 160 << 16;
  ctx.cop2c[25] = 120 << 16;
  ctx.cop2c[26] = 200;               // H
  ctx.cop2d[0] = (5u << 16) | 13u;   // (13, 5)
  ctx.cop2d[1] = 60;                 // VZ0 < H / 2
  ps1::GTE::RTPS(&ctx, true, false);
  const uint32_t sxy = ctx.cop2d[14];
  int32_t ox = 0;
  gtetag::Precise p;
  ASSERT_TRUE(gtetag::lookupPrecise(sxy, ox, p));
  const double q = 0x1FFFF / 65536.0; // the saturated quotient
  const double sx = static_cast<int16_t>(sxy & 0xFFFF) + p.fx / 65536.0;
  const double sy = static_cast<int16_t>(sxy >> 16) + p.fy / 65536.0;
  EXPECT_NEAR(sx, 160 + 13 * q, 0.01);
  EXPECT_NEAR(sy, 120 + 5 * q, 0.01);
  EXPECT_NEAR(p.z, 200 / q, 1);
}

// An ambiguous vertex takes the point nearer in depth to the polygon's
// other vertices: here the near one (fraction 0xC000), so its edge sits at
// x = 20.75 (drawn at 20.25) as EdgesAtSubPixelPositions'.
TEST_F(GpuPgxpTest, AmbiguousVertexPicksTheMatchingDepth) {
  project(20, 10, 0xC000, 0, 100);
  project(60, 10, 0, 0, 110);
  project(20, 50, 0x0000, 0, 5000); // a far surface's point ...
  project(20, 50, 0xC000, 0, 105);  // ... and the polygon's own
  project(60, 50, 0, 0, 100);
  flatQuad(gpu, 0x00F800, xy(20, 10), xy(60, 10), xy(20, 50), xy(60, 50));
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  auto rgb = picture();
  const int y = 45 * 3;
  EXPECT_NE(word(rgb, 960, 60, y), 0x03E0);
  EXPECT_EQ(word(rgb, 960, 61, y), 0x03E0);
}

// Sub-pixel vertices that wind the other way than their whole pixels: the
// triangle is drawn (vertices and attributes swapped), not dropped. Whole
// pixels (10,10) (30,11) (20,10): c is above the line a-b; at its sub-pixel
// y (10.94) it is below. Gouraud: c is blue, so samples near it are blue.
TEST_F(GpuPgxpTest, WindingFlippedBySubPixelsStillDraws) {
  project(10, 10, 0, 0, 100);
  project(30, 11, 0, 0, 100);
  project(20, 10, 0, 0xF000, 100);
  gpu.writeGP0(0x300000F8); // gouraud triangle: a red
  gpu.writeGP0(xy(10, 10));
  gpu.writeGP0(0x000000F8); // b red
  gpu.writeGP0(xy(30, 11));
  gpu.writeGP0(0x00F80000); // c blue
  gpu.writeGP0(xy(20, 10));
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  auto rgb = picture();
  const uint8_t *s = rgb.data() + (static_cast<size_t>(31) * 960 + 58) * 3;
  EXPECT_GT(s[2], s[0]); // blue over red near c
  EXPECT_GT(s[2], 64);
}

// An ordering table drawn again without being projected (the COMMAND menu
// freezes the field): the same packet keeps its sub-pixel vertices after
// the tags aged out, and draws the same picture.
TEST_F(GpuPgxpTest, FrozenPacketKeepsItsSubPixelData) {
  std::vector<uint8_t> ram(2 * 1024 * 1024);
  auto put = [&](uint32_t addr, uint32_t w) { std::memcpy(&ram[addr], &w, 4); };
  put(0x1000, 0x05FFFFFFu); // 5 words, the end of the list
  put(0x1004, 0x2800F800u);
  put(0x1008, xy(20, 10));
  put(0x100C, xy(60, 10));
  put(0x1010, xy(20, 50));
  put(0x1014, xy(60, 50));
  project(20, 10, 0xC000, 0x4000, 100);
  project(60, 10, 0x3000, 0x4000, 100);
  project(20, 50, 0xC000, 0x9000, 100);
  project(60, 50, 0x3000, 0x9000, 100);
  for (int pass = 0; pass < 2; ++pass) {
    if (pass) {
      for (int i = 0; i < 10; ++i)
        gtetag::tick(); // the tags age out
      gpu.writeGP0(0x02000000); // clear
      gpu.writeGP0(xy(0, 0));
      gpu.writeGP0(xy(320, 240));
    }
    gpu.processLinkedList(0x1000, ram.data());
    ASSERT_TRUE(gpu.lastPrimitiveWasPrecise()) << pass;
    auto rgb = picture(); // the left edge at 20.75 (drawn at 20.25)
    EXPECT_NE(word(rgb, 960, 60, 90), 0x03E0) << pass;
    EXPECT_EQ(word(rgb, 960, 61, 90), 0x03E0) << pass;
  }
  put(0x1008, xy(21, 10)); // changed: a different polygon, whole-pixel
  gpu.processLinkedList(0x1000, ram.data());
  EXPECT_FALSE(gpu.lastPrimitiveWasPrecise());
}

// 16:9 at 3x: the wide buffer draws a precise polygon at its unsqueezed
// X's sub-pixel position. Its left edge at unsqueezed x = 50.75 (drawn at
// 50.25) leaves the wide picture's sample at 50.0 outside; Original fills it.
TEST(GeometryWide, WideBufferUsesTheUnsqueezedFraction) {
  for (const bool clean : {true, false}) {
    gtetag::clear();
    GPU gpu;
    gpu.reset();
    gpu.setInternalRes(3);
    gpu.setWidescreen(428);
    gpu.setPreciseGeometry(clean);
    gpu.writeGP1(0x03000000);
    gpu.writeGP1(0x05000000);
    gpu.writeGP1(0x05000000 | (256 << 10));
    drawArea(gpu, 0, 0, 320, 240);
    gtetag::setOn(true);
    auto rec = [](int x, int y, int ox, uint16_t fx, uint16_t fox) {
      gtetag::Precise p;
      p.fx = fx;
      p.fox = fox;
      p.z = 100;
      gtetag::record(xy(x, y), ox, &p);
    };
    rec(100, 50, 50, 0x1111, 0xC000); // squeezed 100, unsqueezed 50.75
    rec(140, 50, 130, 0, 0);
    rec(100, 90, 50, 0x1111, 0xC000);
    gpu.writeGP0(0x200000F8);
    gpu.writeGP0(xy(100, 50));
    gpu.writeGP0(xy(140, 50));
    gpu.writeGP0(xy(100, 90));
    EXPECT_EQ(gpu.lastPrimitiveWasPrecise(), clean);
    gpu.writeGP1(0x05000000); // flip
    gpu.snapshotDisplayBuffer();
    std::vector<Color16> vram;
    DisplayState ds;
    std::vector<uint8_t> tc;
    std::shared_ptr<const HiResFrame> f;
    gpu.copyDisplaySnapshot(vram, ds, tc, f);
    ASSERT_TRUE(f && f->direct);
    ASSERT_EQ(f->w, 428u);
    const size_t stride = f->w * f->n;
    auto at = [&](int sx, int sy) { return f->pix[static_cast<size_t>(sy) * stride + sx]; };
    const int m = (428 - 320) / 2, sy = 52 * 3;
    EXPECT_EQ(at((50 + m) * 3, sy) == 0x001F, !clean) << clean;
    EXPECT_EQ(at((50 + m) * 3 + 1, sy), 0x001F) << clean;
    gtetag::setOn(false);
    gtetag::clear();
  }
}

// 16:9: an ambiguous word's chosen point brings its own unsqueezed X (whole
// part and fraction), not the last point's: the far point at 133.9 (drawn
// at 133.4), not 134.9.
TEST(GeometryWide, ChosenPointKeepsItsUnsqueezedX) {
  gtetag::clear();
  GPU gpu;
  gpu.reset();
  gpu.setInternalRes(3);
  gpu.setWidescreen(428);
  gpu.setPreciseGeometry(true);
  gpu.writeGP1(0x03000000);
  gpu.writeGP1(0x05000000);
  gpu.writeGP1(0x05000000 | (256 << 10));
  drawArea(gpu, 0, 0, 320, 240);
  gtetag::setOn(true);
  auto rec = [](int x, int y, int ox, uint16_t fox, uint16_t z) {
    gtetag::Precise p;
    p.fox = fox;
    p.z = z;
    gtetag::record(xy(x, y), ox, &p);
  };
  rec(100, 50, 133, 0xE666, 5000); // far
  rec(100, 50, 134, 0xE666, 100);  // near, recorded last
  rec(140, 50, 200, 0, 5000);
  rec(100, 90, 133, 0xE666, 5000);
  gpu.writeGP0(0x200000F8);
  gpu.writeGP0(xy(100, 50));
  gpu.writeGP0(xy(140, 50));
  gpu.writeGP0(xy(100, 90));
  ASSERT_TRUE(gpu.lastPrimitiveWasPrecise());
  gpu.writeGP1(0x05000000);
  gpu.snapshotDisplayBuffer();
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> tc;
  std::shared_ptr<const HiResFrame> f;
  gpu.copyDisplaySnapshot(vram, ds, tc, f);
  ASSERT_TRUE(f && f->direct);
  const size_t stride = f->w * f->n;
  const int m = (428 - 320) / 2, sy = 52 * 3;
  EXPECT_EQ(f->pix[sy * stride + (133 + m) * 3 + 2], 0x001F);
  EXPECT_NE(f->pix[sy * stride + (133 + m) * 3], 0x001F);
  gtetag::setOn(false);
  gtetag::clear();
}

// ---- Clean geometry in the wide buffer at 16:9 (428) and 21:9 (560) ----
// (ROADMAP "Geometry precision": the wide pass, frozen packets, winding.)

namespace {
// A 3x GPU with a wide buffer `wide` PS1 pixels across, a green 1x fill as the
// background and the display flipped to the drawn buffer.
struct WideScene {
  GPU gpu;
  int wide, m;
  explicit WideScene(int w, bool clean = true) : wide(w), m((w - 320) / 2) {
    gtetag::clear();
    gpu.reset();
    gpu.setInternalRes(3);
    gpu.setWidescreen(w);
    gpu.setPreciseGeometry(clean);
    gpu.writeGP1(0x03000000);
    gpu.writeGP1(0x05000000);
    gpu.writeGP1(0x05000000 | (256 << 10));
    drawArea(gpu, 0, 0, 320, 240);
    gtetag::setOn(true);
    gpu.writeGP0(0x0200F800); // green background, the whole buffer
    gpu.writeGP0(xy(0, 0));
    gpu.writeGP0(xy(320, 240));
  }
  ~WideScene() {
    gtetag::setOn(false);
    gtetag::clear();
  }
  // A GTE output: whole squeezed pixel (x, y), its unsqueezed X `ox` and the
  // fractions (1/65536 px) of the squeezed X, the unsqueezed X and Y.
  static void rec(int x, int y, int ox, uint16_t fx, uint16_t fox, uint16_t fy, uint16_t z) {
    gtetag::Precise p;
    p.fx = fx;
    p.fox = fox;
    p.fy = fy;
    p.z = z;
    gtetag::record(xy(x, y), ox, &p);
  }
  // The wide picture (flip, snapshot).
  std::shared_ptr<const HiResFrame> frame() {
    gpu.writeGP1(0x05000000);
    gpu.snapshotDisplayBuffer();
    std::vector<Color16> vram;
    DisplayState ds;
    std::vector<uint8_t> tc;
    std::shared_ptr<const HiResFrame> f;
    gpu.copyDisplaySnapshot(vram, ds, tc, f);
    return f;
  }
};
uint16_t at(const HiResFrame &f, int sx, int sy) {
  return f.pix[static_cast<size_t>(sy) * f.w * f.n + sx];
}
} // namespace

class GeometryWideN : public ::testing::TestWithParam<int> {};
INSTANTIATE_TEST_SUITE_P(Aspects, GeometryWideN, ::testing::Values(428, 560));

// The unsqueezed X's sub-pixel position decides the wide edge at either width.
TEST_P(GeometryWideN, EdgeAtTheUnsqueezedFraction) {
  for (const bool clean : {true, false}) {
    WideScene s(GetParam(), clean);
    WideScene::rec(100, 50, 50, 0x1111, 0xC000, 0, 100); // unsqueezed 50.75
    WideScene::rec(140, 50, 130, 0, 0, 0, 100);
    WideScene::rec(100, 90, 50, 0x1111, 0xC000, 0, 100);
    s.gpu.writeGP0(0x200000F8);
    s.gpu.writeGP0(xy(100, 50));
    s.gpu.writeGP0(xy(140, 50));
    s.gpu.writeGP0(xy(100, 90));
    EXPECT_EQ(s.gpu.lastPrimitiveWasPrecise(), clean);
    auto f = s.frame();
    ASSERT_TRUE(f && f->direct);
    ASSERT_EQ(f->w, static_cast<uint32_t>(GetParam()));
    const int sy = 52 * 3;
    EXPECT_EQ(at(*f, (50 + s.m) * 3, sy) == 0x03E0, clean) << clean;
    EXPECT_NE(at(*f, (50 + s.m) * 3 + 1, sy), 0x03E0) << clean;
  }
}

// Sub-pixel vertices that wind the other way than their whole pixels still
// draw in the wide pass (the swap is made where the sub-pixel area is known).
// Whole pixels (13,10) (40,11) (27,10): c is above the line a-b; at its
// sub-pixel y it is below. c is blue, so some samples of the sliver are blue.
TEST_P(GeometryWideN, WindingFlippedBySubPixelsStillDraws) {
  WideScene s(GetParam());
  WideScene::rec(10, 10, 13, 0, 0, 0, 100);
  WideScene::rec(30, 11, 40, 0, 0, 0, 100);
  WideScene::rec(20, 10, 27, 0, 0, 0xF000, 100);
  s.gpu.writeGP0(0x300000F8);
  s.gpu.writeGP0(xy(10, 10));
  s.gpu.writeGP0(0x000000F8);
  s.gpu.writeGP0(xy(30, 11));
  s.gpu.writeGP0(0x00F80000);
  s.gpu.writeGP0(xy(20, 10));
  ASSERT_TRUE(s.gpu.lastPrimitiveWasPrecise());
  auto f = s.frame();
  ASSERT_TRUE(f && f->direct);
  int drawn = 0;
  for (int sx = (13 + s.m) * 3; sx < (40 + s.m) * 3; ++sx)
    for (int sy = 28; sy < 36; ++sy)
      drawn += at(*f, sx, sy) != 0x03E0;
  EXPECT_GT(drawn, 0);
}

// The same quad drawn from a frozen ordering table keeps the wide pass's
// unsqueezed fraction after the tags aged out; fresh tags for the same
// words (the camera moved a sub-pixel) win over the remembered ones.
TEST_P(GeometryWideN, FrozenPacketKeepsItsUnsqueezedFraction) {
  WideScene s(GetParam());
  std::vector<uint8_t> ram(2 * 1024 * 1024);
  auto put = [&](uint32_t addr, uint32_t w) { std::memcpy(&ram[addr], &w, 4); };
  put(0x1000, 0x04FFFFFFu);
  put(0x1004, 0x200000F8u);
  put(0x1008, xy(100, 50));
  put(0x100C, xy(140, 50));
  put(0x1010, xy(100, 90));
  auto tags = [&](uint16_t fox) {
    WideScene::rec(100, 50, 50, 0x1111, fox, 0, 100);
    WideScene::rec(140, 50, 130, 0, 0, 0, 100);
    WideScene::rec(100, 90, 50, 0x1111, fox, 0, 100);
  };
  auto clear = [&] {
    s.gpu.writeGP0(0x0200F800);
    s.gpu.writeGP0(xy(0, 0));
    s.gpu.writeGP0(xy(320, 240));
  };
  const int sy = 52 * 3;
  auto edge = [&](int pass) {
    auto f = s.frame();
    EXPECT_TRUE(f && f->direct) << pass;
    return f && f->direct ? std::make_pair(at(*f, (50 + s.m) * 3, sy), at(*f, (50 + s.m) * 3 + 1, sy))
                          : std::make_pair<uint16_t, uint16_t>(0, 0);
  };
  tags(0xC000); // the left edge at 50.75 (drawn at 50.25)
  s.gpu.processLinkedList(0x1000, ram.data());
  ASSERT_TRUE(s.gpu.lastPrimitiveWasPrecise());
  auto a = edge(0);
  EXPECT_EQ(a.first, 0x03E0); // sample 50.0 is outside
  EXPECT_NE(a.second, 0x03E0);
  for (int i = 0; i < 10; ++i)
    gtetag::tick(); // aged out: only the packet's memory is left
  clear();
  s.gpu.processLinkedList(0x1000, ram.data());
  ASSERT_TRUE(s.gpu.lastPrimitiveWasPrecise());
  auto b = edge(1);
  EXPECT_EQ(b.first, 0x03E0);
  EXPECT_NE(b.second, 0x03E0);
  // Fresh tags for the same words: the left edge now at 50.0 - 0.25 + 0.0,
  // so sample 50.0 is inside (no stale fraction from the packet's memory).
  tags(0x4000);
  clear();
  s.gpu.processLinkedList(0x1000, ram.data());
  ASSERT_TRUE(s.gpu.lastPrimitiveWasPrecise());
  auto c = edge(2);
  EXPECT_NE(c.first, 0x03E0);
}

// Two neighbours around a shared sub-pixel edge leave no red between them in
// the wide picture (every polygon draws a shared vertex at the same place).
TEST_P(GeometryWideN, NoCracksAlongSharedEdges) {
  WideScene s(GetParam());
  WideScene::rec(10, 11, 13, 0x9999, 0x3333, 0x1234, 100);
  WideScene::rec(100, 13, 134, 0x4321, 0x8765, 0xEEEE, 300);
  WideScene::rec(14, 97, 19, 0x0101, 0xFFFF, 0x7777, 120);
  WideScene::rec(103, 99, 138, 0xFFFF, 0x0007, 0x0001, 500);
  WideScene::rec(190, 12, 254, 0x1000, 0x5000, 0x6000, 200);
  WideScene::rec(195, 96, 261, 0x7000, 0x9000, 0xC000, 200);
  flatQuad(s.gpu, 0x0000F8, xy(10, 11), xy(100, 13), xy(14, 97), xy(103, 99));
  ASSERT_TRUE(s.gpu.lastPrimitiveWasPrecise());
  flatQuad(s.gpu, 0x0000F8, xy(100, 13), xy(190, 12), xy(103, 99), xy(195, 96));
  ASSERT_TRUE(s.gpu.lastPrimitiveWasPrecise());
  auto f = s.frame();
  ASSERT_TRUE(f && f->direct);
  // Inside both quads with a pixel from every edge, unsqueezed.
  for (int sy = 16 * 3; sy < 94 * 3; ++sy)
    for (int sx = (26 + s.m) * 3; sx < (250 + s.m) * 3; ++sx)
      ASSERT_NE(at(*f, sx, sy), 0x03E0) << sx << "," << sy;
}
