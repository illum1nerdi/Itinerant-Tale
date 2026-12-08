// Line measuring and wrapping (src/psyq/vs_text_wrap.cpp). Uses a made-up
// width table (every glyph 7 px, font 0: 6 px), never the game's.

#include "runtime/psyq/vs_text_codec.h"
#include "runtime/psyq/vs_text_wrap.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

struct Table {
  uint8_t w[vs_text::kWidthTableSize];
  Table() {
    for (int i = 0; i < vs_text::kWidthTableSize; ++i)
      w[i] = i < vs_text::kGlyphsPerFont ? 6 : 7;
  }
};

Bytes enc(const std::string &s, int sp = 0) {
  Bytes out;
  std::string err;
  EXPECT_TRUE(vs_text::encode(s, sp, out, &err)) << err;
  return out;
}

std::string dec(const Bytes &b, int sp = 0) { return vs_text::decode(b.data(), b.size(), sp); }

} // namespace

TEST(VsTextWrap, MeasuresLines) {
  Table t;
  const Bytes s = enc("abc{br}de f{space:10}g", 0);
  const auto w = vs_text::lineWidths(s.data(), s.size(), t.w);
  ASSERT_EQ(w.size(), 2u);
  EXPECT_EQ(w[0], 21);                  // 3 glyphs * 7
  EXPECT_EQ(w[1], 7 + 7 + 6 + 7 + 10 + 7);
  EXPECT_EQ(vs_text::maxLineWidth(s.data(), s.size(), t.w), w[1]);
}

TEST(VsTextWrap, FontTagsSwitchTable) {
  Table t;
  const Bytes s = enc("a{font:6}a{font:5}a");
  EXPECT_EQ(vs_text::maxLineWidth(s.data(), s.size(), t.w), 7 + 6 + 7);
  // {font:N} with N >= 8 is a vertical offset, not a font change.
  const Bytes y = enc("{font:40}a");
  EXPECT_EQ(vs_text::maxLineWidth(y.data(), y.size(), t.w), 7);
  // Negative {space} steps back.
  const Bytes neg = enc("aa{space:250}");
  EXPECT_EQ(vs_text::maxLineWidth(neg.data(), neg.size(), t.w), 14 - 6);
}

TEST(VsTextWrap, WrapsAtWordBoundaries) {
  Table t;
  // Each word is 3 glyphs = 21 px; a space is 6: two words = 48 px.
  const Bytes s = enc("aaa bbb ccc ddd");
  int lines = 0;
  const Bytes r = vs_text::wrap(s.data(), s.size(), t.w, 50, 0, 1, &lines);
  EXPECT_EQ(dec(r), "aaa bbb{br}ccc ddd");
  EXPECT_EQ(lines, 2);
  const auto w = vs_text::lineWidths(r.data(), r.size(), t.w);
  for (int v : w)
    EXPECT_LE(v, 50);
}

TEST(VsTextWrap, LeavesFittingTextAlone) {
  Table t;
  const Bytes s = enc("aaa bbb{br}ccc");
  EXPECT_EQ(vs_text::wrap(s.data(), s.size(), t.w, 100, 0), s);
}

TEST(VsTextWrap, WordSpaceModeBreaksAtSpaceOps) {
  Table t;
  const Bytes s = enc("{space:12}aaa bbb ccc", 6);
  const Bytes r = vs_text::wrap(s.data(), s.size(), t.w, 70, 6);
  // 12 + 21 + 6 + 21 = 60; the third word would reach 87, so it wraps and
  // repeats the {space:12} indent.
  EXPECT_EQ(dec(r, 6), "{space:12}aaa bbb{br}{space:12}ccc");
}

TEST(VsTextWrap, LongWordIsNotSplit) {
  Table t;
  const Bytes s = enc("aaaaaaaaaa b");
  const Bytes r = vs_text::wrap(s.data(), s.size(), t.w, 30, 0);
  EXPECT_EQ(dec(r), "aaaaaaaaaa{br}b");
}

TEST(VsTextWrap, TagsAreNotBrokenAndPagesReset) {
  Table t;
  const Bytes s = enc("aaa {colour:2}bbb ccc{page}ddd eee");
  const Bytes r = vs_text::wrap(s.data(), s.size(), t.w, 48, 0);
  EXPECT_EQ(dec(r), "aaa {colour:2}bbb{br}ccc{page}ddd eee");
}

TEST(VsTextWrap, CountsLinesPerPage) {
  Table t;
  const Bytes s = enc("a{br}a{br}a{page}a{br}a");
  int lines = 0;
  vs_text::wrap(s.data(), s.size(), t.w, 100, 0, 1, &lines);
  EXPECT_EQ(lines, 3);
}
