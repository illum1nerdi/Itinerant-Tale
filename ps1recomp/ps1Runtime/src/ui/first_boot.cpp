// ps1Runtime -- the First Boot menu; see runtime/ui/first_boot.h.

#include "runtime/ui/first_boot.h"

#include "runtime/input/input.h"
#include "runtime/ui/strings.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>

namespace ps1::ui {

namespace {

using gpu::ScreenFilter;
using gpu::VideoSignal;

constexpr ScreenFilter kFilters[] = {ScreenFilter::None, ScreenFilter::Bilinear,
                                     ScreenFilter::Scanlines, ScreenFilter::Crt,
                                     ScreenFilter::Lcd};
constexpr const char *kFilterIds[] = {"video.filter.none", "video.filter.bilinear",
                                      "video.filter.scanlines", "video.filter.crt",
                                      "video.filter.lcd"};
constexpr VideoSignal kSignals[] = {VideoSignal::Rgb, VideoSignal::Component, VideoSignal::SVideo,
                                    VideoSignal::Composite, VideoSignal::Rf};
constexpr const char *kSignalIds[] = {"video.signal.rgb", "video.signal.component",
                                      "video.signal.svideo", "video.signal.composite",
                                      "video.signal.rf"};

int filterIndex(ScreenFilter f) {
  for (int i = 0; i < 5; ++i)
    if (kFilters[i] == f)
      return i;
  return 0;
}
int signalIndex(VideoSignal s) {
  for (int i = 0; i < 5; ++i)
    if (kSignals[i] == s)
      return i;
  return 0;
}

std::string tenths(float v, bool sign) {
  const int t = static_cast<int>(std::lround(v * 10.0f));
  const int a = std::abs(t);
  return fmt::format("{}{}.{}", sign ? (t < 0 ? "-" : "+") : (t < 0 ? "-" : ""), a / 10, a % 10);
}

} // namespace

std::string FirstBootMenu::chestFootnote() { return tr("first_boot.chest.footnote"); }

FirstBootMenu::FirstBootMenu(FirstBootChoices initial, bool fixedScreen)
    : chosen_(initial), live_(initial), fixedScreen_(fixedScreen) {
  enterPage(Page::Display, +1);
}

bool FirstBootMenu::takeSaveRequest() {
  const bool s = save_;
  save_ = false;
  return s;
}

bool FirstBootMenu::takeToneRequest() {
  const bool t = tone_;
  tone_ = false;
  return t;
}

void FirstBootMenu::setStills(const std::vector<Still> *stills) {
  stills_ = stills && !stills->empty() ? stills : nullptr;
  still_ = 0;
}

bool FirstBootMenu::showsStill() const {
  if (!stills_)
    return false;
  switch (page_) {
  case Page::Scaling:
  case Page::Filter:
  case Page::Curvature:
  case Page::Signal:
  case Page::Calibration: return true;
  default: return false;
  }
}

bool FirstBootMenu::pageShown(Page p) const {
  if (p == Page::Curvature)
    return chosen_.filter == ScreenFilter::Crt;
  return true;
}

FirstBootMenu::Page FirstBootMenu::nextPage(Page p, int dir) const {
  int i = static_cast<int>(p);
  do {
    i += dir;
  } while (i > 0 && i < static_cast<int>(Page::Done) && !pageShown(static_cast<Page>(i)));
  return static_cast<Page>(std::clamp(i, 0, static_cast<int>(Page::Done)));
}

// Curvature is numbered as part of the filter page, so neither number moves
// when the CRT filter adds it.
int FirstBootMenu::pageNumber() const {
  int n = 0;
  for (int i = 0; i <= static_cast<int>(page_); ++i)
    n += static_cast<Page>(i) != Page::Curvature ? 1 : 0;
  return n;
}

int FirstBootMenu::pageCount() const { return static_cast<int>(Page::Done); }

// The cursor starts on the setting in use; on the filter page it starts on
// nothing until one has been chosen (no default is offered).
void FirstBootMenu::enterPage(Page p, int /*dir*/) {
  page_ = p;
  live_ = chosen_;
  switch (p) {
  case Page::Display:
    cursor_ = fixedScreen_ || chosen_.windowMode == gpu::WindowMode::Fullscreen ? 0 : 1;
    break;
  case Page::Scaling: cursor_ = chosen_.scaling == gpu::Scaling::Integer ? 0 : 1; break;
  case Page::Filter: cursor_ = chosen_.filter ? filterIndex(*chosen_.filter) : -1; break;
  case Page::Signal: cursor_ = signalIndex(chosen_.signal); break;
  case Page::Buttons: cursor_ = chosen_.confirmModern ? 0 : 1; break;
  case Page::Chest: cursor_ = chosen_.chestModern ? 1 : 0; break;
  default: cursor_ = 0; break;
  }
}

// The option under the cursor, shown live (Choice pages whose setting can be
// seen on this screen).
void FirstBootMenu::preview() {
  live_ = chosen_;
  if (cursor_ < 0)
    return;
  switch (page_) {
  case Page::Scaling:
    live_.scaling = cursor_ == 0 ? gpu::Scaling::Integer : gpu::Scaling::Fit;
    break;
  case Page::Filter: live_.filter = kFilters[cursor_]; break;
  case Page::Signal: live_.signal = kSignals[cursor_]; break;
  default: break;
  }
}

void FirstBootMenu::choose(int row) {
  switch (page_) {
  case Page::Display:
    if (fixedScreen_)
      return; // nothing to choose
    chosen_.windowMode = row == 0 ? gpu::WindowMode::Fullscreen : gpu::WindowMode::Windowed;
    break;
  case Page::Scaling: chosen_.scaling = row == 0 ? gpu::Scaling::Integer : gpu::Scaling::Fit; break;
  case Page::Filter: chosen_.filter = kFilters[row]; break;
  case Page::Signal: chosen_.signal = kSignals[row]; break;
  case Page::Buttons: chosen_.confirmModern = row == 0; break;
  case Page::Chest: chosen_.chestModern = row == 1; break;
  default: break;
  }
  save_ = true;
}

std::vector<Row> FirstBootMenu::rows() const {
  std::vector<Row> r;
  auto choice = [&](const char *labelId, bool marked) {
    Row row;
    row.kind = Row::Kind::Choice;
    row.label = tr(labelId);
    row.marked = marked;
    r.push_back(row);
  };
  auto picker = [&](const char *labelId, std::string value, bool canL, bool canR) {
    Row row;
    row.kind = Row::Kind::Picker;
    row.label = tr(labelId);
    row.value = std::move(value);
    row.canLeft = canL;
    row.canRight = canR;
    r.push_back(row);
  };
  auto action = [&](const char *labelId) {
    Row row;
    row.kind = Row::Kind::Action;
    row.label = tr(labelId);
    r.push_back(row);
  };
  switch (page_) {
  case Page::Display:
    if (fixedScreen_) {
      action("common.continue");
      break;
    }
    choice("video.display.fullscreen", chosen_.windowMode == gpu::WindowMode::Fullscreen);
    choice("video.display.window", chosen_.windowMode == gpu::WindowMode::Windowed);
    break;
  case Page::Scaling:
    choice("video.scaling.integer", chosen_.scaling == gpu::Scaling::Integer);
    choice("video.scaling.fill", chosen_.scaling == gpu::Scaling::Fit);
    break;
  case Page::Filter:
    for (int i = 0; i < 5; ++i)
      choice(kFilterIds[i], chosen_.filter == kFilters[i]);
    break;
  case Page::Signal:
    for (int i = 0; i < 5; ++i)
      choice(kSignalIds[i], chosen_.signal == kSignals[i]);
    break;
  case Page::Curvature:
    picker("first_boot.curvature.label", tenths(chosen_.crtCurvature, false), chosen_.crtCurvature > 0.05f,
           chosen_.crtCurvature < 0.95f);
    action("common.continue");
    break;
  case Page::Buttons:
    choice("common.modern", chosen_.confirmModern);
    choice("common.original", !chosen_.confirmModern);
    break;
  case Page::Chest:
    choice("common.classic", !chosen_.chestModern);
    choice("first_boot.chest.modern", chosen_.chestModern);
    break;
  case Page::Calibration:
    picker("common.brightness", tenths(chosen_.brightness, true),
           chosen_.brightness > gpu::kBrightnessMin + 0.05f,
           chosen_.brightness < gpu::kBrightnessMax - 0.05f);
    picker("common.gamma", tenths(chosen_.gamma, false), chosen_.gamma > gpu::kGammaMin + 0.05f,
           chosen_.gamma < gpu::kGammaMax - 0.05f);
    action("common.continue");
    break;
  case Page::Volume:
    picker("common.volume", tr("settings.value.percent", {{"value", chosen_.volumePercent}}),
           chosen_.volumePercent > 0,
           chosen_.volumePercent < 100);
    action("common.continue");
    break;
  case Page::Controller: action("common.continue"); break;
  case Page::Done: action("first_boot.done.start_game"); break;
  }
  return r;
}

void FirstBootMenu::handle(Action a) {
  if (finished_)
    return;
  const std::vector<Row> rs = rows();
  switch (a) {
  case Action::Up:
  case Action::Down:
    cursor_ = moveCursor(rs, cursor_, a == Action::Up ? -1 : +1);
    preview();
    return;
  case Action::Left:
  case Action::Right: {
    if (cursor_ < 0 || cursor_ >= static_cast<int>(rs.size()) ||
        rs[cursor_].kind != Row::Kind::Picker)
      return;
    const int d = a == Action::Left ? -1 : +1;
    if (page_ == Page::Curvature) {
      chosen_.crtCurvature = gpu::stepTenths(chosen_.crtCurvature, d);
    } else if (page_ == Page::Calibration && cursor_ == 0) {
      chosen_.brightness =
          gpu::stepTenthsIn(chosen_.brightness, d, gpu::kBrightnessMin, gpu::kBrightnessMax);
    } else if (page_ == Page::Calibration && cursor_ == 1) {
      chosen_.gamma = gpu::stepTenthsIn(chosen_.gamma, d, gpu::kGammaMin, gpu::kGammaMax);
    } else if (page_ == Page::Volume) {
      chosen_.volumePercent = std::clamp(chosen_.volumePercent + 10 * d, 0, 100);
      tone_ = true;
    }
    save_ = true;
    live_ = chosen_;
    return;
  }
  case Action::Confirm: {
    if (cursor_ < 0 || cursor_ >= static_cast<int>(rs.size()))
      return; // the filter page before anything is under the cursor
    // A Choice is picked; Confirm on a value (Picker) or Continue moves on.
    if (rs[cursor_].kind == Row::Kind::Choice)
      choose(cursor_);
    if (page_ == Page::Done) {
      finished_ = true;
      live_ = chosen_;
      return;
    }
    enterPage(nextPage(page_, +1), +1);
    return;
  }
  case Action::Back:
    if (page_ == Page::Display)
      return;
    enterPage(nextPage(page_, -1), -1);
    return;
  case Action::PrevStill:
  case Action::NextStill: {
    if (!showsStill())
      return;
    const int n = static_cast<int>(stills_->size());
    still_ = (still_ + (a == Action::NextStill ? 1 : n - 1)) % n;
    return;
  }
  default: return;
  }
}

View FirstBootMenu::view(const FirstBootIcons &icons, const IconAtlas *atlas,
                         const std::string &family) const {
  View v;
  v.title = tr("first_boot.title");
  v.pageInfo = fmt::format("{}/{}", pageNumber(), pageCount());
  v.rows = rows();
  v.cursor = cursor_;
  const Prompt back{{icons.back}, tr("prompt.back")};
  const Prompt select{{icons.confirm}, tr("prompt.select")};
  const Prompt next{{icons.confirm}, tr("prompt.next")};
  const Prompt change{{icons.left, icons.right}, tr("prompt.change")};
  // The game's stills when the disc gave us some (L2/R2 flip them), else
  // the procedural scene.
  const Still *still = showsStill() ? &(*stills_)[still_] : nullptr;
  const int sceneW = still ? kStillW + 4 : 104;
  // Pages with value rows ("Brightness < +0.0 >") keep more room for them.
  const int pickerSceneW = still ? 124 : 104;
  auto scenePreview = [still](Canvas &c, int x, int y, int w, int h) {
    if (still)
      drawStill(c, x, y, w, std::min(h, kStillH + 4), *still);
    else
      drawPreviewScene(c, x, y, w, std::min(h, 84));
  };
  switch (page_) {
  case Page::Display:
    v.heading = tr(fixedScreen_ ? "first_boot.display.heading_fixed" : "first_boot.display.heading");
    v.body = {tr("first_boot.display.body1"),
              tr(fixedScreen_ ? "first_boot.display.body2_fixed" : "first_boot.display.body2")};
    break;
  case Page::Scaling:
    v.heading = tr("first_boot.scaling.heading");
    v.body = {tr("first_boot.scaling.body1"), tr("first_boot.scaling.body2")};
    v.previewW = sceneW;
    v.preview = scenePreview;
    break;
  case Page::Filter:
    v.heading = tr("first_boot.filter.heading");
    v.body = {tr("first_boot.filter.body")};
    v.previewW = sceneW;
    v.preview = scenePreview;
    break;
  case Page::Signal:
    v.heading = tr("first_boot.signal.heading");
    v.body = {tr("first_boot.signal.body")};
    v.previewW = sceneW;
    v.preview = scenePreview;
    break;
  case Page::Curvature:
    v.heading = tr("first_boot.curvature.heading");
    v.body = {tr("first_boot.curvature.body")};
    v.previewW = pickerSceneW;
    v.preview = scenePreview;
    break;
  case Page::Buttons: {
    v.heading = tr("first_boot.buttons.heading");
    v.body = {tr("first_boot.buttons.body")};
    v.previewW = 132;
    const std::string cross = icons.cross, circle = icons.circle;
    const bool modern = chosen_.confirmModern;
    const std::string modernName = tr("common.modern"), originalName = tr("common.original"),
                      okLabel = tr("first_boot.buttons.ok"), backLabel = tr("first_boot.buttons.back");
    v.preview = [atlas, family, cross, circle, modern, modernName, originalName, okLabel,
                 backLabel](Canvas &c, int x, int y, int w, int) {
      // The two layouts side by side, each with its buttons' real icons.
      const int colW = (w - 4) / 2;
      for (int i = 0; i < 2; ++i) {
        const bool isModern = i == 0;
        const int cx = x + i * (colW + 4);
        drawWindow(c, cx, y, colW, 50);
        if (isModern == modern)
          c.blend(cx + 2, y + 2, colW - 4, 46, {72, 96, 168}, 90);
        drawText(c, cx + 6, y + 4, isModern ? modernName : originalName, kHeadColor);
        const std::string &ok = isModern ? cross : circle;
        const std::string &no = isModern ? circle : cross;
        int iy = y + 15;
        for (int k = 0; k < 2; ++k) {
          const std::string &name = k == 0 ? ok : no;
          int iw = atlas ? atlas->draw(c, cx + 6, iy, family, name) : 0;
          if (!iw)
            iw = drawText(c, cx + 6, iy + 4, "[" + name + "]", kTextColor); // check_strings: ok (the icon's name)
          drawText(c, cx + 8 + iw, iy + 4, k == 0 ? okLabel : backLabel, kTextColor);
          iy += 17;
        }
      }
    };
    break;
  }
  case Page::Chest:
    v.heading = tr("first_boot.chest.heading");
    v.body = {tr("first_boot.chest.body1"), tr("first_boot.chest.body2")};
    v.footnote = chestFootnote();
    break;
  case Page::Calibration:
    v.heading = tr("first_boot.calibration.heading");
    v.body = {tr("first_boot.calibration.body")};
    v.previewW = pickerSceneW;
    v.preview = [still](Canvas &c, int x, int y, int w, int h) {
      if (!still) {
        drawCalibration(c, x, y, w, std::min(h, 80));
        return;
      }
      // The still above (to judge a real picture), the symbols below.
      constexpr int kCalH = 40;
      drawStill(c, x, y, w, std::min(h - kCalH - 2, kStillH + 4), *still);
      drawCalibration(c, x, y + std::min(h - kCalH, kStillH + 6), w, kCalH);
    };
    break;
  case Page::Volume:
    v.heading = tr("first_boot.volume.heading");
    v.body = {tr("first_boot.volume.body")};
    break;
  case Page::Controller: {
    v.heading = tr("first_boot.controller.heading");
    if (controller_.present) {
      const char *fam = controller_.family == "playstation" ? "settings.value.icons_playstation"
                        : controller_.family == "nintendo"  ? "settings.value.icons_nintendo"
                        : controller_.family == "generic"   ? "settings.value.icons_generic"
                                                            : "settings.value.icons_xbox";
      v.body.push_back(tr("first_boot.controller.found",
                          {{"name", controller_.name}, {"family", tr(fam)}}));
    } else {
      v.body.push_back(tr("first_boot.controller.none"));
    }
    v.body.push_back(tr("first_boot.controller.press"));
    v.previewW = 1;
    v.previewBelow = true;
    std::vector<std::pair<uint16_t, std::string>> pad = icons.pad;
    const uint16_t held = held_;
    v.preview = [atlas, family, pad, held](Canvas &c, int x, int y, int w, int) {
      namespace in = ps1::input;
      auto cell = [&](uint16_t button, int cx, int cy) {
        std::string name;
        for (const auto &[b, n] : pad)
          if (b == button)
            name = n;
        if (name.empty())
          return;
        const bool lit = (held & button) != 0;
        const auto sz = atlas ? atlas->size(family, name) : std::array<int, 2>{0, 0};
        const int iw = sz[0] ? sz[0] : 16, ih = sz[1] ? sz[1] : 16;
        if (lit)
          c.blend(cx - 1, cy - 1, iw + 2, ih + 2, {236, 206, 128}, 210);
        const int drawn = atlas ? atlas->draw(c, cx, cy, family, name) : 0;
        if (!drawn)
          drawText(c, cx, cy + 3, "[" + name + "]", lit ? kHeadColor : kTextColor); // check_strings: ok (the icon's name)
        if (!lit)
          c.blend(cx, cy, iw, ih, {0, 0, 24}, 120);
      };
      const int left = x + w / 4, right = x + w * 3 / 4, mid = x + w / 2;
      cell(in::BTN_L2, x + 10, y);
      cell(in::BTN_L1, x + 30, y);
      cell(in::BTN_R1, x + w - 46, y);
      cell(in::BTN_R2, x + w - 26, y);
      const int top = y + 16;
      cell(in::BTN_UP, left - 8, top);
      cell(in::BTN_LEFT, left - 24, top + 16);
      cell(in::BTN_RIGHT, left + 8, top + 16);
      cell(in::BTN_DOWN, left - 8, top + 32);
      cell(in::BTN_TRIANGLE, right - 8, top);
      cell(in::BTN_SQUARE, right - 24, top + 16);
      cell(in::BTN_CIRCLE, right + 8, top + 16);
      cell(in::BTN_CROSS, right - 8, top + 32);
      cell(in::BTN_SELECT, mid - 20, top + 6);
      cell(in::BTN_START, mid + 4, top + 6);
      cell(in::BTN_L3, mid - 20, top + 28);
      cell(in::BTN_R3, mid + 4, top + 28);
    };
    break;
  }
  case Page::Done:
    v.heading = tr("first_boot.done.heading");
    v.body = {tr("first_boot.done.body")};
    break;
  }
  const bool picker = cursor_ >= 0 && cursor_ < static_cast<int>(v.rows.size()) &&
                      v.rows[cursor_].kind == Row::Kind::Picker;
  if (picker)
    v.prompts.push_back(change);
  if (page_ == Page::Controller) {
    std::string start;
    for (const auto &[b, n] : icons.pad)
      if (b == ps1::input::BTN_START)
        start = n;
    v.prompts.push_back(Prompt{{start}, tr("prompt.next")});
    return v;
  }
  v.prompts.push_back(page_ == Page::Done ? Prompt{{icons.confirm}, tr("prompt.start")}
                      : picker || (cursor_ >= 0 && v.rows[cursor_].kind == Row::Kind::Action)
                          ? next
                          : select);
  if (still && stills_->size() > 1)
    v.prompts.push_back(Prompt{{icons.stillL, icons.stillR}, still->name});
  if (page_ != Page::Display)
    v.prompts.push_back(back);
  return v;
}

// --- Previews -------------------------------------------------------------

void drawPreviewScene(Canvas &c, int x, int y, int w, int h) {
  if (w <= 4 || h <= 4)
    return;
  drawWindow(c, x, y, w, h);
  const int ix = x + 2, iy = y + 2, iw = w - 4, ih = h - 4;
  // Dusk sky.
  c.gradient(ix, iy, iw, ih * 2 / 3, {24, 20, 64}, {176, 92, 64});
  // The moon: a pale disc with a darker rim.
  const int mx = ix + iw * 3 / 4, my = iy + ih / 5, mr = 7;
  for (int dy = -mr; dy <= mr; ++dy)
    for (int dx = -mr; dx <= mr; ++dx) {
      const int d2 = dx * dx + dy * dy;
      if (d2 <= mr * mr)
        c.put(mx + dx, my + dy, d2 >= (mr - 1) * (mr - 1) ? Rgb{196, 188, 160} : Rgb{240, 234, 206});
    }
  // Ground, and a stone keep with brick courses and a lit window.
  const int ground = iy + ih * 2 / 3;
  c.fill(ix, ground, iw, ih - ih * 2 / 3, {26, 22, 20});
  const int kx = ix + 10, kw = 34, ky = iy + ih / 4;
  for (int yy = ky; yy < ground; ++yy)
    for (int xx = kx; xx < kx + kw; ++xx) {
      const int row = (yy - ky) / 4;
      const bool mortar = (yy - ky) % 4 == 3 || (xx - kx + (row % 2) * 4) % 8 == 7;
      c.put(xx, yy, mortar ? Rgb{40, 36, 40} : Rgb{86, 80, 84});
    }
  for (int t = 0; t < 4; ++t) // battlements
    c.fill(kx + t * 10, ky - 4, 5, 4, {86, 80, 84});
  c.fill(kx + 14, ky + 10, 5, 8, {250, 200, 90});
  // Colour bars along the bottom, and one-pixel checks for the filters.
  constexpr Rgb kBars[] = {{235, 235, 235}, {235, 235, 16}, {16, 235, 235}, {16, 235, 16},
                           {235, 16, 235},  {235, 16, 16},  {16, 16, 235},  {16, 16, 16}};
  const int barY = iy + ih - 9, barW = iw / 8;
  for (int i = 0; i < 8; ++i)
    c.fill(ix + i * barW, barY, i == 7 ? iw - 7 * barW : barW, 5, kBars[i]);
  for (int yy = barY + 5; yy < iy + ih; ++yy)
    for (int xx = ix; xx < ix + iw; ++xx)
      c.put(xx, yy, (xx + yy) % 2 ? Rgb{230, 230, 230} : Rgb{20, 20, 20});
}

void drawCalibration(Canvas &c, int x, int y, int w, int h) {
  if (w <= 4 || h <= 4)
    return;
  drawWindow(c, x, y, w, h);
  const int ix = x + 2, iy = y + 2, iw = w - 4, ih = h - 4;
  const int half = iw / 2;
  c.fill(ix, iy, half, ih, {0, 0, 0});
  c.fill(ix + half, iy, iw - half, ih, {255, 255, 255});
  // A sigil: a ring with a cross through it, 2% from the field's level, so
  // it shows only once the shadows (or highlights) are set right.
  auto sigil = [&](int cx, int cy, Rgb col) {
    const int r = std::min(half, ih) / 3;
    for (int dy = -r; dy <= r; ++dy)
      for (int dx = -r; dx <= r; ++dx) {
        const int d2 = dx * dx + dy * dy;
        const bool ring = d2 <= r * r && d2 >= (r - 3) * (r - 3);
        const bool bar = (std::abs(dx) <= 1 || std::abs(dy) <= 1) && d2 <= r * r;
        if (ring || bar)
          c.put(cx + dx, cy + dy, col);
      }
  };
  sigil(ix + half / 2, iy + ih / 2, {6, 6, 6});
  sigil(ix + half + (iw - half) / 2, iy + ih / 2, {249, 249, 249});
}

} // namespace ps1::ui
