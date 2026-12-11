// ps1Runtime -- the First Boot menu; see runtime/ui/first_boot.h.

#include "runtime/ui/first_boot.h"

#include "runtime/gpu/widescreen.h"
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


// The Aspect row's value: the very string Settings > Video shows for it.
std::string aspectLabel(int a) {
  return tr("settings.value.aspect",
            {{"value", std::string(gpu::aspectName(static_cast<gpu::AspectRatio>(a)))},
             {"note", std::string()}});
}

} // namespace

std::string FirstBootMenu::chestFootnote() { return tr("first_boot.chest.footnote"); }

FirstBootMenu::FirstBootMenu(FirstBootChoices initial) : chosen_(initial), live_(initial) {
  chosen_.aspect = std::clamp(chosen_.aspect, 0, 3);
  live_ = chosen_;
  enterPage(Page::Language);
}

std::pair<std::string, int> FirstBootMenu::welcomeAt(uint32_t t) {
  const std::vector<std::string> codes = strings::languages();
  const uint32_t n = static_cast<uint32_t>(codes.size());
  const uint32_t slot = (t / kWelcomeTicks) % n, in = t % kWelcomeTicks;
  const uint32_t edge = std::min(in, kWelcomeTicks - 1 - in); // ticks from the nearer end
  const int alpha = edge >= kWelcomeFade ? 256 : static_cast<int>(edge * 256 / kWelcomeFade);
  return {codes[slot], alpha};
}

bool FirstBootMenu::takeSaveRequest() {
  const bool s = save_;
  save_ = false;
  return s;
}

void FirstBootMenu::setStills(const std::vector<Still> *stills) {
  stills_ = stills && !stills->empty() ? stills : nullptr;
  still_ = 0;
}

bool FirstBootMenu::showsStill() const {
  if (!stills_)
    return false;
  return page_ == Page::Filter || page_ == Page::Calibration;
}

int FirstBootMenu::pageNumber() const { return static_cast<int>(page_) + 1; }

int FirstBootMenu::pageCount() const { return static_cast<int>(Page::Calibration) + 1; }

namespace {
// The language page's rows, in strings::languages() order.
int languageIndex(const std::string &code) {
  const auto codes = strings::languages();
  for (int i = 0; i < static_cast<int>(codes.size()); ++i)
    if (codes[i] == code)
      return i;
  return 0;
}
} // namespace

// The cursor starts on the setting in use; on the filter page it starts on
// nothing until one has been chosen (no default is offered).
void FirstBootMenu::enterPage(Page p) {
  page_ = p;
  live_ = chosen_;
  switch (p) {
  case Page::Language: cursor_ = languageIndex(chosen_.language); break;
  case Page::Scaling: cursor_ = 0; break;
  case Page::Filter:
    cursor_ = 0;
    if (!live_.filter) // the picker starts on the default (Sharp pixels), shown at once
      live_.filter = kFilters[0];
    break;
  case Page::Chest: cursor_ = chosen_.chestModern ? 1 : 0; break;
  case Page::Calibration: cursor_ = 0; break;
  }
}

// The option under the cursor, shown live (Choice rows whose setting can be
// seen on this screen).
void FirstBootMenu::preview() {
  live_ = chosen_;
  if (page_ == Page::Filter && !live_.filter)
    live_.filter = kFilters[0];
  if (cursor_ < 0)
    return;
  switch (page_) {
  case Page::Language: { // the text switches as the cursor moves
    const auto codes = strings::languages();
    if (cursor_ < static_cast<int>(codes.size()))
      live_.language = codes[cursor_];
    break;
  }
  default: break;
  }
}

void FirstBootMenu::choose(int row) {
  switch (page_) {
  case Page::Language: {
    const auto codes = strings::languages();
    if (row >= 0 && row < static_cast<int>(codes.size()))
      chosen_.language = codes[row];
    break;
  }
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
    row.pinned = true; // Continue / Start the game: the panel's bottom, set apart
    r.push_back(row);
  };
  switch (page_) {
  case Page::Language:
    for (const std::string &code : strings::languages()) {
      Row row;
      row.kind = Row::Kind::Choice;
      row.label = strings::languageName(code); // each in its own language
      row.marked = code == chosen_.language;
      r.push_back(row);
    }
    break;
  case Page::Scaling:
    picker("settings.label.scaling",
           tr(chosen_.scaling == gpu::Scaling::Integer ? "video.scaling.integer" : "video.scaling.fill"),
           chosen_.scaling != gpu::Scaling::Integer, chosen_.scaling == gpu::Scaling::Integer);
    picker("settings.label.aspect", aspectLabel(chosen_.aspect), chosen_.aspect > 0,
           chosen_.aspect < 3);
    action("common.continue");
    break;
  case Page::Filter: {
    const int fi = filterIndex(chosen_.filter.value_or(kFilters[0]));
    picker("preview.filter", tr(kFilterIds[fi]), fi > 0, fi < 4);
    picker("preview.signal", tr(kSignalIds[signalIndex(chosen_.signal)]),
           signalIndex(chosen_.signal) > 0, signalIndex(chosen_.signal) < 4);
    if (chosen_.filter == ScreenFilter::Crt)
      picker("first_boot.curvature.label", tenths(chosen_.crtCurvature, false),
             chosen_.crtCurvature > 0.05f, chosen_.crtCurvature < 0.95f);
    if (chosen_.filter == ScreenFilter::Crt)
      picker("settings.label.glow", fmt::format("{:.2f}", chosen_.crtGlow), chosen_.crtGlow > 0.025f,
             chosen_.crtGlow < 0.975f);
    action("common.continue");
    break;
  }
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
    action("first_boot.done.start_game");
    break;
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
    if (page_ == Page::Scaling && cursor_ == 0) {
      chosen_.scaling = d < 0 ? gpu::Scaling::Integer : gpu::Scaling::Fit;
    } else if (page_ == Page::Scaling) {
      chosen_.aspect = std::clamp(chosen_.aspect + d, 0, 3);
    } else if (page_ == Page::Filter && cursor_ == 0) {
      const int fi = filterIndex(chosen_.filter.value_or(kFilters[0]));
      chosen_.filter = kFilters[std::clamp(fi + d, 0, 4)];
    } else if (page_ == Page::Filter && cursor_ == 1) {
      chosen_.signal = kSignals[std::clamp(signalIndex(chosen_.signal) + d, 0, 4)];
    } else if (page_ == Page::Filter && cursor_ == 2) {
      chosen_.crtCurvature = gpu::stepTenths(chosen_.crtCurvature, d);
    } else if (page_ == Page::Filter) {
      chosen_.crtGlow = gpu::stepGlow(chosen_.crtGlow, d);
    } else if (page_ == Page::Calibration && cursor_ == 0) {
      chosen_.brightness =
          gpu::stepTenthsIn(chosen_.brightness, d, gpu::kBrightnessMin, gpu::kBrightnessMax);
    } else if (page_ == Page::Calibration && cursor_ == 1) {
      chosen_.gamma = gpu::stepTenthsIn(chosen_.gamma, d, gpu::kGammaMin, gpu::kGammaMax);
    }
    save_ = true;
    preview();
    return;
  }
  case Action::Confirm: {
    if (cursor_ < 0 || cursor_ >= static_cast<int>(rs.size()) || !rs[cursor_].enabled)
      return; // nothing under the cursor (the filter page before one is picked)
    const Row::Kind kind = rs[cursor_].kind;
    if (kind == Row::Kind::Choice) {
      choose(cursor_);
      if (page_ == Page::Language) { // the list and nothing else: on to the next page
        enterPage(Page::Scaling);
      } else if (page_ == Page::Chest) { // two choices and nothing else: on to the next page
        enterPage(Page::Calibration);
      } else { // its picker and Continue follow on the same page
        live_ = chosen_;
        preview();
      }
      return;
    }
    if (kind == Row::Kind::Picker)
      return; // Left/Right change a value
    if (page_ == Page::Filter && !chosen_.filter) { // Continue on the shown default
      chosen_.filter = kFilters[0];
      save_ = true;
    }
    if (page_ == Page::Calibration) { // "Start the game"
      finished_ = true;
      live_ = chosen_;
      return;
    }
    enterPage(static_cast<Page>(static_cast<int>(page_) + 1));
    return;
  }
  case Action::Back:
    if (page_ != Page::Language)
      enterPage(static_cast<Page>(static_cast<int>(page_) - 1));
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
  // Pages with value rows ("Brightness < +0.0 >") keep more room for them.
  const int pickerSceneW = still ? 124 : 104;
  auto scenePreview = [still](Canvas &c, int x, int y, int w, int h) {
    if (still)
      drawStill(c, x, y, w, std::min(h, kStillH + 4), *still);
    else
      drawPreviewScene(c, x, y, w, std::min(h, 84));
  };
  switch (page_) {
  case Page::Language: {
    v.heading = tr("first_boot.language.heading");
    // Beside the list: the welcome phrase, fading from language to language.
    v.previewW = 172;
    const auto [code, alpha] = welcomeAt(clock_);
    const std::string text = strings::textIn(code, "first_boot.language.welcome");
    v.preview = [text, a = alpha](Canvas &c, int x, int y, int w, int h) {
      h = std::min(h, 84);
      drawWindow(c, x, y, w, h);
      const std::vector<std::string> lines = wrapText(text, w - 16);
      // Drawn on a copy, then mixed in at the phrase's opacity (its drop
      // shadow fades with it).
      Canvas t = c;
      int ty = y + (h - static_cast<int>(lines.size()) * kLineH) / 2;
      for (const auto &line : lines) {
        drawText(t, x + (w - textWidth(line)) / 2, ty, line, kHeadColor);
        ty += kLineH;
      }
      for (int yy = y + 2; yy < y + h - 2; ++yy)
        for (int xx = x + 2; xx < x + w - 2; ++xx) {
          const Rgb b = c.at(xx, yy), f = t.at(xx, yy);
          auto mix = [a](uint8_t p, uint8_t q) {
            return static_cast<uint8_t>((p * (256 - a) + q * a) >> 8);
          };
          c.put(xx, yy, {mix(b.r, f.r), mix(b.g, f.g), mix(b.b, f.b)});
        }
    };
    break;
  }
  case Page::Scaling: {
    v.heading = tr("first_boot.scaling.heading");
    v.body = {tr("first_boot.welcome.text"), tr("first_boot.scaling.body1"),
              tr("first_boot.scaling.body2")};
    // Mid-game the aspect changes at the next start: Settings' note, as a
    // footnote (the row's value has no room for it beside the preview).
    if (activeAspect_ >= 0 && chosen_.aspect != activeAspect_)
      v.footnote = tr("settings.label.aspect") + tr("settings.value.on_restart");
    v.previewW = 104;
    const int wideW = gpu::aspectWideWidth(static_cast<gpu::AspectRatio>(live_.aspect));
    v.preview = [wideW](Canvas &c, int x, int y, int w, int h) {
      drawAspectPreview(c, x, y, w, std::min(h, 84), wideW);
    };
    break;
  }
  case Page::Filter:
    v.heading = tr("first_boot.filter.heading");
    v.body = {tr("first_boot.filter.body")};
    v.previewW = pickerSceneW; // the rows (label, value, arrows) need the room
    v.preview = scenePreview;
    break;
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
  }
  const bool picker = cursor_ >= 0 && cursor_ < static_cast<int>(v.rows.size()) &&
                      v.rows[cursor_].kind == Row::Kind::Picker;
  if (picker)
    v.prompts.push_back(change);
  v.prompts.push_back(page_ == Page::Calibration && cursor_ == 2 ? Prompt{{icons.confirm}, tr("prompt.start")}
                      : picker || (cursor_ >= 0 && v.rows[cursor_].kind == Row::Kind::Action)
                          ? next
                          : select);
  if (still && stills_->size() > 1)
    v.prompts.push_back(Prompt{{icons.stillL, icons.stillR}, still->name});
  if (page_ != Page::Language)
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

void drawAspectPreview(Canvas &c, int x, int y, int w, int h, int wideW) {
  // The frame has the shape of the choice, as large as the box allows.
  wideW = std::max(wideW, 320);
  int fw = w, fh = w * 240 / wideW;
  if (fh > h) {
    fh = h;
    fw = h * wideW / 240;
  }
  if (fw <= 8 || fh <= 8)
    return;
  const int fx = x + (w - fw) / 2, fy = y + (h - fh) / 2;
  drawPreviewScene(c, fx, fy, fw, fh);
  // The 4:3 middle is what the game always shows; the edges are the extra
  // view a wide choice adds (tinted, the 4:3 boundary in gold).
  const int midW = fh * 4 / 3;
  if (fw > midW + 2) {
    const int edge = (fw - midW) / 2;
    c.blend(fx + 2, fy + 2, edge - 2, fh - 4, {72, 96, 168}, 90);
    c.blend(fx + fw - edge, fy + 2, edge - 2, fh - 4, {72, 96, 168}, 90);
    c.fill(fx + edge, fy + 2, 1, fh - 4, {236, 206, 128});
    c.fill(fx + fw - edge - 1, fy + 2, 1, fh - 4, {236, 206, 128});
  }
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
