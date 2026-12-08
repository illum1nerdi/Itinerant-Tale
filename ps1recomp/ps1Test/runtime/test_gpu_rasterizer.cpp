#include "runtime/gpu/gpu.h"
#include <gtest/gtest.h>

using namespace ps1::gpu;

class GpuRasterizerTest : public ::testing::Test {
protected:
  GPU gpu;

  void SetUp() override { gpu.reset(); }
};

TEST_F(GpuRasterizerTest, MonochromeTriangleDrawsPixels) {
  // Command: Opcode 0x20
  // C: RGB(0, 255, 0)
  gpu.writeGP0(0x2000FF00); // 0x20 | B=0, G=FF, R=00

  // V0: X=10, Y=10
  gpu.writeGP0((10 << 16) | 10);

  // V1: X=20, Y=10
  gpu.writeGP0((10 << 16) | 20);

  // V2: X=10, Y=20
  gpu.writeGP0((20 << 16) | 10);

  // This should rasterize a right triangle at the top-left (10,10) to (20,10)
  // and (10,20)

  const Color16 *vram = gpu.getVRAM();

  // Green is g5 = 255>>3 = 31 -> packed as 31 << 5
  uint16_t expectedRaw = 31 << 5;

  // Top left vertex should be drawn
  EXPECT_EQ(vram[11 * GPU::VRAM_WIDTH + 11].raw, expectedRaw);

  // Outside bounding box should be 0
  EXPECT_EQ(vram[9 * GPU::VRAM_WIDTH + 10].raw, 0);
  EXPECT_EQ(vram[10 * GPU::VRAM_WIDTH + 9].raw, 0);
  EXPECT_EQ(vram[21 * GPU::VRAM_WIDTH + 10].raw, 0);
}

TEST_F(GpuRasterizerTest, MonochromeQuadDrawsTwoTriangles) {
  // Command: Opcode 0x28
  // C: RGB(0, 0, 255)
  gpu.writeGP0(0x28FF0000); // 0x28 | B=FF, G=00, R=00

  // V0: 10, 10
  gpu.writeGP0((10 << 16) | 10);
  // V1: 20, 10
  gpu.writeGP0((10 << 16) | 20);
  // V2: 10, 20
  gpu.writeGP0((20 << 16) | 10);
  // V3: 20, 20
  gpu.writeGP0((20 << 16) | 20);

  const Color16 *vram = gpu.getVRAM();

  // Blue is b5 = 255>>3 = 31 -> packed as 31 << 10
  uint16_t expectedRaw = 31 << 10;

  // Check typical internal points
  EXPECT_EQ(vram[15 * GPU::VRAM_WIDTH + 15].raw, expectedRaw);

  // Outside
  EXPECT_EQ(vram[9 * GPU::VRAM_WIDTH + 10].raw, 0);
}

// Hardware skips polygons whose vertices are 1024+ apart horizontally or 512+
// vertically (each triangle of a quad on its own).
namespace {
constexpr uint16_t kGreen = 31 << 5;
uint32_t xy(int x, int y) { return ((y & 0x7FF) << 16) | (x & 0x7FF); }
} // namespace

TEST_F(GpuRasterizerTest, OversizedWidthTriangleDropped) {
  gpu.writeGP0(0x2000FF00);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(1024, 0));
  gpu.writeGP0(xy(0, 100));
  EXPECT_EQ(gpu.getVRAM()[10 * GPU::VRAM_WIDTH + 10].raw, 0);
}

TEST_F(GpuRasterizerTest, MaxWidthTriangleDrawn) {
  gpu.writeGP0(0x2000FF00);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(1023, 0));
  gpu.writeGP0(xy(0, 100));
  EXPECT_EQ(gpu.getVRAM()[10 * GPU::VRAM_WIDTH + 10].raw, kGreen);
}

TEST_F(GpuRasterizerTest, OversizedHeightTriangleDropped) {
  gpu.writeGP0(0x2000FF00);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(100, 0));
  gpu.writeGP0(xy(0, 512));
  EXPECT_EQ(gpu.getVRAM()[10 * GPU::VRAM_WIDTH + 10].raw, 0);
}

TEST_F(GpuRasterizerTest, MaxHeightTriangleDrawn) {
  gpu.writeGP0(0x2000FF00);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(100, 0));
  gpu.writeGP0(xy(0, 511));
  EXPECT_EQ(gpu.getVRAM()[10 * GPU::VRAM_WIDTH + 10].raw, kGreen);
}

TEST_F(GpuRasterizerTest, OversizedGouraudTriangleDropped) {
  gpu.writeGP0(0x3000FF00);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(0x0000FF00);
  gpu.writeGP0(xy(1024, 0));
  gpu.writeGP0(0x0000FF00);
  gpu.writeGP0(xy(0, 100));
  EXPECT_EQ(gpu.getVRAM()[10 * GPU::VRAM_WIDTH + 10].raw, 0);
}

TEST_F(GpuRasterizerTest, QuadDropsOnlyOversizedHalf) {
  // Halves are (v0,v1,v2) and (v1,v2,v3); only the second spans 1030 px.
  gpu.writeGP0(0x2800FF00);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(10, 0));
  gpu.writeGP0(xy(0, 10));
  gpu.writeGP0(xy(1030, 10));
  const Color16 *vram = gpu.getVRAM();
  EXPECT_EQ(vram[2 * GPU::VRAM_WIDTH + 2].raw, kGreen);
  EXPECT_EQ(vram[9 * GPU::VRAM_WIDTH + 500].raw, 0);
}

// Polygon vertices are 11-bit signed (psx-spx): bits above bit 10 are ignored
// and bit 10 is the sign, applied before the drawing offset.
TEST_F(GpuRasterizerTest, PolygonVertexBitsAboveBit10Ignored) {
  gpu.writeGP0(0x2000FF00);
  gpu.writeGP0((0xF800u << 16) | 0x1800u); // (0,0) plus junk above bit 10
  gpu.writeGP0(0x8000u | 100);             // (100,0) plus junk
  gpu.writeGP0((100u << 16) | 0);
  EXPECT_EQ(gpu.getVRAM()[10 * GPU::VRAM_WIDTH + 10].raw, kGreen);
}

TEST_F(GpuRasterizerTest, PolygonNegativeVertexSignExtendedFrom11Bits) {
  // x = -5 as 11 bits (0x7FB). Read as 16-bit it is 2043: a 2000+ px span that
  // would be dropped as oversized.
  gpu.writeGP0(0x2000FF00);
  gpu.writeGP0(0x7FB);
  gpu.writeGP0(100);
  gpu.writeGP0(100u << 16);
  EXPECT_EQ(gpu.getVRAM()[10 * GPU::VRAM_WIDTH + 10].raw, kGreen);
}

TEST_F(GpuRasterizerTest, PolygonNegativeVertexExtendsBeforeDrawOffset) {
  gpu.writeGP0(0xE5000000 | 50); // draw offset x=50, y=0
  gpu.writeGP0(0x2000FF00);
  gpu.writeGP0(0x7FB); // -5 + 50 = 45
  gpu.writeGP0(100);
  gpu.writeGP0(100u << 16);
  const Color16 *vram = gpu.getVRAM();
  EXPECT_EQ(vram[10 * GPU::VRAM_WIDTH + 52].raw, kGreen);
  EXPECT_EQ(vram[10 * GPU::VRAM_WIDTH + 40].raw, 0);
}

// Rectangle/sprite positions are 11-bit signed too (psx-spx), applied before
// the drawing offset.
TEST_F(GpuRasterizerTest, RectNegativeXSignExtendedFrom11Bits) {
  gpu.writeGP0(0x7800FF00);          // 16x16 flat rect
  gpu.writeGP0((4u << 16) | 0x7F8u); // x = -8, y = 4
  const Color16 *vram = gpu.getVRAM();
  EXPECT_EQ(vram[8 * GPU::VRAM_WIDTH + 0].raw, kGreen); // x -8..7 -> 0..7 visible
  EXPECT_EQ(vram[8 * GPU::VRAM_WIDTH + 7].raw, kGreen);
  EXPECT_EQ(vram[8 * GPU::VRAM_WIDTH + 8].raw, 0);
}

TEST_F(GpuRasterizerTest, RectX07F0IsMinus16NotTwoThousand) {
  gpu.writeGP0(0x6000FF00);       // variable-size flat rect
  gpu.writeGP0(0x07F0u);          // x = -16, y = 0
  gpu.writeGP0((8u << 16) | 24u); // 24 x 8: covers x -16..7
  const Color16 *vram = gpu.getVRAM();
  EXPECT_EQ(vram[2 * GPU::VRAM_WIDTH + 0].raw, kGreen);
  EXPECT_EQ(vram[2 * GPU::VRAM_WIDTH + 7].raw, kGreen);
  EXPECT_EQ(vram[2 * GPU::VRAM_WIDTH + 8].raw, 0);
  EXPECT_EQ(vram[2 * GPU::VRAM_WIDTH + 1000].raw, 0);
}

TEST_F(GpuRasterizerTest, RectBitsAboveBit10IgnoredAndOffsetAfterExtend) {
  gpu.writeGP0(0xE5000000 | 50); // draw offset x=50
  gpu.writeGP0(0x7800FF00);
  gpu.writeGP0((0xF800u << 16) | 0x1FF8u); // junk above bit 10; x = -8
  const Color16 *vram = gpu.getVRAM();
  EXPECT_EQ(vram[3 * GPU::VRAM_WIDTH + 42].raw, kGreen); // -8+50 = 42
  EXPECT_EQ(vram[3 * GPU::VRAM_WIDTH + 57].raw, kGreen);
  EXPECT_EQ(vram[3 * GPU::VRAM_WIDTH + 58].raw, 0);
}
