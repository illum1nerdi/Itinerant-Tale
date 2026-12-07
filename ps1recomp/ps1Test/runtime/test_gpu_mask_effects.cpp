// GP0(E6h) mask bits on the paths the primitive tests don't cover (fills and
// both transfer directions), and the framebuffer effect Vagrant Story builds
// on them (docs/notes/framebuffer-effects.md). psx-spx: "GP0(E6h) Mask Bit
// Setting", "GP0(02h) Fill Rectangle in VRAM", "VRAM to VRAM Copy".
#include "runtime/gpu/gpu.h"
#include <gtest/gtest.h>

using namespace ps1::gpu;

namespace {
uint16_t pixel(const GPU &gpu, int x, int y) { return gpu.getVRAM()[y * 1024 + x].raw; }

void drawArea(GPU &gpu, int x, int y, int w, int h) {
  gpu.writeGP0(0xE3000000 | (y << 10) | x);
  gpu.writeGP0(0xE4000000 | ((y + h - 1) << 10) | (x + w - 1));
  gpu.writeGP0(0xE5000000 | (y << 11) | x);
}

void flatRect(GPU &gpu, uint32_t colour, int x, int y, int w, int h) {
  gpu.writeGP0(0x60000000 | colour);
  gpu.writeGP0((y << 16) | x);
  gpu.writeGP0((h << 16) | w);
}

void cpuWrite(GPU &gpu, int x, int y, uint16_t p0, uint16_t p1) {
  gpu.writeGP0(0xA0000000);
  gpu.writeGP0((y << 16) | x);
  gpu.writeGP0((1 << 16) | 2);
  gpu.writeGP0(p0 | (p1 << 16));
}
} // namespace

class GpuMaskEffectsTest : public ::testing::Test {
protected:
  GPU gpu;
  void SetUp() override {
    gpu.reset();
    gpu.writeGP0(0xE1000000); // no dither
    drawArea(gpu, 0, 0, 1024, 512);
  }
};

// Fills ignore the mask bits: they overwrite a protected pixel and never set
// bit 15.
TEST_F(GpuMaskEffectsTest, FillIgnoresMaskCheckAndSet) {
  gpu.writeGP0(0xE6000001);
  flatRect(gpu, 0x0000F8, 0, 0, 16, 1); // red with the mask bit
  ASSERT_EQ(pixel(gpu, 3, 0), 0x801F);
  gpu.writeGP0(0xE6000003); // set and check
  gpu.writeGP0(0x02F80000); // fill blue
  gpu.writeGP0(0);
  gpu.writeGP0((1 << 16) | 16);
  EXPECT_EQ(pixel(gpu, 3, 0), 0x7C00);
}

// Fills ignore the drawing area and the drawing offset.
TEST_F(GpuMaskEffectsTest, FillIgnoresDrawAreaAndOffset) {
  drawArea(gpu, 64, 64, 16, 16);
  gpu.writeGP0(0x020000F8);
  gpu.writeGP0((2 << 16) | 32);
  gpu.writeGP0((1 << 16) | 16);
  EXPECT_EQ(pixel(gpu, 32, 2), 0x001F);
  EXPECT_EQ(pixel(gpu, 47, 2), 0x001F);
  EXPECT_EQ(pixel(gpu, 96, 66), 0);
}

// VRAM-to-VRAM copies obey both mask bits.
TEST_F(GpuMaskEffectsTest, VramCopyObeysMaskBits) {
  cpuWrite(gpu, 0, 0, 0x001F, 0x03E0);   // source
  cpuWrite(gpu, 16, 0, 0x8000, 0x0000);  // destination: first pixel protected
  gpu.writeGP0(0xE6000002);              // check
  gpu.writeGP0(0x80000000);
  gpu.writeGP0(0);
  gpu.writeGP0(16);
  gpu.writeGP0((1 << 16) | 2);
  EXPECT_EQ(pixel(gpu, 16, 0), 0x8000) << "protected pixel kept";
  EXPECT_EQ(pixel(gpu, 17, 0), 0x03E0);
  gpu.writeGP0(0xE6000001); // set
  gpu.writeGP0(0x80000000);
  gpu.writeGP0(0);
  gpu.writeGP0(32);
  gpu.writeGP0((1 << 16) | 2);
  EXPECT_EQ(pixel(gpu, 32, 0), 0x801F);
  EXPECT_EQ(pixel(gpu, 33, 0), 0x83E0);
}

// CPU-to-VRAM transfers obey both mask bits.
TEST_F(GpuMaskEffectsTest, CpuToVramObeysMaskBits) {
  cpuWrite(gpu, 0, 0, 0x8000, 0x0000);
  gpu.writeGP0(0xE6000003);
  cpuWrite(gpu, 0, 0, 0x001F, 0x001F);
  EXPECT_EQ(pixel(gpu, 0, 0), 0x8000) << "protected pixel kept";
  EXPECT_EQ(pixel(gpu, 1, 0), 0x801F) << "written with the mask bit";
}

// Vagrant Story's glow (cutscene after the first fight, GP0 capture): the
// draw area moves to an offscreen 320x224 buffer at (704,256), which is
// cleared with an opaque black rectangle (0x0000: a transparent texel), and
// the glowing objects are drawn there with GP0(E6h)=1. Back in the frame, the
// buffer is drawn as 15-bit sprites: once opaque at colour 0x60, then
// semi-transparent and offset (B/2+F/2 at -2,-2 and B+F/4 at +2,+2). Only the
// masked texels draw at all, and only they blend: the rest of the frame
// stays as it was.
TEST_F(GpuMaskEffectsTest, OffscreenGlowCompositesOnlyMaskedTexels) {
  drawArea(gpu, 704, 256, 32, 32);
  gpu.writeGP0(0xE6000000);
  flatRect(gpu, 0x000000, 0, 0, 32, 32); // clear: transparent texels
  gpu.writeGP0(0xE6000001);
  flatRect(gpu, 0x0000F8, 4, 4, 4, 4); // a glowing object, masked
  gpu.writeGP0(0xE6000000);
  ASSERT_EQ(pixel(gpu, 704 + 4, 256 + 4), 0x801F);
  ASSERT_EQ(pixel(gpu, 704 + 2, 256 + 2), 0x0000);

  drawArea(gpu, 0, 0, 64, 64);
  flatRect(gpu, 0x404040, 0, 0, 64, 64); // the frame: grey 8,8,8
  const uint32_t page = 0xE1000000 | (2 << 7) | (1 << 4) | (704 / 64);
  auto sprite = [&](uint32_t op, int x, int y) {
    gpu.writeGP0(op | 0x606060);
    gpu.writeGP0((y << 16) | (x & 0xFFFF));
    gpu.writeGP0(0);
    gpu.writeGP0((32 << 16) | 32);
  };
  gpu.writeGP0(page);
  sprite(0x64000000, 0, 0); // opaque pass
  // 248 * 0x60 / 0x80 = 186: red 23, bit 15 from the texel.
  EXPECT_EQ(pixel(gpu, 5, 5), 0x8017);
  EXPECT_EQ(pixel(gpu, 2, 2), 0x2108) << "black texels are transparent";

  gpu.writeGP0(page | (3 << 5));
  sprite(0x66000000, 2, 2); // B + F/4 at +2,+2
  // Over the glow: 184 + 46 = 230 (red 28).
  EXPECT_EQ(pixel(gpu, 6, 6), 0x801C);
  // Over the grey: red 64 + 46 = 110 (13), green and blue stay 8.
  EXPECT_EQ(pixel(gpu, 9, 9), 0x8000 | 13 | (8 << 5) | (8 << 10));
  EXPECT_EQ(pixel(gpu, 12, 12), 0x2108);
}
