// The Japanese disc font loader on a synthetic SYSTEM.DAT. No game data.

#include "runtime/ui/jp_disc_font.h"

#include <gtest/gtest.h>

using namespace ps1::ui;

namespace {

// A SYSTEM.DAT whose section 7 (offset 64) is a 256 x 600 4-bit image.
std::vector<uint8_t> fakeSystemDat() {
  std::vector<uint8_t> sd(64 + 128 * 600, 0);
  sd[28] = 64;
  return sd;
}

void setLevel(std::vector<uint8_t> &sd, int px, int py, int plane, int level) {
  uint8_t &b = sd[size_t(64 + py * 128 + px / 2)];
  const int shift = (px & 1 ? 4 : 0) + 2 * plane;
  b = uint8_t((b & ~(3 << shift)) | (level << shift));
}

} // namespace

TEST(JpDiscFont, ParsesTable) {
  auto t = parseJpTextCodes("# c\n03E \xE3\x81\x82\n0E5 \xE7\xB6\xBA\nbad\n0FF\n");
  ASSERT_EQ(t.size(), 2u);
  EXPECT_EQ(t[0x03E], U'あ'); // あ
  EXPECT_EQ(t[0x0E5], U'綺'); // 綺
}

TEST(JpDiscFont, EmbeddedTableHasKanaAndKanji) {
  const auto &t = jpTextCodes();
  EXPECT_GT(t.size(), 1900u);
  EXPECT_EQ(t.at(0x03E), U'あ'); // あ, the first hiragana
  EXPECT_EQ(t.at(0x090), U'ア'); // ア
}

TEST(JpDiscFont, DecodesCellPlaneAndPage) {
  auto sd = fakeSystemDat();
  // Code 0x200 + 22: plane 1, cell 22 = row 1, column 1 -> pixel (12, 11).
  setLevel(sd, 12 + 5, 11 + 3, 1, 3);
  const auto lv = jpDiscGlyphLevels(sd, 0x200 + 22);
  ASSERT_EQ(lv.size(), 132u);
  EXPECT_EQ(lv[3 * 12 + 5], 3);
  EXPECT_EQ(jpDiscGlyphLevels(sd, 22)[3 * 12 + 5], 0); // plane 0 is empty
  // Page 2 (codes >= 0x800) starts at cell 126 (row 6), uploaded 66 rows down:
  // its row 6 is image row 448 - 66 + 66.
  EXPECT_TRUE(jpDiscGlyphLevels(sd, 0x800 + 125).empty());
  setLevel(sd, 0, 448, 0, 2);
  EXPECT_EQ(jpDiscGlyphLevels(sd, 0x800 + 126)[0], 2);
}

TEST(JpDiscFont, MenuGlyphKeepsStrokesInColumnsOneToTen) {
  std::vector<uint8_t> lv(132, 0);
  lv[0 * 12 + 1] = 3;  // leftmost menu pixel
  lv[0 * 12 + 10] = 2; // rightmost
  lv[1 * 12 + 5] = 1;  // anti-aliasing: dropped
  lv[2 * 12 + 11] = 3; // outside the 10 columns
  const auto g = jpMenuGlyph(lv);
  EXPECT_EQ(g.rows[0], (1u << 9) | 1u);
  EXPECT_EQ(g.rows[1], 0u);
  EXPECT_EQ(g.rows[2], 0u);
}
