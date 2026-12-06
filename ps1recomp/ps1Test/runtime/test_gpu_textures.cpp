#include "runtime/gpu/gpu.h"
#include <gtest/gtest.h>

using namespace ps1::gpu;

class GpuTexturesTest : public ::testing::Test {
protected:
  GPU gpu;

  void SetUp() override { gpu.reset(); }
};

TEST_F(GpuTexturesTest, TexturedTriangle4BitWithCLUT) {
  // Disable Dithering explicitly for reliable color hex match
  gpu.writeGP0(0xE1000000);

  // Setup CLUT at 0, 480 (CLUT x=0, y=480) -> CLUT code = (480 << 6) | (0 >> 4)
  // = 0x7800 CLUT is 16 colors. We'll set color 0 = transparent, color 1 =
  // 0xAA55
  gpu.writeGP0(0xA0000000);      // CPU to VRAM
  gpu.writeGP0((480 << 16) | 0); // Y=480, X=0
  gpu.writeGP0((1 << 16) |
               8); // H=1, W=8 (16 colors = 16 16-bit words = 8 32-bit words)
  gpu.writeGP0(0xAA550000); // P1=0xAA55 (idx 1), P0=0x0000 (idx 0)
  gpu.writeGP0(0);          // the rest 0
  gpu.writeGP0(0);
  gpu.writeGP0(0);
  gpu.writeGP0(0);
  gpu.writeGP0(0);
  gpu.writeGP0(0);
  gpu.writeGP0(0);

  // Setup Texture Page at X=64 (TPage=1, base 64, 4-bit) (TPage code 0x01)
  gpu.writeGP0(0xA0000000);     // CPU to VRAM
  gpu.writeGP0((0 << 16) | 64); // Y=0, X=64
  gpu.writeGP0((1 << 16) | 1);  // H=1, W=1 (2 words, 4 pixels)
  gpu.writeGP0(0x00000100); // Pixel 0 = idx 0, Pixel 1 = idx 1, Pixel 2 = idx
                            // 0, Pixel 3 = idx 0
  // Note: 0x0100 is 0000 0001 0000 0000 -> Wait, little endian 4-bit indices.
  // 0x0100 has 1 at the 8th bit, meaning it's the 3rd nibble (Pixel 2).
  // Wait, let's just make it 0x00000010 -> Pixel 1 = idx 1

  // Actually, write a block of entirely index 1: 0x11111111 0x11111111
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0((0 << 16) | 64);
  gpu.writeGP0((10 << 16) |
               5); // 10 high by 20 pixels wide (4-bit -> 5 32-bit words wide)
  for (int i = 0; i < 50; i++)
    gpu.writeGP0(0x11111111);

  // Draw Textured Triangle (0x24)
  // V0: 10,10. UV: 0,0. CLUT: 0x7800
  // V1: 20,10. UV: 10,0. TPage: 0x0001 (4-bit, base 64,0)
  // V2: 10,20. UV: 0,10.
  gpu.writeGP0(0x24808080); // 0x80 per channel: modulation is identity
  gpu.writeGP0((10 << 16) | 10);
  gpu.writeGP0((0x7800 << 16) | (0 << 8) | 0);
  gpu.writeGP0((10 << 16) | 20);
  gpu.writeGP0((0x0001 << 16) | (0 << 8) | 10);
  gpu.writeGP0((20 << 16) | 10);
  gpu.writeGP0((10 << 8) | 0);

  const auto *vram = gpu.getVRAM();
  EXPECT_EQ(vram[10 * 1024 + 10].raw, 0xAA55);
}

// Flat textured polygons (GP0 24h-2Fh): modulation by the command colour, and
// semi-transparency (psx-spx "Semi-transparency"): only texels with bit 15 set
// blend, and the mode comes from the polygon's own Texpage attribute.  The
// rasterizer ignored both, so a semi-transparent fog layer drawn this way came
// out opaque and covered the scene.
namespace {
// 15-bit texture page at X=64 (Texpage: X base 1, depth 2), optional mode.
constexpr uint16_t tpage15(uint16_t semiMode) {
  return static_cast<uint16_t>(0x0101 | (semiMode << 5));
}

void putTexel(GPU &gpu, uint16_t texel) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0((0 << 16) | 64);
  gpu.writeGP0((16 << 16) | 16);
  for (int i = 0; i < 16 * 16 / 2; ++i)
    gpu.writeGP0((static_cast<uint32_t>(texel) << 16) | texel);
}

void putBackground(GPU &gpu, uint16_t color) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0((0 << 16) | 0);
  gpu.writeGP0((32 << 16) | 32);
  for (int i = 0; i < 32 * 32 / 2; ++i)
    gpu.writeGP0((static_cast<uint32_t>(color) << 16) | color);
}

// Triangle covering (2,2)-(12,2)-(2,12), sampling the uniform texel block.
void drawTri(GPU &gpu, uint32_t opcodeAndColor, uint16_t tpage) {
  gpu.writeGP0(opcodeAndColor);
  gpu.writeGP0((2 << 16) | 2);
  gpu.writeGP0(0);
  gpu.writeGP0((2 << 16) | 12);
  gpu.writeGP0((static_cast<uint32_t>(tpage) << 16) | 10);
  gpu.writeGP0((12 << 16) | 2);
  gpu.writeGP0(10 << 8);
}

uint16_t pixel(const GPU &gpu, int x, int y) { return gpu.getVRAM()[y * 1024 + x].raw; }
} // namespace

TEST_F(GpuTexturesTest, FlatTexturedTriangleModulatesByCommandColour) {
  gpu.writeGP0(0xE1000000); // no dither
  putTexel(gpu, 0x001F);    // red 31
  drawTri(gpu, 0x24000040, tpage15(0)); // red 0x40 = half brightness
  EXPECT_EQ(pixel(gpu, 4, 4), 0x000F);
}

// psx-spx: (texel * colour) / 0x80 with the full 8-bit colour. Cut to 5 bits
// first, 0x87 became 0x80 and left the texel unchanged.
TEST_F(GpuTexturesTest, FlatTexturedTriangleModulatesWithTheFull8BitColour) {
  gpu.writeGP0(0xE1000000);             // no dither
  putTexel(gpu, 0x0018);                // red 24 (192)
  drawTri(gpu, 0x24878787, tpage15(0)); // 192 * 0x87 / 0x80 = 202: red 25
  EXPECT_EQ(pixel(gpu, 4, 4), 0x0019);
}

TEST_F(GpuTexturesTest, SemiTransparentTexelBlendsWithTexpageMode) {
  gpu.writeGP0(0xE1000000); // E1 says mode 0 (average) ...
  putBackground(gpu, 0x0010);
  putTexel(gpu, 0x8010);    // red 16, semi-transparency flag set
  drawTri(gpu, 0x27000000, tpage15(1)); // ... the polygon says B+F, raw
  EXPECT_EQ(pixel(gpu, 4, 4), 0x801F) << "16 + 16 clamped to 31; the texel's bit 15 is kept";
}

TEST_F(GpuTexturesTest, TexelWithoutFlagIsOpaqueInSemiTransparentCommand) {
  gpu.writeGP0(0xE1000000);
  putBackground(gpu, 0x7C00); // blue
  putTexel(gpu, 0x0010);      // red 16, no semi-transparency flag
  drawTri(gpu, 0x27000000, tpage15(1));
  EXPECT_EQ(pixel(gpu, 4, 4), 0x0010) << "written as-is";
}

// Dither "off" (F2) overrides the game's dither bit: a Gouraud triangle drawn
// with dithering on comes out as one exact colour.
TEST_F(GpuTexturesTest, DeditherIgnoresTheGameDitherBit) {
  auto draw = [&] {
    gpu.reset();
    gpu.writeGP0(0xE1000200);                  // dither on
    gpu.writeGP0(0xE3000000);                  // draw area 0,0 ..
    gpu.writeGP0(0xE4000000 | (63 << 10) | 63); // .. 63,63
    gpu.writeGP0(0x30404040);                  // Gouraud triangle, grey
    gpu.writeGP0(0x00000000);
    gpu.writeGP0(0x00404040);
    gpu.writeGP0(0x00000020);
    gpu.writeGP0(0x00404040);
    gpu.writeGP0(0x00200000);
  };
  draw();
  EXPECT_NE(pixel(gpu, 1, 1), pixel(gpu, 2, 1)) << "game dithering visible";
  gpu.setDither(DitherMode::Off);
  draw();
  EXPECT_EQ(pixel(gpu, 1, 1), pixel(gpu, 2, 1));
  EXPECT_EQ(pixel(gpu, 1, 1), pixel(gpu, 3, 2));
}

// Dithering only applies to shaded or modulated primitives (psx-spx).
TEST_F(GpuTexturesTest, FlatUntexturedPrimitivesAreNeverDithered) {
  gpu.writeGP0(0xE1000200); // dither on
  gpu.writeGP0(0xE3000000);
  gpu.writeGP0(0xE4000000 | (63 << 10) | 63);
  gpu.writeGP0(0x20404040); // flat triangle, grey
  gpu.writeGP0(0x00000000);
  gpu.writeGP0(0x00000020);
  gpu.writeGP0(0x00200000);
  EXPECT_EQ(pixel(gpu, 1, 1), pixel(gpu, 2, 1));
  EXPECT_EQ(pixel(gpu, 1, 1), pixel(gpu, 3, 2));
}

TEST_F(GpuTexturesTest, DitherWorksOnTheEightBitColour) {
  // Grey 0x46 = 70 is 15-bit level 8 (64..71). Dither offsets of +2 or more
  // reach 72 = level 9 and -4..-1 stay at 8, so both levels must appear.
  gpu.writeGP0(0xE1000200);
  gpu.writeGP0(0xE3000000);
  gpu.writeGP0(0xE4000000 | (63 << 10) | 63);
  gpu.writeGP0(0x30464646);
  gpu.writeGP0(0x00000000);
  gpu.writeGP0(0x00464646);
  gpu.writeGP0(0x00000020);
  gpu.writeGP0(0x00464646);
  gpu.writeGP0(0x00200000);
  int brighter = 0, darker = 0;
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 4; ++x) {
      const int r = pixel(gpu, 4 + x, 4 + y) & 0x1F;
      brighter += r == 9;
      darker += r == 8;
    }
  EXPECT_GT(brighter, 0) << "the old code could only darken";
  EXPECT_GT(darker, 0);
}

// GP0(E6h) mask bits.
TEST_F(GpuTexturesTest, MaskBitsForceAndProtect) {
  gpu.writeGP0(0xE1000000);
  gpu.writeGP0(0xE3000000);
  gpu.writeGP0(0xE4000000 | (63 << 10) | 63);
  auto tri = [&](uint32_t colour) {
    gpu.writeGP0(0x20000000 | colour);
    gpu.writeGP0(0x00000000);
    gpu.writeGP0(0x00000020);
    gpu.writeGP0(0x00200000);
  };
  gpu.writeGP0(0xE6000001); // set mask while drawing
  tri(0x0000F8);            // red
  EXPECT_EQ(pixel(gpu, 2, 2), 0x801F);
  gpu.writeGP0(0xE6000002); // check mask: protected pixels stay
  tri(0xF80000);            // blue
  EXPECT_EQ(pixel(gpu, 2, 2), 0x801F);
  EXPECT_EQ(gpu.readGPUSTAT() & (3u << 11), 2u << 11);
  gpu.writeGP0(0xE6000000);
  tri(0xF80000);
  EXPECT_EQ(pixel(gpu, 2, 2), 0x7C00);
}

// Vagrant Story's map screen (MENU5.PRG renderScreen/darkenBackground,
// rood-reverse names). Each frame the main menu redraws its background
// opaquely, then MENU5 sends GP0(E6h)=1 (set mask) and copies the previous
// frame (the other display buffer) over it with two raw, semi-transparent
// 15-bit sprites before drawing the map. A copied texel blends (B/2 + F/2)
// only if its bit 15 is set, and the mask bit is what sets it, so an old map
// line fades out over a few frames. Without the mask bit the copy is opaque
// and every old map line stays: the "tracers" of the 2026-12-06 play test,
// from before GP0(E6h) was implemented.
namespace {
void mapScreenFrame(GPU &gpu, int frame, int mapX, bool setMask) {
  const uint32_t dst = (frame & 1) ? 64 : 0, src = 64 - dst;
  gpu.writeGP0(0xE3000000 | dst);
  gpu.writeGP0(0xE4000000 | (7 << 10) | (dst + 63));
  gpu.writeGP0(0xE5000000 | dst);
  gpu.writeGP0(setMask ? 0xE6000001 : 0xE6000000);
  gpu.writeGP0(0x60080808); // background, opaque
  gpu.writeGP0(0);
  gpu.writeGP0((8 << 16) | 64);
  gpu.writeGP0(0xE1000000 | (2 << 7) | (src / 64)); // 15-bit page, B/2+F/2
  gpu.writeGP0(0x67808080); // raw semi-transparent sprite: the previous frame
  gpu.writeGP0(0);
  gpu.writeGP0(0);
  gpu.writeGP0((8 << 16) | 64);
  gpu.writeGP0(0x60F8F8F8); // the map: a white bar
  gpu.writeGP0(static_cast<uint32_t>(mapX));
  gpu.writeGP0((8 << 16) | 4);
}
int red(const GPU &gpu, int frame, int x) {
  return pixel(gpu, ((frame & 1) ? 64 : 0) + x, 4) & 0x1F;
}
} // namespace

TEST_F(GpuTexturesTest, MapScreenTrailsFadeWithTheMaskBit) {
  mapScreenFrame(gpu, 0, 8, true);
  ASSERT_EQ(red(gpu, 0, 8), 31);
  int last = 31;
  for (int f = 1; f <= 6; ++f) { // the map has moved on to x=40
    mapScreenFrame(gpu, f, 40, true);
    if (last > 1) // halves each frame (31, 16, 8, 4, 2, 1) down to the background
      EXPECT_LT(red(gpu, f, 8), last) << "frame " << f;
    last = red(gpu, f, 8);
    EXPECT_EQ(red(gpu, f, 40), 31);
  }
  EXPECT_EQ(red(gpu, 6, 8), 1) << "back to the background";
  EXPECT_EQ(pixel(gpu, 8, 4) & 0x8000, 0x8000) << "everything drawn carries the mask bit";
}

TEST_F(GpuTexturesTest, MapScreenCopyIsOpaqueWithoutTheMaskBit) {
  mapScreenFrame(gpu, 0, 8, false);
  for (int f = 1; f <= 6; ++f)
    mapScreenFrame(gpu, f, 40, false);
  EXPECT_EQ(red(gpu, 6, 8), 31) << "the old bar is copied forward unchanged";
}
