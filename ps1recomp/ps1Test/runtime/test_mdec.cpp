#include "runtime/mdec/mdec.h"
#include <gtest/gtest.h>

using namespace ps1::mdec;

class MdecTest : public ::testing::Test {
protected:
  MDEC mdec;
  void SetUp() override { mdec.reset(); }
};

TEST_F(MdecTest, InitialState) {
  EXPECT_FALSE(mdec.isBusy());
  EXPECT_TRUE(mdec.dataOutEmpty());
  uint32_t status = mdec.readStatus();
  EXPECT_TRUE(status & (1 << 31)); // Data-out empty
}

TEST_F(MdecTest, ResetCommand) {
  mdec.writeControl(1u << 31); // Reset
  EXPECT_FALSE(mdec.isBusy());
  EXPECT_TRUE(mdec.dataOutEmpty());
}

TEST_F(MdecTest, QuantTableUpload) {
  // Command: upload quant table (opcode 2, 16 words = 64 bytes)
  uint32_t cmd = (2u << 29) | 16;
  mdec.writeCommand(cmd);
  EXPECT_TRUE(mdec.isBusy());

  // Feed 16 words (64 bytes of quantization data)
  for (int i = 0; i < 16; i++) {
    mdec.writeCommand(0x10101010);
  }

  EXPECT_FALSE(mdec.isBusy());
}

TEST_F(MdecTest, DecodeCommandSetsBusy) {
  // Command: decode macroblock (opcode 1, with some data words)
  uint32_t cmd = (1u << 29) | 4;
  mdec.writeCommand(cmd);
  EXPECT_TRUE(mdec.isBusy());
}

TEST_F(MdecTest, StatusRegisterBits) {
  uint32_t status = mdec.readStatus();
  // Data-out empty flag should be set
  EXPECT_TRUE(status & (1 << 31));
  // Data-in not full
  EXPECT_FALSE(status & (1 << 30));
  // Not busy
  EXPECT_FALSE(status & (1 << 29));
}

TEST_F(MdecTest, DmaInterfaceSmoke) {
  // Send a command + data via DMA
  uint32_t cmd = (1u << 29) | 2;
  mdec.writeCommand(cmd);

  uint32_t data[2] = {0xFE00FE00, 0xFE00FE00}; // End markers
  mdec.dmaIn(data, 2);

  // Should process without crash
  EXPECT_FALSE(mdec.isBusy());
}

// Zigzag table sanity

TEST_F(MdecTest, ZigzagTableValid) {
  // The zigzag table should contain each value 0-63 exactly once
  bool seen[64] = {};
  for (int i = 0; i < 64; i++) {
    uint8_t val = MDEC::ZIGZAG[i];
    ASSERT_LT(val, 64u);
    EXPECT_FALSE(seen[val]) << "Duplicate zigzag entry: " << (int)val;
    seen[val] = true;
  }
}

// Command protocol (psx-spx "MDEC Commands").

namespace {

constexpr uint32_t kStatusOutEmpty = 1u << 31;
constexpr uint32_t kStatusBusy = 1u << 29;

uint32_t decodeCmd(uint32_t depth, uint32_t words) {
  return (1u << 29) | (depth << 27) | words;
}

// One RL block: DCT word (q_scale=1, DC) + AC entries + EOB (FE00h).
void appendBlock(std::vector<uint16_t> &hw, int16_t dc,
                 std::initializer_list<uint16_t> ac) {
  hw.push_back(static_cast<uint16_t>((1u << 10) | (dc & 0x3FF)));
  hw.insert(hw.end(), ac.begin(), ac.end());
  hw.push_back(0xFE00);
}

std::vector<uint32_t> toWords(std::vector<uint16_t> hw) {
  if (hw.size() % 2)
    hw.push_back(0xFE00); // padding halfword
  std::vector<uint32_t> w;
  for (size_t i = 0; i < hw.size(); i += 2)
    w.push_back(hw[i] | (static_cast<uint32_t>(hw[i + 1]) << 16));
  return w;
}

} // namespace

TEST_F(MdecTest, NopAndInvalidOpcodesExpectNoParameters) {
  for (uint32_t op : {0u, 4u, 5u, 6u, 7u}) {
    mdec.writeCommand((op << 29) | 5);
    EXPECT_FALSE(mdec.isBusy()) << "opcode " << op;
    EXPECT_EQ(mdec.readStatus() & kStatusBusy, 0u);
  }
  // Still idle: the next word is taken as a command, not a parameter.
  mdec.writeCommand(2u << 29);
  EXPECT_TRUE(mdec.isBusy());
}

TEST_F(MdecTest, LumaQuantTableTakesSixteenParameterWords) {
  mdec.writeCommand(2u << 29);
  for (int i = 0; i < 15; i++)
    mdec.writeCommand(0x02020202);
  EXPECT_TRUE(mdec.isBusy());
  mdec.writeCommand(0x02020202);
  EXPECT_FALSE(mdec.isBusy());
}

TEST_F(MdecTest, ColorQuantTableTakesThirtyTwoParameterWords) {
  mdec.writeCommand((2u << 29) | 1);
  for (int i = 0; i < 31; i++)
    mdec.writeCommand(0x04040404);
  EXPECT_TRUE(mdec.isBusy()) << "luma + color = 128 bytes";
  mdec.writeCommand(0x04040404);
  EXPECT_FALSE(mdec.isBusy());
}

TEST_F(MdecTest, ScaleTableTakesThirtyTwoParameterWords) {
  mdec.writeCommand(3u << 29);
  for (int i = 0; i < 31; i++)
    mdec.writeCommand(0x5A825A82);
  EXPECT_TRUE(mdec.isBusy()) << "64 signed halfwords";
  mdec.writeCommand(0x5A825A82);
  EXPECT_FALSE(mdec.isBusy());
}

TEST_F(MdecTest, DecodeStaysBusyUntilLastParameterWord) {
  mdec.writeCommand(decodeCmd(2, 3));
  mdec.writeCommand(0xFE00FE00);
  mdec.writeCommand(0xFE00FE00);
  EXPECT_NE(mdec.readStatus() & kStatusBusy, 0u);
  mdec.writeCommand(0xFE00FE00);
  EXPECT_EQ(mdec.readStatus() & kStatusBusy, 0u);
}

TEST_F(MdecTest, ResetAbortsCommandInProgress) {
  mdec.writeCommand(decodeCmd(2, 10));
  mdec.writeCommand(0xFE00FE00);
  mdec.writeControl(1u << 31);
  EXPECT_FALSE(mdec.isBusy());
  EXPECT_NE(mdec.readStatus() & kStatusOutEmpty, 0u);
  // The aborted command no longer swallows words as parameters.
  mdec.writeCommand(2u << 29);
  EXPECT_TRUE(mdec.isBusy());
}

TEST_F(MdecTest, ControlWithoutResetBitKeepsCommandRunning) {
  mdec.writeCommand(decodeCmd(2, 10));
  mdec.writeControl(0x60000000); // DMA enables only
  EXPECT_TRUE(mdec.isBusy());
}

class MdecDepthTest : public MdecTest,
                      public ::testing::WithParamInterface<uint32_t> {};

// An all-zero colored macroblock is flat mid-gray (Y=Cr=Cb=0), so every
// output word must be identical whatever the pixel packing; the data then
// drains through the data register until Data-Out Fifo Empty is set again.
TEST_P(MdecDepthTest, FlatMacroblockDrainsAsIdenticalWords) {
  std::vector<uint16_t> hw;
  for (int b = 0; b < 6; b++)
    appendBlock(hw, 0, {});
  const auto words = toWords(hw);
  mdec.writeCommand(decodeCmd(GetParam(), static_cast<uint32_t>(words.size())));
  mdec.dmaIn(words.data(), static_cast<uint32_t>(words.size()));

  ASSERT_EQ(mdec.readStatus() & kStatusOutEmpty, 0u);
  const uint32_t first = mdec.readData();
  EXPECT_NE(first, 0u);
  int count = 1;
  while (!mdec.dataOutEmpty()) {
    EXPECT_EQ(mdec.readData(), first) << "word " << count;
    count++;
  }
  EXPECT_GE(count, 128); // 256 pixels at >= 15bpp
  EXPECT_NE(mdec.readStatus() & kStatusOutEmpty, 0u);
}

// Macroblocks are independent: the same compressed macroblock sent twice in
// one command decodes to two identical halves. Uses AC runs and uploaded
// luma+color quant tables.
TEST_P(MdecDepthTest, RepeatedMacroblockDecodesIdentically) {
  mdec.writeCommand((2u << 29) | 1);
  for (int i = 0; i < 32; i++)
    mdec.writeCommand(i < 16 ? 0x08080808 : 0x10101010);

  std::vector<uint16_t> hw;
  for (int mb = 0; mb < 2; mb++)
    for (int b = 0; b < 6; b++)
      appendBlock(hw, static_cast<int16_t>(8 * b - 20),
                  {static_cast<uint16_t>(5),                       // run 0, +5
                   static_cast<uint16_t>((2u << 10) | 0x3FD)});    // run 2, -3
  const auto words = toWords(hw);
  mdec.writeCommand(decodeCmd(GetParam(), static_cast<uint32_t>(words.size())));
  mdec.dmaIn(words.data(), static_cast<uint32_t>(words.size()));

  std::vector<uint32_t> out;
  while (!mdec.dataOutEmpty())
    out.push_back(mdec.dmaOutRead());
  ASSERT_FALSE(out.empty());
  ASSERT_EQ(out.size() % 2, 0u);
  const size_t half = out.size() / 2;
  for (size_t i = 0; i < half; i++)
    ASSERT_EQ(out[i], out[half + i]) << "word " << i;
}

// Depth 2 = 24bpp, 3 = 15bpp (psx-spx MDEC(1) bits 28-27).
INSTANTIATE_TEST_SUITE_P(ColorDepths, MdecDepthTest, ::testing::Values(2u, 3u));

namespace {

std::vector<uint32_t> decodeAll(MDEC &mdec, const std::vector<uint16_t> &hw) {
  const auto words = toWords(hw);
  mdec.writeCommand(decodeCmd(3, static_cast<uint32_t>(words.size())));
  mdec.dmaIn(words.data(), static_cast<uint32_t>(words.size()));
  std::vector<uint32_t> out;
  while (!mdec.dataOutEmpty())
    out.push_back(mdec.readData());
  return out;
}

} // namespace

// A colored macroblock is Cr, Cb, Y1..Y4 (psx-spx "MDEC Decompression"); a
// command whose data ends before the sixth block yields no pixels.
class MdecTruncatedTest : public MdecTest,
                          public ::testing::WithParamInterface<int> {};

TEST_P(MdecTruncatedTest, MacroblockMissingBlocksProducesNoOutput) {
  std::vector<uint16_t> hw;
  for (int b = 0; b < GetParam(); b++)
    appendBlock(hw, 0, {});

  auto out = decodeAll(mdec, hw);

  EXPECT_TRUE(out.empty());
  EXPECT_FALSE(mdec.isBusy());
}

INSTANTIATE_TEST_SUITE_P(BlocksPresent, MdecTruncatedTest,
                         ::testing::Values(1, 4, 5));

// psx-spx rl_decode_block: any entry whose run steps past coefficient 63
// ends the block ("should end with n=FE00h (that sets k>63)"), so a run-63
// entry acts as the end code and its level is never stored.
TEST_F(MdecTest, AcRunPastTheLastCoefficientEndsTheBlock) {
  std::vector<uint16_t> flat, overflowing;
  for (int b = 0; b < 6; b++) {
    appendBlock(flat, 0, {});
    overflowing.push_back(1u << 10); // q_scale 1, DC 0
    overflowing.push_back(static_cast<uint16_t>((63u << 10) | 100));
  }

  auto expected = decodeAll(mdec, flat);
  auto actual = decodeAll(mdec, overflowing);

  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(actual, expected);
}

// psx-spx: the end code "isn't required if the block was already fully
// defined". Coefficient 63 ends the block, and the next halfword starts the
// next one.
TEST_F(MdecTest, FullBlocksNeedNoEndCode) {
  std::vector<uint16_t> flat, full;
  for (int b = 0; b < 6; b++) {
    const auto dc = static_cast<int16_t>(b * 20);
    appendBlock(flat, dc, {});
    full.push_back(static_cast<uint16_t>((1u << 10) | dc));
    full.insert(full.end(), 63, 0); // 63 AC entries, run 0, level 0
  }
  auto expected = decodeAll(mdec, flat);
  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(decodeAll(mdec, full), expected);

  // An end code after a full block is padding before the next one.
  std::vector<uint16_t> ended;
  for (size_t i = 0; i < full.size(); i += 64) {
    ended.insert(ended.end(), full.begin() + i, full.begin() + i + 64);
    ended.push_back(0xFE00);
  }
  EXPECT_EQ(decodeAll(mdec, ended), expected);
}

// ps1-tests (MIT, see THIRD_PARTY.md) mdec/8bit: its test picture, one 8x8
// block with all 64 coefficients and no end code, and the bytes a console
// decoded it to. Our IDCT rounds some pixels one level differently.
TEST_F(MdecTest, ConsoleEightBitBlock) {
  static const uint8_t quant[64] = {
      2, 16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27,
      27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29,
      29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34,
      35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83,
  };
  static const uint16_t input[64] = {
      0x041E, 0x0074, 0x00BD, 0x0393, 0x0024, 0x032B, 0x0015, 0x03F9,
      0x03E9, 0x03DA, 0x03EE, 0x03FE, 0x002B, 0x003F, 0x03C0, 0x03FE,
      0x03BE, 0x03FE, 0x03CA, 0x03FD, 0x03F3, 0x03F3, 0x03FD, 0x0007,
      0x03D7, 0x0000, 0x03E0, 0x03F5, 0x0005, 0x0002, 0x03EC, 0x0007,
      0x000C, 0x0008, 0x03FE, 0x03F7, 0x03FF, 0x03F9, 0x0001, 0x03DD,
      0x03D8, 0x0009, 0x0016, 0x0001, 0x0013, 0x03CA, 0x0004, 0x03FA,
      0x03FC, 0x03FE, 0x0000, 0x0009, 0x000F, 0x0006, 0x03FE, 0x03FC,
      0x03F2, 0x03FA, 0x03F6, 0x0008, 0x03FA, 0x0015, 0x0001, 0x03F5,
  };
  static const uint8_t console[64] = {
      0x00, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0x04, 0x00,
      0xC9, 0xEC, 0xEF, 0xED, 0xEF, 0xFC, 0xF2, 0x00,
      0xD5, 0xDB, 0xFA, 0xE8, 0xFE, 0xE8, 0xFF, 0x00,
      0xB7, 0xF3, 0xEC, 0xEF, 0xEB, 0xFF, 0xE3, 0x00,
      0x00, 0xFB, 0xFF, 0xF5, 0xF2, 0xFF, 0x03, 0x00,
      0x00, 0x05, 0xFF, 0xFC, 0xFF, 0x08, 0x1A, 0x00,
      0x0F, 0x28, 0x1E, 0xFF, 0x05, 0x2A, 0x23, 0x00,
      0x10, 0x38, 0x40, 0x29, 0x32, 0x32, 0x16, 0x0F,
  };
  mdec.writeCommand(2u << 29); // luma table only
  for (int i = 0; i < 64; i += 4)
    mdec.writeCommand(quant[i] | quant[i + 1] << 8 | quant[i + 2] << 16 |
                      static_cast<uint32_t>(quant[i + 3]) << 24);
  mdec.writeCommand(decodeCmd(1, 32));
  for (int i = 0; i < 64; i += 2)
    mdec.writeCommand(input[i] | static_cast<uint32_t>(input[i + 1]) << 16);
  for (int i = 0; i < 64; i += 4) {
    ASSERT_FALSE(mdec.dataOutEmpty()) << "pixel " << i;
    const uint32_t word = mdec.readData();
    for (int b = 0; b < 4; b++)
      EXPECT_NEAR(static_cast<int>(word >> (8 * b) & 0xFF), console[i + b], 1)
          << "pixel " << i + b;
  }
  EXPECT_TRUE(mdec.dataOutEmpty());
}

// Hand-derived decode vectors (psx-spx rl_decode_block, real_idct_core with
// the standard scale table, yuv_to_rgb). Scale entries are used by their
// upper 13 bits (value >> 3):
//   row 0: 5A82h -> 2896
//   row 1: 7D8Ah 6A6Dh 471Ch 18F8h E707h B8E3h 9592h 8275h
//       -> 4017  3405  2275  799   -800  -2276 -3406 -4018
//   row 2: 7641h 30FBh CF04h 89BEh ... -> 3784 1567 -1568 -3785 ...
// A coefficient F at raster (row v, column u) adds to pixel (x, y)
//   F * S[v][y] * S[u][x] / 2^26, rounded once at the end (+2^25, >> 26).
// Unsigned output adds 128; chroma terms are R = 1.402 Cr,
// G = -0.3437 Cb - 0.7143 Cr, B = 1.772 Cb, rounded to nearest.

namespace {

// Luma and color quant tables: qt[0] = 2, every AC entry `ac`.
void uploadQuant(MDEC &mdec, uint8_t ac = 16) {
  const uint32_t all = ac * 0x01010101u;
  mdec.writeCommand((2u << 29) | 1);
  for (int i = 0; i < 32; i++)
    mdec.writeCommand(i == 0 || i == 16 ? (all & ~0xFFu) | 2 : all);
}

// Six blocks Cr, Cb, Y1..Y4: DC only (q_scale 1), extra AC entries on Y1.
std::vector<uint16_t> macroblock(int cr, int cb, int y, std::initializer_list<uint16_t> y1ac = {}) {
  std::vector<uint16_t> hw;
  appendBlock(hw, static_cast<int16_t>(cr), {});
  appendBlock(hw, static_cast<int16_t>(cb), {});
  appendBlock(hw, static_cast<int16_t>(y), y1ac);
  for (int b = 0; b < 3; b++)
    appendBlock(hw, static_cast<int16_t>(y), {});
  return hw;
}

std::vector<uint8_t> decodeRgb24(MDEC &mdec, const std::vector<uint16_t> &hw,
                                 uint32_t flags = 0) {
  const auto words = toWords(hw);
  mdec.writeCommand(decodeCmd(2, static_cast<uint32_t>(words.size())) | flags);
  mdec.dmaIn(words.data(), static_cast<uint32_t>(words.size()));
  std::vector<uint8_t> bytes;
  while (!mdec.dataOutEmpty()) {
    const uint32_t w = mdec.readData();
    for (int i = 0; i < 4; i++)
      bytes.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
  return bytes;
}

// Green byte of pixel (x, y) in a 16x16 RGB24 macroblock (equals Y + 128
// when the chroma is zero).
uint8_t green(const std::vector<uint8_t> &px, int x, int y) { return px[(y * 16 + x) * 3 + 1]; }

} // namespace

// Y DC 64 -> F = 64 * qt[0] = 128; every pixel = 128 * 2896^2 / 2^26 = 15.996
// -> 16, unsigned 144.
TEST_F(MdecTest, LumaDcGivesFlatGray) {
  uploadQuant(mdec);
  const auto px = decodeRgb24(mdec, macroblock(0, 0, 64));
  ASSERT_EQ(px.size(), 256u * 3);
  for (size_t i = 0; i < px.size(); i++)
    ASSERT_EQ(px[i], 144) << "byte " << i;
}

// Signed output (command bit 26) leaves out the +128: Y DC -64 -> -16.
TEST_F(MdecTest, SignedOutputSkipsTheBias) {
  uploadQuant(mdec);
  const auto px = decodeRgb24(mdec, macroblock(0, 0, -64), 1u << 26);
  ASSERT_EQ(px.size(), 256u * 3);
  EXPECT_EQ(px[0], static_cast<uint8_t>(-16));
  EXPECT_EQ(px[767], static_cast<uint8_t>(-16));
}

// Cr DC 32 -> F = 64 -> Cr = 7.998 -> 8 everywhere, Y = 0:
//   R = 1.402 * 8 = 11.2 -> 11, G = -0.7143 * 8 = -5.7 -> -6, B = 0
// -> (139, 122, 128), bytes in R, G, B order.
TEST_F(MdecTest, CrDcTintsRed) {
  uploadQuant(mdec);
  const auto px = decodeRgb24(mdec, macroblock(32, 0, 0));
  ASSERT_EQ(px.size(), 256u * 3);
  for (int p = 0; p < 256; p++) {
    ASSERT_EQ(px[p * 3 + 0], 139) << "pixel " << p;
    ASSERT_EQ(px[p * 3 + 1], 122) << "pixel " << p;
    ASSERT_EQ(px[p * 3 + 2], 128) << "pixel " << p;
  }
}

// Cb DC 32 -> Cb = 8: B = 1.772 * 8 = 14.2 -> 14, G = -0.3437 * 8 = -2.7 -> -3.
TEST_F(MdecTest, CbDcTintsBlue) {
  uploadQuant(mdec);
  const auto px = decodeRgb24(mdec, macroblock(0, 32, 0));
  ASSERT_EQ(px.size(), 256u * 3);
  EXPECT_EQ(px[0], 128);
  EXPECT_EQ(px[1], 125);
  EXPECT_EQ(px[2], 142);
}

// The first AC entry (run 0) is zigzag index 1 = raster (0, 1): a horizontal
// cosine; with run 1 it is zigzag 2 = raster (1, 0), the same cosine
// vertically. Level 32, qt 16, q_scale 1 -> F = (32 * 16) >> 3 = 64.
// Pixel 0 = 64 * 2896 * 4017 / 2^26 = 11.09 -> 11 (139); pixel 7 =
// 64 * 2896 * -4018 / 2^26 = -11.09 -> -11 (117).
TEST_F(MdecTest, FirstAcCoefficientsFollowTheZigzag) {
  for (int vertical = 0; vertical < 2; vertical++) {
    mdec.reset();
    uploadQuant(mdec);
    const auto px =
        decodeRgb24(mdec, macroblock(0, 0, 0, {static_cast<uint16_t>((vertical << 10) | 32)}));
    ASSERT_EQ(px.size(), 256u * 3);
    auto at = [&](int along, int across) {
      return vertical ? green(px, across, along) : green(px, along, across);
    };
    for (int i = 0; i < 8; i++)
      for (int j = 0; j < 8; j++)
        ASSERT_EQ(at(i, j), at(i, 0)) << vertical << ": " << i << "," << j;
    EXPECT_EQ(at(0, 0), 139) << vertical;
    EXPECT_EQ(at(7, 0), 117) << vertical;
    // Y2 and Y3 (the quadrants right of and below Y1) stay flat.
    EXPECT_EQ(green(px, 8, 0), 128);
    EXPECT_EQ(green(px, 0, 8), 128);
  }
}

// AC dequantisation shifts right without the +4 psx-spx shows (it matches
// DuckStation better): level -1 * qt 17 * q_scale 4 = -68 -> -68 >> 3 = -9
// (with +4: -64 >> 3 = -8; C division: -8). F = -9 at raster (0, 1) gives
// pixel 0 = -9 * 2896 * 4017 / 2^26 = -1.56 -> -2 (126); F = -8 would be
// -1.39 -> -1 (127). Level +1 -> 68 >> 3 = 8 -> 1.39 -> 1 (129).
TEST_F(MdecTest, AcDequantisationRoundsDown) {
  uploadQuant(mdec, 17);
  for (int sign : {-1, 1}) {
    std::vector<uint16_t> hw;
    appendBlock(hw, 0, {});
    appendBlock(hw, 0, {});
    hw.push_back(4u << 10); // Y1: q_scale 4, DC 0
    hw.push_back(static_cast<uint16_t>(sign & 0x3FF));
    hw.push_back(0xFE00);
    for (int b = 0; b < 3; b++)
      appendBlock(hw, 0, {});
    const auto px = decodeRgb24(mdec, hw);
    ASSERT_EQ(px.size(), 768u);
    EXPECT_EQ(green(px, 0, 0), sign < 0 ? 126 : 129);
  }
}

// q_scale 0: entries are taken unquantised (level * 2) in raster order
// (psx-spx "special mode without qt[k]"). DC 64 -> 128 -> 16, as with
// qt[0] = 2. An entry with run 1 lands at k = 2 = raster (0, 2) (the zigzag
// would put it at raster (1, 0)): F = 64 with row 2 of the scale table:
// pixel 0 = (128 * 2896^2 + 64 * 2896 * 3784) / 2^26 = 26.4 -> 26 (154),
// pixel 3 = (128 * 2896^2 - 64 * 2896 * 3785) / 2^26 = 5.5 -> 6 (134).
TEST_F(MdecTest, QScaleZeroIsUnquantisedRasterOrder) {
  // The quant tables do not matter in this mode: make them absurd.
  mdec.writeCommand((2u << 29) | 1);
  for (int i = 0; i < 32; i++)
    mdec.writeCommand(0xFFFFFFFF);
  std::vector<uint16_t> hw;
  for (int b = 0; b < 6; b++) {
    hw.push_back(b < 2 ? 0 : 64); // q_scale 0, DC
    if (b == 2)
      hw.push_back((1u << 10) | 32); // run 1, level 32
    hw.push_back(0xFE00);
  }
  const auto px = decodeRgb24(mdec, hw);
  ASSERT_EQ(px.size(), 768u);
  EXPECT_EQ(green(px, 0, 0), 154);
  EXPECT_EQ(green(px, 0, 5), 154); // constant down the column
  EXPECT_EQ(green(px, 3, 0), 134);
  EXPECT_EQ(green(px, 8, 0), 144); // Y2: DC only
}

// 15bpp packs each 8-bit channel as (c + 4) >> 3, R low, plus bit 15 from
// command bit 25: (139, 122, 128) -> 17 | 15 << 5 | 16 << 10.
TEST_F(MdecTest, Depth15PacksTopFiveBits) {
  uploadQuant(mdec);
  const auto words = toWords(macroblock(32, 0, 0));
  for (uint32_t stp : {0u, 1u}) {
    mdec.writeCommand(decodeCmd(3, static_cast<uint32_t>(words.size())) | stp << 25);
    mdec.dmaIn(words.data(), static_cast<uint32_t>(words.size()));
    std::vector<uint32_t> out;
    while (!mdec.dataOutEmpty())
      out.push_back(mdec.readData());
    ASSERT_EQ(out.size(), 128u);
    const uint32_t pix = 17u | 15u << 5 | 16u << 10 | stp << 15;
    for (uint32_t w : out)
      ASSERT_EQ(w, pix | pix << 16);
  }
}

// 15bpp rounds to nearest: the Cb tint (128, 125, 142) gives 16, 16, 18
// (truncating would give 16, 15, 17). Y DC 511 -> F = 1022 -> 128.2 -> 128,
// saturated to 127 -> 255, and (255 + 4) >> 3 = 32 saturates at 31.
TEST_F(MdecTest, Depth15RoundsAndSaturates) {
  uploadQuant(mdec);
  auto decode15 = [&](const std::vector<uint16_t> &hw) {
    const auto words = toWords(hw);
    mdec.writeCommand(decodeCmd(3, static_cast<uint32_t>(words.size())));
    mdec.dmaIn(words.data(), static_cast<uint32_t>(words.size()));
    std::vector<uint32_t> out;
    while (!mdec.dataOutEmpty())
      out.push_back(mdec.readData());
    return out;
  };
  auto tint = decode15(macroblock(0, 32, 0));
  ASSERT_EQ(tint.size(), 128u);
  EXPECT_EQ(tint[0] & 0xFFFF, 16u | 16u << 5 | 18u << 10);
  auto white = decode15(macroblock(0, 0, 511));
  ASSERT_EQ(white.size(), 128u);
  EXPECT_EQ(white[0], 0x7FFF7FFFu);
}

// An IDCT result outside the signed 9-bit range wraps (psx-spx y_to_mono:
// AND 1FFh) before saturating, in the colour path too. Y1 = DC 511 (F =
// 1022) plus a raster (0, 1) term of F = 1023 (level 511 * 16 * q_scale 2
// >> 3 = 2044, clamped): pixel 0 = (1022 * 2896^2 + 1023 * 2896 * 4017) /
// 2^26 = 305.6 -> 305, wraps to -207 -> -128 -> 0 (plain saturation would
// give 255); pixel 7 = (1022 * 2896^2 - 1023 * 2896 * 4018) / 2^26 = -49.7
// -> -50 -> 78.
TEST_F(MdecTest, IdctOverflowWrapsToNineBits) {
  uploadQuant(mdec);
  std::vector<uint16_t> hw;
  appendBlock(hw, 0, {});
  appendBlock(hw, 0, {});
  hw.push_back((2u << 10) | 511); // Y1: q_scale 2, DC 511
  hw.push_back(511);              // run 0, level 511
  hw.push_back(0xFE00);
  for (int b = 0; b < 3; b++)
    appendBlock(hw, 0, {});
  const auto px = decodeRgb24(mdec, hw);
  ASSERT_EQ(px.size(), 768u);
  EXPECT_EQ(green(px, 0, 0), 0);
  EXPECT_EQ(green(px, 7, 0), 78);
}

// A block whose data ends before its end code is incomplete: the macroblock
// it belongs to produces no pixels, like a missing block.
TEST_F(MdecTest, BlockWithoutEndCodeProducesNoOutput) {
  uploadQuant(mdec);
  auto hw = macroblock(0, 0, 64);
  ASSERT_EQ(hw.back(), 0xFE00);
  hw.back() = 5; // Y4's end code becomes an AC entry; the data then ends
  const auto words = toWords(hw);
  // toWords pads an odd count with FE00, which would end the block again.
  ASSERT_EQ(hw.size() % 2, 0u);
  mdec.writeCommand(decodeCmd(2, static_cast<uint32_t>(words.size())));
  mdec.dmaIn(words.data(), static_cast<uint32_t>(words.size()));
  EXPECT_TRUE(mdec.dataOutEmpty());
  EXPECT_FALSE(mdec.isBusy());
}

// psx-spx gives the data-in FIFO no size and our MDEC takes every parameter
// word at once, so the status never reports it full: a CPU feeding a long
// command word by word while polling bit 30 must not stall.
TEST_F(MdecTest, LongCommandNeverReportsInputFull) {
  mdec.writeCommand(decodeCmd(2, 0)); // 0 = 10000h words
  for (int i = 0; i < 0x10000; i++) {
    ASSERT_EQ(mdec.readStatus() & (1u << 30), 0u) << "word " << i;
    mdec.writeCommand(0xFE00FE00);
  }
  EXPECT_FALSE(mdec.isBusy());
}

// Monochrome (depth 0/1): one 8x8 Y block per macroblock with the luma
// table. 8bpp: 4 pixels a word; 4bpp: the top nibble, 8 pixels a word.
// Y DC 64 -> 16 -> unsigned 90h; DC -64 -> -16 -> 70h.
TEST_F(MdecTest, MonochromeDepths) {
  uploadQuant(mdec);
  std::vector<uint16_t> hw;
  appendBlock(hw, 64, {});
  appendBlock(hw, -64, {});
  const auto words = toWords(hw);
  auto run = [&](uint32_t depth) {
    mdec.writeCommand(decodeCmd(depth, static_cast<uint32_t>(words.size())));
    mdec.dmaIn(words.data(), static_cast<uint32_t>(words.size()));
    std::vector<uint32_t> out;
    while (!mdec.dataOutEmpty())
      out.push_back(mdec.readData());
    return out;
  };
  auto out8 = run(1);
  ASSERT_EQ(out8.size(), 32u); // 2 blocks * 64 bytes
  EXPECT_EQ(out8[0], 0x90909090u);
  EXPECT_EQ(out8[16], 0x70707070u);
  auto out4 = run(0);
  ASSERT_EQ(out4.size(), 16u); // 2 blocks * 32 bytes
  EXPECT_EQ(out4[0], 0x99999999u);
  EXPECT_EQ(out4[8], 0x77777777u);
}

// An uploaded scale table replaces the standard one. Row 0 = 2D41h (half
// of 5A82h, >> 3 = 1448), the rest 0: a DC block of F = 128 gives
// 128 * 1448^2 / 2^26 = 4.0 -> 4 (132) instead of 16.
TEST_F(MdecTest, ScaleTableUploadIsUsed) {
  uploadQuant(mdec);
  mdec.writeCommand(3u << 29);
  for (int i = 0; i < 32; i++)
    mdec.writeCommand(i < 4 ? 0x2D412D41u : 0u);
  const auto px = decodeRgb24(mdec, macroblock(0, 0, 64));
  ASSERT_EQ(px.size(), 768u);
  EXPECT_EQ(px[0], 132);
  EXPECT_EQ(px[767], 132);
}

// psx-spx: reset sets status = 80040000h; a command shows its remaining
// parameter words minus 1, FFFFh once done; the DMA request bits follow
// the control register's enables (bits 30/29).
TEST_F(MdecTest, StatusAfterResetAndDuringCommand) {
  mdec.writeControl(0x80000000);
  EXPECT_EQ(mdec.readStatus(), 0x80040000u);
  mdec.writeControl(0x60000000);
  EXPECT_EQ(mdec.readStatus(), 0x90040000u); // data-in request
  mdec.writeCommand(decodeCmd(2, 3) | (1u << 25));
  EXPECT_EQ(mdec.readStatus(), 0xB4840002u); // busy, depth 2, bit 15, 3-1 left
  mdec.writeCommand(0xFE00FE00);
  EXPECT_EQ(mdec.readStatus() & 0xFFFF, 1u);
  mdec.writeCommand(0xFE00FE00);
  mdec.writeCommand(0xFE00FE00);
  EXPECT_EQ(mdec.readStatus(), 0x9484FFFFu);
}
