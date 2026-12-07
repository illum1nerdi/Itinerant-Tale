// ps1Runtime -- the Settings menu; see runtime/ui/settings_menu.h.

#include "runtime/ui/settings_menu.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>

namespace ps1::ui {

namespace {

using gpu::ScreenFilter;
using gpu::VideoSignal;
using Item = SettingsMenu::Item;
using Category = SettingsMenu::Category;

constexpr ScreenFilter kFilters[] = {ScreenFilter::None, ScreenFilter::Bilinear,
                                     ScreenFilter::Scanlines, ScreenFilter::Crt,
                                     ScreenFilter::Lcd};
constexpr const char *kFilterNames[] = {"Sharp pixels", "Smooth", "Scanlines", "CRT TV",
                                        "Handheld LCD"};
constexpr VideoSignal kSignals[] = {VideoSignal::Rgb, VideoSignal::Component, VideoSignal::SVideo,
                                    VideoSignal::Composite, VideoSignal::Rf};
constexpr const char *kSignalNames[] = {"RGB", "Component", "S-Video", "Composite", "RF"};
constexpr gpu::DitherStyle kDithers[] = {gpu::DitherStyle::Original, gpu::DitherStyle::HighRes,
                                         gpu::DitherStyle::TrueGradient};
constexpr const char *kDitherNames[] = {"Original", "High-res dither", "True gradient"};
constexpr int kInternalRes[] = {1, 2, 3, 4};

template <typename T, size_t N> int indexOf(const T (&arr)[N], T v) {
  for (size_t i = 0; i < N; ++i)
    if (arr[i] == v)
      return static_cast<int>(i);
  return 0;
}

std::string tenths(float v, bool sign) {
  const int t = static_cast<int>(std::lround(v * 10.0f));
  const int a = std::abs(t);
  return fmt::format("{}{}.{}", sign ? (t < 0 ? "-" : "+") : (t < 0 ? "-" : ""), a / 10, a % 10);
}

// Steps a list index without wrapping (the arrows dim at the ends).
template <typename T, size_t N> T step(const T (&arr)[N], T v, int dir) {
  const int i = std::clamp(indexOf(arr, v) + dir, 0, static_cast<int>(N) - 1);
  return arr[i];
}

} // namespace

SettingsMenu::SettingsMenu(PortSettings initial, SettingsContext ctx)
    : values_(initial), ctx_(ctx) {}

const char *SettingsMenu::categoryName(Category c) {
  switch (c) {
  case Category::Video: return "Video";
  case Category::Audio: return "Audio";
  case Category::Gameplay: return "Gameplay";
  case Category::System: return "System";
  default: return "";
  }
}

std::vector<Item> SettingsMenu::items() const {
  switch (category_) {
  case Category::Video:
    return {Item::DisplayMode, Item::Scaling,    Item::Filter, Item::Scanlines,
            Item::Signal,      Item::Curvature,  Item::Brightness, Item::Gamma,
            Item::Dither,      Item::InternalRes};
  case Category::Audio: return {Item::Volume, Item::FastForwardAudio};
  case Category::Gameplay:
    return {Item::Confirm,    Item::Chest,   Item::ChestLimits, Item::SaveList,
            Item::ListPaging, Item::ForestMap, Item::HoldMap, Item::HoldMapMs,
            Item::FastForwardSpeed};
  default: return {Item::RunFirstBoot, Item::BackToTitle};
  }
}

bool SettingsMenu::takeFirstBootRequest() {
  const bool r = firstBoot_;
  firstBoot_ = false;
  return r;
}

bool SettingsMenu::takeToneRequest() {
  const bool t = tone_;
  tone_ = false;
  return t;
}

Row SettingsMenu::row(Item it) const {
  const PortSettings &v = values_;
  Row r;
  r.kind = Row::Kind::Picker;
  auto onOff = [&](const char *label, bool on, const char *yes = "On", const char *no = "Off") {
    r.label = label;
    r.value = on ? yes : no;
    // Two values, `yes` on the left: the arrow toward the other one is lit.
    r.canLeft = !on;
    r.canRight = on;
  };
  auto list = [&](const char *label, int idx, int n, std::string value) {
    r.label = label;
    r.value = std::move(value);
    r.canLeft = idx > 0;
    r.canRight = idx < n - 1;
  };
  auto number = [&](const char *label, std::string value, bool canL, bool canR) {
    r.label = label;
    r.value = std::move(value);
    r.canLeft = canL;
    r.canRight = canR;
  };
  switch (it) {
  case Item::DisplayMode:
    onOff("Display", v.windowMode == gpu::WindowMode::Fullscreen, "Full screen", "Window");
    break;
  case Item::Scaling:
    onOff("Scaling", v.scaling == gpu::Scaling::Integer, "Integer", "Fill screen");
    break;
  case Item::Filter: {
    const int i = indexOf(kFilters, v.filter);
    list("Screen filter", i, 5, kFilterNames[i]);
    break;
  }
  case Item::Scanlines:
    number("Scanline strength", tenths(v.scanlineStrength, false), v.scanlineStrength > 0.05f,
           v.scanlineStrength < 0.95f);
    r.enabled = v.filter == ScreenFilter::Scanlines;
    break;
  case Item::Signal: {
    const int i = indexOf(kSignals, v.signal);
    list("Video signal", i, 5, kSignalNames[i]);
    break;
  }
  case Item::Curvature:
    number("CRT curvature", tenths(v.crtCurvature, false), v.crtCurvature > 0.05f,
           v.crtCurvature < 0.95f);
    r.enabled = v.filter == ScreenFilter::Crt;
    break;
  case Item::Brightness:
    number("Brightness", tenths(v.brightness, true), v.brightness > gpu::kBrightnessMin + 0.05f,
           v.brightness < gpu::kBrightnessMax - 0.05f);
    break;
  case Item::Gamma:
    number("Gamma", tenths(v.gamma, false), v.gamma > gpu::kGammaMin + 0.05f,
           v.gamma < gpu::kGammaMax - 0.05f);
    break;
  case Item::Dither: {
    const int i = indexOf(kDithers, v.dithering);
    list("Dithering", i, 3, kDitherNames[i]);
    break;
  }
  case Item::InternalRes: {
    const int i = indexOf(kInternalRes, v.internalRes);
    list("Internal resolution", i, 4,
         fmt::format("{}x{}", v.internalRes,
                     v.internalRes != ctx_.activeInternalRes ? " (on restart)" : ""));
    break;
  }
  case Item::Volume:
    number("Volume", fmt::format("{}%", v.volumePercent), v.volumePercent > 0,
           v.volumePercent < 100);
    break;
  case Item::FastForwardAudio:
    onOff("Sound in fast forward", !v.fastForwardMute, "Play", "Mute");
    break;
  case Item::Confirm:
    onOff("Confirm / cancel", v.confirmModern, "Modern", "Original");
    break;
  case Item::Chest: onOff("Storage chest", v.chestInstant, "Instant", "Classic"); break;
  case Item::ChestLimits:
    onOff("Chest limits", !v.chestModern,
          ctx_.chestHalf2Saved ? "Classic (half 2 hidden)" : "Classic", "Modern *");
    break;
  case Item::SaveList: onOff("Save list", v.saveList, "List of 50", "Classic"); break;
  case Item::ListPaging: onOff("List paging (L2/R2)", v.listPaging); break;
  case Item::ForestMap: onOff("Snowfly Forest map", v.forestMap, "Modern", "Classic"); break;
  case Item::HoldMap: onOff("Hold menu for map", v.holdMenuForMap); break;
  case Item::HoldMapMs:
    number("Hold time", fmt::format("{} ms", v.holdMenuForMapMs), v.holdMenuForMapMs > 100,
           v.holdMenuForMapMs < 3000);
    r.enabled = v.holdMenuForMap;
    break;
  case Item::FastForwardSpeed: {
    const int i = indexOf(kFastForwardSpeeds, v.fastForwardSpeed);
    list("Fast forward speed", i, static_cast<int>(std::size(kFastForwardSpeeds)),
         fmt::format("{}x", v.fastForwardSpeed));
    break;
  }
  case Item::RunFirstBoot:
    r.kind = Row::Kind::Action;
    r.label = "Run First Boot again";
    break;
  case Item::BackToTitle:
    r.kind = Row::Kind::Action;
    r.label = "Back to the title";
    break;
  }
  return r;
}

void SettingsMenu::change(Item it, int d) {
  PortSettings &v = values_;
  const bool right = d > 0;
  switch (it) {
  case Item::DisplayMode:
    v.windowMode = right ? gpu::WindowMode::Windowed : gpu::WindowMode::Fullscreen;
    break;
  case Item::Scaling: v.scaling = right ? gpu::Scaling::Fit : gpu::Scaling::Integer; break;
  case Item::Filter: v.filter = step(kFilters, v.filter, d); break;
  case Item::Scanlines: v.scanlineStrength = gpu::stepTenths(v.scanlineStrength, d); break;
  case Item::Signal: v.signal = step(kSignals, v.signal, d); break;
  case Item::Curvature: v.crtCurvature = gpu::stepTenths(v.crtCurvature, d); break;
  case Item::Brightness:
    v.brightness = gpu::stepTenthsIn(v.brightness, d, gpu::kBrightnessMin, gpu::kBrightnessMax);
    break;
  case Item::Gamma: v.gamma = gpu::stepTenthsIn(v.gamma, d, gpu::kGammaMin, gpu::kGammaMax); break;
  case Item::Dither: v.dithering = step(kDithers, v.dithering, d); break;
  case Item::InternalRes: v.internalRes = step(kInternalRes, v.internalRes, d); break;
  case Item::Volume: {
    const int before = v.volumePercent;
    v.volumePercent = std::clamp(v.volumePercent + 10 * d, 0, 100);
    tone_ = tone_ || v.volumePercent != before;
    break;
  }
  case Item::FastForwardAudio: v.fastForwardMute = right; break;
  case Item::Confirm: v.confirmModern = !right; break;
  case Item::Chest: v.chestInstant = !right; break;
  case Item::ChestLimits: v.chestModern = right; break;
  case Item::SaveList: v.saveList = !right; break;
  case Item::ListPaging: v.listPaging = !right; break;
  case Item::ForestMap: v.forestMap = !right; break;
  case Item::HoldMap: v.holdMenuForMap = !right; break;
  case Item::HoldMapMs:
    v.holdMenuForMapMs = std::clamp(v.holdMenuForMapMs + 100 * d, 100, 3000);
    break;
  case Item::FastForwardSpeed: v.fastForwardSpeed = step(kFastForwardSpeeds, v.fastForwardSpeed, d); break;
  default: break;
  }
}

void SettingsMenu::handle(Action a) {
  if (finished_)
    return;
  const std::vector<Item> its = items();
  std::vector<Row> rows;
  for (Item it : its)
    rows.push_back(row(it));
  switch (a) {
  case Action::Up:
  case Action::Down:
    cursor_ = moveCursor(rows, cursor_, a == Action::Up ? -1 : +1);
    return;
  case Action::PrevPage:
  case Action::NextPage: {
    const int n = static_cast<int>(Category::Count);
    const int c = (static_cast<int>(category_) + (a == Action::NextPage ? 1 : n - 1)) % n;
    category_ = static_cast<Category>(c);
    cursor_ = 0;
    return;
  }
  case Action::Left:
  case Action::Right:
    if (cursor_ >= 0 && cursor_ < static_cast<int>(rows.size()) &&
        rows[cursor_].kind == Row::Kind::Picker && rows[cursor_].enabled)
      change(its[cursor_], a == Action::Left ? -1 : +1);
    return;
  case Action::Confirm:
    if (cursor_ < 0 || cursor_ >= static_cast<int>(its.size()))
      return;
    if (its[cursor_] == Item::RunFirstBoot)
      firstBoot_ = true;
    else if (its[cursor_] == Item::BackToTitle)
      finished_ = true;
    return;
  case Action::Back: finished_ = true; return;
  default: return;
  }
}

std::string SettingsMenu::help(Item it) const {
  switch (it) {
  case Item::DisplayMode: return "Full screen or a window. F11 or Alt+Enter also switches.";
  case Item::Scaling:
    return "Integer: the sharpest, a whole multiple of the PS1's pixels. Fill screen: the 4:3 "
           "picture as large as it fits. Never stretched.";
  case Item::Filter: return "How the picture looks once it is scaled.";
  case Item::Scanlines: return "How dark the lines between the picture's lines are (Scanlines filter).";
  case Item::Signal:
    return "The cable to the TV. RGB is the cleanest; Composite and RF add an old TV's colour "
           "bleed.";
  case Item::Curvature: return "How curved the TV's glass is (CRT TV filter).";
  case Item::Brightness: return "Applied last, to movies too. 0 leaves the picture as it is.";
  case Item::Gamma: return "Above 1 lifts the midtones, below darkens them.";
  case Item::Dither:
    return "Original: the PS1's 4x4 dither at its own pixel size. High-res dither: the same "
           "pattern at the internal resolution. True gradient: no dither, smooth 8-bit shading "
           "(shown at 1x for now).";
  case Item::InternalRes:
    return "Draws 3D at up to 4x the PS1's resolution: sharper edges, same picture size. Takes "
           "effect on the next start.";
  case Item::Volume: return "How loud the game plays. A tone plays as it changes.";
  case Item::FastForwardAudio: return "Sound while the fast-forward button is held.";
  case Item::Confirm:
    return "Modern: the bottom button confirms. Original: the right button, as on the PS1. Only "
           "menus change.";
  case Item::Chest:
    return "Instant: chests open at once and save on closing. Classic: the original card "
           "screens.";
  case Item::ChestLimits:
    if (!values_.chestModern && ctx_.chestHalf2Saved)
      return kChestHalf2Note;
    return FirstBootMenu::kChestFootnote;
  case Item::SaveList:
    return "List of 50: one list of save slots over ten card files. Classic: the two-card "
           "picker.";
  case Item::ListPaging: return "L2/R2 page up and down through the menus' item lists.";
  case Item::ForestMap:
    return "Modern: forest exits on the map and minimap show a letter once taken (the same letter "
           "at the other end), ? until then. Classic: no labels.";
  case Item::HoldMap: return "Holding the menu button in the field opens the map; a tap is still the menu.";
  case Item::HoldMapMs: return "How long the menu button must be held to open the map.";
  case Item::FastForwardSpeed: return "How fast the game runs while fast forward is held.";
  case Item::RunFirstBoot: return "Shows the First Boot setup pages again, from the first one.";
  case Item::BackToTitle: return "Closes Settings. Every change is already saved.";
  }
  return "";
}

View SettingsMenu::view(const FirstBootIcons &icons) const {
  View v;
  v.title = "SETTINGS";
  v.heading = categoryName(category_);
  v.pageInfo = fmt::format("{}/{}", static_cast<int>(category_) + 1,
                           static_cast<int>(Category::Count));
  const std::vector<Item> its = items();
  for (Item it : its)
    v.rows.push_back(row(it));
  v.cursor = cursor_;
  if (cursor_ >= 0 && cursor_ < static_cast<int>(its.size()))
    v.footnote = help(its[cursor_]);
  const bool picker = cursor_ >= 0 && cursor_ < static_cast<int>(v.rows.size()) &&
                      v.rows[cursor_].kind == Row::Kind::Picker;
  v.prompts.push_back({{icons.pageL, icons.pageR}, "Category"});
  if (picker)
    v.prompts.push_back({{icons.left, icons.right}, "Change"});
  else
    v.prompts.push_back({{icons.confirm}, "Select"});
  v.prompts.push_back({{icons.back}, "Back"});
  return v;
}

} // namespace ps1::ui
