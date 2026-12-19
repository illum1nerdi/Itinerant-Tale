// Widescreen, increments 6 and 7 (docs/notes/hardware-renderer.md): GTE
// output tags tell 3D primitives from 2D ones, and a display-only wide
// buffer shows 3D at its unsqueezed X with 2D centred. VRAM stays the 4:3
// picture the game drew.
#include "runtime/gpu/display_layout.h"
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/vram_dump.h"
#include "runtime/gpu/widescreen.h"
#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <vector>

using namespace ps1::gpu;

namespace {
uint32_t xy(int x, int y) { return (static_cast<uint32_t>(y) << 16) | (x & 0xFFFF); }

void drawArea(GPU &gpu, int x, int y, int w, int h) {
  gpu.writeGP0(0xE3000000 | (y << 10) | x);
  gpu.writeGP0(0xE4000000 | ((y + h - 1) << 10) | (x + w - 1));
  gpu.writeGP0(0xE5000000 | (y << 11) | x); // offset = the area's origin
}

void flatTri(GPU &gpu, uint32_t colour, uint32_t v0, uint32_t v1, uint32_t v2) {
  gpu.writeGP0(0x20000000u | colour);
  gpu.writeGP0(v0);
  gpu.writeGP0(v1);
  gpu.writeGP0(v2);
}

void flatRect(GPU &gpu, uint32_t colour, int x, int y, int w, int h) {
  gpu.writeGP0(0x60000000 | colour);
  gpu.writeGP0(xy(x, y));
  gpu.writeGP0(xy(w, h));
}

// The wide snapshot's 15-bit sample at logical (x, y) (scale n), or ~0 when
// the snapshot has no wide frame.
uint32_t wideAt(const GPU &gpu, int x, int y) {
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> tc;
  std::shared_ptr<const HiResFrame> f;
  gpu.copyDisplaySnapshot(vram, ds, tc, f);
  if (!f || !f->direct)
    return ~0u;
  return f->pix[static_cast<size_t>(y) * f->n * f->w * f->n + static_cast<size_t>(x) * f->n];
}

constexpr uint16_t kRed = 0x001F, kGreen = 0x03E0;
} // namespace

class GpuWidescreenTest : public ::testing::Test {
protected:
  GPU gpu;
  void SetUp() override { gtetag::clear(); }
  void TearDown() override {
    gtetag::setOn(false);
    gtetag::setSqueeze(1, 1);
    gtetag::clear();
  }
  // The game's double buffers at (0,0) and (0,256), as Vagrant Story's.
  void start(int scale = 1) {
    gpu.reset();
    gpu.setInternalRes(scale);
    gpu.setWidescreen(428);
    gpu.writeGP1(0x03000000);           // display on
    gpu.writeGP1(0x05000000);           // (0,0) shown once: it gets a slot
    gpu.writeGP1(0x05000000 | (256 << 10)); // shows (0,256)
    drawArea(gpu, 0, 0, 320, 240);      // draws (0,0)
  }
  void flip() { gpu.writeGP1(0x05000000); } // shows (0,0)
};

TEST(GteTags, RecordLookupAgeAndElevenBits) {
  gtetag::clear();
  int32_t ox = 0;
  EXPECT_FALSE(gtetag::lookup(xy(10, 20), ox));
  gtetag::record(xy(10, 20), 33);
  ASSERT_TRUE(gtetag::lookup(xy(10, 20), ox));
  EXPECT_EQ(ox, 33);
  // The GPU reads 11 bits: a sign-extended or masked copy is the same vertex.
  gtetag::record(xy(-5, 7), -9);
  EXPECT_TRUE(gtetag::lookup(xy(-5, 7) & 0x07FF07FFu, ox));
  EXPECT_EQ(ox, -9);
  for (int i = 0; i < 8; ++i)
    gtetag::tick();
  EXPECT_TRUE(gtetag::lookup(xy(10, 20), ox));
  gtetag::tick();
  EXPECT_FALSE(gtetag::lookup(xy(10, 20), ox)); // too old
  gtetag::clear();
}

TEST(Widescreen, AspectNamesAndWidths) {
  AspectRatio a{};
  ASSERT_TRUE(parseAspect("16:9", a));
  EXPECT_EQ(a, AspectRatio::R16_9);
  EXPECT_EQ(aspectWideWidth(a), 428);
  ASSERT_TRUE(parseAspect(" 21x9", a));
  EXPECT_EQ(aspectWideWidth(a), 568);
  ASSERT_TRUE(parseAspect("16:10", a));
  EXPECT_EQ(aspectWideWidth(a), 384);
  ASSERT_TRUE(parseAspect("4:3", a));
  EXPECT_EQ(aspectWideWidth(a), 320);
  EXPECT_FALSE(parseAspect("stretch", a));
  EXPECT_STREQ(aspectName(AspectRatio::R16_10), "16:10");
}

// The point of keeping VRAM authoritative: whatever widescreen draws into the
// wide buffer, VRAM gets exactly the game's own commands.
TEST_F(GpuWidescreenTest, VramIsIdenticalWithAndWithoutTheWideBuffer) {
  GPU plain;
  plain.reset();
  plain.writeGP1(0x03000000);
  plain.writeGP1(0x05000000 | (256 << 10));
  drawArea(plain, 0, 0, 320, 240);
  start();
  gtetag::setOn(true);
  gtetag::record(xy(40, 10), 20);
  gtetag::record(xy(200, 30), 230);
  gtetag::record(xy(90, 150), 75);
  for (GPU *g : {&plain, &gpu}) {
    flatTri(*g, 0x0000F8, xy(40, 10), xy(200, 30), xy(90, 150));
    flatRect(*g, 0x00F800, 5, 5, 30, 12);
    g->writeGP0(0x02000000 | 0x404040); // a fill
    g->writeGP0(xy(100, 100));
    g->writeGP0(xy(16, 8));
  }
  EXPECT_EQ(std::memcmp(plain.getVRAM(), gpu.getVRAM(), GPU::VRAM_WIDTH * GPU::VRAM_HEIGHT * 2),
            0);
}

TEST_F(GpuWidescreenTest, TwoDStaysCentredAndThreeDUnsqueezes) {
  start();
  gtetag::setOn(true);
  // A clear across the buffer covers the margins too.
  gpu.writeGP0(0x02000000);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(320, 240));
  // 3D: the GTE produced these words (squeezed) from these X values.
  gtetag::record(xy(100, 50), 50);
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  EXPECT_TRUE(gpu.lastPrimitiveWas3D());
  // 2D: a message box in the middle, and HUD pieces in the top corners.
  flatRect(gpu, 0x00F800, 140, 120, 20, 10);
  EXPECT_FALSE(gpu.lastPrimitiveWas3D());
  flatRect(gpu, 0x00F800, 10, 10, 20, 10);  // top-left (HP)
  flatRect(gpu, 0x00F800, 290, 10, 20, 10); // top-right (BATTLE MODE)
  flip();
  gpu.snapshotDisplayBuffer();
  const int m = (428 - 320) / 2;
  // Centred: its 4:3 position plus the margin.
  EXPECT_EQ(wideAt(gpu, 140 + m, 120), kGreen);
  EXPECT_EQ(wideAt(gpu, 159 + m, 129), kGreen);
  EXPECT_EQ(wideAt(gpu, 139 + m, 120), 0u);
  // Anchored: the same padding from the wide picture's edges.
  EXPECT_EQ(wideAt(gpu, 10, 10), kGreen);
  EXPECT_EQ(wideAt(gpu, 9, 10), 0u);
  EXPECT_EQ(wideAt(gpu, 428 - 11, 10), kGreen);
  EXPECT_EQ(wideAt(gpu, 428 - 10, 10), 0u);
  // The triangle from its unsqueezed X: 50..130 wide at the top.
  EXPECT_EQ(wideAt(gpu, 51 + m, 51), kRed);
  EXPECT_EQ(wideAt(gpu, 125 + m, 51), kRed);
  EXPECT_EQ(wideAt(gpu, 135 + m, 51), 0u);
  // VRAM keeps the squeezed triangle (100..140).
  EXPECT_EQ(gpu.getVRAM()[51 * 1024 + 101].raw, kRed);
  EXPECT_EQ(gpu.getVRAM()[51 * 1024 + 95].raw, 0u);
}

// The bottom-right corner is the minimap's, but a menu row can reach it: with a
// main-game row list COMMAND's SETTINGS is at y 146. Its bar (a 126 x 12
// gouraud quad) stays with its label and shadow; a minimap piece still moves.
TEST_F(GpuWidescreenTest, LowMenuRowBarStaysCentredMinimapPieceMoves) {
  start();
  gtetag::setOn(true);
  gpu.writeGP0(0x02000000);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(320, 240));
  gtetag::record(xy(100, 50), 50); // (a 3D piece makes it a wide frame)
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  for (const auto &[x, y, w, h] : {std::array{194, 146, 126, 12}, std::array{250, 180, 40, 30}}) {
    gpu.writeGP0(0x38000000 | 0x00F800); // a gouraud quad of one colour
    gpu.writeGP0(xy(x, y));
    gpu.writeGP0(0x00F800);
    gpu.writeGP0(xy(x + w, y));
    gpu.writeGP0(0x00F800);
    gpu.writeGP0(xy(x, y + h));
    gpu.writeGP0(0x00F800);
    gpu.writeGP0(xy(x + w, y + h));
  }
  flip();
  gpu.snapshotDisplayBuffer();
  const int m = (428 - 320) / 2;
  EXPECT_EQ(wideAt(gpu, 194 + m, 150), kGreen);
  EXPECT_EQ(wideAt(gpu, 319 + m, 150), kGreen);
  EXPECT_EQ(wideAt(gpu, 321 + m, 150), 0u);
  EXPECT_EQ(wideAt(gpu, 252 + m, 190), 0u); // the minimap's piece: at the edge
  EXPECT_EQ(wideAt(gpu, 252 + 2 * m, 190), kGreen);
}

// A cinematic has no HUD (docs/notes/widescreen-cutscenes.md, D1): 2D pieces
// near its top corners (the sky's tile mosaic) stay centred, so neighbouring
// tiles still touch. In the field they anchor to the picture's corners.
TEST_F(GpuWidescreenTest, CinematicTopCornerPiecesStayCentred) {
  start();
  gtetag::setOn(true);
  gpu.setCutscene(true);
  gpu.writeGP0(0x02000000);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(320, 240));
  gtetag::record(xy(100, 50), 50); // (a 3D piece makes it a wide frame)
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  flatRect(gpu, 0x00F800, 10, 10, 20, 10);  // top-left
  flatRect(gpu, 0x00F800, 290, 10, 20, 10); // top-right
  flip();
  gpu.snapshotDisplayBuffer();
  const int m = (428 - 320) / 2;
  EXPECT_EQ(wideAt(gpu, 10 + m, 10), kGreen);
  EXPECT_EQ(wideAt(gpu, 10, 10), 0u);
  EXPECT_EQ(wideAt(gpu, 290 + m, 10), kGreen);
  EXPECT_EQ(wideAt(gpu, 428 - 11, 10), 0u);
}

// A black credits or text page (docs/notes/widescreen-cutscenes.md, D2): in a
// cinematic, a frame whose 4:3 picture is almost all black shows only what the
// 4:3 picture shows, so 3D that lands in the margins (the backdrop strip's
// stale tiles) is black, and the glyphs stay.
TEST_F(GpuWidescreenTest, BlackCinematicPageKeepsBlackMargins) {
  start();
  gtetag::setOn(true);
  gpu.writeGP0(0x02000000); // the clear
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(320, 240));
  // 3D whose unsqueezed X (-30..-10) is in the left margin: the 4:3 picture
  // has only the squeezed sliver at x 4..14.
  gtetag::record(xy(4, 50), -30);
  gtetag::record(xy(14, 50), -10);
  gtetag::record(xy(4, 70), -30);
  flatTri(gpu, 0x0000F8, xy(4, 50), xy(14, 50), xy(4, 70));
  EXPECT_TRUE(gpu.lastPrimitiveWas3D());
  // 3D whose unsqueezed X is in the centre but whose squeezed 4:3 words are
  // elsewhere: the centre of a black cinematic frame is left alone.
  gtetag::record(xy(30, 150), 150);
  gtetag::record(xy(40, 150), 170);
  gtetag::record(xy(30, 160), 150);
  flatTri(gpu, 0x0000F8, xy(30, 150), xy(40, 150), xy(30, 160));
  flatRect(gpu, 0x00F800, 140, 120, 20, 10); // a "glyph" in the middle
  flip();
  const int m = (428 - 320) / 2;
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(wideAt(gpu, 28, 52), kRed); // not a cinematic: the margin keeps it
  gpu.setCutscene(true);
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(wideAt(gpu, 28, 52), 0u);
  EXPECT_EQ(wideAt(gpu, 150 + m, 125), kGreen);
  EXPECT_EQ(wideAt(gpu, 152 + m, 151), kRed);
  // A frame that is not mostly black keeps its margins in a cinematic too.
  gpu.writeGP1(0x05000000 | (256 << 10));
  drawArea(gpu, 0, 0, 320, 240);
  gpu.writeGP0(0x02000000 | 0x404040);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(320, 240));
  gtetag::record(xy(4, 50), -30);
  gtetag::record(xy(14, 50), -10);
  gtetag::record(xy(4, 70), -30);
  flatTri(gpu, 0x0000F8, xy(4, 50), xy(14, 50), xy(4, 70));
  flip();
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(wideAt(gpu, 28, 52), kRed);
}

TEST_F(GpuWidescreenTest, AFrameWithoutThreeDIsFourThree) {
  start();
  gtetag::setOn(true);
  flatRect(gpu, 0x00F800, 10, 10, 20, 10);
  flip();
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(wideAt(gpu, 70, 15), ~0u); // no wide frame: the presenters pillarbox
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0, scale = 0;
  composePresentSnapshot(gpu, vram, ds, rgb, w, h, scale);
  EXPECT_EQ(w, 320u);
  EXPECT_EQ(scale, 1u);
}

TEST_F(GpuWidescreenTest, WidePictureAtTwoX) {
  start(2);
  gtetag::setOn(true);
  gtetag::record(xy(100, 50), 50);
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  flip();
  gpu.snapshotDisplayBuffer();
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0, scale = 0;
  composePresentSnapshot(gpu, vram, ds, rgb, w, h, scale);
  EXPECT_EQ(scale, 2u);
  EXPECT_EQ(w, 856u); // 428 x 2
  EXPECT_EQ(h, 480u);
  EXPECT_EQ(wideAt(gpu, 125 + 54, 51), kRed);
}

TEST_F(GpuWidescreenTest, OverlayTintsThreeDGreenAndTwoDMagenta) {
  gpu.reset();
  gpu.setTagOverlay(true);
  gpu.writeGP1(0x03000000);
  drawArea(gpu, 0, 0, 320, 240);
  gtetag::record(xy(100, 50), 100);
  gtetag::record(xy(140, 50), 140);
  gtetag::record(xy(100, 90), 100);
  flatTri(gpu, 0x000000, xy(100, 50), xy(140, 50), xy(100, 90)); // black, 3D
  flatTri(gpu, 0x000000, xy(10, 10), xy(40, 10), xy(10, 40));    // black, 2D
  gpu.snapshotDisplayBuffer();
  const Color16 *d = gpu.getDisplayVRAM();
  EXPECT_EQ(d[52 * 1024 + 102].raw, 15u << 5);             // green
  EXPECT_EQ(d[12 * 1024 + 12].raw, 15u | (15u << 10));     // magenta
  EXPECT_EQ(gpu.getVRAM()[52 * 1024 + 102].raw, 0u);       // VRAM untouched
  gpu.setTagOverlay(false);
}

namespace {
// The snapshot's picture width (0: no N x / wide frame, the 1x 4:3 picture).
uint32_t frameWidth(const GPU &gpu) {
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> tc;
  std::shared_ptr<const HiResFrame> f;
  gpu.copyDisplaySnapshot(vram, ds, tc, f);
  return f && f->direct ? f->w : 0;
}
} // namespace

// Full-screen menus (user decision, 2026-12-07): pillarboxed 4:3. The GTE
// stops squeezing, so the game's own picture is right, and the HUD corners
// stay where the game put them.
TEST_F(GpuWidescreenTest, PillarboxStopsTheSqueezeAndShowsFourThree) {
  start();
  gtetag::setOn(true);
  EXPECT_NE(gtetag::g_squeezeNum, gtetag::g_squeezeDen);
  gpu.setPillarbox(true);
  EXPECT_EQ(gtetag::g_squeezeNum, gtetag::g_squeezeDen);
  gtetag::record(xy(100, 50), 100); // projected without the squeeze
  gtetag::record(xy(140, 50), 140);
  gtetag::record(xy(100, 90), 100);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  EXPECT_TRUE(gpu.lastPrimitiveWas3D());
  flip();
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(frameWidth(gpu), 0u); // VRAM's own 4:3 picture
  gpu.setPillarbox(false);
  EXPECT_NE(gtetag::g_squeezeNum, gtetag::g_squeezeDen);
}

// The cut never shows a squeezed frame: one drawn squeezed before a menu
// opened stays wide, and a menu frame copying it (the framebuffer as a
// texture) shows the unsqueezed copy, cropped to 4:3.
TEST_F(GpuWidescreenTest, MenuFrameCopiesTheWidePictureUnsqueezed) {
  start();
  gtetag::setOn(true);
  gpu.writeGP0(0x02000000); // clear (0,0), margins too
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(320, 240));
  gtetag::record(xy(100, 50), 50); // squeezed words, unsqueezed X
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  gpu.setPillarbox(true); // the menu opens: (0,0) was drawn squeezed
  flip();
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(frameWidth(gpu), 428u);
  // The menu's first frame, into (0,256): (0,0) redrawn as raw 15-bit
  // sprites (tpage (0,0) 256 wide, then (256,0) 64 wide).
  drawArea(gpu, 0, 256, 320, 240);
  gpu.writeGP0(0xE1000100); // 15-bit, page (0,0)
  gpu.writeGP0(0x65808080);
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(0x00000000); // uv (0,0)
  gpu.writeGP0(xy(256, 224));
  gpu.writeGP0(0xE1000104); // page (256,0)
  gpu.writeGP0(0x65808080);
  gpu.writeGP0(xy(256, 0));
  gpu.writeGP0(0x00000000);
  gpu.writeGP0(xy(64, 224));
  gpu.writeGP1(0x05000000 | (256 << 10)); // shows (0,256)
  gpu.snapshotDisplayBuffer();
  ASSERT_EQ(frameWidth(gpu), 320u); // the centre 4:3 of the wide picture
  // The triangle unsqueezed (50..130 at the top), not VRAM's 100..140.
  EXPECT_EQ(wideAt(gpu, 60, 51), kRed);
  EXPECT_EQ(wideAt(gpu, 135, 51), 0u);
  EXPECT_EQ(gpu.getVRAM()[(256 + 51) * 1024 + 60].raw, 0u);
  EXPECT_EQ(gpu.getVRAM()[(256 + 51) * 1024 + 135].raw, kRed);
}

// A frozen ordering table: the game draws the same packets again without
// projecting them (the field under the COMMAND menu). The polygon stays 3D
// by its address and words after its GTE tags aged out.
TEST_F(GpuWidescreenTest, RedrawnPacketStaysThreeD) {
  start();
  gtetag::setOn(true);
  std::vector<uint8_t> ram(2 * 1024 * 1024);
  auto put = [&](uint32_t addr, uint32_t w) { std::memcpy(&ram[addr], &w, 4); };
  auto packet = [&](uint32_t addr) {
    put(addr, 0x04FFFFFFu); // 4 words, the end of the list
    put(addr + 4, 0x200000F8u);
    put(addr + 8, xy(100, 50));
    put(addr + 12, xy(140, 50));
    put(addr + 16, xy(100, 90));
  };
  packet(0x1000);
  packet(0x2000);
  gtetag::record(xy(100, 50), 50);
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  gpu.processLinkedList(0x1000, ram.data());
  EXPECT_TRUE(gpu.lastPrimitiveWas3D());
  gtetag::clear(); // the tags age out
  gpu.processLinkedList(0x1000, ram.data());
  EXPECT_TRUE(gpu.lastPrimitiveWas3D());
  gpu.processLinkedList(0x2000, ram.data()); // never seen 3D
  EXPECT_FALSE(gpu.lastPrimitiveWas3D());
  put(0x1000 + 8, xy(101, 50)); // changed: not the same polygon
  gpu.processLinkedList(0x1000, ram.data());
  EXPECT_FALSE(gpu.lastPrimitiveWas3D());
}

// The first frame drawn into a buffer the display hasn't shown yet is wide.
TEST_F(GpuWidescreenTest, FirstFrameIntoANewBufferIsWide) {
  gpu.reset();
  gpu.setWidescreen(428);
  gtetag::setOn(true);
  gpu.writeGP1(0x03000000);
  gpu.writeGP1(0x05000000 | (256 << 10)); // only (0,256) has been shown
  drawArea(gpu, 0, 0, 320, 224);
  gtetag::record(xy(100, 50), 50);
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  flip();
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(frameWidth(gpu), 428u);
}

// A full-screen 2D layer (Vagrant Story's backdrop: a quad over the whole
// screen sampling a 2x2 texel patch; a flat fade or clear) covers the wide
// margins; a full-screen picture with real texture detail stays centred, so
// nothing is stretched.
// Snowfly Forest's snow: 1x1 / 2x2 translucent flat rectangles in the 4:3
// picture's 320 columns. Once a frame of the buffer drew a snowfall's worth,
// one in an edge's outer margin-width of columns is repeated in the opposite
// margin (the pattern wraps); the rest stay put, at their 4:3 size and place.
// A few rectangles (a spark) are never copied.
TEST_F(GpuWidescreenTest, SnowFlakesAtTheEdgesWrapIntoTheMargins) {
  start();
  gtetag::setOn(true);
  gtetag::record(xy(100, 50), 50); // one 3D triangle: the frame is wide
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  auto frame = [&](int fillers) {
    flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
    auto flake = [&](int x, int y, int w) { // GP0 62: translucent variable rectangle
      gpu.writeGP0(0x62000000 | 0xF8F8F8);
      gpu.writeGP0(xy(x, y));
      gpu.writeGP0(xy(w, w));
    };
    for (int i = 0; i < fillers; ++i)
      flake(100 + 3 * (i % 40), 150 + 3 * (i / 40), 1); // the snowfall's body
    flake(300, 100, 1); // right edge: also the left margin (x 34)
    flake(10, 120, 2);  // left edge: also the right margin (x 384)
    flake(160, 140, 1); // the middle: stays alone
    flip();
  };
  const int m = (428 - 320) / 2;
  frame(40); // the first frame only counts
  gpu.snapshotDisplayBuffer();
  EXPECT_EQ(wideAt(gpu, 300 - 320 + m, 100), 0u);
  frame(40);
  gpu.snapshotDisplayBuffer();
  ASSERT_EQ(frameWidth(gpu), 428u);
  EXPECT_NE(wideAt(gpu, 300 + m, 100), 0u);
  EXPECT_NE(wideAt(gpu, 300 - 320 + m, 100), 0u);
  EXPECT_EQ(wideAt(gpu, 300 - 320 + m + 1, 100), 0u); // 1x1: not stretched
  EXPECT_NE(wideAt(gpu, 10 + m + 1, 121), 0u);
  EXPECT_NE(wideAt(gpu, 10 + 320 + m + 1, 121), 0u);
  EXPECT_NE(wideAt(gpu, 160 + m, 140), 0u);
  EXPECT_EQ(wideAt(gpu, 160 + m + 1, 140), 0u);
}

TEST_F(GpuWidescreenTest, ALoneSparkAtTheEdgeIsNotCopied) {
  start();
  gtetag::setOn(true);
  gtetag::record(xy(100, 50), 50);
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  for (int f = 0; f < 3; ++f) {
    flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
    gpu.writeGP0(0x62000000 | 0xF8F8F8);
    gpu.writeGP0(xy(300, 100));
    gpu.writeGP0(xy(1, 1));
    flip();
  }
  gpu.snapshotDisplayBuffer();
  const int m = (428 - 320) / 2;
  EXPECT_NE(wideAt(gpu, 300 + m, 100), 0u);
  EXPECT_EQ(wideAt(gpu, 300 - 320 + m, 100), 0u);
}

TEST_F(GpuWidescreenTest, FullScreenLayerCoversTheMargins) {
  start();
  gtetag::setOn(true);
  gpu.writeGP0(0xA0000000); // a green 15-bit texture page at (640,0)
  gpu.writeGP0(xy(640, 0));
  gpu.writeGP0(xy(256, 2));
  for (int i = 0; i < 256; ++i)
    gpu.writeGP0((static_cast<uint32_t>(kGreen) << 16) | kGreen);
  gtetag::record(xy(100, 50), 50); // one 3D triangle: the frame is wide
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  auto texQuad = [&](int u1, int y0, int y1) { // raw textured quad, x 0..320
    gpu.writeGP0(0x2D808080);
    gpu.writeGP0(xy(0, y0));
    gpu.writeGP0(0x00000000);            // uv (0,0)
    gpu.writeGP0(xy(320, y0));
    gpu.writeGP0(0x010A0000u | u1);      // uv (u1,0), tpage (640,0) 15-bit
    gpu.writeGP0(xy(0, y1));
    gpu.writeGP0(0x00000100);            // uv (0,1)
    gpu.writeGP0(xy(320, y1));
    gpu.writeGP0(0x00000100u | u1);
  };
  texQuad(2, 100, 120);   // a backdrop patch: widened
  texQuad(255, 130, 150); // a picture: centred
  flatRect(gpu, 0x00F800, 0, 160, 320, 20); // a flat band: widened
  flip();
  gpu.snapshotDisplayBuffer();
  ASSERT_EQ(frameWidth(gpu), 428u);
  EXPECT_EQ(wideAt(gpu, 1, 110), kGreen);
  EXPECT_EQ(wideAt(gpu, 426, 110), kGreen);
  EXPECT_EQ(wideAt(gpu, 1, 140), 0u);
  EXPECT_EQ(wideAt(gpu, 426, 140), 0u);
  EXPECT_EQ(wideAt(gpu, 60, 140), kGreen);
  EXPECT_EQ(wideAt(gpu, 1, 170), kGreen);
  EXPECT_EQ(wideAt(gpu, 427, 170), kGreen);
}

// The cutscene glow's offscreen buffer at (704,256): once a flat clear has
// covered its margins, the sprites that draw it back sample its wide
// picture, so 3D drawn into its margins reaches the frame's margins.
TEST_F(GpuWidescreenTest, OffscreenBufferIsSampledWide) {
  start();
  gtetag::setOn(true);
  drawArea(gpu, 704, 256, 320, 224);
  flatRect(gpu, 0x000000, 0, 0, 320, 224); // its clear
  gtetag::record(xy(0, 10), -40);          // a triangle in its left margin
  gtetag::record(xy(20, 10), -10);
  gtetag::record(xy(0, 40), -40);
  flatTri(gpu, 0x0000F8, xy(0, 10), xy(20, 10), xy(0, 40));
  drawArea(gpu, 0, 0, 320, 240);
  gpu.writeGP0(0xE100011B); // 15-bit, page (704,256)
  gpu.writeGP0(0x65808080); // raw sprite at (0,0), uv (0,0), 32x32
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(0x00000000);
  gpu.writeGP0(xy(32, 32));
  flip();
  gpu.snapshotDisplayBuffer();
  ASSERT_EQ(frameWidth(gpu), 428u);
  EXPECT_EQ(wideAt(gpu, 20, 12), kRed); // the margin triangle, copied
  EXPECT_EQ(wideAt(gpu, 50, 12), 0u);
}

// The presenters' layout: the scale is chosen for the wide box, so the wide
// picture and a pillarboxed 4:3 one have the same height and pixel shape.
TEST(WidescreenLayout, SameHeightForWideAndFourThree) {
  for (Scaling s : {Scaling::Integer, Scaling::Fit}) {
    const Viewport wide = layoutPicture(1920, 1080, 428, 224, false, s, 428);
    const Viewport narrow = layoutPicture(1920, 1080, 320, 224, false, s, 428);
    EXPECT_EQ(wide.h, narrow.h) << static_cast<int>(s);
    // Width over height is in the same proportion as the logical widths.
    EXPECT_NEAR(static_cast<double>(wide.w) / narrow.w, 428.0 / 320.0, 0.01);
    EXPECT_EQ(narrow.x + narrow.w / 2, 960);
  }
  // Integer at 1080p: 4x (the 428x240 envelope), as 4:3 gets.
  const Viewport w4 = layoutPicture(1920, 1080, 428, 224, false, Scaling::Integer, 428);
  EXPECT_EQ(w4.w, 428 * 4);
  EXPECT_EQ(w4.h, 224 * 4);
  // 4:3 (boxW 320) is exactly the old layout.
  for (Scaling s : {Scaling::Integer, Scaling::Fit}) {
    const Viewport a = layoutPicture(1366, 768, 320, 224, false, s);
    const Viewport b = layoutPicture(1366, 768, 320, 224, false, s, 320);
    EXPECT_EQ(a.x, b.x);
    EXPECT_EQ(a.w, b.w);
    EXPECT_EQ(a.h, b.h);
  }
}

// Live internal-resolution switch in widescreen: the wide buffer on show is
// resampled, not cleared, so the picture stays wide (never the squeezed 4:3
// fallback).
TEST_F(GpuWidescreenTest, LiveSwitchKeepsTheWidePicture) {
  start(2);
  gtetag::setOn(true);
  gtetag::record(xy(100, 50), 50);
  gtetag::record(xy(140, 50), 130);
  gtetag::record(xy(100, 90), 50);
  flatTri(gpu, 0x0000F8, xy(100, 50), xy(140, 50), xy(100, 90));
  flip();
  gpu.snapshotDisplayBuffer();
  ASSERT_EQ(wideAt(gpu, 125 + 54, 51), kRed);
  for (int n : {4, 3, 2}) {
    gpu.requestInternalRes(n);
    gpu.writeGP0(0xE1000000); // a GP0 word applies it
    ASSERT_EQ(gpu.internalRes(), n);
    gpu.snapshotDisplayBuffer();
    std::vector<Color16> vram;
    DisplayState ds;
    std::vector<uint8_t> tc;
    std::shared_ptr<const HiResFrame> f;
    gpu.copyDisplaySnapshot(vram, ds, tc, f);
    ASSERT_TRUE(f && f->direct);
    EXPECT_EQ(f->n, static_cast<uint32_t>(n));
    EXPECT_EQ(f->w, 428u);
    EXPECT_EQ(wideAt(gpu, 125 + 54, 51), kRed);
  }
}

// The battle targeting sphere: green 0x42 segments with one GTE output end and
// one stepped-off end (GPU::lineNeighbour). The stepped-off end is unsqueezed
// from the matched end; the colour signature keeps HUD lines out.
TEST_F(GpuWidescreenTest, BattleSphereSegmentWithOneProjectedEndIsThreeD) {
  start();
  gtetag::setOn(true);
  gpu.writeGP0(0x02000000); // a clear across the buffer: the margins count
  gpu.writeGP0(xy(0, 0));
  gpu.writeGP0(xy(320, 240));
  gtetag::record(xy(100, 50), 50); // squeezed (320/428) from unsqueezed 50
  const uint32_t green = 0x114411;
  auto line = [&](uint32_t colour, uint32_t a, uint32_t b) {
    gpu.writeGP0(0x42000000u | colour);
    gpu.writeGP0(a);
    gpu.writeGP0(b);
  };
  line(green, xy(100, 50), xy(110, 50));
  EXPECT_TRUE(gpu.lastPrimitiveWas3D());
  line(green, xy(110, 50), xy(100, 50)); // either way round
  EXPECT_TRUE(gpu.lastPrimitiveWas3D());
  line(green, xy(200, 90), xy(210, 90)); // no end projected: 2D
  EXPECT_FALSE(gpu.lastPrimitiveWas3D());
  // Where the free end lands, from the matched end (not from any OFX): a
  // second matched point, projected about OFX 100 (200 -> 233), with the
  // free end 10 squeezed pixels to its left: 13 wide pixels (428/320).
  gtetag::record(xy(200, 80), 233);
  line(green, xy(200, 80), xy(190, 80));
  EXPECT_TRUE(gpu.lastPrimitiveWas3D());
  flip();
  gpu.snapshotDisplayBuffer();
  const int m = (428 - 320) / 2;
  // First line: 50 .. 63 (not the 4:3 100 .. 110).
  EXPECT_NE(wideAt(gpu, 55 + m, 50), 0u);
  EXPECT_NE(wideAt(gpu, 62 + m, 50), 0u);
  EXPECT_EQ(wideAt(gpu, 70 + m, 50), 0u);
  EXPECT_EQ(wideAt(gpu, 105 + m, 50), 0u);
  // Second: 220 .. 233 (not 190 .. 200).
  EXPECT_NE(wideAt(gpu, 225 + m, 80), 0u);
  EXPECT_NE(wideAt(gpu, 232 + m, 80), 0u);
  EXPECT_EQ(wideAt(gpu, 195 + m, 80), 0u);
  EXPECT_EQ(wideAt(gpu, 215 + m, 80), 0u);
  // The 2D line stays at its 4:3 place (centred).
  EXPECT_NE(wideAt(gpu, 205 + m, 90), 0u);
  // Not the sphere's colour (drawn after the snapshot): 2D.
  line(0x0000FF, xy(100, 50), xy(110, 50));
  EXPECT_FALSE(gpu.lastPrimitiveWas3D());
}
