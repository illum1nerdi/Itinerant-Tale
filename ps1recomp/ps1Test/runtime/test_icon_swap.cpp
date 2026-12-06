// Tests for ps1Runtime -- the button-prompt icon swap (runtime/gpu/icon_swap.h).

#include <gtest/gtest.h>
#include <runtime/gpu/gpu.h>
#include <runtime/gpu/icon_swap.h>
#include <runtime/input/input.h>

#include <memory>

using namespace ps1::gpu;

namespace {

void put32(std::vector<uint8_t> &v, uint32_t x) {
  for (int s = 24; s >= 0; s -= 8)
    v.push_back(static_cast<uint8_t>(x >> s));
}

void chunk(std::vector<uint8_t> &png, const char *type, const std::vector<uint8_t> &data) {
  put32(png, static_cast<uint32_t>(data.size()));
  png.insert(png.end(), type, type + 4);
  png.insert(png.end(), data.begin(), data.end());
  put32(png, 0); // CRC: not checked
}

// What tools/make_button_icons.py writes: stored zlib blocks, filter 0.
std::vector<uint8_t> storedPng(int w, int h, const std::vector<uint8_t> &rgba,
                               size_t blockSize = 65535) {
  std::vector<uint8_t> raw;
  for (int y = 0; y < h; ++y) {
    raw.push_back(0);
    raw.insert(raw.end(), rgba.begin() + y * w * 4, rgba.begin() + (y + 1) * w * 4);
  }
  std::vector<uint8_t> z = {0x78, 0x01};
  for (size_t p = 0; p < raw.size(); p += blockSize) {
    const size_t n = std::min(blockSize, raw.size() - p);
    z.push_back(p + n == raw.size() ? 1 : 0);
    z.push_back(n & 0xFF);
    z.push_back(n >> 8);
    z.push_back(~n & 0xFF);
    z.push_back((~n >> 8) & 0xFF);
    z.insert(z.end(), raw.begin() + p, raw.begin() + p + n);
  }
  put32(z, 0); // adler32: not checked
  std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  std::vector<uint8_t> ihdr;
  put32(ihdr, w);
  put32(ihdr, h);
  ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
  chunk(png, "IHDR", ihdr);
  chunk(png, "IDAT", z);
  chunk(png, "IEND", {});
  return png;
}

// A solid-colour w x h image.
Image solid(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
  Image img{w, h, {}};
  for (int i = 0; i < w * h; ++i)
    img.rgba.insert(img.rgba.end(), {r, g, b, a});
  return img;
}

// CLUT: 0 transparent, 1 black-ish, 2 white, 3 red, 4 blue.
const std::array<uint16_t, 16> kClut = {0x0000, 0x0421, 0x7FFF, 0x001F, 0x7C00};

} // namespace

TEST(IconSwapPng, DecodesStoredBlocksAcrossSeveralBlocks) {
  std::vector<uint8_t> rgba;
  for (int i = 0; i < 6 * 5; ++i)
    rgba.insert(rgba.end(), {uint8_t(i), uint8_t(2 * i), uint8_t(3 * i), 255});
  Image img;
  std::string err;
  ASSERT_TRUE(decodeStoredPng(storedPng(6, 5, rgba, 7), img, err)) << err;
  EXPECT_EQ(img.w, 6);
  EXPECT_EQ(img.h, 5);
  EXPECT_EQ(img.rgba, rgba);
}

TEST(IconSwapPng, RejectsACompressedStream) {
  auto png = storedPng(2, 2, std::vector<uint8_t>(16, 255));
  // First deflate block header byte sits after sig(8) + IHDR(25) + IDAT len/type(8) + zlib(2).
  png[8 + 25 + 8 + 2] = 0x03; // BFINAL, BTYPE=01 (fixed Huffman)
  Image img;
  std::string err;
  EXPECT_FALSE(decodeStoredPng(png, img, err));
  EXPECT_NE(err.find("compressed"), std::string::npos);
}

TEST(IconSwapQuantize, TransparentIsIndexZeroAndColoursPickTheNearestEntry) {
  Image img = solid(4, 1, 250, 250, 250);
  // texel 0 transparent, 1 white, 2 red-ish, 3 blue-ish
  img.rgba[3] = 0;
  img.rgba[8] = 230, img.rgba[9] = 20, img.rgba[10] = 10;
  img.rgba[12] = 10, img.rgba[13] = 10, img.rgba[14] = 240;
  const auto words = quantize4(img, 0, 0, 4, 1, kClut);
  ASSERT_EQ(words.size(), 1u);
  EXPECT_EQ(words[0], 0x4320) << "low nibble first: 0, 2, 3, 4";
}

TEST(IconSwapQuantize, NeverUsesTheTransparentEntryForAColour) {
  const auto words = quantize4(solid(4, 1, 0, 0, 0), 0, 0, 4, 1, kClut);
  EXPECT_EQ(words[0], 0x1111) << "black maps to entry 1, not the transparent 0";
}

namespace {
struct Fixture {
  std::unique_ptr<GPU> gpu = std::make_unique<GPU>();
  IconSwap swap;
  std::vector<uint16_t> stock = std::vector<uint16_t>(4 * 4, 0x1212); // a 16x4 icon
  uint32_t stockCrc = crc32Words(stock.data(), stock.size());

  Fixture() {
    gpu->writeVramWords(944, 223, 16, 1, kClut.data());
    // Our "xbox" atlas: one white 16x4 icon at (0,0), one red at (16,0).
    Image atlas = solid(32, 4, 255, 255, 255);
    for (int y = 0; y < 4; ++y)
      for (int x = 16; x < 32; ++x) {
        uint8_t *p = &atlas.rgba[(y * 32 + x) * 4];
        p[0] = 255, p[1] = 0, p[2] = 0;
      }
    swap.addFamily("xbox", atlas, {{"white", {0, 0, 16, 4}}, {"red", {16, 0, 16, 4}}}, {});
    swap.setPage(768, 0, 944, 223);
    swap.addSlot({0, 128, 16, 4, ps1::input::BTN_CROSS, false, stockCrc});
  }
  void uploadStock() { gpu->writeVramWords(768, 128, 4, 4, stock.data()); }
  uint16_t word() const { return gpu->getVRAM()[128 * GPU::VRAM_WIDTH + 768].raw; }
};
} // namespace

TEST(IconSwap, LeavesARectWithoutTheStockIconAlone) {
  Fixture f; // VRAM still zero: the game hasn't uploaded its icons
  EXPECT_EQ(f.swap.apply(*f.gpu, [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "white"}; }), 0);
  EXPECT_EQ(f.word(), 0);
}

TEST(IconSwap, PaintsOverTheStockIconAndCanSwitchAndRestore) {
  Fixture f;
  f.uploadStock();
  std::string icon = "white";
  std::string family = "xbox";
  auto choose = [&](uint16_t) { return std::pair<std::string, std::string>{family, icon}; };

  EXPECT_EQ(f.swap.apply(*f.gpu, choose), 1);
  EXPECT_EQ(f.word(), 0x2222) << "white -> CLUT entry 2";
  EXPECT_EQ(f.swap.apply(*f.gpu, choose), 0) << "nothing changed: no rewrite";

  icon = "red";
  EXPECT_EQ(f.swap.apply(*f.gpu, choose), 1);
  EXPECT_EQ(f.word(), 0x3333);

  family.clear(); // the game's own icon again
  EXPECT_EQ(f.swap.apply(*f.gpu, choose), 1);
  EXPECT_EQ(f.word(), 0x1212);
}

TEST(IconSwap, RepaintsAfterTheGameReuploadsItsIcon) {
  Fixture f;
  f.uploadStock();
  auto choose = [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "white"}; };
  f.swap.apply(*f.gpu, choose);
  f.uploadStock();
  EXPECT_EQ(f.swap.apply(*f.gpu, choose), 1);
  EXPECT_EQ(f.word(), 0x2222);
}

TEST(IconSwap, AnIconOfTheWrongSizeKeepsTheStockOne) {
  Fixture f;
  f.uploadStock();
  f.swap.addFamily("tiny", solid(8, 8, 255, 255, 255), {{"white", {0, 0, 8, 8}}}, {});
  EXPECT_EQ(f.swap.apply(*f.gpu, [](uint16_t) { return std::pair<std::string, std::string>{"tiny", "white"}; }), 0);
  EXPECT_EQ(f.word(), 0x1212);
}

TEST(IconSwapQuantize, GreysStayGreyInASparsePalette) {
  // Greys 0x10 and 0xC8 only, plus a pale blue nearer to light grey.
  const std::array<uint16_t, 16> clut = {0x0000, 0x0842, 0x6739, 0x6A92};
  const auto words = quantize4(solid(4, 1, 160, 160, 155), 0, 0, 4, 1, clut);
  EXPECT_EQ(words[0] & 0xF, 2) << "light grey -> the grey entry, not pale blue";
}

TEST(IconSwap, AShortVariantFillsASlotOfItsSize) {
  // A keycap is 16x16 natively; the game's L1 cap slot is 16x12 (here 16x4).
  Fixture f;
  f.uploadStock();
  Image atlas = solid(16, 20, 255, 255, 255);
  for (int y = 16; y < 20; ++y)
    for (int x = 0; x < 16; ++x) {
      uint8_t *p = &atlas.rgba[(y * 16 + x) * 4];
      p[0] = 255, p[1] = 0, p[2] = 0;
    }
  f.swap.addFamily("keyboard", atlas, {{"key_q", {0, 0, 16, 16}}}, {}, {{"key_q", {0, 16, 16, 4}}});
  EXPECT_EQ(f.swap.apply(*f.gpu, [](uint16_t) { return std::pair<std::string, std::string>{"keyboard", "key_q"}; }), 1);
  EXPECT_EQ(f.word(), 0x3333) << "the red short variant, not the white 16x16 one";
}

TEST(IconSwap, ASlotWithAFixedPaletteIsQuantisedAgainstIt) {
  // VS prints its inline glyphs through a text palette, not the icon CLUT,
  // and fades rewrite that palette: the slot uses a constant copy of it.
  Fixture f;
  const std::array<uint16_t, 16> textRamp = {0x0000, 0x0421, 0x0421, 0x0421, 0x0421, 0xFFFF};
  const std::array<uint16_t, 16> faded{}; // a fade to black in VRAM: all zero
  f.gpu->writeVramWords(896, 222, 16, 1, faded.data());
  std::vector<uint16_t> stock(4 * 4, 0x0F0F);
  f.gpu->writeVramWords(768, 98, 4, 4, stock.data());
  IconSlot slot{0, 98, 16, 4, ps1::input::BTN_CIRCLE, false,
                crc32Words(stock.data(), stock.size())};
  slot.palette = textRamp;
  f.swap.addSlot(slot);
  f.swap.apply(*f.gpu, [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "white"}; });
  EXPECT_EQ(f.gpu->getVRAM()[98 * GPU::VRAM_WIDTH + 768].raw, 0x5555)
      << "white -> entry 5 of the fixed ramp, whatever VRAM holds";
}

namespace {
std::array<uint16_t, 16> clutAt(const GPU &gpu) {
  std::array<uint16_t, 16> c{};
  for (int i = 0; i < 16; ++i)
    c[i] = gpu.getVRAM()[223 * GPU::VRAM_WIDTH + 944 + i].raw;
  return c;
}
} // namespace

TEST(IconSwap, RecoloursTheClutForAFamilyAndRestoresIt) {
  Fixture f;
  f.uploadStock();
  f.swap.setClutGuard(crc32Words(kClut.data(), kClut.size()));
  f.swap.setClutColours("xbox", {{3, 0x03FF}}); // red -> yellow
  f.swap.addFamily("playstation", solid(16, 4, 255, 255, 255), {{"red", {0, 0, 16, 4}}}, {});
  std::string family = "xbox";
  auto choose = [&](uint16_t) { return std::pair<std::string, std::string>{family, "red"}; };

  EXPECT_EQ(f.swap.apply(*f.gpu, choose, family), 1);
  EXPECT_TRUE(f.swap.clutWritten());
  EXPECT_EQ(clutAt(*f.gpu)[3], 0x03FF);
  EXPECT_EQ(clutAt(*f.gpu)[2], kClut[2]) << "other entries untouched";
  EXPECT_EQ(f.swap.apply(*f.gpu, choose, family), 0) << "steady: no rewrite";
  EXPECT_FALSE(f.swap.clutWritten());

  family = "playstation"; // no colours of its own: the stock CLUT again
  f.swap.apply(*f.gpu, choose, family);
  EXPECT_EQ(clutAt(*f.gpu), kClut);

  family = "xbox";
  f.swap.apply(*f.gpu, choose, family);
  family.clear(); // the game's own icons: stock CLUT, stock icon
  f.swap.apply(*f.gpu, choose, family);
  EXPECT_EQ(clutAt(*f.gpu), kClut);
  EXPECT_EQ(f.word(), 0x1212);
}

TEST(IconSwap, LeavesAClutItDoesNotRecogniseAlone) {
  Fixture f;
  f.uploadStock();
  f.swap.setClutGuard(0x12345678); // not this CLUT's CRC
  f.swap.setClutColours("xbox", {{3, 0x03FF}});
  f.swap.apply(*f.gpu, [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "red"}; },
               "xbox");
  EXPECT_EQ(clutAt(*f.gpu), kClut);
}

TEST(IconSwap, RecolouredClutFollowsAReuploadOfTheStockOne) {
  Fixture f;
  f.uploadStock();
  f.swap.setClutGuard(crc32Words(kClut.data(), kClut.size()));
  f.swap.setClutColours("xbox", {{3, 0x03FF}});
  auto choose = [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "red"}; };
  f.swap.apply(*f.gpu, choose, "xbox");
  f.gpu->writeVramWords(944, 223, 16, 1, kClut.data()); // the game reloads it
  f.swap.apply(*f.gpu, choose, "xbox");
  EXPECT_EQ(clutAt(*f.gpu)[3], 0x03FF);
}

TEST(IconSwap, NoRecolourWhileNoSlotHoldsOurIcons) {
  // The icon page isn't in VRAM (or was overwritten): leave the CLUT alone.
  Fixture f; // no stock icon uploaded
  f.swap.setClutGuard(crc32Words(kClut.data(), kClut.size()));
  f.swap.setClutColours("xbox", {{3, 0x03FF}});
  f.swap.apply(*f.gpu, [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "red"}; },
               "xbox");
  EXPECT_FALSE(f.swap.clutWritten());
  EXPECT_EQ(clutAt(*f.gpu), kClut);
}

TEST(IconSwap, RecolourIsUndoneWhenThePageGoesAway) {
  Fixture f;
  f.uploadStock();
  f.swap.setClutGuard(crc32Words(kClut.data(), kClut.size()));
  f.swap.setClutColours("xbox", {{3, 0x03FF}});
  auto choose = [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "red"}; };
  f.swap.apply(*f.gpu, choose, "xbox");
  ASSERT_EQ(clutAt(*f.gpu)[3], 0x03FF);
  std::vector<uint16_t> other(4 * 4, 0x7777); // something else loaded over the icon
  f.gpu->writeVramWords(768, 128, 4, 4, other.data());
  f.swap.apply(*f.gpu, choose, "xbox");
  EXPECT_EQ(clutAt(*f.gpu), kClut) << "our CLUT goes back to the stock one";
}

TEST(IconSwap, AStockFallbackKeepsTheStockColours) {
  // A binding with no icon of the slot's size shows the game's icon, which
  // must not show through the recoloured entries.
  Fixture f;
  f.uploadStock();
  f.swap.setClutGuard(crc32Words(kClut.data(), kClut.size()));
  f.swap.setClutColours("xbox", {{3, 0x03FF}});
  f.swap.apply(*f.gpu, [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "none"}; },
               "xbox");
  EXPECT_EQ(clutAt(*f.gpu), kClut);
  EXPECT_EQ(f.word(), 0x1212);
}

TEST(IconSwap, RecolourKeepsTheStockSemiTransparencyBit) {
  Fixture f;
  std::array<uint16_t, 16> clut = kClut;
  clut[3] |= 0x8000;
  f.gpu->writeVramWords(944, 223, 16, 1, clut.data());
  f.uploadStock();
  f.swap.setClutGuard(crc32Words(clut.data(), clut.size()));
  f.swap.setClutColours("xbox", {{3, 0x03FF}, {4, 0x83FF}});
  f.swap.apply(*f.gpu, [](uint16_t) { return std::pair<std::string, std::string>{"xbox", "red"}; },
               "xbox");
  EXPECT_EQ(clutAt(*f.gpu)[3], 0x83FF) << "stock STP kept";
  EXPECT_EQ(clutAt(*f.gpu)[4], 0x03FF) << "and not invented";
}

TEST(IconSwapConfig, ClutColourEntriesAreChecked) {
  int entry = 0;
  uint16_t colour = 0;
  std::string err;
  EXPECT_TRUE(parseClutColour("14", 0x1EFC, entry, colour, err));
  EXPECT_EQ(entry, 14);
  EXPECT_EQ(colour, 0x1EFC);
  EXPECT_FALSE(parseClutColour("pink", 0x1EFC, entry, colour, err));
  EXPECT_FALSE(parseClutColour("0", 0x1EFC, entry, colour, err)) << "entry 0 is transparent";
  EXPECT_FALSE(parseClutColour("16", 0x1EFC, entry, colour, err));
  EXPECT_FALSE(parseClutColour("14x", 0x1EFC, entry, colour, err));
  EXPECT_FALSE(parseClutColour("14", 0x8000, entry, colour, err)) << "not 15-bit";
  EXPECT_FALSE(parseClutColour("14", -1, entry, colour, err));
}
