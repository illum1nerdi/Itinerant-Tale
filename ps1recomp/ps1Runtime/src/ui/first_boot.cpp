// ps1Runtime -- the First Boot menu; see runtime/ui/first_boot.h.

#include "runtime/ui/first_boot.h"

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
constexpr const char *kFilterNames[] = {"Sharp pixels", "Smooth", "Scanlines", "CRT TV",
                                        "Handheld LCD"};
constexpr VideoSignal kSignals[] = {VideoSignal::Rgb, VideoSignal::Component, VideoSignal::SVideo,
                                    VideoSignal::Composite, VideoSignal::Rf};
constexpr const char *kSignalNames[] = {"RGB", "Component", "S-Video", "Composite", "RF"};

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

FirstBootMenu::FirstBootMenu(FirstBootChoices initial) : chosen_(initial), live_(initial) {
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
    cursor_ = chosen_.windowMode == gpu::WindowMode::Fullscreen ? 0 : 1;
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
  auto choice = [&](const char *label, bool marked) {
    Row row;
    row.kind = Row::Kind::Choice;
    row.label = label;
    row.marked = marked;
    r.push_back(row);
  };
  auto picker = [&](const char *label, std::string value, bool canL, bool canR) {
    Row row;
    row.kind = Row::Kind::Picker;
    row.label = label;
    row.value = std::move(value);
    row.canLeft = canL;
    row.canRight = canR;
    r.push_back(row);
  };
  auto action = [&](const char *label) {
    Row row;
    row.kind = Row::Kind::Action;
    row.label = label;
    r.push_back(row);
  };
  switch (page_) {
  case Page::Display:
    choice("Full screen", chosen_.windowMode == gpu::WindowMode::Fullscreen);
    choice("Window", chosen_.windowMode == gpu::WindowMode::Windowed);
    break;
  case Page::Scaling:
    choice("Integer", chosen_.scaling == gpu::Scaling::Integer);
    choice("Fill screen", chosen_.scaling == gpu::Scaling::Fit);
    break;
  case Page::Filter:
    for (int i = 0; i < 5; ++i)
      choice(kFilterNames[i], chosen_.filter == kFilters[i]);
    break;
  case Page::Signal:
    for (int i = 0; i < 5; ++i)
      choice(kSignalNames[i], chosen_.signal == kSignals[i]);
    break;
  case Page::Curvature:
    picker("Curvature", tenths(chosen_.crtCurvature, false), chosen_.crtCurvature > 0.05f,
           chosen_.crtCurvature < 0.95f);
    action("Continue");
    break;
  case Page::Buttons:
    choice("Modern", chosen_.confirmModern);
    choice("Original", !chosen_.confirmModern);
    break;
  case Page::Chest:
    choice("Classic", !chosen_.chestModern);
    choice("Modern *", chosen_.chestModern);
    break;
  case Page::Calibration:
    picker("Brightness", tenths(chosen_.brightness, true),
           chosen_.brightness > gpu::kBrightnessMin + 0.05f,
           chosen_.brightness < gpu::kBrightnessMax - 0.05f);
    picker("Gamma", tenths(chosen_.gamma, false), chosen_.gamma > gpu::kGammaMin + 0.05f,
           chosen_.gamma < gpu::kGammaMax - 0.05f);
    action("Continue");
    break;
  case Page::Volume:
    picker("Volume", fmt::format("{}%", chosen_.volumePercent), chosen_.volumePercent > 0,
           chosen_.volumePercent < 100);
    action("Continue");
    break;
  case Page::Done: action("Start the game"); break;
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
  v.title = "FIRST BOOT";
  v.pageInfo = fmt::format("{}/{}", pageNumber(), pageCount());
  v.rows = rows();
  v.cursor = cursor_;
  const Prompt back{{icons.back}, "Back"};
  const Prompt select{{icons.confirm}, "Select"};
  const Prompt next{{icons.confirm}, "Next"};
  const Prompt change{{icons.left, icons.right}, "Change"};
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
    v.heading = "Display";
    v.body = {"Welcome. A few choices before the game starts; each one applies at once, and "
              "all of them can be changed later in Settings.",
              "Play in full screen or in a window? (In the game, F11 or Alt+Enter switches.)"};
    break;
  case Page::Scaling:
    v.heading = "Scaling";
    v.body = {"Integer: the sharpest picture, a whole multiple of the PS1's pixels, with a "
              "black border.",
              "Fill screen: the 4:3 picture as large as the screen allows. Neither one ever "
              "stretches it."};
    v.previewW = sceneW;
    v.preview = scenePreview;
    break;
  case Page::Filter:
    v.heading = "Screen filter";
    v.body = {"How should the picture look? Move over each one to see it on this screen, then "
              "pick one."};
    v.previewW = sceneW;
    v.preview = scenePreview;
    break;
  case Page::Signal:
    v.heading = "Video signal";
    v.body = {"The cable between the console and the TV. RGB is the cleanest; Composite and RF "
              "add the colour bleed of an old TV."};
    v.previewW = sceneW;
    v.preview = scenePreview;
    break;
  case Page::Curvature:
    v.heading = "Screen filter: CRT curvature";
    v.body = {"How curved the TV's glass is, from flat (0.0) to strongly rounded (1.0)."};
    v.previewW = pickerSceneW;
    v.preview = scenePreview;
    break;
  case Page::Buttons: {
    v.heading = "Confirm and cancel";
    v.body = {"Which button confirms in menus? Modern: the bottom button. Original: the right "
              "button, as on the PS1. Only menus change; field controls stay as they are."};
    v.previewW = 132;
    const std::string cross = icons.cross, circle = icons.circle;
    const bool modern = chosen_.confirmModern;
    v.preview = [atlas, family, cross, circle, modern](Canvas &c, int x, int y, int w, int) {
      // The two layouts side by side, each with its buttons' real icons.
      const int colW = (w - 4) / 2;
      for (int i = 0; i < 2; ++i) {
        const bool isModern = i == 0;
        const int cx = x + i * (colW + 4);
        drawWindow(c, cx, y, colW, 50);
        if (isModern == modern)
          c.blend(cx + 2, y + 2, colW - 4, 46, {72, 96, 168}, 90);
        drawText(c, cx + 6, y + 4, isModern ? "Modern" : "Original", kHeadColor);
        const std::string &ok = isModern ? cross : circle;
        const std::string &no = isModern ? circle : cross;
        int iy = y + 15;
        for (int k = 0; k < 2; ++k) {
          const std::string &name = k == 0 ? ok : no;
          int iw = atlas ? atlas->draw(c, cx + 6, iy, family, name) : 0;
          if (!iw)
            iw = drawText(c, cx + 6, iy + 4, "[" + name + "]", kTextColor);
          drawText(c, cx + 8 + iw, iy + 4, k == 0 ? "OK" : "Back", kTextColor);
          iy += 17;
        }
      }
    };
    break;
  }
  case Page::Chest:
    v.heading = "Storage chest";
    v.body = {"Classic: the PS1's limits (32 weapons, 64 blades, 192 gems, 256 items, ...).",
              "Modern: twice the room. The second half is kept in its own file beside the "
              "memory card."};
    v.footnote = kChestFootnote;
    break;
  case Page::Calibration:
    v.heading = "Brightness";
    v.body = {"Adjust until each symbol is barely visible: the dark one on black, the light one "
              "on white."};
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
    v.heading = "Volume";
    v.body = {"How loud the game plays. A tone plays as the level changes."};
    break;
  case Page::Done:
    v.heading = "Ready";
    v.body = {"All set. Everything chosen here is saved and can be changed later from "
              "Settings on the title screen."};
    break;
  }
  const bool picker = cursor_ >= 0 && cursor_ < static_cast<int>(v.rows.size()) &&
                      v.rows[cursor_].kind == Row::Kind::Picker;
  if (picker)
    v.prompts.push_back(change);
  v.prompts.push_back(page_ == Page::Done ? Prompt{{icons.confirm}, "Start"}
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
