#include "runtime/gpu/gpu.h"
#include <cmath>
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

// Console pictures: ps1-tests gpu/triangle, gpu/quad, gpu/uv-interpolation and
// gpu/lines (MIT). Each scene is what the test program draws; the hash is that of the
// vram.png a real PS1 produced, cut to 15 bits, so every pixel has to match.
namespace {
uint64_t vramHash(const GPU &gpu, int x0, int y0, int w, int h) {
  uint64_t f = 1469598103934665603ull; // FNV-1a
  for (int y = y0; y < y0 + h; ++y)
    for (int x = x0; x < x0 + w; ++x) {
      const uint16_t v = gpu.getVRAM()[y * GPU::VRAM_WIDTH + x].raw & 0x7FFF;
      f = (f ^ (v & 0xFF)) * 1099511628211ull;
      f = (f ^ (v >> 8)) * 1099511628211ull;
    }
  return f;
}

void consoleScene(GPU &gpu, uint32_t background) {
  gpu.writeGP0(0xE3000000);
  gpu.writeGP0(0xE4000000 | (511 << 10) | 1023);
  for (int y : {0, 256})
    for (int x : {0, 512}) {
      gpu.writeGP0(0x02000000 | background);
      gpu.writeGP0(static_cast<uint32_t>(y << 16 | x));
      gpu.writeGP0((256u << 16) | (x && y ? 0x3F1u : 512u));
    }
}

void triangleOfSide(GPU &gpu, int cx, int cy, int side) {
  const float h = side * 0.866025f;
  gpu.writeGP0(0x300000FF);
  gpu.writeGP0(xy(cx - side / 2, static_cast<int>(cy + h / 2)));
  gpu.writeGP0(0x0000FF00);
  gpu.writeGP0(xy(cx + side / 2, static_cast<int>(cy + h / 2)));
  gpu.writeGP0(0x00FF0000);
  gpu.writeGP0(xy(cx, static_cast<int>(cy - h / 2)));
}

void blendedQuad(GPU &gpu, uint32_t colour, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  gpu.writeGP0(0x2A000000 | colour);
  for (uint32_t v : {a, b, c, d})
    gpu.writeGP0(v);
}
} // namespace

TEST_F(GpuRasterizerTest, ConsolePictureGouraudTriangles) {
  consoleScene(gpu, 0xFFFFFF);
  gpu.writeGP0(0xE1000400);
  triangleOfSide(gpu, 160, 120, 240);
  triangleOfSide(gpu, 768, 256, 500);
  gpu.writeGP0(0xE1000600); // dithered
  triangleOfSide(gpu, 160, 360, 240);

  EXPECT_EQ(vramHash(gpu, 0, 0, 1024, 512), 0xf0b8a7ef1dcef2d5ull);
}

TEST_F(GpuRasterizerTest, ConsolePictureQuadSeams) {
  consoleScene(gpu, 0xFFFFFF);
  const uint32_t p0 = xy(48, 48), p1 = xy(176, 32), p2 = xy(64, 144), p3 = xy(208, 160);
  const uint32_t tl = xy(0, 0), tr = xy(320, 0), bl = xy(0, 240), br = xy(320, 240);
  blendedQuad(gpu, 0x000000, p0, p1, p2, p3);
  blendedQuad(gpu, 0x0000FF, tl, p0, bl, p2);
  blendedQuad(gpu, 0x00FF00, tl, tr, p0, p1);
  blendedQuad(gpu, 0xFF0000, p1, tr, p3, br);
  blendedQuad(gpu, 0xFF00FF, p2, p3, bl, br);
  for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 8; ++x) {
      const uint32_t c = y ? 0xFF : 0xA0;
      const int X = 64 + 16 * x, Y = 192 + 16 * y;
      blendedQuad(gpu, c * (x & 1) | (c * (x >> 1 & 1)) << 8 | (c * (x >> 2 & 1)) << 16, xy(X, Y),
                  xy(X + 16, Y), xy(X, Y + 16), xy(X + 16, Y + 16));
    }

  EXPECT_EQ(vramHash(gpu, 0, 0, 1024, 512), 0x1c01113d3d5172c3ull);
}

TEST_F(GpuRasterizerTest, ConsolePictureGouraudRampsOfEveryWidth) {
  consoleScene(gpu, 0);
  for (int dither = 0; dither < 2; ++dither) {
    gpu.writeGP0(0xE1000400 | dither << 9);
    const int x = 256 * dither;
    for (int w = 0; w < 256; ++w) {
      gpu.writeGP0(0x380000FF);
      gpu.writeGP0(xy(x, 256 + w));
      gpu.writeGP0(0x0000FF00);
      gpu.writeGP0(xy(x + w, 256 + w));
      gpu.writeGP0(0x000000FF);
      gpu.writeGP0(xy(x, 257 + w));
      gpu.writeGP0(0x0000FF00);
      gpu.writeGP0(xy(x + w, 257 + w));
    }
  }

  EXPECT_EQ(vramHash(gpu, 0, 256, 512, 256), 0x2f86d0a5151ce7d2ull);
}

// A quad across two texels, red then green, at every width: the console rounds
// texture coordinates to the nearest texel, so the colour changes half way.
TEST_F(GpuRasterizerTest, ConsolePictureTextureCoordinatesOfEveryWidth) {
  consoleScene(gpu, 0);
  gpu.writeGP0(0xE1000400);
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0(xy(512, 0));
  gpu.writeGP0(xy(2, 1));
  gpu.writeGP0(0x03E0001F);
  for (int w = 0; w < 256; ++w) {
    gpu.writeGP0(0x2C808080);
    gpu.writeGP0(xy(0, w));
    gpu.writeGP0(0x00000000);
    gpu.writeGP0(xy(w, w));
    gpu.writeGP0(0x01080001); // 15-bit page at (512, 0)
    gpu.writeGP0(xy(0, w + 1));
    gpu.writeGP0(0x00000000);
    gpu.writeGP0(xy(w, w + 1));
    gpu.writeGP0(0x00000001);
  }

  EXPECT_EQ(vramHash(gpu, 0, 0, 512, 256), 0xa73168b31f2007c3ull);
}

TEST_F(GpuRasterizerTest, ConsolePictureTransparencyModes) {
  consoleScene(gpu, 0xFFFFFF);
  const uint32_t greys[] = {0x000000, 0x404040, 0x808080, 0xFFFFFF};
  for (int i = 0; i < 4; ++i) {
    gpu.writeGP0(0x02000000 | greys[i]);
    gpu.writeGP0(xy(80 * i, 0));
    gpu.writeGP0(xy(80, 240));
  }
  for (int mode = 0; mode < 4; ++mode) {
    gpu.writeGP0(0xE1000400 | mode << 5);
    for (int x = 0; x < 32; ++x) {
      gpu.writeGP0(0x62000000 | (x & 1) << 7 | (x >> 1 & 1) << 15 | (x >> 2 & 1) << 23);
      gpu.writeGP0(xy(1 + 10 * x, 64 + 24 * mode));
      gpu.writeGP0(xy(8, 8));
    }
  }

  EXPECT_EQ(vramHash(gpu, 0, 0, 1024, 512), 0x449365d6cc1bc183ull);
}

// Squares copied onto themselves, 0 to 3 pixels aside and 0 or 1 up or down:
// one row of cells per size, without the picture's printed labels.
TEST_F(GpuRasterizerTest, ConsolePictureOverlappingCopies) {
  constexpr int kCell = 42, kCells = 21;
  const struct {
    int size, dx, dy; // dx, dy: how far the copied square is off the drawn one
    uint64_t hash;
  } rows[] = {{2, 0, 0, 0x39763ef695b54215ull},  {8, 0, 0, 0x29190d6f60c2863dull},
              {15, 0, 0, 0xd167c12e3ce7a0d6ull}, {16, 0, 0, 0x519a61232d6b8361ull},
              {16, 1, 0, 0xd080e2e9a50493ceull}, {16, 0, 1, 0xb8e83978333954bdull},
              {16, 1, 1, 0xd5840d722b146407ull}};
  consoleScene(gpu, 0);
  for (int t = 0; t < 7; ++t) {
    const auto &row = rows[t];
    for (int i = 0; i < kCells; ++i) {
      const int x0 = (i + 1) * kCell, y0 = t * kCell + 4;
      gpu.writeGP0(0x60FFFFFF); // the grid line
      gpu.writeGP0(xy(x0, t * kCell));
      gpu.writeGP0(xy(1, kCell));
      for (int y = 0; y < row.size; ++y)
        for (int x = 0; x < row.size; ++x) {
          gpu.writeGP0(0xA0000000);
          gpu.writeGP0(xy(x0 + 4 + x, y0 + y));
          gpu.writeGP0(xy(1, 1));
          gpu.writeGP0(static_cast<uint32_t>(y * 64 + x * 2));
        }
      const int sx = x0 + 4 + row.dx, sy = y0 + row.dy;
      gpu.writeGP0(0x80000000);
      gpu.writeGP0(xy(sx, sy));
      gpu.writeGP0(xy(sx + i % 7 - 3, sy + i / 7 - 1));
      gpu.writeGP0(xy(row.size, row.size));
    }
    EXPECT_EQ(vramHash(gpu, kCell, t * kCell + 1, kCells * kCell, 31), row.hash) << "row " << t;
  }
}

TEST_F(GpuRasterizerTest, ConsolePictureLines) {
  consoleScene(gpu, 0xFFFFFF);
  auto flat = [this](uint32_t c, int x0, int y0, int x1, int y1) {
    for (uint32_t w : {0x40000000 | c, xy(x0, y0), xy(x1, y1)})
      gpu.writeGP0(w);
  };
  gpu.writeGP0(0xE1000400);
  for (int i = 0; i < 10; ++i)
    flat(0, 16, 16 + i * 8, 96, 16 + i * 9);
  for (int i = 0; i < 10; ++i)
    flat(0, 110 + i * 8, 16, 110 + i * 9, 96);
  for (int i = 0; i < 20; ++i)
    flat(0, 200, 16 + i * 4, 200 + i, 17 + i * 4);
  for (int x : {16, 84}) {
    gpu.writeGP0(x == 16 ? 0xE1000400 : 0xE1000600); // the second set dithered
    for (int i = 0; i < 64; ++i)
      flat(0x0000AA, x, 100 + i, x + i, 100 + i);
    for (int i = 0; i < 64; ++i)
      for (uint32_t w : {0x50000000u, xy(x, 166 + i), 0xFFu, xy(x + i, 166 + i)})
        gpu.writeGP0(w);
  }
  // Poly-lines, opaque and blended. The program leaves the last colour of the
  // shaded ones unset; 6400D2 is what the picture shows it was.
  for (int x : {150, 210}) {
    const uint32_t blend = x == 210 ? 0x02000000 : 0;
    for (uint32_t w : {0x480000AA | blend, xy(x, 100), xy(x + 32, 100), xy(x + 32, 132),
                       xy(x, 100), 0x55555555u})
      gpu.writeGP0(w);
    for (uint32_t w : {0x580000FF | blend, xy(x, 140), 0x00FF00u, xy(x + 32, 140), 0xFFFF00u,
                       xy(x + 32, 172), 0x6400D2u, xy(x, 140), 0x55555555u})
      gpu.writeGP0(w);
  }
  // A 16-sided circle.
  auto at = [](int angle) {
    const double a = angle * 3.14159265358979323846 / 2048;
    return xy(200 + static_cast<int>(std::lround(4096 * std::cos(a))) / 140,
              200 + static_cast<int>(std::lround(4096 * std::sin(a))) / 140);
  };
  for (int i = 0; i < 16; ++i)
    for (uint32_t w : {0x40000000u, at(256 * i - 128), at(256 * i + 128)})
      gpu.writeGP0(w);

  EXPECT_EQ(vramHash(gpu, 0, 0, 1024, 512), 0x8c6f3f4f0979c30aull);
}
