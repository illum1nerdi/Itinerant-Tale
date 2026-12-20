// ps1Runtime -- the host's menu toolkit; see runtime/ui/menu.h.

#include "runtime/ui/menu.h"

#include "runtime/input/input.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>

#include <toml.hpp>

// The bundled Japanese glyphs (third_party/fonts/mplus/mplus_j10r.txt,
// embedded by CMakeLists.txt).
extern const unsigned char kEmbeddedCjkFont[];
extern const unsigned long kEmbeddedCjkFontSize;

namespace ps1::ui {

// --- Canvas ---------------------------------------------------------------

void Canvas::clear(Rgb c) { fill(0, 0, w, h, c); }

void Canvas::put(int x, int y, Rgb c) {
  if (x < 0 || y < 0 || x >= w || y >= h || x < clipX0 || y < clipY0 || x >= clipX1 ||
      y >= clipY1)
    return;
  uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
  p[0] = c.r;
  p[1] = c.g;
  p[2] = c.b;
}

Rgb Canvas::at(int x, int y) const {
  if (x < 0 || y < 0 || x >= w || y >= h)
    return {};
  const uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
  return {p[0], p[1], p[2]};
}

void Canvas::fill(int x, int y, int fw, int fh, Rgb c) {
  for (int yy = std::max(0, y); yy < std::min(h, y + fh); ++yy)
    for (int xx = std::max(0, x); xx < std::min(w, x + fw); ++xx)
      put(xx, yy, c);
}

namespace {
uint8_t mix(uint8_t a, uint8_t b, int alpha) {
  return static_cast<uint8_t>((a * (256 - alpha) + b * alpha) >> 8);
}
Rgb mixRgb(Rgb a, Rgb b, int alpha) {
  return {mix(a.r, b.r, alpha), mix(a.g, b.g, alpha), mix(a.b, b.b, alpha)};
}
} // namespace

void Canvas::blend(int x, int y, int fw, int fh, Rgb c, int alpha) {
  alpha = std::clamp(alpha, 0, 256);
  for (int yy = std::max(0, y); yy < std::min(h, y + fh); ++yy)
    for (int xx = std::max(0, x); xx < std::min(w, x + fw); ++xx)
      put(xx, yy, mixRgb(at(xx, yy), c, alpha));
}

void Canvas::gradient(int x, int y, int fw, int fh, Rgb top, Rgb bottom, int alpha) {
  for (int i = 0; i < fh; ++i) {
    const int t = fh > 1 ? i * 256 / (fh - 1) : 0;
    blend(x, y + i, fw, 1, mixRgb(top, bottom, t), alpha);
  }
}

void Canvas::blit(const gpu::Image &src, int sx, int sy, int sw, int sh, int x, int y) {
  for (int j = 0; j < sh; ++j)
    for (int i = 0; i < sw; ++i) {
      const int u = sx + i, v = sy + j;
      if (u < 0 || v < 0 || u >= src.w || v >= src.h)
        continue;
      const uint8_t *p = &src.rgba[(static_cast<size_t>(v) * src.w + u) * 4];
      if (p[3] < 128)
        continue;
      put(x + i, y + j, {p[0], p[1], p[2]});
    }
}

// --- Font -----------------------------------------------------------------

namespace {

// Hand-authored for this project. Rows 0-6 are the cap height, 7-8 the
// descenders; '#' is lit. Widths are the strings' own (proportional), with
// one pixel between letters.
struct Glyph {
  char c;
  const char *rows[kGlyphH];
};

// clang-format off
constexpr Glyph kGlyphs[] = {
  {'A', {" ### ", "#   #", "#   #", "#####", "#   #", "#   #", "#   #", "", ""}},
  {'B', {"#### ", "#   #", "#   #", "#### ", "#   #", "#   #", "#### ", "", ""}},
  {'C', {" ####", "#    ", "#    ", "#    ", "#    ", "#    ", " ####", "", ""}},
  {'D', {"#### ", "#   #", "#   #", "#   #", "#   #", "#   #", "#### ", "", ""}},
  {'E', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#####", "", ""}},
  {'F', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#    ", "", ""}},
  {'G', {" ####", "#    ", "#    ", "#  ##", "#   #", "#   #", " ####", "", ""}},
  {'H', {"#   #", "#   #", "#   #", "#####", "#   #", "#   #", "#   #", "", ""}},
  {'I', {"###", " # ", " # ", " # ", " # ", " # ", "###", "", ""}},
  {'J', {"  ###", "   # ", "   # ", "   # ", "   # ", "#  # ", " ##  ", "", ""}},
  {'K', {"#   #", "#  # ", "# #  ", "##   ", "# #  ", "#  # ", "#   #", "", ""}},
  {'L', {"#    ", "#    ", "#    ", "#    ", "#    ", "#    ", "#####", "", ""}},
  {'M', {"#   #", "## ##", "# # #", "# # #", "#   #", "#   #", "#   #", "", ""}},
  {'N', {"#   #", "##  #", "# # #", "#  ##", "#   #", "#   #", "#   #", "", ""}},
  {'O', {" ### ", "#   #", "#   #", "#   #", "#   #", "#   #", " ### ", "", ""}},
  {'P', {"#### ", "#   #", "#   #", "#### ", "#    ", "#    ", "#    ", "", ""}},
  {'Q', {" ### ", "#   #", "#   #", "#   #", "# # #", "#  # ", " ## #", "", ""}},
  {'R', {"#### ", "#   #", "#   #", "#### ", "# #  ", "#  # ", "#   #", "", ""}},
  {'S', {" ####", "#    ", "#    ", " ### ", "    #", "    #", "#### ", "", ""}},
  {'T', {"#####", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "", ""}},
  {'U', {"#   #", "#   #", "#   #", "#   #", "#   #", "#   #", " ### ", "", ""}},
  {'V', {"#   #", "#   #", "#   #", "#   #", "#   #", " # # ", "  #  ", "", ""}},
  {'W', {"#   #", "#   #", "#   #", "# # #", "# # #", "## ##", "#   #", "", ""}},
  {'X', {"#   #", "#   #", " # # ", "  #  ", " # # ", "#   #", "#   #", "", ""}},
  {'Y', {"#   #", "#   #", " # # ", "  #  ", "  #  ", "  #  ", "  #  ", "", ""}},
  {'Z', {"#####", "    #", "   # ", "  #  ", " #   ", "#    ", "#####", "", ""}},
  {'a', {"", "", " ### ", "    #", " ####", "#   #", " ####", "", ""}},
  {'b', {"#    ", "#    ", "#### ", "#   #", "#   #", "#   #", "#### ", "", ""}},
  {'c', {"", "", " ###", "#   ", "#   ", "#   ", " ###", "", ""}},
  {'d', {"    #", "    #", " ####", "#   #", "#   #", "#   #", " ####", "", ""}},
  {'e', {"", "", " ### ", "#   #", "#####", "#    ", " ####", "", ""}},
  {'f', {"  ##", " #  ", "####", " #  ", " #  ", " #  ", " #  ", "", ""}},
  {'g', {"", "", " ####", "#   #", "#   #", "#   #", " ####", "    #", " ### "}},
  {'h', {"#    ", "#    ", "#### ", "#   #", "#   #", "#   #", "#   #", "", ""}},
  {'i', {"#", " ", "#", "#", "#", "#", "#", "", ""}},
  {'j', {"  #", "   ", "  #", "  #", "  #", "  #", "  #", "  #", "## "}},
  {'k', {"#   ", "#   ", "#  #", "# # ", "##  ", "# # ", "#  #", "", ""}},
  {'l', {"##", " #", " #", " #", " #", " #", " #", "", ""}},
  {'m', {"", "", "#### ", "# # #", "# # #", "# # #", "# # #", "", ""}},
  {'n', {"", "", "#### ", "#   #", "#   #", "#   #", "#   #", "", ""}},
  {'o', {"", "", " ### ", "#   #", "#   #", "#   #", " ### ", "", ""}},
  {'p', {"", "", "#### ", "#   #", "#   #", "#   #", "#### ", "#    ", "#    "}},
  {'q', {"", "", " ####", "#   #", "#   #", "#   #", " ####", "    #", "    #"}},
  {'r', {"", "", "# ##", "##  ", "#   ", "#   ", "#   ", "", ""}},
  {'s', {"", "", " ###", "#   ", " ## ", "   #", "### ", "", ""}},
  {'t', {" #  ", " #  ", "####", " #  ", " #  ", " #  ", "  ##", "", ""}},
  {'u', {"", "", "#   #", "#   #", "#   #", "#   #", " ####", "", ""}},
  {'v', {"", "", "#   #", "#   #", "#   #", " # # ", "  #  ", "", ""}},
  {'w', {"", "", "#   #", "#   #", "# # #", "# # #", " # # ", "", ""}},
  {'x', {"", "", "#   #", " # # ", "  #  ", " # # ", "#   #", "", ""}},
  {'y', {"", "", "#   #", "#   #", "#   #", "#   #", " ####", "    #", " ### "}},
  {'z', {"", "", "#####", "   # ", "  #  ", " #   ", "#####", "", ""}},
  {'0', {" ### ", "#   #", "#  ##", "# # #", "##  #", "#   #", " ### ", "", ""}},
  {'1', {" # ", "## ", " # ", " # ", " # ", " # ", "###", "", ""}},
  {'2', {" ### ", "#   #", "    #", "   # ", "  #  ", " #   ", "#####", "", ""}},
  {'3', {"#### ", "    #", "    #", " ### ", "    #", "    #", "#### ", "", ""}},
  {'4', {"   # ", "  ## ", " # # ", "#  # ", "#####", "   # ", "   # ", "", ""}},
  {'5', {"#####", "#    ", "#### ", "    #", "    #", "#   #", " ### ", "", ""}},
  {'6', {" ### ", "#    ", "#    ", "#### ", "#   #", "#   #", " ### ", "", ""}},
  {'7', {"#####", "    #", "   # ", "  #  ", "  #  ", "  #  ", "  #  ", "", ""}},
  {'8', {" ### ", "#   #", "#   #", " ### ", "#   #", "#   #", " ### ", "", ""}},
  {'9', {" ### ", "#   #", "#   #", " ####", "    #", "    #", " ### ", "", ""}},
  {'.', {"", "", "", "", "", "", "#", "", ""}},
  {',', {"", "", "", "", "", " #", " #", "# ", ""}},
  {':', {"", "", "#", "", "", "", "#", "", ""}},
  {';', {"", "", " #", "", "", "", " #", "# ", ""}},
  {'!', {"#", "#", "#", "#", "#", " ", "#", "", ""}},
  {'?', {" ### ", "#   #", "    #", "   # ", "  #  ", "     ", "  #  ", "", ""}},
  {'\'', {"#", "#", "", "", "", "", "", "", ""}},
  {'"', {"# #", "# #", "", "", "", "", "", "", ""}},
  {'-', {"", "", "", "####", "", "", "", "", ""}},
  {'+', {"", "  #  ", "  #  ", "#####", "  #  ", "  #  ", "", "", ""}},
  {'=', {"", "", "####", "", "####", "", "", "", ""}},
  {'*', {"# #", " # ", "# #", "", "", "", "", "", ""}},
  {'/', {"    #", "   # ", "   # ", "  #  ", " #   ", " #   ", "#    ", "", ""}},
  {'(', {" #", "# ", "# ", "# ", "# ", "# ", " #", "", ""}},
  {')', {"# ", " #", " #", " #", " #", " #", "# ", "", ""}},
  {'%', {"##  #", "## # ", "   # ", "  #  ", " #   ", " # ##", "#  ##", "", ""}},
  {'<', {"", "  #", " # ", "#  ", " # ", "  #", "", "", ""}},
  {'>', {"", "#  ", " # ", "  #", " # ", "#  ", "", "", ""}},
  {'_', {"", "", "", "", "", "", "", "#####", ""}},
  {'&', {" ##  ", "#  # ", "# #  ", " #   ", "# # #", "#  # ", " ## #", "", ""}},
};
// clang-format on
constexpr int kSpaceW = 3;

// Decodes one UTF-8 code point at text[i] and advances i. A malformed byte
// stands for itself (it will not be in the font and draws as a space).
char32_t nextCodePoint(std::string_view t, size_t &i) {
  const auto b = static_cast<uint8_t>(t[i++]);
  if (b < 0xC0)
    return b;
  int extra = 1;
  char32_t cp = b & 0x1F;
  if (b >= 0xF0) {
    extra = 3;
    cp = b & 0x07;
  } else if (b >= 0xE0) {
    extra = 2;
    cp = b & 0x0F;
  }
  for (int k = 0; k < extra; ++k) {
    if (i >= t.size() || (static_cast<uint8_t>(t[i]) & 0xC0) != 0x80)
      return b;
    cp = (cp << 6) | (static_cast<uint8_t>(t[i++]) & 0x3F);
  }
  return cp;
}

// A glyph as drawn: the nine rows, and one row above the cap line for the
// accents on capitals (the lower-case accents sit in rows 0 and 1, above the
// x-height, so nothing moves).
struct GlyphData {
  std::array<std::string, kGlyphH> rows;
  std::string above;
  int width = 0;
  /// A Japanese glyph: its 11 rows, drawn from one row above the cap line
  /// (in place of `above` and `rows`).
  std::vector<std::string> tall;
};

void setPx(std::string &row, int x) {
  if (x < 0)
    return;
  if (static_cast<int>(row.size()) <= x)
    row.resize(static_cast<size_t>(x) + 1, ' ');
  row[static_cast<size_t>(x)] = '#';
}

// The accented Latin letters FR/IT/DE/ES need, put together from the plain
// glyphs above: lower case gets a two-row mark over the x-height, capitals a
// one-row mark above the cap line, a cedilla hangs under the c. Original
// pixel work on the same proportional grid.
struct Composed {
  char32_t cp;
  char base;
  char mark; // a acute, g grave, c circumflex, d diaeresis, t tilde, z cedilla
};
// clang-format off
constexpr Composed kComposed[] = {
  {U'à','a','g'},{U'á','a','a'},{U'â','a','c'},{U'ä','a','d'},
  {U'è','e','g'},{U'é','e','a'},{U'ê','e','c'},{U'ë','e','d'},
  {U'ì','i','g'},{U'í','i','a'},{U'î','i','c'},{U'ï','i','d'},
  {U'ò','o','g'},{U'ó','o','a'},{U'ô','o','c'},{U'ö','o','d'},
  {U'ù','u','g'},{U'ú','u','a'},{U'û','u','c'},{U'ü','u','d'},
  {U'ñ','n','t'},{U'ç','c','z'},
  {U'À','A','g'},{U'Á','A','a'},{U'Â','A','c'},{U'Ä','A','d'},
  {U'È','E','g'},{U'É','E','a'},{U'Ê','E','c'},{U'Ë','E','d'},
  {U'Ì','I','g'},{U'Í','I','a'},{U'Î','I','c'},{U'Ï','I','d'},
  {U'Ò','O','g'},{U'Ó','O','a'},{U'Ô','O','c'},{U'Ö','O','d'},
  {U'Ù','U','g'},{U'Ú','U','a'},{U'Û','U','c'},{U'Ü','U','d'},
  {U'Ñ','N','t'},{U'Ç','C','z'},
};
// clang-format on

int rowsWidth(const GlyphData &g) {
  int w = static_cast<int>(g.above.size());
  for (const auto &r : g.rows)
    w = std::max(w, static_cast<int>(r.size()));
  return w;
}

GlyphData fromBase(const Glyph &b) {
  GlyphData g;
  for (int i = 0; i < kGlyphH; ++i)
    g.rows[i] = b.rows[i];
  g.width = rowsWidth(g);
  return g;
}

GlyphData compose(const Glyph &base, char mark) {
  GlyphData g = fromBase(base);
  const bool lower = base.c >= 'a' && base.c <= 'z';
  if (base.c == 'i') { // the dot goes; a stem in the middle of a 3 px cell
    for (int i = 0; i < kGlyphH; ++i)
      g.rows[i] = i >= 2 && i <= 6 ? " # " : "";
    g.width = 3;
  }
  const int c = (g.width - 1) / 2;
  std::string &r0 = lower ? g.rows[0] : g.above;
  std::string &r1 = lower ? g.rows[1] : g.above; // capitals: one row only
  switch (mark) {
  case 'a':
    setPx(r0, c + 1);
    if (lower)
      setPx(r1, c);
    break;
  case 'g':
    setPx(r0, c - 1);
    if (lower)
      setPx(r1, c);
    break;
  case 'c':
    setPx(r0, c);
    if (lower) {
      setPx(r1, c - 1);
      setPx(r1, c + 1);
    }
    break;
  case 'd':
    setPx(r1, c - 1);
    setPx(r1, c + 1);
    break;
  case 't':
    if (lower) { // a wave over two rows
      setPx(r0, c - 1);
      setPx(r0, c);
      setPx(r0, c + 2);
      setPx(r1, c - 2);
      setPx(r1, c + 1);
    } else {
      setPx(r0, c - 1);
      setPx(r0, c);
      setPx(r0, c + 1);
    }
    break;
  case 'z':
    setPx(g.rows[7], c);
    setPx(g.rows[8], c - 1);
    break;
  default: break;
  }
  g.width = rowsWidth(g);
  return g;
}

// --- Japanese glyphs: the bundled M+ font, or the disc's own ---------------

struct CjkSet {
  std::string source;
  std::map<char32_t, GlyphData> glyphs;
};

GlyphData toGlyphData(const CjkGlyph &k) {
  GlyphData g;
  g.tall.resize(kCjkH);
  for (int r = 0; r < kCjkH; ++r)
    for (int x = 0; x < kCjkW; ++x)
      if (k.rows[r] & (1u << (kCjkW - 1 - x)))
        setPx(g.tall[r], x);
  g.width = kCjkW - 1; // the cell's last column is its gap (a few glyphs use it: lines that join)
  return g;
}

std::mutex g_cjkMu;
std::shared_ptr<const CjkSet> g_cjk;               // the set in use
std::vector<std::shared_ptr<const CjkSet>> g_cjkOld; // kept: pointers into them may be held

std::shared_ptr<const CjkSet> makeSet(const std::map<char32_t, CjkGlyph> &from, std::string source) {
  auto s = std::make_shared<CjkSet>();
  s->source = std::move(source);
  for (const auto &[cp, k] : from)
    s->glyphs.emplace(cp, toGlyphData(k));
  return s;
}

std::shared_ptr<const CjkSet> cjkSet() {
  std::lock_guard<std::mutex> lock(g_cjkMu);
  if (!g_cjk) {
    const std::string_view text(reinterpret_cast<const char *>(kEmbeddedCjkFont),
                                static_cast<size_t>(kEmbeddedCjkFontSize));
    g_cjk = makeSet(parseCjkTable(text), "bundled");
  }
  return g_cjk;
}

const GlyphData *cjkGlyph(char32_t cp) {
  const auto set = cjkSet(); // kept alive by g_cjk / g_cjkOld
  const auto it = set->glyphs.find(cp);
  return it == set->glyphs.end() ? nullptr : &it->second;
}

const GlyphData *glyph(char32_t cp) {
  static const std::map<char32_t, GlyphData> table = [] {
    std::map<char32_t, GlyphData> t;
    for (const auto &b : kGlyphs)
      t[static_cast<char32_t>(static_cast<uint8_t>(b.c))] = fromBase(b);
    for (const auto &k : kComposed)
      for (const auto &b : kGlyphs)
        if (b.c == k.base)
          t[k.cp] = compose(b, k.mark);
    GlyphData sharpS; // the German sharp s
    sharpS.rows = {" ##  ", "#  # ", "#  # ", "# ## ", "#   #", "#   #", "# ## ", "", ""};
    sharpS.width = 5;
    t[U'ß'] = sharpS;
    GlyphData invBang; // the Spanish inverted ! and ?
    invBang.rows = {"#", " ", "#", "#", "#", "#", "#", "", ""};
    invBang.width = 1;
    t[U'¡'] = invBang;
    GlyphData invQ;
    invQ.rows = {"  #  ", "     ", "  #  ", " #   ", "#    ", "#   #", " ### ", "", ""};
    invQ.width = 5;
    t[U'¿'] = invQ;
    return t;
  }();
  const auto it = table.find(cp);
  if (it != table.end())
    return &it->second;
  return cp >= 0x80 ? cjkGlyph(cp) : nullptr;
}

} // namespace

int textWidth(std::string_view text) {
  int w = 0;
  for (size_t i = 0; i < text.size();) {
    const GlyphData *g = glyph(nextCodePoint(text, i));
    w += (g ? g->width : kSpaceW) + 1;
  }
  return w > 0 ? w - 1 : 0;
}

int drawText(Canvas &c, int x, int y, std::string_view text, Rgb color) {
  // The top two rows a little lighter, the bottom ones a little darker: the
  // soft vertical shading of the game's own menu text.
  const Rgb light = mixRgb(color, {255, 255, 255}, 80);
  const Rgb dark = mixRgb(color, {0, 0, 0}, 40);
  const Rgb shadow{12, 12, 24};
  int pen = x;
  for (size_t i = 0; i < text.size();) {
    const GlyphData *g = glyph(nextCodePoint(text, i));
    if (!g) {
      pen += kSpaceW + 1;
      continue;
    }
    // Shadow first (1 px right and down), then the letter over it.
    for (int pass = 0; pass < 2; ++pass) {
      auto plot = [&](const std::string &row, int gy) {
        for (int gx = 0; gx < static_cast<int>(row.size()); ++gx) {
          if (row[gx] != '#')
            continue;
          if (pass == 0)
            c.put(pen + gx + 1, y + gy + 1, shadow);
          else
            c.put(pen + gx, y + gy, gy < 2 ? light : gy >= 5 ? dark : color);
        }
      };
      if (!g->tall.empty()) { // a kana or kanji: one row higher, two lower
        for (int r = 0; r < static_cast<int>(g->tall.size()); ++r)
          plot(g->tall[r], r - 1);
        continue;
      }
      plot(g->above, -1);
      for (int gy = 0; gy < kGlyphH; ++gy)
        plot(g->rows[gy], gy);
    }
    pen += g->width + 1;
  }
  return pen > x ? pen - x - 1 : 0;
}

namespace {
// Japanese, for line breaking: kana, kanji, CJK punctuation, full-width forms.
bool isCjk(char32_t cp) {
  return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
         (cp >= 0xFF00 && cp <= 0xFFEF);
}
// Never at the start of a line (kinsoku): closing marks, small kana, the
// long-vowel mark, and the Latin closers when they follow Japanese.
bool noLineStart(char32_t cp) {
  static const std::u32string k =
      U"、。，．・：；？！）〕］｝〉》」』】ー～…‥ぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮヵヶ゛゜)]}.,!?:;%";
  return k.find(cp) != std::u32string::npos;
}
// Never at the end of a line: opening brackets.
bool noLineEnd(char32_t cp) {
  static const std::u32string k = U"（〔［｛〈《「『【(\[{";
  return k.find(cp) != std::u32string::npos;
}
void appendUtf8(std::string &out, char32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}
// A paragraph as the units a line may break between: words (between spaces)
// and, in Japanese, single characters with their kinsoku neighbours glued on.
// `space`: a space separates the unit from the one before.
struct Unit {
  std::string text;
  bool space = false;
};
std::vector<Unit> breakUnits(std::string_view para) {
  std::vector<Unit> units;
  bool pendingSpace = false, lastCjk = false, glueNext = false;
  for (size_t i = 0; i < para.size();) {
    const char32_t cp = nextCodePoint(para, i);
    if (cp == U' ') {
      pendingSpace = true;
      glueNext = false;
      continue;
    }
    const bool cjk = isCjk(cp);
    // Starts a new unit unless it continues a word, follows an opening
    // bracket, or may not start a line.
    const bool join = !units.empty() && !pendingSpace &&
                      (glueNext || (!cjk && !lastCjk) || noLineStart(cp));
    if (!join)
      units.push_back({std::string(), pendingSpace && !units.empty()});
    appendUtf8(units.back().text, cp);
    pendingSpace = false;
    lastCjk = cjk;
    glueNext = noLineEnd(cp);
  }
  return units;
}
} // namespace

std::vector<std::string> wrapText(std::string_view text, int maxW) {
  std::vector<std::string> lines;
  size_t start = 0;
  while (start <= text.size()) {
    const size_t nl = text.find('\n', start);
    const std::string_view para =
        text.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
    std::string line;
    for (const Unit &u : breakUnits(para)) {
      const std::string tryLine = line.empty() ? u.text : line + (u.space ? " " : "") + u.text;
      if (!line.empty() && textWidth(tryLine) > maxW) {
        lines.push_back(line);
        line = u.text;
      } else {
        line = tryLine;
      }
    }
    lines.push_back(line);
    if (nl == std::string_view::npos)
      break;
    start = nl + 1;
  }
  return lines;
}

std::map<char32_t, CjkGlyph> parseCjkTable(std::string_view text) {
  std::map<char32_t, CjkGlyph> out;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t eol = text.find('\n', pos);
    if (eol == std::string_view::npos)
      eol = text.size();
    const std::string line(text.substr(pos, eol - pos));
    pos = eol + 1;
    if (line.empty() || line[0] == '#')
      continue;
    std::istringstream in(line);
    std::string cpHex;
    in >> cpHex;
    CjkGlyph g;
    int n = 0;
    std::string rowHex;
    while (n < kCjkH && in >> rowHex)
      g.rows[n++] = static_cast<uint16_t>(std::stoul(rowHex, nullptr, 16));
    if (n == kCjkH && !cpHex.empty())
      out[static_cast<char32_t>(std::stoul(cpHex, nullptr, 16))] = g;
  }
  return out;
}

void setCjkGlyphs(std::map<char32_t, CjkGlyph> glyphs, std::string source) {
  std::shared_ptr<const CjkSet> next;
  if (glyphs.empty()) {
    const std::string_view text(reinterpret_cast<const char *>(kEmbeddedCjkFont),
                                static_cast<size_t>(kEmbeddedCjkFontSize));
    next = makeSet(parseCjkTable(text), "bundled");
  } else {
    next = makeSet(glyphs, std::move(source));
  }
  std::lock_guard<std::mutex> lock(g_cjkMu);
  if (g_cjk)
    g_cjkOld.push_back(g_cjk);
  g_cjk = std::move(next);
}

std::string cjkGlyphSource() { return cjkSet()->source; }

bool hasGlyph(char32_t cp) { return glyph(cp) != nullptr; }

// --- Frames ---------------------------------------------------------------

void drawWindow(Canvas &c, int x, int y, int w, int h) {
  // Body: deep blue at the top fading to near black, 7/8 opaque.
  c.gradient(x + 1, y + 1, w - 2, h - 2, {28, 40, 92}, {6, 8, 26}, 224);
  // Frame: light outer edge with its corners clipped, a dark inner line.
  const Rgb edge{168, 172, 196}, edgeDim{96, 100, 132}, inner{8, 8, 20};
  c.fill(x + 1, y, w - 2, 1, edge);
  c.fill(x, y + 1, 1, h - 2, edge);
  c.fill(x + 1, y + h - 1, w - 2, 1, edgeDim);
  c.fill(x + w - 1, y + 1, 1, h - 2, edgeDim);
  c.fill(x + 1, y + 1, w - 2, 1, inner);
  c.fill(x + 1, y + 1, 1, h - 2, inner);
}

void drawHighlight(Canvas &c, int x, int y, int w, int h) {
  c.gradient(x, y, w, h, {72, 96, 168}, {36, 52, 112}, 200);
  c.blend(x, y, w, 1, {170, 190, 240}, 140);
}

void drawCursor(Canvas &c, int x, int y) {
  // A small right-pointing wedge with a dark outline, tip at (x, y + 4).
  for (int i = 0; i < 5; ++i) {
    const int len = 5 - i;
    for (int k = -1; k <= len; ++k) {
      const bool outline = k == -1 || k == len;
      c.put(x - 5 + k + i, y + i, outline ? Rgb{10, 10, 24} : Rgb{240, 220, 150});
      if (i)
        c.put(x - 5 + k + i, y + 8 - i, outline ? Rgb{10, 10, 24} : Rgb{200, 170, 96});
    }
  }
}

void drawScrollBar(Canvas &c, int x, int y, int h, int total, int first, int shown) {
  if (h <= 0 || total <= 0 || shown >= total)
    return;
  shown = std::max(shown, 1);
  first = std::clamp(first, 0, total - shown);
  c.blend(x, y, 2, h, {236, 206, 128}, 60); // the track
  const int th = std::clamp(h * shown / total, 6, h);
  const int ty = y + (h - th) * first / (total - shown);
  c.blend(x - 1, ty, 4, th, {236, 206, 128}, 230); // the thumb
}

void drawArrow(Canvas &c, int x, int y, int dir, bool enabled) {
  const Rgb col = enabled ? Rgb{236, 206, 128} : Rgb{70, 72, 90};
  for (int i = 0; i < 4; ++i)
    for (int k = -i; k <= i; ++k)
      c.put(dir < 0 ? x + i : x + 3 - i, y + 3 + k, col);
}

void drawMark(Canvas &c, int x, int y) {
  const Rgb col{236, 206, 128};
  for (int i = 0; i < 3; ++i)
    for (int k = -i; k <= i; ++k) {
      c.put(x + 2 + k, y + i, col);
      c.put(x + 2 + k, y + 4 - i, col);
    }
}

void drawBackdrop(Canvas &c) {
  c.clear({0, 0, 0});
  c.gradient(0, 0, c.w, 96, {14, 18, 44}, {0, 0, 0});
}

// --- Icons ----------------------------------------------------------------

bool IconAtlas::load(const std::string &dir, std::string &err) {
  toml::value index;
  try {
    index = toml::parse(dir + "/icons.toml");
  } catch (const std::exception &e) {
    err = e.what();
    return false;
  }
  try {
    for (const auto &[family, list] : index.as_table()) {
      std::ifstream f(dir + "/" + family + ".png", std::ios::binary);
      const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                       std::istreambuf_iterator<char>());
      gpu::Image img;
      if (!gpu::decodeStoredPng(bytes, img, err)) {
        err = family + ".png: " + err;
        return false;
      }
      std::map<std::string, std::array<int, 4>> rects;
      for (const auto &[name, v] : list.as_table()) {
        const auto &r = v.at("native");
        rects[name] = {static_cast<int>(r.at(0).as_integer()), static_cast<int>(r.at(1).as_integer()),
                       static_cast<int>(r.at(2).as_integer()), static_cast<int>(r.at(3).as_integer())};
      }
      addFamily(family, std::move(img), std::move(rects));
    }
  } catch (const std::exception &e) {
    err = e.what();
    return false;
  }
  return true;
}

void IconAtlas::addFamily(const std::string &family, gpu::Image atlas,
                          std::map<std::string, std::array<int, 4>> rects) {
  families_[family] = Family{std::move(atlas), std::move(rects)};
}

bool IconAtlas::has(const std::string &family, const std::string &icon) const {
  const auto f = families_.find(family);
  return f != families_.end() && f->second.rects.count(icon);
}

std::array<int, 2> IconAtlas::size(const std::string &family, const std::string &icon) const {
  const auto f = families_.find(family);
  if (f == families_.end())
    return {0, 0};
  const auto r = f->second.rects.find(icon);
  if (r == f->second.rects.end())
    return {0, 0};
  return {r->second[2], r->second[3]};
}

int IconAtlas::draw(Canvas &c, int x, int y, const std::string &family,
                    const std::string &icon) const {
  const auto f = families_.find(family);
  if (f == families_.end())
    return 0;
  const auto r = f->second.rects.find(icon);
  if (r == f->second.rects.end())
    return 0;
  const auto &[rx, ry, rw, rh] = r->second;
  c.blit(f->second.atlas, rx, ry, rw, rh, x, y);
  return rw;
}

void drawPromptBar(Canvas &c, const IconAtlas &icons, const std::string &family,
                   const std::vector<Prompt> &prompts) {
  constexpr int kBarY = 218, kBarH = 20;
  c.gradient(0, kBarY, c.w, kBarH, {10, 12, 30}, {0, 0, 0}, 230);
  c.blend(0, kBarY, c.w, 1, {96, 100, 132}, 160);
  // Lay out right to left, so the bar ends at the right margin.
  struct Item {
    const Prompt *p;
    int w;
  };
  std::vector<Item> items;
  int total = 0;
  for (const auto &p : prompts) {
    int w = 0;
    for (const auto &name : p.icons) {
      const int iw = icons.size(family, name)[0];
      w += (iw ? iw : textWidth("[" + name + "]")) + 1;
    }
    w += 2 + textWidth(p.label);
    items.push_back({&p, w});
    total += w;
  }
  total += 12 * (static_cast<int>(items.size()) - 1);
  int x = std::max(4, c.w - 8 - total);
  for (const auto &it : items) {
    for (const auto &name : it.p->icons) {
      const auto sz = icons.size(family, name);
      if (sz[0]) {
        icons.draw(c, x, kBarY + 2 + (16 - sz[1]) / 2, family, name);
        x += sz[0] + 1;
      } else {
        x += drawText(c, x, kBarY + 6, "[" + name + "]", kTextColor) + 1;
      }
    }
    x += 2;
    x += drawText(c, x, kBarY + 6, it.p->label, kTextColor);
    x += 12;
  }
}

// --- Menus ----------------------------------------------------------------

uint16_t confirmButton(bool modern) {
  return modern ? input::BTN_CROSS : input::BTN_CIRCLE;
}
uint16_t backButton(bool modern) { return modern ? input::BTN_CIRCLE : input::BTN_CROSS; }

Action actionForButton(uint16_t b, bool modern) {
  if (b == input::BTN_UP)
    return Action::Up;
  if (b == input::BTN_DOWN)
    return Action::Down;
  if (b == input::BTN_LEFT)
    return Action::Left;
  if (b == input::BTN_RIGHT)
    return Action::Right;
  if (b == confirmButton(modern))
    return Action::Confirm;
  if (b == backButton(modern))
    return Action::Back;
  if (b == input::BTN_L1)
    return Action::PrevPage;
  if (b == input::BTN_R1)
    return Action::NextPage;
  if (b == input::BTN_L2)
    return Action::PrevStill;
  if (b == input::BTN_R2)
    return Action::NextStill;
  return Action::None;
}

int moveCursor(const std::vector<Row> &rows, int cursor, int step) {
  const int n = static_cast<int>(rows.size());
  if (n == 0)
    return -1;
  int i = cursor;
  if (i < 0 || i >= n)
    i = step > 0 ? -1 : n;
  for (int tries = 0; tries < n; ++tries) {
    i = ((i + step) % n + n) % n;
    if (rows[i].enabled)
      return i;
  }
  return cursor;
}

namespace {
constexpr int kCellW = 54; // the width of one icon cell in a row

// `text` cut to fit `maxW` pixels, with ".." for what was dropped.
std::string ellipsize(const std::string &text, int maxW) {
  if (textWidth(text) <= maxW)
    return text;
  std::string t = text;
  while (!t.empty() && textWidth(t + "..") > maxW)
    t.pop_back();
  return t + "..";
}
} // namespace

namespace {
// The body window, and the fixed help box at its bottom (View::fixedHelp):
// 2.25 lines, under a divider, the rows above it.
constexpr int kBodyX = 8, kBodyY = 36, kBodyH = 176;
constexpr int kTextX = kBodyX + 10;
// The body window's and its text's widths on a canvas `canvasW` wide.
constexpr int bodyWOf(int canvasW) { return canvasW - 16; }
constexpr int textWOf(int canvasW) { return bodyWOf(canvasW) - 20; }
constexpr int kHelpH = (kHelpLines4 * kLineH + 3) / 4;      // 23 px
constexpr int kHelpTop = kBodyY + kBodyH - 5 - kHelpH;       // 184
constexpr int kHelpRule = kHelpTop - 3;                      // the divider
constexpr int kRowsLimit = kHelpTop - 5;                     // rows end above it
// The part of a row that peeks out under a list that goes on.
int peekH(int rowH) { return rowH / 4; }

// Where the rows start: under the paragraphs and the column titles.
int rowsTopOf(const View &v) {
  int y = kBodyY + 8;
  for (const auto &para : v.body)
    y += static_cast<int>(wrapText(para, textWOf(v.width)).size()) * kLineH + 4;
  y += 2;
  if (!v.columnHeads.empty())
    y += kLineH + 2;
  return y;
}

// The header's tabs (View::tabs): the page-turn button icons at both ends,
// the tabs between them, scrolled so the one on show fits; an arrow on a
// side with tabs out of sight.
void drawTabs(Canvas &c, const View &v, const IconAtlas &icons, const std::string &family) {
  constexpr int kY = 8, kH = 22, kTabY = kY + 3, kTabH = kH - 6, kGap = 1, kArrowW = 7, kPad = 4;
  auto drawIcon = [&](const std::string &name, int x, bool right) {
    const auto sz = icons.size(family, name);
    const int w = sz[0] ? sz[0] : textWidth("[" + name + "]");
    const int ix = right ? x - w : x;
    if (sz[0])
      icons.draw(c, ix, kY + (kH - sz[1]) / 2, family, name);
    else if (!name.empty())
      drawText(c, ix, kY + 6, "[" + name + "]", kTextColor);
    return name.empty() ? 0 : w;
  };
  const int x0 = 11 + drawIcon(v.tabIconL, 11, false) + 3;
  const int x1 = c.w - 11 - drawIcon(v.tabIconR, c.w - 11, true) - 3;
  const int n = static_cast<int>(v.tabs.size());
  const int cur = std::clamp(v.tab, 0, n - 1);
  std::vector<int> tw(n);
  int total = -kGap;
  for (int i = 0; i < n; ++i)
    total += (tw[i] = textWidth(v.tabs[i]) + 2 * kPad) + kGap;
  int first = 0, last = n - 1, x = x0;
  if (total <= x1 - x0) {
    x = x0 + (x1 - x0 - total) / 2; // all fit: centred
  } else {
    // Room for an arrow at each end; the tabs from `first` through the one
    // on show must fit, then as many after it as still do.
    const int avail = x1 - x0 - 2 * kArrowW;
    auto span = [&](int a, int b) {
      int w = -kGap;
      for (int i = a; i <= b; ++i)
        w += tw[i] + kGap;
      return w;
    };
    first = 0;
    while (first < cur && span(first, cur) > avail)
      ++first;
    last = cur;
    while (last + 1 < n && span(first, last + 1) <= avail)
      ++last;
    // Room left over after the last: show earlier tabs instead of a gap.
    while (first > 0 && span(first - 1, last) <= avail)
      --first;
    x = x0 + kArrowW;
    if (first > 0)
      drawArrow(c, x0, kY + 8, -1, true);
    if (last < n - 1)
      drawArrow(c, x1 - 4, kY + 8, +1, true);
  }
  for (int i = first; i <= last; ++i) {
    if (i == cur) {
      drawHighlight(c, x, kTabY, tw[i], kTabH);
      drawText(c, x + kPad, kY + 6, v.tabs[i], kHeadColor);
    } else {
      c.blend(x, kTabY, tw[i], kTabH, {44, 56, 112}, 90);
      drawText(c, x + kPad, kY + 6, v.tabs[i], kDimColor);
    }
    x += tw[i] + kGap;
  }
}
} // namespace

int helpLines(const std::string &text, int width) {
  return text.empty() ? 0 : static_cast<int>(wrapText(text, textWOf(width)).size());
}

int helpMaxScroll(const std::string &text, int width) {
  return std::max(0, helpLines(text, width) - kHelpLines4 / 4);
}

int rowsAboveHelp(const View &v) {
  return std::max(1, (kRowsLimit - rowsTopOf(v) - peekH(v.rowH)) / v.rowH);
}

void drawView(Canvas &c, const View &v, const IconAtlas &icons, const std::string &family) {
  drawBackdrop(c);
  // Header: the menu's name in gold, the page's name, its number on the
  // right; or the page tabs.
  drawWindow(c, 8, 8, c.w - 16, 22);
  if (!v.tabs.empty()) {
    drawTabs(c, v, icons, family);
  } else {
    int hx = 16;
    hx += drawText(c, hx, 14, v.title, kHeadColor);
    if (!v.heading.empty()) {
      hx += 6;
      drawText(c, hx, 14, v.heading, kTextColor);
    }
    if (!v.pageInfo.empty())
      drawText(c, c.w - 16 - textWidth(v.pageInfo), 14, v.pageInfo, kDimColor);
  }

  // Body.
  const int bodyW = bodyWOf(c.w);
  drawWindow(c, kBodyX, kBodyY, bodyW, kBodyH);
  const int textX = kTextX;
  const int textW = textWOf(c.w);
  int y = kBodyY + 8;
  for (const auto &para : v.body) {
    for (const auto &line : wrapText(para, textW)) {
      drawText(c, textX, y, line, kTextColor);
      y += kLineH;
    }
    y += 4;
  }
  y += 2;

  // Rows, and the preview on their right.
  const int rowsX = textX + 8;
  const bool side = v.previewW > 0 && !v.previewBelow;
  const int rowsWNormal = textW - 8 - (side ? v.previewW + 8 : 0);
  const int rowsW = rowsWNormal;
  const int kRowH = v.rowH;
  const int cellsRight = rowsX + rowsW - 4;
  if (!v.columnHeads.empty()) { // titles over the icon cells
    const int n = static_cast<int>(v.columnHeads.size());
    for (int k = 0; k < n; ++k) {
      const std::string &h = v.columnHeads[k];
      const int cx = cellsRight - (n - k) * kCellW;
      drawText(c, cx + (kCellW - textWidth(h)) / 2, y, h, kHeadColor);
    }
    y += kLineH + 2;
  }
  const int rowsTop = y;
  const int shownRows = v.maxRows > 0 ? std::min<int>(v.maxRows, static_cast<int>(v.rows.size()))
                                      : static_cast<int>(v.rows.size());
  const int firstRow = std::clamp(v.firstRow, 0, static_cast<int>(v.rows.size()) - shownRows);
  // Pinned rows (Continue / Start): the panel's bottom, above the footnote,
  // under a divider.
  int nPinned = 0;
  for (const Row &r : v.rows)
    nPinned += r.pinned ? 1 : 0;
  const int noteLinesAll =
      v.footnote.empty() ? 0 : static_cast<int>(wrapText(v.footnote, textW).size());
  const int pinnedTop =
      kBodyY + kBodyH - 6 - noteLinesAll * kLineH - (noteLinesAll ? 2 : 0) - nPinned * kRowH;
  if (nPinned > 0) {
    c.blend(rowsX - 2, pinnedTop - 4, textW - 6, 1, {236, 206, 128}, 90);
  }
  int pinIdx = 0;
  // A list that goes on past what is shown: the next row peeks out a quarter
  // of its height (fixed help box pages).
  const bool peek = v.fixedHelp && v.maxRows > 0 && firstRow + shownRows < static_cast<int>(v.rows.size()) &&
                    !v.rows[firstRow + shownRows].pinned;
  const int lastDrawn = firstRow + shownRows + (peek ? 1 : 0);
  for (int i = 0; i < static_cast<int>(v.rows.size()); ++i) {
    const Row &r = v.rows[i];
    if (!r.pinned && (i < firstRow || i >= lastDrawn))
      continue;
    if (peek && i == firstRow + shownRows)
      c.setClip(0, rowsTop, c.w, shownRows * kRowH + peekH(kRowH));
    else
      c.resetClip();
    const int ry = r.pinned ? pinnedTop + (pinIdx++) * kRowH : rowsTop + (i - firstRow) * kRowH;
    const int rowsW = r.pinned ? textW - 8 : rowsWNormal;
    // Rows tighter than 13 px (long scrolling pages) sit a pixel higher.
    const int tight = kRowH < 13 ? 1 : 0;
    if (i == v.cursor) {
      drawHighlight(c, rowsX - 2, ry, rowsW + 2, kRowH - 1);
      drawCursor(c, rowsX - 3, ry + 2 - tight);
    }
    const Rgb col = r.enabled ? kTextColor : kDimColor;
    if (r.kind == Row::Kind::Choice && r.marked)
      drawMark(c, rowsX + 3, ry + 4 - tight);
    int labelX = rowsX + 12;
    if (!r.labelIcon.family.empty()) {
      const int iw = icons.draw(c, labelX, ry + (kRowH - 16) / 2, r.labelIcon.family, r.labelIcon.icon);
      labelX += (iw ? iw : 0) + 4;
    }
    drawText(c, labelX, ry + (kRowH - kGlyphH) / 2 + 1 - (kRowH > 13 ? 0 : 1), r.label, col);
    for (size_t k = 0; k < r.icons.size(); ++k) {
      const RowIcon &ic = r.icons[k];
      const int cx = cellsRight - (static_cast<int>(r.icons.size()) - static_cast<int>(k)) * kCellW;
      if (ic.focus) { // the cell a press of Confirm changes
        c.blend(cx + 1, ry, kCellW - 2, kRowH - 1, {236, 206, 128}, 70);
        c.blend(cx + 1, ry, kCellW - 2, 1, {236, 206, 128}, 220);
        c.blend(cx + 1, ry + kRowH - 2, kCellW - 2, 1, {236, 206, 128}, 220);
        c.blend(cx + 1, ry, 1, kRowH - 1, {236, 206, 128}, 220);
        c.blend(cx + kCellW - 2, ry, 1, kRowH - 1, {236, 206, 128}, 220);
      }
      const auto sz = icons.size(ic.family, ic.icon);
      if (sz[0]) {
        icons.draw(c, cx + (kCellW - sz[0]) / 2, ry + (kRowH - sz[1]) / 2, ic.family, ic.icon);
      } else if (!ic.text.empty()) {
        const std::string t = ellipsize(ic.text, kCellW - 4);
        drawText(c, cx + (kCellW - textWidth(t)) / 2, ry + (kRowH - kGlyphH) / 2 + 1, t,
                 ic.dim ? kDimColor : kTextColor);
      }
    }
    if (r.kind == Row::Kind::Picker) {
      const int vw = textWidth(r.value);
      const int right = rowsX + rowsW - 6;
      drawArrow(c, right - 4, ry + 2 - tight, +1, r.enabled && r.canRight);
      drawText(c, right - 8 - vw, ry + 2 - tight, r.value, col);
      drawArrow(c, right - 16 - vw, ry + 2 - tight, -1, r.enabled && r.canLeft);
    }
  }
  c.resetClip();
  {
    // The scroll bar: a track as tall as the rows on show, a thumb sized and
    // placed by the part of the list they are, just inside the window's
    // right edge (the rows end 10 px short of it).
    int total = 0, first = 0, shown = 0;
    if (v.scrollTotal > 0) {
      total = v.scrollTotal;
      first = v.scrollFirst;
      shown = static_cast<int>(v.rows.size()) - nPinned;
    } else if (v.maxRows > 0) {
      total = static_cast<int>(v.rows.size()) - nPinned;
      first = firstRow;
      shown = shownRows - nPinned;
    }
    if (shown > 0 && total > shown)
      drawScrollBar(c, kBodyX + bodyW - 7, rowsTop, shown * kRowH - 1, total, first, shown);
  }
  if (v.preview && v.previewW > 0 && v.previewBelow) {
    // Under the rows, down to the footnote's first line.
    const int py = rowsTop + (shownRows - nPinned) * kRowH + 4;
    const int noteLines =
        v.footnote.empty() ? 0 : static_cast<int>(wrapText(v.footnote, textW).size());
    const int bottom = v.fixedHelp ? kHelpRule - 3
                       : (nPinned ? pinnedTop - 6 : kBodyY + kBodyH - 6 - noteLines * kLineH - 4);
    v.preview(c, rowsX - 2, py, rowsW + 2, std::max(0, bottom - py));
  } else if (v.preview && v.previewW > 0) {
    const int px = kBodyX + bodyW - 10 - v.previewW;
    const int ph = (nPinned ? pinnedTop - 8 : kBodyY + kBodyH - 8 - (v.footnote.empty() ? 0 : 24)) -
                   rowsTop;
    v.preview(c, px, rowsTop, v.previewW, std::max(0, ph));
  }

  if (v.fixedHelp) {
    // The help box: always the same size, the text scrolled inside it.
    c.blend(rowsX - 2, kHelpRule, textW - 6, 1, {236, 206, 128}, 90);
    const auto lines = wrapText(v.footnote, textW);
    const int n = static_cast<int>(lines.size());
    const int scroll = std::clamp(v.helpScroll, 0, std::max(0, n - kHelpLines4 / 4));
    c.setClip(0, kHelpTop, c.w, kHelpH);
    for (int k = scroll; k < n && k <= scroll + kHelpLines4 / 4; ++k)
      drawText(c, textX, kHelpTop + (k - scroll) * kLineH, lines[k], kNoteColor);
    c.resetClip();
    drawScrollBar(c, kBodyX + bodyW - 7, kHelpTop, kHelpH, n, scroll, kHelpLines4 / 4);
  } else if (!v.footnote.empty()) {
    const auto lines = wrapText(v.footnote, textW);
    int fy = kBodyY + kBodyH - 6 - static_cast<int>(lines.size()) * kLineH;
    for (const auto &line : lines) {
      drawText(c, textX, fy, line, kNoteColor);
      fy += kLineH;
    }
  }

  drawPromptBar(c, icons, family, v.prompts);
}

void drawRowsPanel(Canvas &c, const std::vector<Row> &rows, int cursor) {
  constexpr int kRowH = 13, kPadY = 6, kPromptBarY = 218;
  const int n = static_cast<int>(rows.size());
  const int h = n * kRowH + 2 * kPadY;
  const int x = 8, w = c.w - 16, y = kPromptBarY - 4 - h;
  drawWindow(c, x, y, w, h);
  const int rowsX = x + 10, rowsW = w - 20;
  for (int i = 0; i < n; ++i) {
    const Row &r = rows[i];
    const int ry = y + kPadY + i * kRowH;
    if (i == cursor) {
      drawHighlight(c, rowsX - 2, ry, rowsW + 2, kRowH - 1);
      drawCursor(c, rowsX - 3, ry + 2);
    }
    const Rgb col = r.enabled ? kTextColor : kDimColor;
    drawText(c, rowsX + 12, ry + (kRowH - kGlyphH) / 2, r.label, col);
    if (r.kind == Row::Kind::Picker) {
      const int vw = textWidth(r.value);
      const int right = rowsX + rowsW - 6;
      drawArrow(c, right - 4, ry + 2, +1, r.enabled && r.canRight);
      drawText(c, right - 8 - vw, ry + 2, r.value, col);
      drawArrow(c, right - 16 - vw, ry + 2, -1, r.enabled && r.canLeft);
    }
  }
}

std::vector<std::string> layoutProblems(const View &v) {
  std::vector<std::string> out;
  // The same numbers as drawView.
  const int kRowH = v.rowH;
  const int bodyW = bodyWOf(v.width);
  const int textX = kBodyX + 10, textW = bodyW - 20;

  int hx = 16 + textWidth(v.title);
  if (!v.heading.empty())
    hx += 6 + textWidth(v.heading);
  const int pageW = v.pageInfo.empty() ? 0 : 8 + textWidth(v.pageInfo);
  if (v.tabs.empty() && hx + pageW > v.width - 16)
    out.push_back("header too wide: " + v.title + " " + v.heading);

  int y = kBodyY + 8;
  for (const auto &para : v.body)
    y += static_cast<int>(wrapText(para, textW).size()) * kLineH + 4;
  y += 2;
  if (!v.columnHeads.empty())
    y += kLineH + 2;
  const int rowsX = textX + 8;
  const bool side = v.previewW > 0 && !v.previewBelow;
  const int rowsW = textW - 8 - (side ? v.previewW + 8 : 0);
  for (const Row &r : v.rows) {
    const int labelEnd = rowsX + 12 + (r.labelIcon.family.empty() ? 0 : 20) + textWidth(r.label);
    const int cellsLeft = rowsX + rowsW - 4 - static_cast<int>(r.icons.size()) * kCellW;
    if (!r.icons.empty() && labelEnd + 4 > cellsLeft)
      out.push_back("label runs into its icons: " + r.label);
    if (r.kind == Row::Kind::Picker) {
      const int leftArrow = rowsX + rowsW - 6 - 16 - textWidth(r.value);
      if (labelEnd + 6 > leftArrow)
        out.push_back("label runs into its value: " + r.label + " / " + r.value);
    } else if (labelEnd > rowsX + rowsW) {
      out.push_back("label too wide: " + r.label);
    }
  }
  const int shownRows = v.maxRows > 0 ? std::min<int>(v.maxRows, static_cast<int>(v.rows.size()))
                                      : static_cast<int>(v.rows.size());
  // Pinned rows sit below, under a divider: 4 px of gap and the rule.
  int nPinned = 0;
  for (const Row &r : v.rows)
    nPinned += r.pinned ? 1 : 0;
  int rowsBottom = y + (shownRows - nPinned) * kRowH + (nPinned ? nPinned * kRowH + 8 : 0);
  const int noteLines =
      v.footnote.empty() ? 0 : static_cast<int>(wrapText(v.footnote, textW).size());
  int limit = kBodyY + kBodyH - 6 - noteLines * kLineH - (noteLines ? 2 : -2);
  if (v.fixedHelp) { // the help scrolls in its box; the rows end above it
    limit = kRowsLimit;
    if (shownRows < static_cast<int>(v.rows.size()))
      rowsBottom += peekH(kRowH);
  }
  if (rowsBottom > limit)
    out.push_back("text and rows run " + std::to_string(rowsBottom - limit) +
                  " px past the body window: " + v.heading);

  int total = 0;
  for (const auto &p : v.prompts) {
    int w = 2 + textWidth(p.label);
    for (const auto &name : p.icons)
      w += (name.empty() ? 0 : 16) + 1;
    total += w;
  }
  if (!v.prompts.empty())
    total += 12 * (static_cast<int>(v.prompts.size()) - 1);
  if (total > v.width - 16)
    out.push_back("prompt bar too wide (" + std::to_string(total) + " px): " + v.heading);
  return out;
}

} // namespace ps1::ui
