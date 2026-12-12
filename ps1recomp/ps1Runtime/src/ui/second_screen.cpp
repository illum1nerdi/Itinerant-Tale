// The second screen: see runtime/ui/second_screen.h.

#include "runtime/ui/second_screen.h"

#include "runtime/debug/vs_rooms.h"
#include "runtime/ui/bestiary.h"
#include "runtime/ui/strings.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdlib>

namespace ps1::ui {

const char *dualScreenModeName(DualScreenMode m) {
  switch (m) {
  case DualScreenMode::Auto: return "auto";
  case DualScreenMode::Window: return "window";
  default: return "off";
  }
}

bool parseDualScreenMode(std::string_view name, DualScreenMode &out) {
  std::string s(name);
  for (char &ch : s)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (s == "off" || s == "0" || s == "none")
    out = DualScreenMode::Off;
  else if (s == "auto" || s == "on" || s == "1")
    out = DualScreenMode::Auto;
  else if (s == "window" || s == "windowed")
    out = DualScreenMode::Window;
  else
    return false;
  return true;
}

// --- ARM parsing ---------------------------------------------------------------

namespace {
uint32_t le32(const std::vector<uint8_t> &d, size_t at) {
  if (at + 4 > d.size())
    return 0;
  return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | static_cast<uint32_t>(d[at + 3]) << 24;
}
uint16_t le16(const std::vector<uint8_t> &d, size_t at) {
  if (at + 2 > d.size())
    return 0;
  return static_cast<uint16_t>(d[at] | d[at + 1] << 8);
}

// One room's outline data, [at, end) of the file.
void parseRoom(const std::vector<uint8_t> &d, size_t at, size_t end, MapRoom &r) {
  auto count = [&](size_t &p, size_t each, uint32_t cap) -> uint32_t {
    const uint32_t n = le32(d, p);
    p += 4;
    if (n > cap || p + static_cast<size_t>(n) * each > end)
      return UINT32_MAX;
    return n;
  };
  size_t p = at;
  const uint32_t nv = count(p, 8, 255); // vertices are indexed by a byte
  if (nv == UINT32_MAX)
    return;
  for (uint32_t i = 0; i < nv; ++i, p += 8)
    r.verts.push_back({static_cast<int16_t>(le16(d, p)), static_cast<int16_t>(le16(d, p + 2)),
                       static_cast<int16_t>(le16(d, p + 4))});
  const auto ok = [&](uint8_t v) { return v < nv; };
  const uint32_t nt = count(p, 4, 4096);
  if (nt == UINT32_MAX)
    return;
  for (uint32_t i = 0; i < nt; ++i, p += 4)
    if (ok(d[p]) && ok(d[p + 1]) && ok(d[p + 2]))
      r.tris.push_back({d[p], d[p + 1], d[p + 2]});
  const uint32_t nq = count(p, 4, 4096);
  if (nq == UINT32_MAX)
    return;
  for (uint32_t i = 0; i < nq; ++i, p += 4)
    if (ok(d[p]) && ok(d[p + 1]) && ok(d[p + 2]) && ok(d[p + 3]))
      r.quads.push_back({d[p], d[p + 1], d[p + 2], d[p + 3]});
  const uint32_t nl = count(p, 4, 4096);
  if (nl == UINT32_MAX)
    return;
  for (uint32_t i = 0; i < nl; ++i, p += 4)
    if (ok(d[p]) && ok(d[p + 1]))
      r.lines.push_back({d[p], d[p + 1]});
  // Optional in a short room record: the other edges and the marks.
  if (p + 4 > end)
    return;
  const uint32_t ne = count(p, 4, 4096);
  if (ne == UINT32_MAX)
    return;
  for (uint32_t i = 0; i < ne; ++i, p += 4)
    if (ok(d[p]) && ok(d[p + 1]))
      r.edges.push_back({d[p], d[p + 1]});
  if (p + 4 > end)
    return;
  const uint32_t nm = count(p, 4, 4096);
  if (nm == UINT32_MAX)
    return;
  for (uint32_t i = 0; i < nm; ++i, p += 4)
    if (ok(d[p]))
      r.marks.push_back({d[p], d[p + 2]});
}
} // namespace

bool parseArmScene(const std::vector<uint8_t> &arm, int scene, AreaMap &out) {
  out = {};
  out.scene = scene;
  const uint32_t n = le32(arm, 0);
  if (n == 0 || n > 256 || 4 + 12ull * n > arm.size())
    return false;
  size_t at = 4 + 12ull * n;
  for (uint32_t i = 0; i < n; ++i) {
    const size_t h = 4 + 12ull * i;
    const uint32_t size = le32(arm, h + 4);
    if (size > arm.size() || at + size > arm.size()) {
      out.rooms.clear();
      return false;
    }
    MapRoom r;
    r.zone = le16(arm, h + 8);
    r.map = le16(arm, h + 10);
    parseRoom(arm, at, at + size, r);
    out.rooms.push_back(std::move(r));
    at += size;
  }
  // The names follow: {name[32], prev s16, next s16} per room.
  for (uint32_t i = 0; i < n; ++i) {
    const size_t nameAt = at + 36ull * i;
    if (nameAt + 32 <= arm.size())
      out.rooms[i].name = debug::vs::decodeText(arm.data() + nameAt, 32);
  }
  return true;
}

SecondScreenPage nextSecondScreenPage(SecondScreenPage p) {
  const int n = static_cast<int>(SecondScreenPage::Count);
  return static_cast<SecondScreenPage>((static_cast<int>(p) + 1) % n);
}

int stepRoomEnemy(int index, int delta, int count) {
  if (count <= 0)
    return 0;
  return (((index + delta) % count) + count) % count;
}

std::array<int, 2> secondScreenCanvasSize(int dispW, int dispH) {
  if (dispW <= 0 || dispH <= 0)
    return {kCanvasW, kCanvasH};
  const int h = static_cast<int>(std::lround(320.0 * dispH / dispW));
  return {320, std::clamp(h, 200, 320)};
}

// --- Drawing ---------------------------------------------------------------------

namespace {

[[maybe_unused]] constexpr Rgb kHpColor{64, 200, 112}, kMpColor{80, 136, 232};
constexpr Rgb kPlusColor{48, 224, 208}, kMinusColor{220, 120, 159};
constexpr Rgb kBarBack{16, 20, 44};
constexpr int kMargin = 4;
// The page tabs: square icon buttons along the top, centred. 34 canvas
// pixels is about 8 mm on the AYN Thor's bottom screen (1240 px across
// 3.92"; the 320-wide canvas is scaled ~3.9x): a fingertip, no more.
constexpr int kTabSize = 34, kTabGap = 6;
constexpr int kTabY = kMargin, kTabH = kTabSize;
constexpr int kBodyY = kTabY + kTabH + 4;
constexpr int kTabs = static_cast<int>(SecondScreenPage::Count);

// A line with its colour going from `c0` to `c1`, mixed over what is there
// at `alpha` (0..256), clipped to the rect (cx, cy, cw, ch).
void line(Canvas &c, float fx0, float fy0, float fx1, float fy1, Rgb c0, Rgb c1, int alpha, int cx,
          int cy, int cw, int ch) {
  int x0 = static_cast<int>(std::floor(fx0)), y0 = static_cast<int>(std::floor(fy0));
  const int x1 = static_cast<int>(std::floor(fx1)), y1 = static_cast<int>(std::floor(fy1));
  const int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  const int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  const int steps = std::max(1, std::max(dx, -dy));
  int err = dx + dy;
  for (int i = 0; i <= 4096; ++i) {
    if (x0 >= cx && x0 < cx + cw && y0 >= cy && y0 < cy + ch) {
      const int t = std::min(256, i * 256 / steps);
      const Rgb col{static_cast<uint8_t>(c0.r + (c1.r - c0.r) * t / 256),
                    static_cast<uint8_t>(c0.g + (c1.g - c0.g) * t / 256),
                    static_cast<uint8_t>(c0.b + (c1.b - c0.b) * t / 256)};
      if (alpha >= 256)
        c.put(x0, y0, col);
      else
        c.blend(x0, y0, 1, 1, col, alpha);
    }
    if (x0 == x1 && y0 == y1)
      break;
    const int e2 = 2 * err;
    if (e2 >= dy)
      err += dy, x0 += sx;
    if (e2 <= dx)
      err += dx, y0 += sy;
  }
}

struct Pt {
  float x, y;
};

// A Gouraud-shaded triangle (colours per corner), clipped to the rect.
void fillTri(Canvas &c, Pt a, Pt b, Pt d, Rgb ca, Rgb cb, Rgb cd, int cx, int cy, int cw, int ch) {
  const int x0 = std::max(cx, static_cast<int>(std::floor(std::min({a.x, b.x, d.x}))));
  const int x1 = std::min(cx + cw - 1, static_cast<int>(std::ceil(std::max({a.x, b.x, d.x}))));
  const int y0 = std::max(cy, static_cast<int>(std::floor(std::min({a.y, b.y, d.y}))));
  const int y1 = std::min(cy + ch - 1, static_cast<int>(std::ceil(std::max({a.y, b.y, d.y}))));
  const auto edge = [](Pt p, Pt q, float x, float y) {
    return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x);
  };
  const float area = edge(a, b, d.x, d.y);
  if (std::abs(area) < 1e-3f)
    return;
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      const float px = x + 0.5f, py = y + 0.5f;
      float w0 = edge(b, d, px, py) / area, w1 = edge(d, a, px, py) / area,
            w2 = edge(a, b, px, py) / area;
      if (w0 < 0 || w1 < 0 || w2 < 0)
        continue;
      const auto mix = [&](uint8_t u, uint8_t v, uint8_t w) {
        return static_cast<uint8_t>(std::clamp(w0 * u + w1 * v + w2 * w + 0.5f, 0.0f, 255.0f));
      };
      c.put(x, y, {mix(ca.r, cb.r, cd.r), mix(ca.g, cb.g, cd.g), mix(ca.b, cb.b, cd.b)});
    }
}

// A labelled bar: "HP" then the bar then "cur/max", on one text line at y.
[[maybe_unused]] void statBar(Canvas &c, int x, int y, int w, const std::string &label, int cur,
                              int max, Rgb col, const std::string &value) {
  drawText(c, x, y, label, kHeadColor);
  const int bx = x + 26, bw = w - 26 - 62, by = y + 2, bh = 5;
  c.fill(bx, by, bw, bh, kBarBack);
  c.fill(bx, by, bw, 1, {8, 10, 24});
  if (max > 0 && cur > 0) {
    const int fw = std::clamp(static_cast<int>(static_cast<int64_t>(bw) * cur / max), 1, bw);
    c.gradient(bx, by, fw, bh, {static_cast<uint8_t>(std::min(255, col.r + 48)),
                                static_cast<uint8_t>(std::min(255, col.g + 48)),
                                static_cast<uint8_t>(std::min(255, col.b + 48))},
               col);
  }
  drawText(c, x + w - textWidth(value), y, value, kTextColor);
}

// The tab icons: original 12 x 12 pixel art, drawn at 2x. '#' is the icon's
// colour, '.' a dark fill, 'o' a dim line, 'x' the accent; ' ' is clear.
// One per page, in SecondScreenPage order: map, weapon, then a book for a
// Bestiary page.
constexpr const char *kTabIcons[][12] = {
    {
        // a map: a compass rose, its north point in the accent colour
        "     ##     ", "    #xx#    ", "    #xx#    ", "   #.xx.#   ", " ###.##.### ",
        "#....##....#", "#....##....#", " ###.##.### ", "   #....#   ", "    #..#    ",
        "    #..#    ", "     ##     ",
    },
    {
        // a sword, point up
        "     ##     ", "     ##     ", "     ##     ", "     ##     ", "     ##     ",
        "     ##     ", "     ##     ", "  ########  ", "     ##     ", "     ##     ",
        "    ####    ", "     ##     ",
    },
    {
        // a closed book
        " ########## ", "#..........#", "#.########.#", "#..........#", "#.######...#",
        "#..........#", "#.#######..#", "#..........#", "#..........#", "############",
        " ########## ", "            ",
    },
};

// --- The game's look ---------------------------------------------------------

Rgb mix8(Rgb a, Rgb b, int t) { // a -> b, t of 8 (lerpColor)
  return {static_cast<uint8_t>((a.r * (8 - t) + b.r * t) / 8),
          static_cast<uint8_t>((a.g * (8 - t) + b.g * t) / 8),
          static_cast<uint8_t>((a.b * (8 - t) + b.b * t) / 8)};
}

// vs_battle_uiGradientStop's two ends for colorIndex `tint` (0 blue .. 8
// teal): the light one (right) and the dark one (left).
void plateEnds(int tint, Rgb &light, Rgb &dark) {
  tint = std::clamp(tint, 0, 8);
  light = mix8({0, 65, 107}, {25, 130, 108}, tint);
  dark = mix8({0, 5, 51}, {1, 40, 38}, tint);
}

void addPixel(Canvas &c, int x, int y, Rgb a) {
  if (x < 0 || y < 0 || x >= c.w || y >= c.h)
    return;
  const Rgb b = c.at(x, y);
  c.put(x, y, {static_cast<uint8_t>(std::min(255, b.r + a.r)),
               static_cast<uint8_t>(std::min(255, b.g + a.g)),
               static_cast<uint8_t>(std::min(255, b.b + a.b))});
}

// The plate body: dark -> light across, each line brighter than the one
// above (the game's 32 + 8 * line of 128), added over what is there.
void plateGradient(Canvas &c, int x, int y, int w, int h, int tint) {
  Rgb light, dark;
  plateEnds(tint, light, dark);
  for (int i = 0; i < h; ++i) {
    const int b = 32 + 88 * i / std::max(1, h - 1);
    for (int k = 0; k < w; ++k) {
      const int t = w > 1 ? k * 256 / (w - 1) : 256;
      const auto ch = [&](uint8_t d, uint8_t l) {
        return static_cast<uint8_t>((d * (256 - t) + l * t) / 256 * b / 128);
      };
      addPixel(c, x + k, y + i, {ch(dark.r, light.r), ch(dark.g, light.g), ch(dark.b, light.b)});
    }
  }
}

// The map screen's backdrop: a blue glow, brightest a little below the
// middle, to black at the edges.
void drawGlowBackdrop(Canvas &c) {
  const float cx = c.w * 0.5f, cy = c.h * 0.58f, r = std::max(c.w, c.h) * 0.72f;
  for (int y = 0; y < c.h; ++y)
    for (int x = 0; x < c.w; ++x) {
      const float d = std::hypot(x - cx, y - cy) / r;
      const float k = std::pow(std::clamp(1.0f - d, 0.0f, 1.0f), 1.5f);
      c.put(x, y, {0, static_cast<uint8_t>(57 * k), static_cast<uint8_t>(6 + 117 * k)});
    }
}

const GameFont *pick(const GameFonts *f, SsFont kind, std::string_view s) {
  if (!f)
    return nullptr;
  if (kind == SsFont::Caps && gameFontCovers(f->caps, s))
    return &f->caps;
  if (gameFontCovers(f->text, s))
    return &f->text;
  return nullptr;
}

void drawTabIcon(Canvas &c, int x, int y, int page, bool on) {
  if (page < 0 || page >= static_cast<int>(std::size(kTabIcons)))
    return;
  const Rgb col = on ? Rgb{236, 244, 236} : Rgb{112, 132, 172};
  const Rgb dark{4, 12, 36}, dim = on ? Rgb{150, 200, 180} : Rgb{60, 74, 110};
  const Rgb accent = on ? Rgb{224, 88, 72} : Rgb{110, 70, 70};
  for (int r = 0; r < 12; ++r)
    for (int k = 0; k < 12 && kTabIcons[page][r][k]; ++k) {
      const char ch = kTabIcons[page][r][k];
      if (ch == ' ')
        continue;
      const Rgb p = ch == '#' ? col : ch == 'o' ? dim : ch == 'x' ? accent : dark;
      c.fill(x + 2 * k, y + 2 * r, 2, 2, p);
    }
}

int tabX(int canvasW, int i) {
  const int total = kTabs * kTabSize + (kTabs - 1) * kTabGap;
  return (canvasW - total) / 2 + i * (kTabSize + kTabGap);
}

// A square plate in the row plates' colours: the page shown is teal (the map
// screen's heading plates), the others the menus' blue.
void drawTabs(Canvas &c, SecondScreenPage page) {
  for (int i = 0; i < kTabs; ++i) {
    const int tx = tabX(c.w, i);
    const bool on = static_cast<int>(page) == i;
    plateGradient(c, tx, kTabY, kTabSize, kTabSize, on ? 8 : 0);
    const Rgb edge = on ? Rgb{96, 200, 168} : Rgb{24, 52, 104};
    c.fill(tx, kTabY, kTabSize, 1, edge);
    c.fill(tx, kTabY, 1, kTabSize, edge);
    c.fill(tx, kTabY + kTabSize - 1, kTabSize, 1, {0, 0, 0});
    c.fill(tx + kTabSize - 1, kTabY, 1, kTabSize, {0, 0, 0});
    drawTabIcon(c, tx + (kTabSize - 24) / 2, kTabY + (kTabSize - 24) / 2, i, on);
  }
}

// The game's map screen (MENU5): the scene scaled x4, centred on the
// current room (its x/z middle, its floor), seen from a camera 768 away,
// pitched down by 568 (of 4096), turned to the field camera's yaw; GTE
// perspective with the game's projection distance, and depth cueing to
// black from 768 out (SetFogNear(768, H)). Floors are flat Gouraud polygons,
// blue (0, 64, 128), the current room green (0, 128, 64); the outline glows
// (half-transparent copies one pixel around it) under a solid line, bright
// green for the current room; the other edges are half-transparent; the
// current room's doorways are small cyan crosses.
constexpr int kMapPitch = 568, kMapDistance = 768, kMapScale = 4;

struct MapView {
  double sy, cy, sp, cp; // yaw / pitch sines and cosines
  double camX, camY, camZ;
  double h;
  float ox, oy;
  int cx, cyFloor, cz; // the centre, scaled scene units
};

struct MapVert {
  Pt p;
  float z;   // view depth
  float fog; // 0 (none) .. 1 (black)
};

MapVert project(const MapView &v, double ix, double iy, double iz) {
  const double px = ix * kMapScale - v.cx - v.camX;
  const double py = iy * kMapScale - v.cyFloor - v.camY;
  const double pz = iz * kMapScale - v.cz - v.camZ;
  // buildYawMatrix(-yaw) then buildPitchMatrix(pitch), as setCamera.
  const double s = -v.sy, c = v.cy;
  const double x1 = c * px - s * pz, y1 = py, z1 = s * px + c * pz;
  const double x2 = x1, y2 = v.cp * y1 - v.sp * z1, z2 = v.sp * y1 + v.cp * z1;
  MapVert out{};
  out.z = static_cast<float>(z2);
  if (z2 < 16)
    return out;
  out.p = {static_cast<float>(v.ox + v.h * x2 / z2), static_cast<float>(v.oy + v.h * y2 / z2)};
  out.fog = static_cast<float>(std::clamp(1.25 * (1.0 - kMapDistance / z2), 0.0, 1.0));
  return out;
}

MapVert project(const MapView &v, const std::array<int16_t, 3> &in) {
  return project(v, in[0], in[1], in[2]);
}

Rgb fogged(Rgb c, float fog) {
  const float k = 1.0f - fog;
  return {static_cast<uint8_t>(c.r * k), static_cast<uint8_t>(c.g * k),
          static_cast<uint8_t>(c.b * k)};
}

// The map screen's compass (MENU5 renderCompass), centred on (cx, cy) and
// turned by `angle` (the map camera's yaw, 4096 a turn): sixteen rays (the
// four main ones bright), the letters on round badges 27 px out, N first
// (its badge red), clockwise E, S, W, and the camera's pointer in the middle.
void drawCompass(Canvas &c, const GameFonts *f, int cx, int cy, int angle) {
  constexpr double kTurn = 3.14159265358979323846 * 2 / 4096;
  const int big = c.w + c.h;
  for (int r = 30; r > 0; --r) // the glow under it
    for (int k = 0; k < 64; ++k) {
      const double a = k * 3.14159265358979323846 / 32;
      addPixel(c, cx + static_cast<int>(std::lround(r * std::cos(a))),
               cy + static_cast<int>(std::lround(r * std::sin(a))),
               {0, static_cast<uint8_t>(r < 24 ? 3 : 1), static_cast<uint8_t>(r < 24 ? 8 : 3)});
    }
  for (int i = 0; i < 8; ++i) {
    const double a = (angle + i * 256) * kTurn, ux = std::cos(a), uy = std::sin(a);
    const bool major = (i & 3) == 0;
    const Rgb col = major ? Rgb{72, 150, 255} : Rgb{24, 80, 210};
    const float r0 = major ? 0.0f : 11.0f;
    for (int side = -1; side <= 1; side += 2)
      line(c, static_cast<float>(cx + side * r0 * ux), static_cast<float>(cy + side * r0 * uy),
           static_cast<float>(cx + side * 18.0 * ux), static_cast<float>(cy + side * 18.0 * uy),
           col, col, major ? 224 : 160, 0, 0, big, big);
  }
  static const char *kLetters[4] = {"N", "E", "S", "W"};
  const double a = angle * kTurn;
  const double dirs[4][2] = {{std::sin(a), -std::cos(a)},
                             {std::cos(a), std::sin(a)},
                             {-std::sin(a), std::cos(a)},
                             {-std::cos(a), -std::sin(a)}};
  for (int i = 0; i < 4; ++i) {
    const int bx = cx + static_cast<int>(std::lround(24.0 * dirs[i][0]));
    const int by = cy + static_cast<int>(std::lround(24.0 * dirs[i][1]));
    const Rgb ring{40, 110, 255}, fill{0, 24, 96};
    for (int yy = -6; yy <= 6; ++yy)
      for (int xx = -6; xx <= 6; ++xx) {
        const int d2 = xx * xx + yy * yy;
        if (d2 <= 25)
          c.put(bx + xx, by + yy, fill);
        else if (d2 <= 42)
          c.blend(bx + xx, by + yy, 1, 1, ring, 192);
      }
    const std::string_view l = kLetters[i];
    const Rgb ink = i == 0 ? Rgb{255, 88, 72} : Rgb{208, 232, 255}; // N in red
    ssDrawText(c, f, SsFont::Caps, bx - ssTextWidth(f, SsFont::Caps, l) / 2, by - 6, l, ink);
  }
  // The pointer: an orange outlined triangle, pointing the way the camera
  // looks (up the screen).
  const Rgb o{232, 150, 56};
  for (int k = 0; k < 2; ++k) { // two pixels thick
    line(c, cx, cy - 8 + k, cx - 6 + k, cy + 5, o, o, 256, 0, 0, big, big);
    line(c, cx, cy - 8 + k, cx + 6 - k, cy + 5, o, o, 256, 0, 0, big, big);
    line(c, cx - 6, cy + 5 - k, cx + 6, cy + 5 - k, o, o, 256, 0, 0, big, big);
  }
}

void drawMapPage(Canvas &c, const SecondScreenState &s, const AreaMap *map, const GameFonts *f) {
  const int x = kMargin, y = kBodyY, w = c.w - 2 * kMargin, h = c.h - kBodyY - kMargin;
  int ty = y;
  if (!s.areaName.empty()) { // the map screen's second plate ("Wine Cellar")
    // As the game's plates: as long as the name needs, not the screen.
    const int pw = std::min(w, ssTextWidth(f, SsFont::Text, s.areaName) + 48);
    drawRowPlate(c, x + w - pw, ty, pw, 8);
    ssDrawText(c, f, SsFont::Text, x + w - pw + 6, ty, s.areaName, {173, 231, 74});
    ty += kRowPitch;
  }
  const int bottom = s.roomName.empty() ? y + h : y + h - 14;
  const int mx = x, my = ty, mw = w, mh = bottom - my;
  int current = -1;
  std::vector<int> shown;
  if (map)
    for (size_t i = 0; i < map->rooms.size(); ++i) {
      const auto &r = map->rooms[i];
      const bool cur = r.zone == s.zone && r.map == s.map;
      const bool seen = i < s.visited.size() && s.visited[i];
      if (cur)
        current = static_cast<int>(i);
      if ((cur || seen) && !r.verts.empty())
        shown.push_back(static_cast<int>(i));
    }
  if (shown.empty() || mw < 8 || mh < 8) {
    const std::string t = tr(s.inGame ? "second_screen.no_map" : "second_screen.not_in_game");
    ssDrawText(c, f, SsFont::Text, x + (w - ssTextWidth(f, SsFont::Text, t)) / 2,
               my + std::max(0, mh - kRowPlateH) / 2, t, kDimColor);
    return;
  }
  // The centre: the current room (snapMapToRoom), else the first shown.
  const auto &centreRoom = map->rooms[current >= 0 ? current : shown.front()];
  int x0 = INT_MAX, x1 = INT_MIN, z0 = INT_MAX, z1 = INT_MIN, yMax = INT_MIN;
  for (const auto &v : centreRoom.verts) {
    x0 = std::min(x0, int(v[0])), x1 = std::max(x1, int(v[0]));
    z0 = std::min(z0, int(v[2])), z1 = std::max(z1, int(v[2]));
    yMax = std::max(yMax, int(v[1]));
  }
  MapView v{};
  constexpr double kTurn = 3.14159265358979323846 * 2 / 4096;
  const int yaw = (2048 - s.cameraYaw) & 4095;
  v.sy = std::sin(yaw * kTurn), v.cy = std::cos(yaw * kTurn);
  v.sp = std::sin(kMapPitch * kTurn), v.cp = std::cos(kMapPitch * kTurn);
  v.camX = v.sy * kMapDistance * v.cp;
  v.camZ = -v.cy * kMapDistance * v.cp;
  v.camY = -v.sp * kMapDistance;
  v.h = std::clamp(s.projection, 128, 2048);
  v.ox = mx + mw * 0.5f, v.oy = my + mh * 0.5f;
  v.cx = (x0 + x1) / 2 * kMapScale, v.cz = (z0 + z1) / 2 * kMapScale, v.cyFloor = yMax * kMapScale;

  struct Fill {
    float depth;
    MapVert a, b, d;
    Rgb col;
  };
  std::vector<Fill> fills;
  struct Edge {
    float depth;
    MapVert a, b;
    int kind; // 0 outline, 1 outline of the current room, 2 other edge, 3 other edge (current)
  };
  std::vector<Edge> edges;
  std::vector<std::pair<MapVert, Rgb>> marks;
  for (int i : shown) {
    const auto &r = map->rooms[i];
    const bool cur = i == current;
    std::vector<MapVert> p;
    p.reserve(r.verts.size());
    bool ok = true;
    for (const auto &vv : r.verts) {
      p.push_back(project(v, vv));
      ok = ok && p.back().z >= 16;
    }
    if (!ok)
      continue; // as renderRoom: a room reaching behind the camera is skipped
    const Rgb col = cur ? Rgb{0, 128, 64} : Rgb{0, 64, 128};
    auto addFill = [&](int a, int b, int d) {
      fills.push_back({std::max({p[a].z, p[b].z, p[d].z}), p[a], p[b], p[d], col});
    };
    for (const auto &t : r.tris)
      addFill(t[0], t[1], t[2]);
    for (const auto &q : r.quads) {
      addFill(q[0], q[1], q[2]);
      addFill(q[0], q[2], q[3]);
    }
    for (const auto &l : r.lines)
      edges.push_back({std::max(p[l[0]].z, p[l[1]].z), p[l[0]], p[l[1]], cur ? 1 : 0});
    for (const auto &l : r.edges)
      edges.push_back({std::max(p[l[0]].z, p[l[1]].z), p[l[0]], p[l[1]], cur ? 3 : 2});
    if (cur)
      for (const auto &m : r.marks) {
        if (m[1] & 4)
          marks.push_back({p[m[0]], Rgb{0, 192, 192}}); // a doorway
        else if (m[1] == 0)
          marks.push_back({p[m[0]], Rgb{192, 192, 192}});
      }
  }
  // Far to near, as the game's ordering table.
  std::stable_sort(fills.begin(), fills.end(),
                   [](const Fill &a, const Fill &b) { return a.depth > b.depth; });
  std::stable_sort(edges.begin(), edges.end(),
                   [](const Edge &a, const Edge &b) { return a.depth > b.depth; });
  for (const auto &f : fills)
    fillTri(c, f.a.p, f.b.p, f.d.p, fogged(f.col, f.a.fog), fogged(f.col, f.b.fog),
            fogged(f.col, f.d.fog), mx, my, mw, mh);
  for (const auto &e : edges) {
    if (e.kind >= 2) {
      const Rgb col{0, static_cast<uint8_t>(e.kind == 3 ? 255 : 64), 128};
      line(c, e.a.p.x, e.a.p.y, e.b.p.x, e.b.p.y, fogged(col, e.a.fog), fogged(col, e.b.fog), 128,
           mx, my, mw, mh);
      continue;
    }
    const Rgb glow{0, 128, 255};
    const Rgb g0 = fogged(glow, e.a.fog), g1 = fogged(glow, e.b.fog);
    static const int kAround[4][2] = {{-1, 0}, {0, -1}, {1, 0}, {0, 1}};
    for (const auto &o : kAround)
      line(c, e.a.p.x + o[0], e.a.p.y + o[1], e.b.p.x + o[0], e.b.p.y + o[1], g0, g1, 128, mx, my,
           mw, mh);
    const Rgb solid = e.kind == 1 ? Rgb{0, 255, 128} : glow;
    line(c, e.a.p.x, e.a.p.y, e.b.p.x, e.b.p.y, fogged(solid, e.a.fog), fogged(solid, e.b.fog), 256,
         mx, my, mw, mh);
  }
  for (const auto &[m, col] : marks) {
    const int px = static_cast<int>(m.p.x), py = static_cast<int>(m.p.y);
    if (px >= mx + 1 && px < mx + mw - 1 && py >= my + 1 && py < my + mh - 1) {
      c.fill(px - 1, py, 3, 1, col);
      c.fill(px, py - 1, 1, 3, col);
    }
  }
  // Ashley: her place on the room's tile grid, put on its outline's box (x
  // runs opposite to the map's, z the same way: checked 2026-12-12 against
  // the Wine Cellar's door to Worker's Breakroom), a small yellow dot.
  if (current >= 0 && s.hasPos && s.tilesW > 0 && s.tilesH > 0) {
    const double fx = std::clamp(s.posX / 128.0 / s.tilesW, 0.0, 1.0);
    const double fz = std::clamp(s.posZ / 128.0 / s.tilesH, 0.0, 1.0);
    const MapVert a = project(v, x1 - fx * (x1 - x0), yMax, z0 + fz * (z1 - z0));
    const int px = static_cast<int>(std::lround(a.p.x)), py = static_cast<int>(std::lround(a.p.y));
    if (a.z >= 16 && px >= mx + 2 && px < mx + mw - 2 && py >= my + 2 && py < my + mh - 2) {
      c.fill(px - 2, py - 1, 5, 3, {0, 0, 0});
      c.fill(px - 1, py - 2, 3, 5, {0, 0, 0});
      c.fill(px - 1, py - 1, 3, 3, {255, 224, 80});
      c.put(px, py, {255, 255, 200});
    }
  }
  if (mh >= 80)
    drawCompass(c, f, mx + 32, my + mh - 32, yaw);
  if (!s.roomName.empty()) // the room's name under the map, as its text box
    ssDrawText(c, f, SsFont::Text, x + (w - ssTextWidth(f, SsFont::Text, s.roomName)) / 2,
               y + h - 13, s.roomName, kTextColor);
}

// One value on a half-width row plate: the name, a bar centred on zero, the
// signed value (plus and minus coloured apart, as the game's class and
// affinity pages).
void valueRow(Canvas &c, const GameFonts *f, int x, int y, int w, const std::string &label,
              int v) {
  drawRowPlate(c, x, y, w);
  ssDrawText(c, f, SsFont::Text, x + 4, y, label, kTextColor);
  const std::string num = fmt::format("{:+d}", v);
  const int numX = x + w - 4 - ssTextWidth(f, SsFont::Caps, num);
  ssDrawText(c, f, SsFont::Caps, numX, y, num,
             v > 0 ? kPlusColor : v < 0 ? kMinusColor : kDimColor);
  const int bx = x + 52, bw = numX - 4 - bx, mid = bx + bw / 2;
  if (bw < 8)
    return;
  c.fill(bx, y + 5, bw, 2, {0, 0, 24});
  c.fill(mid, y + 3, 1, 6, {90, 110, 160});
  const int len = std::clamp(v * (bw / 2) / 100, -(bw / 2), bw / 2);
  if (len > 0)
    c.fill(mid + 1, y + 5, len, 2, kPlusColor);
  else if (len < 0)
    c.fill(mid + len, y + 5, -len, 2, kMinusColor);
}

void drawWeaponPage(Canvas &c, const SecondScreenState &s, const GameFonts *f) {
  const int x = kMargin, y = kBodyY, w = c.w - 2 * kMargin, h = c.h - kBodyY - kMargin;
  const WeaponInfo &wp = s.weapon;
  if (!s.inGame || !wp.valid) {
    const std::string t =
        tr(s.inGame ? "second_screen.no_weapon" : "second_screen.not_in_game");
    ssDrawText(c, f, SsFont::Text, x + (w - ssTextWidth(f, SsFont::Text, t)) / 2,
               y + (h - kRowPlateH) / 2, t, kDimColor);
    return;
  }
  int ty = y;
  // The name on a teal heading plate, the weapon's RISK at its right.
  drawRowPlate(c, x, ty, w, 8);
  ssDrawText(c, f, SsFont::Text, x + 6, ty, wp.name, kTextColor);
  const std::string risk = tr("second_screen.weapon_risk", {{"value", wp.risk}});
  ssDrawText(c, f, SsFont::Caps, x + w - 6 - ssTextWidth(f, SsFont::Caps, risk), ty, risk,
             kNoteColor);
  ty += kRowPitch;
  std::string kind;
  static const char *kCategories[] = {
      "second_screen.category.dagger",     "second_screen.category.sword",
      "second_screen.category.great_sword", "second_screen.category.axe_mace",
      "second_screen.category.great_axe",  "second_screen.category.staff",
      "second_screen.category.heavy_mace", "second_screen.category.polearm",
      "second_screen.category.crossbow"};
  static const char *kTypes[] = {"second_screen.damage.blunt", "second_screen.damage.edged",
                                 "second_screen.damage.piercing"};
  if (wp.category >= 1 && wp.category <= 9)
    kind = tr(kCategories[wp.category - 1]);
  if (wp.damageType >= 1 && wp.damageType <= 3) {
    const std::string t = tr(kTypes[wp.damageType - 1]);
    kind = kind.empty() ? t : tr("second_screen.kind", {{"category", kind}, {"type", t}});
  }
  drawRowPlate(c, x, ty, w);
  ssDrawText(c, f, SsFont::Text, x + 6, ty, kind, kTextColor);
  ty += kRowPitch;
  const std::string dp = tr("second_screen.dp", {{"cur", wp.dp}, {"max", wp.dpMax}});
  const std::string pp = tr("second_screen.pp", {{"cur", wp.pp}, {"max", wp.ppMax}});
  drawRowPlate(c, x, ty, w);
  ssDrawText(c, f, SsFont::Caps, x + 6, ty, dp, kTextColor);
  ssDrawText(c, f, SsFont::Caps, x + w / 2 + 4, ty, pp, kTextColor);
  ty += kRowPitch;
  const std::string stats = tr("second_screen.stats", {{"str", fmt::format("{:+d}", wp.str)},
                                                       {"int", fmt::format("{:+d}", wp.intel)},
                                                       {"agl", fmt::format("{:+d}", wp.agl)}});
  drawRowPlate(c, x, ty, w);
  ssDrawText(c, f, SsFont::Caps, x + 6, ty, stats, kTextColor);
  ty += kRowPitch + 3;
  // Two columns: class (6) and affinity (7), under teal headings.
  const int colW = (w - 6) / 2, ax = x + colW + 6;
  drawRowPlate(c, x, ty, colW, 8);
  drawRowPlate(c, ax, ty, colW, 8);
  ssDrawText(c, f, SsFont::Caps, x + 4, ty, tr("second_screen.class"), kHeadColor);
  ssDrawText(c, f, SsFont::Caps, ax + 4, ty, tr("second_screen.affinity"), kHeadColor);
  ty += kRowPitch;
  static const char *kClasses[] = {
      "second_screen.classes.human",   "second_screen.classes.beast",
      "second_screen.classes.undead",  "second_screen.classes.phantom",
      "second_screen.classes.dragon",  "second_screen.classes.evil"};
  static const char *kAffinities[] = {
      "second_screen.affinities.physical", "second_screen.affinities.air",
      "second_screen.affinities.fire",     "second_screen.affinities.earth",
      "second_screen.affinities.water",    "second_screen.affinities.light",
      "second_screen.affinities.dark"};
  const int pitch = kRowPlateH + 2; // the 2-line shadows touch the next row
  for (int i = 0; i < 7; ++i) {
    const int ry = ty + i * pitch;
    if (ry + kRowPlateH > y + h)
      break;
    if (i < 6)
      valueRow(c, f, x, ry, colW, tr(kClasses[i]), wp.classes[i]);
    valueRow(c, f, ax, ry, colW, tr(kAffinities[i]), wp.affinities[i]);
  }
}

constexpr int kArrowW = 40, kArrowH = 30; // the < > touch targets

// A big < (dir < 0) or > arrow, 7 x 11, its middle at (x, y).
void bigArrow(Canvas &c, int x, int y, int dir, Rgb col) {
  for (int r = -5; r <= 5; ++r) {
    const int len = 6 - std::abs(r);
    const int x0 = dir < 0 ? x - 3 + (6 - len) : x - 3;
    c.fill(x0, y + r, len, 1, col);
    c.put(dir < 0 ? x0 : x0 + len - 1, y + r + 1, {8, 10, 24}); // shadow
  }
}

// Words of `text` wrapped to lines no wider than `maxW` in `kind`'s font.
std::vector<std::string> ssWrap(const GameFonts *f, SsFont kind, std::string_view text, int maxW) {
  std::vector<std::string> out;
  std::string line;
  size_t i = 0;
  while (i < text.size()) {
    if (text[i] == '\n') {
      out.push_back(line), line.clear(), ++i;
      continue;
    }
    if (text[i] == ' ') {
      ++i;
      continue;
    }
    size_t j = i;
    while (j < text.size() && text[j] != ' ' && text[j] != '\n')
      ++j;
    const std::string word(text.substr(i, j - i));
    const std::string tryLine = line.empty() ? word : line + " " + word;
    if (!line.empty() && ssTextWidth(f, kind, tryLine) > maxW)
      out.push_back(line), line = word;
    else
      line = tryLine;
    i = j;
  }
  if (!line.empty())
    out.push_back(line);
  return out;
}

// HP or MP on a row plate: the label, a bar, "cur/max" (or ??? and no bar
// before the enemy is Analyzed).
void plateBar(Canvas &c, const GameFonts *f, int x, int y, int w, const std::string &label,
              bool known, int cur, int max, Rgb col) {
  drawRowPlate(c, x, y, w);
  ssDrawText(c, f, SsFont::Caps, x + 6, y, label, kHeadColor);
  const std::string v = known ? fmt::format("{}/{}", cur, max) : tr("bestiary.unknown_value");
  const int vx = x + w - 6 - ssTextWidth(f, SsFont::Caps, v);
  ssDrawText(c, f, SsFont::Caps, vx, y, v, known ? kTextColor : kDimColor);
  const int bx = x + 30, bw = vx - 6 - bx, by = y + 4, bh = 4;
  if (bw < 8)
    return;
  c.fill(bx, by, bw, bh, {0, 0, 24});
  if (known && max > 0 && cur > 0) {
    const int fw = std::clamp(static_cast<int>(static_cast<int64_t>(bw) * cur / max), 1, bw);
    c.gradient(bx, by, fw, bh,
               {static_cast<uint8_t>(std::min(255, col.r + 48)),
                static_cast<uint8_t>(std::min(255, col.g + 48)),
                static_cast<uint8_t>(std::min(255, col.b + 48))},
               col);
  }
}

void drawBestiaryPage(Canvas &c, const SecondScreenState &s, int index, const GameFonts *f) {
  const int x = kMargin, y = kBodyY, w = c.w - 2 * kMargin, h = c.h - kBodyY - kMargin;
  if (!s.inGame || s.enemies.empty()) {
    const std::string t =
        tr(s.inGame ? "second_screen.no_enemies" : "second_screen.not_in_game");
    ssDrawText(c, f, SsFont::Text, x + (w - ssTextWidth(f, SsFont::Text, t)) / 2,
               y + (h - kRowPlateH) / 2, t, kDimColor);
    return;
  }
  const int n = static_cast<int>(s.enemies.size());
  index = stepRoomEnemy(index, 0, n);
  const RoomEnemy &e = s.enemies[static_cast<size_t>(index)];
  // The name (teal heading plate) and number / class under it, between the
  // < > arrows when the room holds more than one kind.
  const int px = n > 1 ? x + kArrowW : x, pw = n > 1 ? w - 2 * kArrowW : w;
  if (n > 1) {
    bigArrow(c, x + kArrowW / 2, y + kArrowH / 2, -1, kHeadColor);
    bigArrow(c, x + w - kArrowW / 2, y + kArrowH / 2, 1, kHeadColor);
  }
  int ty = y + 1;
  drawRowPlate(c, px, ty, pw, 8);
  std::string name = e.name;
  while (!name.empty() && ssTextWidth(f, SsFont::Text, name) > pw - 12)
    name.pop_back();
  ssDrawText(c, f, SsFont::Text, px + (pw - ssTextWidth(f, SsFont::Text, name)) / 2, ty, name,
             kTextColor);
  ty += kRowPitch;
  std::string sub;
  if (e.entry >= 0)
    sub = fmt::format("{:03}", e.entry + 1);
  const char *cls = enemyClassId(e.enemyClass);
  const std::string clsText = e.revealed && cls ? tr(cls) : tr("bestiary.unknown");
  sub = sub.empty() ? clsText : sub + "  " + clsText;
  if (n > 1)
    sub += "   " + tr("second_screen.enemy_count", {{"index", index + 1}, {"count", n}});
  drawRowPlate(c, px, ty, pw);
  ssDrawText(c, f, SsFont::Caps, px + (pw - ssTextWidth(f, SsFont::Caps, sub)) / 2, ty, sub,
             kNoteColor);
  ty = std::max(ty + kRowPitch, y + kArrowH) + 3;
  plateBar(c, f, x, ty, w, tr("second_screen.hp"), e.revealed, e.hp, e.hpMax, kHpColor);
  ty += kRowPitch;
  plateBar(c, f, x, ty, w, tr("second_screen.mp"), e.revealed, e.mp, e.mpMax, kMpColor);
  ty += kRowPitch;
  // STR / INT / AGL in three columns on one plate.
  drawRowPlate(c, x, ty, w);
  const int colW = (w - 6) / 3;
  const std::string labels[3] = {tr("bestiary.str"), tr("bestiary.int"), tr("bestiary.agl")};
  const int values[3] = {e.str, e.intel, e.agl};
  for (int i = 0; i < 3; ++i) {
    const int cx = x + 6 + i * colW;
    ssDrawText(c, f, SsFont::Caps, cx, ty, labels[i], kHeadColor);
    const std::string v = e.revealed ? fmt::format("{}", values[i]) : tr("bestiary.unknown_value");
    ssDrawText(c, f, SsFont::Caps, cx + colW - 10 - ssTextWidth(f, SsFont::Caps, v), ty, v,
               e.revealed ? kTextColor : kDimColor);
  }
  ty += kRowPitch + 4;
  // The game's own description once Analyzed, else how to reveal it.
  const std::string text = e.revealed ? e.description : tr("bestiary.hint");
  for (const auto &l : ssWrap(f, SsFont::Text, text, w - 12)) {
    if (ty + kRowPlateH > y + h)
      break;
    ssDrawText(c, f, SsFont::Text, x + 6, ty, l, e.revealed ? kTextColor : kDimColor);
    ty += kRowPlateH;
  }
}

} // namespace

void drawRowPlate(Canvas &c, int x, int y, int w, int tint) {
  plateGradient(c, x, y, w, kRowPlateH, tint);
  c.fill(x + 2, y + kRowPlateH, w, 2, {0, 0, 0});
}

int ssTextWidth(const GameFonts *f, SsFont kind, std::string_view s) {
  if (const GameFont *g = pick(f, kind, s))
    return gameTextWidth(*g, s);
  return textWidth(s);
}

int ssDrawText(Canvas &c, const GameFonts *f, SsFont kind, int x, int y, std::string_view s,
               Rgb color) {
  if (const GameFont *g = pick(f, kind, s)) // caps 10 lines, text cells 12
    return drawGameText(c, *g, x, y + (g == &f->caps ? 1 : 0), s, color);
  return drawText(c, x, y + (kRowPlateH - kGlyphH) / 2, s, color);
}

void drawSecondScreen(Canvas &c, const SecondScreenState &s, const AreaMap *map,
                      SecondScreenPage page, const GameFonts *fonts, int enemy) {
  drawGlowBackdrop(c);
  drawTabs(c, page);
  if (page == SecondScreenPage::Weapon)
    drawWeaponPage(c, s, fonts);
  else if (page == SecondScreenPage::Bestiary)
    drawBestiaryPage(c, s, enemy, fonts);
  else
    drawMapPage(c, s, map, fonts);
}

SecondScreenPage secondScreenTabAt(int w, int h, int x, int y) {
  if (y < kTabY || y >= kTabY + kTabH || h <= kTabY + kTabH)
    return SecondScreenPage::Count;
  for (int i = 0; i < kTabs; ++i) {
    const int tx = tabX(w, i);
    if (x >= tx && x < tx + kTabSize)
      return static_cast<SecondScreenPage>(i);
  }
  return SecondScreenPage::Count;
}

int secondScreenArrowAt(int w, int h, int x, int y) {
  if (y < kBodyY || y >= kBodyY + kArrowH || h <= kBodyY + kArrowH)
    return 0;
  if (x >= kMargin && x < kMargin + kArrowW)
    return -1;
  if (x >= w - kMargin - kArrowW && x < w - kMargin)
    return 1;
  return 0;
}

} // namespace ps1::ui
