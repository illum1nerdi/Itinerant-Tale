// Vagrant Story text codec and pack format (src/psyq/vs_text_codec.cpp).
// All strings here are made up for the test; none is the game's text.

#include "runtime/memory.h"
#include "runtime/psyq/vs_text_codec.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

std::vector<uint8_t> enc(const std::string &s, int sp = 0) {
  std::vector<uint8_t> out;
  std::string err;
  EXPECT_TRUE(vs_text::encode(s, sp, out, &err)) << err;
  return out;
}

} // namespace

TEST(VsTextCodec, EncodesGlyphs) {
  EXPECT_EQ(enc("Az09"), (std::vector<uint8_t>{0x0A, 0x3D, 0x00, 0x09}));
  EXPECT_EQ(enc("é ."), (std::vector<uint8_t>{0x5C, 0x8F, 0xA0}));
  EXPECT_EQ(enc("—⋯★"), (std::vector<uint8_t>{0x8D, 0x8E, 0xB7}));
}

TEST(VsTextCodec, EncodesTags) {
  EXPECT_EQ(enc("A{br}B{wait}{page}"), (std::vector<uint8_t>{0x0A, 0xE8, 0x0B, 0xE6, 0xE5}));
  EXPECT_EQ(enc("{colour:2}{font:104}{space:12}{speed:0}{str:1}{int:3}{hex:4}"),
            (std::vector<uint8_t>{0xFB, 2, 0xFB, 104, 0xFA, 12, 0xF8, 0, 0xFF, 1, 0xFE, 3, 0xFD, 4}));
  EXPECT_EQ(enc("{Lv}{lbrace}{rbrace}{pad}{sp}{xC3}{k1:210}"),
            (std::vector<uint8_t>{0xB6, 0xAB, 0xAC, 0xEB, 0x8F, 0xC3, 0xEE, 210}));
}

TEST(VsTextCodec, WordSpaceMode) {
  // Dialogue separates words with {space:6}; the dump shows them as spaces.
  const std::vector<uint8_t> b{0x10, 0xFA, 6, 0x11, 0xE8, 0x12};
  EXPECT_EQ(vs_text::wordSpace(b.data(), b.size()), 6);
  EXPECT_EQ(vs_text::decode(b.data(), b.size(), 6), "G H{br}I");
  EXPECT_EQ(enc("G H{br}I", 6), b);
  EXPECT_EQ(vs_text::decode(b.data(), b.size(), 0), "G{space:6}H{br}I");
  // A string with the 0x8F space glyph keeps plain spaces.
  const std::vector<uint8_t> c{0x10, 0x8F, 0x11, 0xFA, 6};
  EXPECT_EQ(vs_text::wordSpace(c.data(), c.size()), 0);
}

TEST(VsTextCodec, RejectsUnknown) {
  std::vector<uint8_t> out;
  std::string err;
  EXPECT_FALSE(vs_text::encode("ĳ", 0, out, &err));
  EXPECT_FALSE(vs_text::encode("{nope}", 0, out, &err));
  EXPECT_FALSE(vs_text::encode("{br", 0, out, &err));
  EXPECT_FALSE(vs_text::encode("{space:x}", 0, out, &err));
}

TEST(VsTextCodec, EveryByteRoundTrips) {
  // Every single byte, every code with every operand, in both space modes.
  for (int sp : {0, 6}) {
    for (int b = 0; b < 256; ++b) {
      if (b == vs_text::kTerminator)
        continue;
      for (int v : {0, 1, 6, 0xE7, 0xFF}) {
        const std::vector<uint8_t> in{static_cast<uint8_t>(b), static_cast<uint8_t>(v), 0x0A};
        const std::string text = vs_text::decode(in.data(), in.size(), sp);
        std::vector<uint8_t> out;
        std::string err;
        ASSERT_TRUE(vs_text::encode(text, sp, out, &err)) << b << " " << v << ": " << err;
        EXPECT_EQ(out, in) << "byte " << b << " operand " << v << " sp " << sp << " text " << text;
      }
      const std::vector<uint8_t> lone{static_cast<uint8_t>(b)}; // a code with no operand
      std::vector<uint8_t> out;
      ASSERT_TRUE(vs_text::encode(vs_text::decode(lone.data(), 1, sp), sp, out));
      EXPECT_EQ(out, lone);
    }
  }
}

TEST(VsTextHostRegion, ReadableThroughKseg0AndCapped) {
  static const uint8_t region[4] = {1, 2, 3, 0xE7};
  ASSERT_TRUE(ps1::Memory::setHostText(region, 4, 77));
  {
    ps1::Memory mem;
    EXPECT_EQ(mem.read8(0x9F000002), 3);
    EXPECT_EQ(mem.read8(0x9F000003), 0xE7);
    EXPECT_EQ(mem.read8(0x9F000004), 0); // past the region
  }
  EXPECT_EQ(ps1::Memory::hostTextIdentity(), 77u);
  // Over the cap: refused, previous region untouched.
  EXPECT_FALSE(ps1::Memory::setHostText(region, ps1::Memory::HOST_TEXT_MAX + 1, 5));
  EXPECT_EQ(ps1::Memory::hostTextIdentity(), 77u);
  ps1::Memory::setHostText(nullptr, 0, 0);
  ps1::Memory mem;
  EXPECT_EQ(mem.read8(0x9F000000), 0);
}

TEST(VsTextCodec, Fnv64) {
  EXPECT_EQ(vs_text::fnv64(nullptr, 0), 0xCBF29CE484222325ull);
  const uint8_t a = 'a';
  EXPECT_EQ(vs_text::fnv64(&a, 1), 0xAF63DC4C8601EC8Cull); // FNV-1a 64 of "a"
}

TEST(VsTextCodec, ParsesPackFiles) {
  const auto e = vs_text::parsePack("\xEF\xBB\xBF# comment\r\n\r\n"
                                    "@FOO.MPD:script:0 fnv=00000000000000ff sp=6\r\n"
                                    "<Old line\n"
                                    ">New line{br}two\n"
                                    "\n"
                                    "@ITEMNAME.BIN:rec:3 fnv=1234\n"
                                    ">Item 3\n"
                                    "@NOKEY:x:1\n");
  ASSERT_EQ(e.size(), 3u);
  EXPECT_EQ(e[0].id, "FOO.MPD:script:0");
  EXPECT_TRUE(e[0].hasFnv);
  EXPECT_EQ(e[0].fnv, 0xFFu);
  EXPECT_EQ(e[0].sp, 6);
  EXPECT_EQ(e[0].original, "Old line");
  EXPECT_EQ(e[0].text, "New line{br}two");
  EXPECT_EQ(e[1].fnv, 0x1234u);
  EXPECT_FALSE(e[1].hasOriginal);
  EXPECT_EQ(e[1].text, "Item 3");
  EXPECT_FALSE(e[2].hasFnv);
  EXPECT_FALSE(e[2].hasText);
}
