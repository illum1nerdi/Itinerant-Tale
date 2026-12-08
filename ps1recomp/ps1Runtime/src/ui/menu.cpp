// ps1Runtime -- the host's menu toolkit; see runtime/ui/menu.h.

#include "runtime/ui/menu.h"

#include "runtime/input/input.h"

#include <algorithm>
#include <fstream>
#include <iterator>

#include <toml.hpp>

namespace ps1::ui {

// --- Canvas ---------------------------------------------------------------

void Canvas::clear(Rgb c) { fill(0, 0, w, h, c); }

void Canvas::put(int x, int y, Rgb c) {
  if (x < 0 || y < 0 || x >= w || y >= h)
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

const Glyph *glyph(char c) {
  for (const auto &g : kGlyphs)
    if (g.c == c)
      return &g;
  return nullptr;
}

int glyphWidth(const Glyph &g) {
  int w = 0;
  for (const char *row : g.rows)
    w = std::max(w, static_cast<int>(std::string_view(row).size()));
  return w;
}

} // namespace

int textWidth(std::string_view text) {
  int w = 0;
  for (const char ch : text) {
    const Glyph *g = glyph(ch);
    w += (g ? glyphWidth(*g) : kSpaceW) + 1;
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
  for (const char ch : text) {
    const Glyph *g = glyph(ch);
    if (!g) {
      pen += kSpaceW + 1;
      continue;
    }
    // Shadow first (1 px right and down), then the letter over it.
    for (int pass = 0; pass < 2; ++pass)
      for (int gy = 0; gy < kGlyphH; ++gy) {
        const std::string_view row = g->rows[gy];
        for (int gx = 0; gx < static_cast<int>(row.size()); ++gx) {
          if (row[gx] != '#')
            continue;
          if (pass == 0)
            c.put(pen + gx + 1, y + gy + 1, shadow);
          else
            c.put(pen + gx, y + gy, gy < 2 ? light : gy >= 5 ? dark : color);
        }
      }
    pen += glyphWidth(*g) + 1;
  }
  return pen > x ? pen - x - 1 : 0;
}

std::vector<std::string> wrapText(std::string_view text, int maxW) {
  std::vector<std::string> lines;
  size_t start = 0;
  while (start <= text.size()) {
    const size_t nl = text.find('\n', start);
    const std::string_view para =
        text.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
    std::string line;
    size_t i = 0;
    while (i < para.size()) {
      size_t j = para.find(' ', i);
      if (j == std::string_view::npos)
        j = para.size();
      const std::string word(para.substr(i, j - i));
      const std::string tryLine = line.empty() ? word : line + " " + word;
      if (!line.empty() && textWidth(tryLine) > maxW) {
        lines.push_back(line);
        line = word;
      } else {
        line = tryLine;
      }
      i = j + 1;
    }
    lines.push_back(line);
    if (nl == std::string_view::npos)
      break;
    start = nl + 1;
  }
  return lines;
}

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

void drawView(Canvas &c, const View &v, const IconAtlas &icons, const std::string &family) {
  drawBackdrop(c);
  // Header: the menu's name in gold, the page's name, its number on the right.
  drawWindow(c, 8, 8, c.w - 16, 22);
  int hx = 16;
  hx += drawText(c, hx, 14, v.title, kHeadColor);
  if (!v.heading.empty()) {
    hx += 6;
    drawText(c, hx, 14, v.heading, kTextColor);
  }
  if (!v.pageInfo.empty())
    drawText(c, c.w - 16 - textWidth(v.pageInfo), 14, v.pageInfo, kDimColor);

  // Body.
  constexpr int kBodyX = 8, kBodyY = 36, kBodyH = 176;
  const int bodyW = c.w - 16;
  drawWindow(c, kBodyX, kBodyY, bodyW, kBodyH);
  const int textX = kBodyX + 10;
  const int textW = bodyW - 20;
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
  const int rowsW = textW - 8 - (side ? v.previewW + 8 : 0);
  constexpr int kRowH = 13;
  const int rowsTop = y;
  for (size_t i = 0; i < v.rows.size(); ++i) {
    const Row &r = v.rows[i];
    const int ry = rowsTop + static_cast<int>(i) * kRowH;
    if (static_cast<int>(i) == v.cursor) {
      drawHighlight(c, rowsX - 2, ry, rowsW + 2, kRowH - 1);
      drawCursor(c, rowsX - 3, ry + 2);
    }
    const Rgb col = r.enabled ? kTextColor : kDimColor;
    if (r.kind == Row::Kind::Choice && r.marked)
      drawMark(c, rowsX + 3, ry + 4);
    drawText(c, rowsX + 12, ry + 2, r.label, col);
    if (r.kind == Row::Kind::Picker) {
      const int vw = textWidth(r.value);
      const int right = rowsX + rowsW - 6;
      drawArrow(c, right - 4, ry + 2, +1, r.enabled && r.canRight);
      drawText(c, right - 8 - vw, ry + 2, r.value, col);
      drawArrow(c, right - 16 - vw, ry + 2, -1, r.enabled && r.canLeft);
    }
  }
  if (v.preview && v.previewW > 0 && v.previewBelow) {
    // Under the rows, down to the footnote's first line.
    const int py = rowsTop + static_cast<int>(v.rows.size()) * kRowH + 4;
    const int noteLines =
        v.footnote.empty() ? 0 : static_cast<int>(wrapText(v.footnote, textW).size());
    const int bottom = kBodyY + kBodyH - 6 - noteLines * kLineH - 4;
    v.preview(c, rowsX - 2, py, rowsW + 2, std::max(0, bottom - py));
  } else if (v.preview && v.previewW > 0) {
    const int px = kBodyX + bodyW - 10 - v.previewW;
    const int ph = kBodyY + kBodyH - 8 - rowsTop - (v.footnote.empty() ? 0 : 24);
    v.preview(c, px, rowsTop, v.previewW, std::max(0, ph));
  }

  if (!v.footnote.empty()) {
    const auto lines = wrapText(v.footnote, textW);
    int fy = kBodyY + kBodyH - 6 - static_cast<int>(lines.size()) * kLineH;
    for (const auto &line : lines) {
      drawText(c, textX, fy, line, kNoteColor);
      fy += kLineH;
    }
  }

  drawPromptBar(c, icons, family, v.prompts);
}

} // namespace ps1::ui
