// The game's fonts built from VRAM (runtime/ui/game_font.h), on a synthetic
// VRAM and tables (no game data).
#include "runtime/ui/game_font.h"
#include "runtime/ui/second_screen.h"

#include <gtest/gtest.h>

#include <vector>

using namespace ps1::ui;

namespace {

struct FakeVram {
  std::vector<uint16_t> w = std::vector<uint16_t>(1024 * 512, 0);
  void texel(int pageX, int u, int v, int idx) {
    uint16_t &x = w[static_cast<size_t>(v) * 1024 + pageX + u / 4];
    const int sh = (u & 3) * 4;
    x = static_cast<uint16_t>((x & ~(0xF << sh)) | (idx << sh));
  }
  void block(int pageX, int u, int v, int bw, int bh, int idx) {
    for (int y = 0; y < bh; ++y)
      for (int x = 0; x < bw; ++x)
        texel(pageX, u + x, v + y, idx);
  }
  void clut(int cx, int cy) {
    for (int i = 1; i < 16; ++i) {
      const uint16_t g = static_cast<uint16_t>(i * 2);
      w[static_cast<size_t>(cy) * 1024 + cx + i] = static_cast<uint16_t>(g | g << 5 | g << 10);
    }
  }
};

GameFontTables tables() {
  GameFontTables t;
  t.capsWidths.fill(0x55); // every caps glyph 5 wide
  for (int c = 0; c < 59; ++c)
    t.capsIndex[c] = static_cast<uint8_t>(c * 2);
  t.textWidths.fill(7);
  // "AB": kerning 1 (pair index 0 * 26 + 1, bits 2-3 of byte 0).
  t.capsKern[0] = 1 << 2;
  return t;
}

FakeVram vram() {
  FakeVram v;
  v.clut(864, 223);
  v.clut(896, 222);
  v.block(768, ('A' - ' ') * 2, 76, 4, 10, 15); // caps A
  v.block(832, (10 % 21) * 12, (10 / 21) * 12, 6, 9, 15); // text A
  v.block(832, (36 % 21) * 12, (36 / 21) * 12, 5, 7, 15); // text a
  return v;
}

} // namespace

TEST(GameFont, TextCodes) {
  EXPECT_EQ(gameTextCode('0'), 0);
  EXPECT_EQ(gameTextCode('A'), 10);
  EXPECT_EQ(gameTextCode('z'), 61);
  EXPECT_EQ(gameTextCode('!'), 0x90);
  EXPECT_EQ(gameTextCode(' '), -1);
  EXPECT_EQ(gameTextCode('~'), -1);
}

TEST(GameFont, BuildsFromVram) {
  auto v = vram();
  const auto f = buildGameFonts(v.w.data(), tables());
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(f->caps.glyphs['A'].w, 5);
  EXPECT_EQ(f->caps.glyphs['A'].h, 10);
  EXPECT_EQ(f->text.glyphs['a'].w, 7);
  EXPECT_EQ(f->text.glyphs['a'].h, 12);
  EXPECT_TRUE(f->caps.glyphs['#'].px.empty()); // a centring code, not a glyph
}

TEST(GameFont, NeedsTheArtAndTheTables) {
  FakeVram empty;
  EXPECT_EQ(buildGameFonts(empty.w.data(), tables()), nullptr);
  auto v = vram();
  GameFontTables bad = tables();
  bad.capsWidths.fill(0); // BATTLE.PRG not loaded
  EXPECT_FALSE(gameFontTablesLookValid(bad));
  EXPECT_EQ(buildGameFonts(v.w.data(), bad), nullptr);
  EXPECT_EQ(buildGameFonts(nullptr, tables()), nullptr);  // The US disc's W is 13 wide (the 4-bit table's widest letters pass).
  GameFontTables wide = tables();
  wide.capsWidths[('W' - ' ') >> 1] = 0xD5;
  EXPECT_TRUE(gameFontTablesLookValid(wide));
}

TEST(GameFont, CoversWidthsAndKerning) {
  auto v = vram();
  const auto f = buildGameFonts(v.w.data(), tables());
  ASSERT_NE(f, nullptr);
  EXPECT_TRUE(gameFontCovers(f->caps, "RISK 12"));
  EXPECT_TRUE(gameFontCovers(f->caps, "Map")); // drawn as capitals
  EXPECT_FALSE(gameFontCovers(f->caps, "[x]"));
  EXPECT_TRUE(gameFontCovers(f->text, "Wine Cellar"));
  EXPECT_FALSE(gameFontCovers(f->text, "\xC3\xA9")); // é: not in the US font
  EXPECT_EQ(gameTextWidth(f->caps, "AB"), 9);         // 5 + 5 - kerning 1
  EXPECT_EQ(gameTextWidth(f->caps, "A A"), 5 + f->caps.spaceW + 5);
  EXPECT_EQ(gameTextWidth(f->text, "a a"), 7 + 6 + 7);
}

TEST(GameFont, DrawsTintedArt) {
  auto v = vram();
  const auto f = buildGameFonts(v.w.data(), tables());
  ASSERT_NE(f, nullptr);
  Canvas c;
  c.clear({0, 0, 0});
  EXPECT_EQ(drawGameText(c, f->caps, 10, 20, "A", {248, 124, 0}), 5);
  // CLUT entry 15 is 30 of 31 (240): times the colour over 248.
  const Rgb p = c.at(11, 22);
  EXPECT_EQ(p.r, 240);
  EXPECT_EQ(p.g, 120);
  EXPECT_EQ(p.b, 0);
  EXPECT_EQ(c.at(14, 22).r, 0); // past the art: transparent
}

TEST(GameFont, SecondScreenUsesThem) {
  auto v = vram();
  const auto f = buildGameFonts(v.w.data(), tables());
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(ssTextWidth(f.get(), SsFont::Caps, "AB"), 9);
  EXPECT_EQ(ssTextWidth(nullptr, SsFont::Caps, "AB"), textWidth("AB"));
  // Text the game's font lacks falls back to the host's font.
  EXPECT_EQ(ssTextWidth(f.get(), SsFont::Text, "\xC3\xA9t\xC3\xA9"), textWidth("\xC3\xA9t\xC3\xA9"));
  SecondScreenState s;
  Canvas a, b;
  drawSecondScreen(a, s, nullptr, SecondScreenPage::Map, nullptr);
  drawSecondScreen(b, s, nullptr, SecondScreenPage::Map, f.get());
  EXPECT_NE(a.rgb, b.rgb);
}
