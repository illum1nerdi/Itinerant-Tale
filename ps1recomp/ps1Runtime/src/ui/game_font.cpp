// Vagrant Story's fonts read from VRAM at run time (runtime/ui/game_font.h).

#include "runtime/ui/game_font.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace ps1::ui {

namespace {

constexpr int kVramW = 1024, kVramH = 512;

// Punctuation from text code 0x8F (debug::vs::decodeText's table).
constexpr const char *kPunct = " !\"#$%&'()=@[];:,./\\<>?_-+*`{}";

Rgb rgb15(uint16_t c) {
  return Rgb{static_cast<uint8_t>((c & 31) << 3), static_cast<uint8_t>(((c >> 5) & 31) << 3),
             static_cast<uint8_t>(((c >> 10) & 31) << 3)};
}

uint16_t word(const uint16_t *vram, int x, int y) {
  if (x < 0 || y < 0 || x >= kVramW || y >= kVramH)
    return 0;
  return vram[static_cast<size_t>(y) * kVramW + x];
}

// A 4-bit texel of the page at word x `pageX`.
int texel4(const uint16_t *vram, int pageX, int u, int v) {
  return (word(vram, pageX + u / 4, v) >> ((u & 3) * 4)) & 0xF;
}

// Copies a w x h cell at texel (u, v) through the CLUT at (cx, cy).
GameGlyph cell(const uint16_t *vram, int pageX, int u, int v, int w, int h, int cx, int cy) {
  GameGlyph g;
  g.artW = w;
  g.h = h;
  g.px.resize(static_cast<size_t>(w) * h);
  g.on.resize(static_cast<size_t>(w) * h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const uint16_t c = word(vram, cx + texel4(vram, pageX, u + x, v + y), cy);
      const size_t i = static_cast<size_t>(y) * w + x;
      g.on[i] = c != 0; // colour 0 is transparent on the PS1
      g.px[i] = rgb15(c);
    }
  return g;
}

bool hasArt(const GameGlyph &g) {
  return std::any_of(g.on.begin(), g.on.end(), [](uint8_t b) { return b != 0; });
}

int capsWidth(const GameFontTables &t, int c) { // c from ' '
  return (t.capsWidths[c >> 1] >> ((c << 2) & 4)) & 0xF;
}

int kernOf(const GameFont &f, char a, char b) {
  if (f.kern.empty() || a < 'A' || a > 'Z' || b < 'A' || b > 'Z')
    return 0;
  const int idx = (a - 'A') * 26 + (b - 'A');
  return (f.kern[idx >> 2] >> ((idx & 3) * 2)) & 3;
}

char fold(const GameFont &f, char ch) {
  return f.capsOnly ? static_cast<char>(std::toupper(static_cast<unsigned char>(ch))) : ch;
}

} // namespace

bool GameFont::empty() const {
  return std::none_of(glyphs.begin(), glyphs.end(), [](const GameGlyph &g) { return g.w > 0; });
}

int gameTextCode(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'Z')
    return 10 + c - 'A';
  if (c >= 'a' && c <= 'z')
    return 36 + c - 'a';
  if (c == ' ')
    return -1; // a space is an advance, not a glyph
  if (const char *p = std::strchr(kPunct, c); p && c)
    return 0x8F + static_cast<int>(p - kPunct);
  return -1;
}

bool gameFontTablesLookValid(const GameFontTables &t) {
  for (char ch = 'A'; ch <= 'Z'; ++ch) {
    const int w = capsWidth(t, ch - ' '); // 4 bits: the US W is 13
    if (w < 3 || t.textWidths[gameTextCode(ch)] < 3 ||
        t.textWidths[gameTextCode(ch)] > 12)
      return false;
  }
  return true;
}

std::shared_ptr<const GameFonts> buildGameFonts(const uint16_t *vram, const GameFontTables &t) {
  if (!vram || !gameFontTablesLookValid(t))
    return nullptr;
  auto out = std::make_shared<GameFonts>();
  // Caps (vs_battle_renderTextRaw).
  GameFont &caps = out->caps;
  caps.capsOnly = true;
  caps.lineH = 10;
  caps.kern.assign(t.capsKern.begin(), t.capsKern.end());
  for (int c = 0; c < 0x3B; ++c) {
    const char ch = static_cast<char>(' ' + c);
    if (ch == '#' || ch == '$') // centring codes, not glyphs
      continue;
    const int w = capsWidth(t, c);
    if (w == 0)
      continue;
    const int index = t.capsIndex[c];
    GameGlyph g = cell(vram, 768, index & 0xFE, (index & 1) * 10 + 76, w, 10, 864, 223);
    g.w = w;
    caps.glyphs[static_cast<unsigned char>(ch)] = std::move(g);
  }
  caps.spaceW = caps.glyphs[' '].w ? caps.glyphs[' '].w : 4;
  caps.glyphs[' '] = GameGlyph{};
  // Text (vs_mainMenu_renderRowLabel), white CLUT.
  GameFont &text = out->text;
  text.lineH = 12;
  text.spaceW = 6;
  for (int ch = 33; ch < 127; ++ch) {
    const int code = gameTextCode(static_cast<char>(ch));
    if (code < 0 || code >= static_cast<int>(t.textWidths.size()))
      continue;
    const int w = t.textWidths[code];
    if (w == 0)
      continue;
    GameGlyph g = cell(vram, 832, (code % 21) * 12, (code / 21) * 12, 12, 12, 896, 222);
    g.w = w;
    text.glyphs[ch] = std::move(g);
  }
  if (!hasArt(caps.glyphs['A']) || !hasArt(text.glyphs['A']) || !hasArt(text.glyphs['a']))
    return nullptr;
  return out;
}

bool gameFontCovers(const GameFont &f, std::string_view s) {
  for (char ch : s) {
    if (ch == ' ')
      continue;
    const unsigned char u = static_cast<unsigned char>(fold(f, ch));
    if (u >= 128 || f.glyphs[u].w == 0)
      return false;
  }
  return true;
}

int gameTextWidth(const GameFont &f, std::string_view s) {
  int w = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    const char ch = fold(f, s[i]);
    if (ch == ' ') {
      w += f.spaceW;
      continue;
    }
    const unsigned char u = static_cast<unsigned char>(ch);
    if (u < 128)
      w += f.glyphs[u].w;
    if (i + 1 < s.size())
      w -= kernOf(f, ch, fold(f, s[i + 1]));
  }
  return w;
}

int drawGameText(Canvas &c, const GameFont &f, int x, int y, std::string_view s, Rgb color) {
  const int x0 = x;
  for (size_t i = 0; i < s.size(); ++i) {
    const char ch = fold(f, s[i]);
    if (ch == ' ') {
      x += f.spaceW;
      continue;
    }
    const unsigned char u = static_cast<unsigned char>(ch);
    if (u >= 128 || f.glyphs[u].w == 0)
      continue;
    const GameGlyph &g = f.glyphs[u];
    for (int gy = 0; gy < g.h; ++gy)
      for (int gx = 0; gx < g.artW; ++gx) {
        const size_t k = static_cast<size_t>(gy) * g.artW + gx;
        if (!g.on[k])
          continue;
        // The PS1's texture modulation, with the art's white (0xF8) as 1.
        const Rgb t = g.px[k];
        c.put(x + gx, y + gy,
              Rgb{static_cast<uint8_t>(std::min(255, t.r * color.r / 248)),
                  static_cast<uint8_t>(std::min(255, t.g * color.g / 248)),
                  static_cast<uint8_t>(std::min(255, t.b * color.b / 248))});
      }
    x += g.w;
    if (i + 1 < s.size())
      x -= kernOf(f, ch, fold(f, s[i + 1]));
  }
  return x - x0;
}

} // namespace ps1::ui
