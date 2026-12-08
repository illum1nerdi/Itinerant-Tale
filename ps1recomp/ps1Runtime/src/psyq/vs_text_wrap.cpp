// Vagrant Story line measuring / wrapping (see runtime/psyq/vs_text_wrap.h).
// tools/text_wrap.py is the Python twin and must stay in step with this file.

#include "runtime/psyq/vs_text_wrap.h"

#include <algorithm>

namespace vs_text {
namespace {

constexpr uint8_t kSpaceGlyph = 0x8F;

int glyphWidth(const uint8_t *widths, uint8_t b, int font) {
  if (b == kSpaceGlyph)
    return 6;
  const int idx = b + kGlyphsPerFont * font;
  return idx < kWidthTableSize ? widths[idx] : 12;
}

// Width an inline {int:N}/{hex:N} adds: the digits it will print (a guess:
// the value is not known here); {str:N} is unknowable (0).
int inlineWidth(uint8_t code, uint8_t param, const uint8_t *widths, int font) {
  if (code == 0xFF)
    return 0;
  const int digits = param >= 10 ? param / 10 : 3;
  return digits * glyphWidth(widths, 0, font);
}

int spaceAdvance(uint8_t p) { return p >= 240 ? int(p) - 256 : int(p); }

bool isOperandCode(uint8_t b) { return b >= 0xEC; }

} // namespace

std::vector<int> lineWidths(const uint8_t *d, size_t n, const uint8_t *widths, int font) {
  std::vector<int> out;
  int x = 0;
  size_t i = 0;
  while (i < n) {
    const uint8_t b = d[i];
    if (b == 0xE8 || b == 0xE5) {
      out.push_back(x);
      x = 0;
      ++i;
    } else if (b < 0xE5) {
      x += glyphWidth(widths, b, font);
      ++i;
    } else if (isOperandCode(b) && i + 1 < n) {
      const uint8_t p = d[i + 1];
      if (b == 0xFA)
        x += spaceAdvance(p);
      else if (b == 0xFB && !(p & 0xF8)) {
        if (p == 6)
          font = 0;
        else if (p == 5)
          font = 1;
      } else if (b == 0xFD || b == 0xFE || b == 0xFF)
        x += inlineWidth(b, p, widths, font);
      i += 2;
    } else {
      ++i;
    }
  }
  out.push_back(x);
  return out;
}

int maxLineWidth(const uint8_t *d, size_t n, const uint8_t *widths, int font) {
  int w = 0;
  for (int v : lineWidths(d, n, widths, font))
    w = std::max(w, v);
  return w;
}

std::vector<uint8_t> wrap(const uint8_t *d, size_t n, const uint8_t *widths, int maxPx,
                          int wordSpace, int font, int *lines) {
  std::vector<uint8_t> out;
  out.reserve(n + 16);
  int x = 0;
  bool content = false;        // a glyph has been printed on this line
  std::vector<uint8_t> indent; // the line's leading {space:N} codes
  int indentW = 0;
  // The last break candidate on the current line: offset in `out`, byte
  // length, and x after it.
  struct Cand {
    size_t pos = 0, len = 0;
    int xAfter = 0;
    bool ok = false;
  } cand;
  int pageLines = 1, widest = 1;

  auto newLine = [&]() {
    x = 0;
    content = false;
    indent.clear();
    indentW = 0;
    cand.ok = false;
  };

  size_t i = 0;
  while (i < n) {
    const uint8_t b = d[i];
    if (b == 0xE8 || b == 0xE5) {
      out.push_back(b);
      ++i;
      if (b == 0xE5)
        pageLines = 1;
      else
        widest = std::max(widest, ++pageLines);
      newLine();
      continue;
    }
    int adv = 0;
    bool isBreakSpace = false;
    size_t len = 1;
    if (b < 0xE5) {
      adv = glyphWidth(widths, b, font);
      isBreakSpace = b == kSpaceGlyph;
    } else if (isOperandCode(b) && i + 1 < n) {
      const uint8_t p = d[i + 1];
      len = 2;
      if (b == 0xFA) {
        adv = spaceAdvance(p);
        isBreakSpace = wordSpace && p == wordSpace;
      } else if (b == 0xFB && !(p & 0xF8)) {
        if (p == 6)
          font = 0;
        else if (p == 5)
          font = 1;
      } else if (b == 0xFD || b == 0xFE || b == 0xFF) {
        adv = inlineWidth(b, p, widths, font);
      }
    }
    if (b == 0xFA && len == 2 && !content && !isBreakSpace) {
      indent.push_back(b);
      indent.push_back(d[i + 1]);
      indentW += adv;
    }
    if (isBreakSpace && content) {
      cand.pos = out.size();
      cand.len = len;
      cand.xAfter = x + adv;
      cand.ok = true;
    }
    for (size_t k = 0; k < len; ++k)
      out.push_back(d[i + k]);
    i += len;
    x += adv;
    if (b < 0xE5 && !isBreakSpace)
      content = true;
    if (x > maxPx && cand.ok) {
      // Turn the last space into a line break (+ the indent) and carry on
      // with what followed it.
      std::vector<uint8_t> brk{0xE8};
      brk.insert(brk.end(), indent.begin(), indent.end());
      out.erase(out.begin() + cand.pos, out.begin() + cand.pos + cand.len);
      out.insert(out.begin() + cand.pos, brk.begin(), brk.end());
      x = indentW + (x - cand.xAfter);
      cand.ok = false;
      widest = std::max(widest, ++pageLines);
    }
  }
  if (lines)
    *lines = widest;
  return out;
}

} // namespace vs_text
