// The second screen: see runtime/ui/second_screen.h.

#include "runtime/ui/second_screen.h"

#include "runtime/debug/vs_rooms.h"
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
  return p == SecondScreenPage::Map ? SecondScreenPage::Weapon : SecondScreenPage::Map;
}

std::array<int, 2> secondScreenCanvasSize(int dispW, int dispH) {
  if (dispW <= 0 || dispH <= 0)
    return {kCanvasW, kCanvasH};
  const int h = static_cast<int>(std::lround(320.0 * dispH / dispW));
  return {320, std::clamp(h, 200, 320)};
}

// --- Drawing ---------------------------------------------------------------------

namespace {

constexpr Rgb kHpColor{64, 200, 112}, kMpColor{80, 136, 232}, kRiskColor{224, 88, 72};
constexpr Rgb kPlusColor{48, 224, 208}, kMinusColor{220, 120, 159};
constexpr Rgb kBarBack{16, 20, 44};
constexpr int kMargin = 4;
constexpr int kStatusH = 40;
constexpr int kTabY = kMargin + kStatusH + 3, kTabH = 15;
constexpr int kBodyY = kTabY + kTabH + 3;

void line(Canvas &c, int x0, int y0, int x1, int y1, Rgb col) {
  const int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  const int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (int guard = 0; guard < 4096; ++guard) {
    c.put(x0, y0, col);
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

// A filled triangle, mixed over what is there at `alpha` (0..256), clipped to
// the rect (cx, cy, cw, ch).
void fillTri(Canvas &c, Pt a, Pt b, Pt d, Rgb col, int alpha, int cx, int cy, int cw, int ch) {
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
      float w0 = edge(b, d, px, py), w1 = edge(d, a, px, py), w2 = edge(a, b, px, py);
      if (area < 0)
        w0 = -w0, w1 = -w1, w2 = -w2;
      if (w0 >= 0 && w1 >= 0 && w2 >= 0)
        c.blend(x, y, 1, 1, col, alpha);
    }
}

// A labelled bar: "HP" then the bar then "cur/max", on one text line at y.
void statBar(Canvas &c, int x, int y, int w, const std::string &label, int cur, int max, Rgb col,
             const std::string &value) {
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

void drawStatus(Canvas &c, const SecondScreenState &s) {
  const int w = c.w - 2 * kMargin;
  drawWindow(c, kMargin, kMargin, w, kStatusH);
  const int x = kMargin + 8, iw = w - 16;
  if (!s.inGame) {
    const std::string t = tr("second_screen.not_in_game");
    drawText(c, kMargin + (w - textWidth(t)) / 2, kMargin + (kStatusH - kGlyphH) / 2, t,
             kDimColor);
    return;
  }
  statBar(c, x, kMargin + 5, iw, tr("second_screen.hp"), s.hp, s.hpMax, kHpColor,
          fmt::format("{}/{}", s.hp, s.hpMax));
  statBar(c, x, kMargin + 15, iw, tr("second_screen.mp"), s.mp, s.mpMax, kMpColor,
          fmt::format("{}/{}", s.mp, s.mpMax));
  statBar(c, x, kMargin + 25, iw, tr("second_screen.risk"), s.risk, 100, kRiskColor,
          fmt::format("{}", s.risk));
}

void drawTabs(Canvas &c, SecondScreenPage page) {
  const int w = c.w - 2 * kMargin, tw = (w - 4) / 2;
  const std::string names[2] = {tr("second_screen.tab_map"), tr("second_screen.tab_weapon")};
  for (int i = 0; i < 2; ++i) {
    const int tx = kMargin + i * (tw + 4);
    const bool on = static_cast<int>(page) == i;
    drawWindow(c, tx, kTabY, tw, kTabH);
    if (on)
      drawHighlight(c, tx + 2, kTabY + 2, tw - 4, kTabH - 4);
    drawText(c, tx + (tw - textWidth(names[i])) / 2, kTabY + 3, names[i],
             on ? kTextColor : kDimColor);
  }
}

void drawMapPage(Canvas &c, const SecondScreenState &s, const AreaMap *map) {
  const int x = kMargin, y = kBodyY, w = c.w - 2 * kMargin, h = c.h - kBodyY - kMargin;
  drawWindow(c, x, y, w, h);
  int ty = y + 5;
  if (!s.areaName.empty()) {
    drawText(c, x + 8, ty, s.areaName, kHeadColor);
    ty += kLineH;
  }
  if (!s.roomName.empty()) {
    drawText(c, x + 8, ty, s.roomName, kTextColor);
    ty += kLineH;
  }
  const int mx = x + 6, my = ty + 3, mw = w - 12, mh = y + h - 6 - my;
  // The rooms to draw: visited ones and the current one.
  std::vector<int> shown;
  if (map)
    for (size_t i = 0; i < map->rooms.size(); ++i) {
      const auto &r = map->rooms[i];
      const bool current = r.zone == s.zone && r.map == s.map;
      const bool seen = i < s.visited.size() && s.visited[i];
      if ((current || seen) && !r.verts.empty())
        shown.push_back(static_cast<int>(i));
    }
  if (shown.empty() || mw < 8 || mh < 8) {
    const std::string t = tr(s.inGame ? "second_screen.no_map" : "second_screen.not_in_game");
    drawText(c, x + (w - textWidth(t)) / 2, my + std::max(0, mh - kGlyphH) / 2, t, kDimColor);
    return;
  }
  // Fit the shown rooms' x/z extent into the map rect, square units.
  int x0 = INT_MAX, x1 = INT_MIN, z0 = INT_MAX, z1 = INT_MIN;
  for (int i : shown)
    for (const auto &v : map->rooms[i].verts) {
      x0 = std::min(x0, int(v[0])), x1 = std::max(x1, int(v[0]));
      z0 = std::min(z0, int(v[2])), z1 = std::max(z1, int(v[2]));
    }
  const float ex = std::max(1, x1 - x0), ez = std::max(1, z1 - z0);
  const float k = std::min((mw - 8) / ex, (mh - 8) / ez);
  const float cxm = (x0 + x1) * 0.5f, czm = (z0 + z1) * 0.5f;
  const float sx = mx + mw * 0.5f, sy = my + mh * 0.5f;
  // Scene x to the right, z up (the map screen's camera at its start angle).
  const auto proj = [&](const std::array<int16_t, 3> &v) {
    return Pt{sx + (v[0] - cxm) * k, sy - (v[2] - czm) * k};
  };
  // Lower floors first (y points down: the larger the mean y, the lower).
  auto meanY = [&](int i) {
    long sum = 0;
    for (const auto &v : map->rooms[i].verts)
      sum += v[1];
    return sum / static_cast<long>(map->rooms[i].verts.size());
  };
  std::stable_sort(shown.begin(), shown.end(), [&](int a, int b) { return meanY(a) > meanY(b); });
  for (int i : shown) {
    const auto &r = map->rooms[i];
    const bool current = r.zone == s.zone && r.map == s.map;
    const Rgb fillCol = current ? Rgb{40, 168, 112} : Rgb{40, 80, 160};
    std::vector<Pt> p;
    p.reserve(r.verts.size());
    for (const auto &v : r.verts)
      p.push_back(proj(v));
    for (const auto &t : r.tris)
      fillTri(c, p[t[0]], p[t[1]], p[t[2]], fillCol, 256, mx, my, mw, mh);
    for (const auto &q : r.quads) {
      // The corners go round the edge: the game draws them as a POLY_G4 in
      // the order 0, 1, 3, 2 (its zigzag), so the halves are 0-1-2 and 0-2-3.
      fillTri(c, p[q[0]], p[q[1]], p[q[2]], fillCol, 256, mx, my, mw, mh);
      fillTri(c, p[q[0]], p[q[2]], p[q[3]], fillCol, 256, mx, my, mw, mh);
    }
    const Rgb edge = current ? Rgb{170, 255, 200} : Rgb{110, 170, 255};
    for (const auto &l : r.lines)
      line(c, static_cast<int>(p[l[0]].x), static_cast<int>(p[l[0]].y),
           static_cast<int>(p[l[1]].x), static_cast<int>(p[l[1]].y), edge);
  }
}

// One value with a bar centred on zero (the game's class / affinity pages
// colour plus and minus apart the same way).
void valueRow(Canvas &c, int x, int y, int w, const std::string &label, int v) {
  drawText(c, x, y, label, kTextColor);
  const std::string num = fmt::format("{:+d}", v);
  const int numX = x + w - textWidth(num);
  drawText(c, numX, y, num, v > 0 ? kPlusColor : v < 0 ? kMinusColor : kDimColor);
  const int bx = x + 44, bw = numX - 4 - bx, mid = bx + bw / 2;
  if (bw < 8)
    return;
  c.fill(bx, y + 3, bw, 3, kBarBack);
  c.fill(mid, y + 2, 1, 5, kDimColor);
  const int len = std::clamp(v * (bw / 2) / 100, -(bw / 2), bw / 2);
  if (len > 0)
    c.fill(mid + 1, y + 3, len, 3, kPlusColor);
  else if (len < 0)
    c.fill(mid + len, y + 3, -len, 3, kMinusColor);
}

void drawWeaponPage(Canvas &c, const SecondScreenState &s) {
  const int x = kMargin, y = kBodyY, w = c.w - 2 * kMargin, h = c.h - kBodyY - kMargin;
  drawWindow(c, x, y, w, h);
  const WeaponInfo &wp = s.weapon;
  if (!s.inGame || !wp.valid) {
    const std::string t =
        tr(s.inGame ? "second_screen.no_weapon" : "second_screen.not_in_game");
    drawText(c, x + (w - textWidth(t)) / 2, y + (h - kGlyphH) / 2, t, kDimColor);
    return;
  }
  const int ix = x + 8, iw = w - 16;
  int ty = y + 5;
  drawText(c, ix, ty, wp.name, kHeadColor);
  const std::string risk = tr("second_screen.weapon_risk", {{"value", wp.risk}});
  drawText(c, ix + iw - textWidth(risk), ty, risk, kNoteColor);
  ty += kLineH;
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
  drawText(c, ix, ty, kind, kTextColor);
  ty += kLineH + 2;
  const std::string dp = tr("second_screen.dp", {{"cur", wp.dp}, {"max", wp.dpMax}});
  const std::string pp = tr("second_screen.pp", {{"cur", wp.pp}, {"max", wp.ppMax}});
  drawText(c, ix, ty, dp, kTextColor);
  drawText(c, ix + iw / 2, ty, pp, kTextColor);
  ty += kLineH;
  const std::string stats = tr("second_screen.stats", {{"str", fmt::format("{:+d}", wp.str)},
                                                       {"int", fmt::format("{:+d}", wp.intel)},
                                                       {"agl", fmt::format("{:+d}", wp.agl)}});
  drawText(c, ix, ty, stats, kTextColor);
  ty += kLineH + 3;
  c.fill(ix, ty - 2, iw, 1, {60, 68, 110});
  // Two columns: class (6) and affinity (7).
  const int colW = (iw - 8) / 2, ax = ix + colW + 8;
  drawText(c, ix, ty, tr("second_screen.class"), kHeadColor);
  drawText(c, ax, ty, tr("second_screen.affinity"), kHeadColor);
  ty += kLineH;
  static const char *kClasses[] = {
      "second_screen.classes.human",   "second_screen.classes.beast",
      "second_screen.classes.undead",  "second_screen.classes.phantom",
      "second_screen.classes.dragon",  "second_screen.classes.evil"};
  static const char *kAffinities[] = {
      "second_screen.affinities.physical", "second_screen.affinities.air",
      "second_screen.affinities.fire",     "second_screen.affinities.earth",
      "second_screen.affinities.water",    "second_screen.affinities.light",
      "second_screen.affinities.dark"};
  for (int i = 0; i < 7; ++i) {
    const int ry = ty + i * kLineH;
    if (ry + kGlyphH > y + h - 3)
      break;
    if (i < 6)
      valueRow(c, ix, ry, colW, tr(kClasses[i]),
               wp.classes[i]);
    valueRow(c, ax, ry, colW, tr(kAffinities[i]),
             wp.affinities[i]);
  }
}

} // namespace

void drawSecondScreen(Canvas &c, const SecondScreenState &s, const AreaMap *map,
                      SecondScreenPage page) {
  drawBackdrop(c);
  drawStatus(c, s);
  drawTabs(c, page);
  if (page == SecondScreenPage::Weapon)
    drawWeaponPage(c, s);
  else
    drawMapPage(c, s, map);
}

SecondScreenPage secondScreenTabAt(int w, int h, int x, int y) {
  if (y < kTabY || y >= kTabY + kTabH || x < kMargin || x >= w - kMargin || h <= kTabY)
    return SecondScreenPage::Count;
  const int tw = (w - 2 * kMargin - 4) / 2;
  if (x < kMargin + tw)
    return SecondScreenPage::Map;
  if (x >= kMargin + tw + 4)
    return SecondScreenPage::Weapon;
  return SecondScreenPage::Count;
}

} // namespace ps1::ui
