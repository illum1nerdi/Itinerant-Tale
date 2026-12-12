#include "runtime/ui/jp_disc_font.h"

#include "runtime/cdrom/virtual_fs.h"

#include <fmt/format.h>

extern const unsigned char kEmbeddedJpTextCodes[];
extern const unsigned long kEmbeddedJpTextCodesSize;
extern const unsigned char kEmbeddedCjkFont[];
extern const unsigned long kEmbeddedCjkFontSize;

namespace ps1::ui {

namespace {

// Decodes one UTF-8 character at s[i], advancing i; 0 on a bad sequence.
char32_t utf8At(std::string_view s, size_t &i) {
  const auto b = static_cast<unsigned char>(s[i++]);
  int n = b < 0x80 ? 0 : (b >> 5) == 6 ? 1 : (b >> 4) == 14 ? 2 : (b >> 3) == 30 ? 3 : -1;
  if (n < 0)
    return 0;
  char32_t cp = n == 0 ? b : b & (0x3F >> n);
  for (int k = 0; k < n; ++k) {
    if (i >= s.size())
      return 0;
    const auto c = static_cast<unsigned char>(s[i++]);
    if ((c & 0xC0) != 0x80)
      return 0;
    cp = (cp << 6) | (c & 0x3F);
  }
  return cp;
}

constexpr int kW = 12, kH = 11;
// Usable cells of each 512-code block (BATTLE's VRAM upload; page 2 starts at
// y = 66, so its blocks 4 and 5 begin at cell 126).
constexpr int kBlockLo[6] = {0, 0, 0, 0, 126, 126};
constexpr int kBlockHi = 420;
constexpr int kPageRow0[3] = {0, 224, 448 - 66}; // first pixel row of each page

} // namespace

std::map<uint16_t, char32_t> parseJpTextCodes(std::string_view text) {
  std::map<uint16_t, char32_t> out;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t end = text.find('\n', pos);
    if (end == std::string_view::npos)
      end = text.size();
    std::string_view line = text.substr(pos, end - pos);
    pos = end + 1;
    if (line.empty() || line[0] == '#')
      continue;
    unsigned code = 0;
    size_t i = 0;
    int digits = 0;
    for (; i < line.size(); ++i, ++digits) {
      const char c = line[i];
      const int v = c >= '0' && c <= '9' ? c - '0'
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10
                    : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                           : -1;
      if (v < 0)
        break;
      code = code * 16 + unsigned(v);
    }
    if (digits == 0 || i >= line.size() || line[i] != ' ')
      continue;
    ++i;
    const char32_t cp = utf8At(line, i);
    if (cp && code < 0x10000)
      out[uint16_t(code)] = cp;
  }
  return out;
}

const std::map<uint16_t, char32_t> &jpTextCodes() {
  static const auto table = parseJpTextCodes(
      std::string_view(reinterpret_cast<const char *>(kEmbeddedJpTextCodes),
                       static_cast<size_t>(kEmbeddedJpTextCodesSize)));
  return table;
}

std::vector<uint8_t> jpDiscGlyphLevels(const std::vector<uint8_t> &sd, uint16_t code) {
  const int block = code >> 9, cell = code & 0x1FF;
  if (block >= 6 || cell < kBlockLo[block] || cell >= kBlockHi || sd.size() < 32)
    return {};
  // SYSTEM.DAT starts with 8 u32 section offsets; section 7 is the font, a
  // 256-pixel-wide 4-bit image whose nibbles hold two 2-bit planes.
  const uint32_t off = uint32_t(sd[28]) | uint32_t(sd[29]) << 8 | uint32_t(sd[30]) << 16 |
                       uint32_t(sd[31]) << 24;
  const int page = code >> 10, plane = (code >> 9) & 1;
  const int row = cell / 21, col = cell % 21;
  const size_t y0 = size_t(kPageRow0[page] + row * kH);
  std::vector<uint8_t> out(kW * kH);
  for (int y = 0; y < kH; ++y) {
    const size_t base = size_t(off) + (y0 + size_t(y)) * 128;
    for (int x = 0; x < kW; ++x) {
      const int px = col * kW + x;
      const size_t at = base + size_t(px / 2);
      if (at >= sd.size())
        return {};
      const uint8_t b = sd[at];
      const int n = (px & 1) ? (b >> 4) : (b & 15);
      out[size_t(y * kW + x)] = uint8_t((n >> (2 * plane)) & 3);
    }
  }
  return out;
}

CjkGlyph jpMenuGlyph(const std::vector<uint8_t> &levels) {
  CjkGlyph g;
  if (levels.size() != size_t(kW * kH))
    return g;
  // The strokes sit in columns 1-10 (column 0 and 11 hold only faint edge
  // pixels); levels 1 is anti-aliasing, 2-3 the stroke.
  for (int y = 0; y < kH && y < kCjkH; ++y)
    for (int x = 1; x <= kCjkW; ++x)
      if (levels[size_t(y * kW + x)] >= 2)
        g.rows[size_t(y)] |= uint16_t(1u << (kCjkW - x));
  return g;
}

std::map<char32_t, CjkGlyph> jpDiscGlyphs(const std::vector<uint8_t> &sd,
                                          const std::map<uint16_t, char32_t> &codes) {
  std::map<char32_t, CjkGlyph> out;
  for (const auto &[code, cp] : codes) {
    const auto lv = jpDiscGlyphLevels(sd, code);
    if (lv.empty())
      continue;
    out[cp] = jpMenuGlyph(lv);
  }
  return out;
}

bool useJpDiscFont(ps1::cdrom::VirtualFs &fs) {
  std::optional<std::vector<uint8_t>> sd;
  {
    auto lock = fs.lockImage();
    sd = fs.readFile("BATTLE/SYSTEM.DAT");
  }
  if (!sd || sd->size() < 32) {
    fmt::print(stderr, "[font] the Japanese disc's BATTLE/SYSTEM.DAT is missing: bundled font kept\n");
    return false;
  }
  auto disc = jpDiscGlyphs(*sd, jpTextCodes());
  if (disc.size() < 100) { // not the font we expect
    fmt::print(stderr, "[font] the disc's font didn't decode ({} glyphs): bundled font kept\n",
               disc.size());
    return false;
  }
  auto merged = parseCjkTable(std::string_view(reinterpret_cast<const char *>(kEmbeddedCjkFont),
                                               static_cast<size_t>(kEmbeddedCjkFontSize)));
  const size_t n = disc.size();
  for (auto &[cp, g] : disc)
    merged[cp] = g;
  setCjkGlyphs(std::move(merged), "disc");
  fmt::print("[font] menus use the Japanese disc's font ({} characters; the rest bundled)\n", n);
  return true;
}

} // namespace ps1::ui
