// ps1Runtime -- the in-game filter / signal live preview panel; see
// runtime/ui/filter_preview.h.

#include "runtime/ui/filter_preview.h"

#include "runtime/ui/strings.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>
#include <iterator>

namespace ps1::ui {

namespace {

using gpu::ScreenFilter;
using gpu::VideoSignal;

// The same options, in the same order, as the Settings menu's rows.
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

template <typename T, size_t N> int indexOf(const T (&arr)[N], T v) {
  for (size_t i = 0; i < N; ++i)
    if (arr[i] == v)
      return static_cast<int>(i);
  return 0;
}

std::string tenths(float v) {
  const int t = static_cast<int>(std::lround(v * 10.0f));
  return fmt::format("{}.{}", t / 10, t % 10);
}

} // namespace

FilterPreview::FilterPreview(const PortSettings &initial, Field start)
    : values_(initial), original_(initial), cursor_(start) {
  if (cursor_ == Field::Curvature && values_.filter != ScreenFilter::Crt)
    cursor_ = Field::Filter;
}

std::vector<FilterPreview::Field> FilterPreview::fields() const {
  std::vector<Field> f;
  if (values_.filter == ScreenFilter::Crt)
    f.push_back(Field::Curvature);
  f.push_back(Field::Filter);
  f.push_back(Field::Signal);
  return f;
}

int FilterPreview::cursorIndex() const {
  const auto f = fields();
  const auto it = std::find(f.begin(), f.end(), cursor_);
  return it == f.end() ? 0 : static_cast<int>(it - f.begin());
}

void FilterPreview::change(Field f, int d) {
  switch (f) {
  case Field::Filter: {
    const int i = std::clamp(indexOf(kFilters, values_.filter) + d, 0,
                             static_cast<int>(std::size(kFilters)) - 1);
    values_.filter = kFilters[i];
    break;
  }
  case Field::Signal: {
    const int i = std::clamp(indexOf(kSignals, values_.signal) + d, 0,
                             static_cast<int>(std::size(kSignals)) - 1);
    values_.signal = kSignals[i];
    break;
  }
  case Field::Curvature: values_.crtCurvature = gpu::stepTenths(values_.crtCurvature, d); break;
  }
}

void FilterPreview::handle(Action a) {
  if (finished())
    return;
  const auto f = fields();
  switch (a) {
  case Action::Up:
  case Action::Down: {
    const int n = static_cast<int>(f.size());
    cursor_ = f[(cursorIndex() + (a == Action::Up ? n - 1 : 1)) % n];
    return;
  }
  case Action::Left:
  case Action::Right: change(cursor_, a == Action::Left ? -1 : +1); return;
  case Action::Confirm: outcome_ = Outcome::Kept; return;
  case Action::Back:
    values_ = original_; // the old choices come back
    outcome_ = Outcome::Cancelled;
    return;
  default: return;
  }
}

std::vector<Row> FilterPreview::rows() const {
  std::vector<Row> out;
  for (const Field f : fields()) {
    Row r;
    r.kind = Row::Kind::Picker;
    switch (f) {
    case Field::Curvature:
      r.label = tr("preview.curvature");
      r.value = tenths(values_.crtCurvature);
      r.canLeft = values_.crtCurvature > 0.05f;
      r.canRight = values_.crtCurvature < 0.95f;
      break;
    case Field::Filter: {
      const int i = indexOf(kFilters, values_.filter);
      r.label = tr("preview.filter");
      r.value = tr(kFilterIds[i]);
      r.canLeft = i > 0;
      r.canRight = i < static_cast<int>(std::size(kFilters)) - 1;
      break;
    }
    case Field::Signal: {
      const int i = indexOf(kSignals, values_.signal);
      r.label = tr("preview.signal");
      r.value = tr(kSignalIds[i]);
      r.canLeft = i > 0;
      r.canRight = i < static_cast<int>(std::size(kSignals)) - 1;
      break;
    }
    }
    out.push_back(std::move(r));
  }
  return out;
}

std::vector<Prompt> FilterPreview::prompts(const FirstBootIcons &icons) const {
  return {{{icons.left, icons.right}, tr("prompt.change")},
          {{icons.confirm}, tr("prompt.keep")},
          {{icons.back}, tr("prompt.cancel")}};
}

void FilterPreview::draw(Canvas &c, const FirstBootIcons &icons, const IconAtlas &atlas,
                         const std::string &family) const {
  drawRowsPanel(c, rows(), cursorIndex());
  drawPromptBar(c, atlas, family, prompts(icons));
}

} // namespace ps1::ui
