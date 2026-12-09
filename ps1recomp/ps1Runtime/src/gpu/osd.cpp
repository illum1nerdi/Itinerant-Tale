#include "runtime/gpu/osd.h"

#include "runtime/ui/strings.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps1::gpu {

Osd &osd() {
  static Osd state;
  return state;
}

namespace {
int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
} // namespace

void Osd::showBanner(OsdBanner banner, uint32_t ms) {
  bannerUntilMs_.store(nowMs() + ms, std::memory_order_relaxed);
  banner_.store(static_cast<int>(banner), std::memory_order_release);
}

OsdBanner Osd::banner() const {
  const auto b = static_cast<OsdBanner>(banner_.load(std::memory_order_acquire));
  if (b == OsdBanner::None || nowMs() >= bannerUntilMs_.load(std::memory_order_relaxed))
    return OsdBanner::None;
  return b;
}

const char *osdBannerText(OsdBanner banner) {
  // The string is kept per thread: the caller draws it before asking again.
  static thread_local std::string text;
  const int t = osd().valueTenths();
  char num[16];
  switch (banner) {
  case OsdBanner::ReportSaving: text = ui::tr("osd.report_saving"); break;
  case OsdBanner::ReportSaved: text = ui::tr("osd.report_saved"); break;
  case OsdBanner::ReportFailed: text = ui::tr("osd.report_failed"); break;
  case OsdBanner::ReportBusy: text = ui::tr("osd.report_busy"); break;
  case OsdBanner::Brightness:
    std::snprintf(num, sizeof num, "%c%d.%d", t < 0 ? '-' : '+', std::abs(t) / 10,
                  std::abs(t) % 10);
    text = ui::tr("osd.brightness", {{"value", num}});
    break;
  case OsdBanner::Gamma:
    std::snprintf(num, sizeof num, "%d.%d", std::abs(t) / 10, std::abs(t) % 10);
    text = ui::tr("osd.gamma", {{"value", num}});
    break;
  case OsdBanner::StateSaved:
  case OsdBanner::StateLoaded:
  case OsdBanner::StateSlot:
  case OsdBanner::StateEmpty:
  case OsdBanner::StateFailed:
  case OsdBanner::StateBad:
  case OsdBanner::StateMismatch:
  case OsdBanner::StateConfirm:
  case OsdBanner::StateWaiting: {
    const std::string slot = std::to_string(t);
    const std::string when = osd().detail();
    const char *id = banner == OsdBanner::StateSaved    ? "osd.state_saved"
                     : banner == OsdBanner::StateLoaded ? "osd.state_loaded"
                     : banner == OsdBanner::StateSlot   ? (when.empty() ? "osd.state_slot"
                                                                        : "osd.state_slot_used")
                     : banner == OsdBanner::StateEmpty  ? "osd.state_empty"
                     : banner == OsdBanner::StateFailed ? "osd.state_failed"
                     : banner == OsdBanner::StateBad    ? "osd.state_bad"
                     : banner == OsdBanner::StateMismatch ? "osd.state_mismatch"
                     : banner == OsdBanner::StateConfirm ? "osd.state_confirm"
                                                          : "osd.state_waiting";
    text = ui::tr(id, {{"slot", slot}, {"when", when}});
    break;
  }
  case OsdBanner::StateNeedsInterp: text = ui::tr("osd.state_needs_interp"); break;
  default: return "";
  }
  return text.c_str();
}

namespace {

// The fast-forward glyph at 1x: two right-pointing triangles, 7 wide and 11
// tall each, touching. '#' fill, '.' outline, ' ' transparent.
constexpr int kGlyphW = 15, kGlyphH = 13;
constexpr const char *kGlyph[kGlyphH] = {
    "..     ..      ",
    ".#.    .#.     ",
    ".##.   .##.    ",
    ".###.  .###.   ",
    ".####. .####.  ",
    ".#####..#####. ",
    ".######.######.",
    ".#####..#####. ",
    ".####. .####.  ",
    ".###.  .###.   ",
    ".##.   .##.    ",
    ".#.    .#.     ",
    "..     ..      ",
};

// A 5x7 font for the banners' capitals ('#' lit).
struct Letter {
  char c;
  const char *rows[7];
};
constexpr Letter kFont[] = {
    {'A', {" ### ", "#   #", "#   #", "#####", "#   #", "#   #", "#   #"}},
    {'B', {"#### ", "#   #", "#   #", "#### ", "#   #", "#   #", "#### "}},
    {'D', {"#### ", "#   #", "#   #", "#   #", "#   #", "#   #", "#### "}},
    {'E', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#####"}},
    {'F', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#    "}},
    {'G', {" ####", "#    ", "#    ", "#  ##", "#   #", "#   #", " ####"}},
    {'H', {"#   #", "#   #", "#   #", "#####", "#   #", "#   #", "#   #"}},
    {'M', {"#   #", "## ##", "# # #", "# # #", "#   #", "#   #", "#   #"}},
    {'+', {"     ", "  #  ", "  #  ", "#####", "  #  ", "  #  ", "     "}},
    {'-', {"     ", "     ", "     ", "#####", "     ", "     ", "     "}},
    {'.', {"     ", "     ", "     ", "     ", "     ", " ##  ", " ##  "}},
    {':', {"     ", " ##  ", " ##  ", "     ", " ##  ", " ##  ", "     "}},
    {'0', {" ### ", "#   #", "#  ##", "# # #", "##  #", "#   #", " ### "}},
    {'1', {"  #  ", " ##  ", "  #  ", "  #  ", "  #  ", "  #  ", " ### "}},
    {'2', {" ### ", "#   #", "    #", "   # ", "  #  ", " #   ", "#####"}},
    {'3', {"#### ", "    #", "    #", " ### ", "    #", "    #", "#### "}},
    {'4', {"   # ", "  ## ", " # # ", "#  # ", "#####", "   # ", "   # "}},
    {'5', {"#####", "#    ", "#### ", "    #", "    #", "#   #", " ### "}},
    {'6', {" ### ", "#    ", "#    ", "#### ", "#   #", "#   #", " ### "}},
    {'7', {"#####", "    #", "   # ", "  #  ", "  #  ", "  #  ", "  #  "}},
    {'8', {" ### ", "#   #", "#   #", " ### ", "#   #", "#   #", " ### "}},
    {'9', {" ### ", "#   #", "#   #", " ####", "    #", "    #", " ### "}},
    {'I', {" ### ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", " ### "}},
    {'L', {"#    ", "#    ", "#    ", "#    ", "#    ", "#    ", "#####"}},
    {'N', {"#   #", "##  #", "# # #", "#  ##", "#   #", "#   #", "#   #"}},
    {'O', {" ### ", "#   #", "#   #", "#   #", "#   #", "#   #", " ### "}},
    {'P', {"#### ", "#   #", "#   #", "#### ", "#    ", "#    ", "#    "}},
    {'R', {"#### ", "#   #", "#   #", "#### ", "# #  ", "#  # ", "#   #"}},
    {'S', {" ####", "#    ", "#    ", " ### ", "    #", "    #", "#### "}},
    {'T', {"#####", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  "}},
    {'U', {"#   #", "#   #", "#   #", "#   #", "#   #", "#   #", " ### "}},
    {'V', {"#   #", "#   #", "#   #", "#   #", "#   #", " # # ", "  #  "}},
    {'Y', {"#   #", "#   #", " # # ", "  #  ", "  #  ", "  #  ", "  #  "}},
};
constexpr int kLetterW = 5, kLetterH = 7, kAdvance = 6, kPad = 3;

const Letter *letter(char c) {
  for (const auto &l : kFont)
    if (l.c == c)
      return &l;
  return nullptr;
}

// `bottom`: centred at the screen's bottom (save states, clear of the
// game's HUD at the top-left), with room above for the thumbnail
// (`aboveH` glyph rows); else the top-left corner.
void drawBanner(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, int sx, int sy,
                OsdBanner banner, bool bottom = false) {
  const char *text = osdBannerText(banner);
  const int n = static_cast<int>(std::strlen(text));
  if (n == 0)
    return;
  const int boxW = (n * kAdvance - 1 + 2 * kPad) * sx, boxH = (kLetterH + 2 * kPad) * sy;
  const int x0 = bottom ? (static_cast<int>(w) - boxW) / 2 : 8 * sx;
  const int y0 = bottom ? static_cast<int>(h) - 8 * sy - boxH : 8 * sy;
  if (x0 + boxW > static_cast<int>(w) || y0 + boxH > static_cast<int>(h))
    return;
  // Darken the box to a quarter, so the text reads on any picture.
  for (int y = y0; y < y0 + boxH; ++y)
    for (int x = x0; x < x0 + boxW; ++x) {
      uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
      p[0] = static_cast<uint8_t>(p[0] / 4);
      p[1] = static_cast<uint8_t>(p[1] / 4);
      p[2] = static_cast<uint8_t>(p[2] / 4);
    }
  for (int i = 0; i < n; ++i) {
    const Letter *l = letter(text[i]);
    if (!l)
      continue; // a space
    const int lx = x0 + (kPad + i * kAdvance) * sx, ly = y0 + kPad * sy;
    for (int gy = 0; gy < kLetterH; ++gy)
      for (int gx = 0; gx < kLetterW; ++gx) {
        if (l->rows[gy][gx] != '#')
          continue;
        for (int py = 0; py < sy; ++py)
          for (int px = 0; px < sx; ++px) {
            uint8_t *p =
                &rgb[(static_cast<size_t>(ly + gy * sy + py) * w + lx + gx * sx + px) * 3];
            p[0] = 0xF0;
            p[1] = 0xE8;
            p[2] = 0xD8;
          }
      }
  }
}

} // namespace

void drawOsd(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, bool fastForward,
             OsdBanner banner) {
  const bool hintOn = osd().hintShown();
  const bool noticeOn = osd().noticeShown();
  if ((!fastForward && banner == OsdBanner::None && !hintOn && !noticeOn) || w == 0 || h == 0 ||
      rgb.size() < static_cast<size_t>(w) * h * 3)
    return;
  // One glyph pixel per PS1 pixel at 320x240; 640-wide modes get 2 across,
  // 480-line modes 2 down, so the shape survives the 4:3 stretch.
  const int sx = std::max(1, static_cast<int>((w + 160) / 320));
  const int sy = std::max(1, static_cast<int>((h + 120) / 240));
  const bool stateBanner = banner >= OsdBanner::StateSaved && banner <= OsdBanner::StateWaiting;
  drawBanner(rgb, w, h, sx, sy, banner, stateBanner);
  // A save state's thumbnail under its banner, at half its size (80x60 at
  // the 320x240 scale), in a light frame.
  std::vector<uint8_t> thumb;
  int tw = 0, th = 0;
  if (banner >= OsdBanner::StateSaved && banner <= OsdBanner::StateWaiting &&
      osd().thumb(thumb, tw, th)) {
    const int dw = tw / 2, dh = th / 2;
    // Above the bottom-centred banner, centred too.
    const int bx = (static_cast<int>(w) - dw * sx) / 2;
    const int by = static_cast<int>(h) - (8 + kLetterH + 2 * kPad + 3 + dh) * sy;
    for (int py = -1; py <= dh; ++py)
      for (int px = -1; px <= dw; ++px) {
        const bool frame = py < 0 || px < 0 || py == dh || px == dw;
        const uint8_t *src = frame ? nullptr : &thumb[(static_cast<size_t>(py * 2) * tw + px * 2) * 3];
        for (int ky = 0; ky < sy; ++ky)
          for (int kx = 0; kx < sx; ++kx) {
            const int x = bx + px * sx + kx, y = by + py * sy + ky;
            if (x < 0 || y < 0 || x >= static_cast<int>(w) || y >= static_cast<int>(h))
              continue;
            uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
            p[0] = src ? src[0] : 0xF0;
            p[1] = src ? src[1] : 0xE8;
            p[2] = src ? src[2] : 0xD8;
          }
      }
  }
  OsdPicture pic;
  if (noticeOn && osd().notice(pic) &&
      pic.rgba.size() >= static_cast<size_t>(pic.w) * pic.h * 4) {
    const int nx = (static_cast<int>(w) - pic.w * sx) / 2;
    const int ny = 8 * sy;
    for (int py = 0; py < pic.h; ++py)
      for (int px = 0; px < pic.w; ++px) {
        const uint8_t *src = &pic.rgba[(static_cast<size_t>(py) * pic.w + px) * 4];
        for (int ky = 0; ky < sy; ++ky)
          for (int kx = 0; kx < sx; ++kx) {
            const int x = nx + px * sx + kx, y = ny + py * sy + ky;
            if (x < 0 || y < 0 || x >= static_cast<int>(w) || y >= static_cast<int>(h))
              continue;
            uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
            p[0] = src[0];
            p[1] = src[1];
            p[2] = src[2];
          }
      }
  }
  pic = OsdPicture();
  if (hintOn && osd().hint(pic) && pic.rgba.size() >= static_cast<size_t>(pic.w) * pic.h * 4) {
    const int hx = static_cast<int>(w) - (pic.w + 8) * sx;
    const int hy = static_cast<int>(h) - (pic.h + 8) * sy;
    for (int py = 0; py < pic.h; ++py)
      for (int px = 0; px < pic.w; ++px) {
        const uint8_t *src = &pic.rgba[(static_cast<size_t>(py) * pic.w + px) * 4];
        if (src[3] < 128)
          continue;
        for (int ky = 0; ky < sy; ++ky)
          for (int kx = 0; kx < sx; ++kx) {
            const int x = hx + px * sx + kx, y = hy + py * sy + ky;
            if (x < 0 || y < 0 || x >= static_cast<int>(w) || y >= static_cast<int>(h))
              continue;
            uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
            p[0] = src[0];
            p[1] = src[1];
            p[2] = src[2];
          }
      }
  }
  if (!fastForward)
    return;
  const int x0 = static_cast<int>(w) - (kGlyphW + 8) * sx;
  const int y0 = 8 * sy;
  if (x0 < 0)
    return;
  for (int gy = 0; gy < kGlyphH; ++gy)
    for (int gx = 0; gx < kGlyphW; ++gx) {
      const char c = kGlyph[gy][gx];
      if (c == ' ')
        continue;
      const uint8_t r = c == '#' ? 0xF0 : 0x10, g = c == '#' ? 0xE8 : 0x10,
                    b = c == '#' ? 0xD8 : 0x10;
      for (int py = 0; py < sy; ++py)
        for (int px = 0; px < sx; ++px) {
          const int x = x0 + gx * sx + px, y = y0 + gy * sy + py;
          if (x < 0 || y < 0 || x >= static_cast<int>(w) || y >= static_cast<int>(h))
            continue;
          uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
          p[0] = r;
          p[1] = g;
          p[2] = b;
        }
    }
}

} // namespace ps1::gpu
