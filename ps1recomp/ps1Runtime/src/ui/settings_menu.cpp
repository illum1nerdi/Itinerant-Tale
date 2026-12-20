// ps1Runtime -- the Settings menu; see runtime/ui/settings_menu.h.

#include "runtime/ui/settings_menu.h"
#include "runtime/gpu/frame_pacing.h"
#include "runtime/gpu/widescreen.h"

#include "runtime/ui/strings.h"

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
constexpr const char *kFilterIds[] = {"video.filter.none", "video.filter.bilinear",
                                      "video.filter.scanlines", "video.filter.crt",
                                      "video.filter.lcd"};
constexpr VideoSignal kSignals[] = {VideoSignal::Rgb, VideoSignal::Component, VideoSignal::SVideo,
                                    VideoSignal::Composite, VideoSignal::Rf};
constexpr const char *kSignalIds[] = {"video.signal.rgb", "video.signal.component",
                                      "video.signal.svideo", "video.signal.composite",
                                      "video.signal.rf"};
constexpr gpu::DitherStyle kDithers[] = {gpu::DitherStyle::Original, gpu::DitherStyle::HighRes};
constexpr const char *kDitherIds[] = {"video.dither.original", "video.dither.highres"};
constexpr const char *kTexFilterIds[] = {"video.texfilter.off", "video.texfilter.bilinear"};
constexpr const char *kGeometryIds[] = {"common.modern", "common.classic"};
constexpr int kInternalRes[] = {1, 2, 3, 4};
constexpr int kAspects[] = {0, 1, 2, 3}; // gpu::AspectRatio
constexpr const char *kBfiIds[] = {"video.bfi.off", "video.bfi.full", "video.bfi.beam"};
constexpr int kBoosts[] = {0, 25, 50};
constexpr int kRumbleSteps[] = {0, 25, 50, 75, 100};
constexpr const char *kIconSetIds[] = {"settings.value.icons_auto", "settings.value.icons_xbox",
                                       "settings.value.icons_playstation",
                                       "settings.value.icons_nintendo",
                                       "settings.value.icons_generic"};
constexpr const char *kPromptIds[] = {"settings.value.prompts_last", "settings.value.prompts_controller",
                                      "settings.value.prompts_keyboard"};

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

// The Motion page's live preview: the First Boot preview scene with a
// bright bar and a lantern crossing it at a steady 2 pixels per 60 Hz tick,
// so black frame insertion (sharper motion, flicker) and Classic Framerate
// (30 fps steps) show as they apply.
void drawMotionPreview(Canvas &c, int x, int y, int w, int h, uint32_t tick) {
  if (w <= 16 || h <= 16)
    return;
  drawPreviewScene(c, x, y, w, h);
  const int ix = x + 2, iy = y + 2, iw = w - 4, ih = h - 4;
  const int span = iw + 8;
  const int bx = ix - 4 + static_cast<int>((tick * 2u) % static_cast<uint32_t>(span));
  for (int yy = iy + 2; yy < iy + ih * 2 / 3; ++yy) // the bar: 3 px of white
    for (int xx = bx; xx < bx + 3; ++xx)
      if (xx >= ix && xx < ix + iw)
        c.put(xx, yy, Rgb{250, 250, 240});
  // The lantern, the other way along the ground.
  const int lx = ix + iw - 1 - static_cast<int>((tick * 2u + span / 2) % static_cast<uint32_t>(span));
  const int ly = iy + ih * 2 / 3 + 3;
  for (int dy = -2; dy <= 2; ++dy)
    for (int dx = -2; dx <= 2; ++dx)
      if (std::abs(dx) + std::abs(dy) <= 2 && lx + dx >= ix && lx + dx < ix + iw &&
          ly + dy < iy + ih)
        c.put(lx + dx, ly + dy, Rgb{250, 200, 90});
}

// Steps a list index without wrapping (the arrows dim at the ends).
template <typename T, size_t N> T step(const T (&arr)[N], T v, int dir) {
  const int i = std::clamp(indexOf(arr, v) + dir, 0, static_cast<int>(N) - 1);
  return arr[i];
}

} // namespace

SettingsMenu::SettingsMenu(PortSettings initial, SettingsContext ctx)
    : values_(initial), ctx_(ctx) {}

bool SettingsMenu::bfiModeUsable(int m) const {
  return gpu::bfiUsable(static_cast<gpu::BfiMode>(m), gpu::refreshMultiple(ctx_.displayHz),
                        values_.classicFramerate, ctx_.displayVrr);
}

std::string SettingsMenu::categoryName(Category c) {
  switch (c) {
  case Category::Video: return tr("settings.category.video");
  case Category::Audio: return tr("settings.category.audio");
  case Category::Gameplay: return tr("settings.category.gameplay");
  case Category::Motion: return tr("settings.category.motion");
  case Category::Controller: return tr("settings.category.controller");
  case Category::System: return tr("settings.category.system");
  default: return "";
  }
}

std::string SettingsMenu::chestHalf2Note() { return tr("settings.help.chest_half2"); }

std::vector<Item> SettingsMenu::items() const {
  switch (category_) {
  case Category::Video: {
    std::vector<Item> v = {
#if !defined(__ANDROID__) // Android: always full screen, no window to choose
        Item::DisplayMode,
#endif
        Item::Scaling,    Item::Filter, Item::Scanlines,  Item::Signal,
        Item::Curvature,  Item::Glow, Item::Brightness, Item::Gamma, Item::Dither,
        Item::InternalRes, Item::Downsample, Item::Renderer, Item::Geometry, Item::TextureFilter, Item::Aspect, Item::Cutscene43, Item::Overscan, Item::DualScreen, Item::HideMinimap, Item::TexturePack};
    return v;
  }
  case Category::Motion: {
    std::vector<Item> v = {Item::ClassicFramerate, Item::FrameCap, Item::Bfi, Item::BfiBoost};
    if (ctx_.palDisc) // PAL discs only: run at 50 Hz like a PAL console
      v.insert(v.begin() + 1, Item::Pal50);
    if (values_.bfi != 0) // the photosensitivity warning, while BFI is on
      v.push_back(Item::BfiWarning);
    return v;
  }
  case Category::Audio: {
    std::vector<Item> v = {Item::Volume, Item::FastForwardAudio};
    if (ctx_.gameFlags)
      v.push_back(Item::SoundMode);
    return v;
  }
  case Category::Controller:
    if (ctx_.gameFlags)
      return {Item::PromptsFollow, Item::PromptIcons, Item::Vibration, Item::RumbleStrength,
              Item::Controls};
    return {Item::PromptsFollow, Item::PromptIcons, Item::RumbleStrength, Item::Controls};
  case Category::Gameplay:
    return {Item::Confirm,    Item::Chest,   Item::ChestLimits, Item::SaveList,
            Item::ListPaging, Item::ForestMap, Item::HoldMap, Item::HoldMapMs,
            Item::FastForwardSpeed,
#if defined(__ANDROID__)
            Item::TouchControls, Item::TouchOpacity,
#endif
    };
  default:
    return {Item::Language, Item::SkipLogos, Item::SkipIntroMovie, Item::RunFirstBoot,
            Item::BackToTitle};
  }
}

bool SettingsMenu::takeFirstBootRequest() {
  const bool r = firstBoot_;
  firstBoot_ = false;
  return r;
}

bool SettingsMenu::takeTexturePacksRequest() {
  const bool r = texturePacks_;
  texturePacks_ = false;
  return r;
}

bool SettingsMenu::takeControlsRequest() {
  const bool r = controls_;
  controls_ = false;
  return r;
}

PreviewRequest SettingsMenu::takePreviewRequest() {
  const PreviewRequest r = preview_;
  preview_ = PreviewRequest::None;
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
  auto onOff = [&](const char *labelId, bool on, const char *yesId = "common.on",
                   const char *noId = "common.off") {
    r.label = tr(labelId);
    r.value = tr(on ? yesId : noId);
    // Two values, `yes` on the left: the arrow toward the other one is lit.
    r.canLeft = !on;
    r.canRight = on;
  };
  auto list = [&](const char *labelId, int idx, int n, std::string value) {
    r.label = tr(labelId);
    r.value = std::move(value);
    r.canLeft = idx > 0;
    r.canRight = idx < n - 1;
  };
  auto number = [&](const char *labelId, std::string value, bool canL, bool canR) {
    r.label = tr(labelId);
    r.value = std::move(value);
    r.canLeft = canL;
    r.canRight = canR;
  };
  switch (it) {
  case Item::DisplayMode:
    onOff("settings.label.display", v.windowMode == gpu::WindowMode::Fullscreen,
          "video.display.fullscreen", "video.display.window");
    break;
  case Item::Scaling:
    onOff("settings.label.scaling", v.scaling == gpu::Scaling::Integer, "video.scaling.integer",
          "video.scaling.fill");
    break;
  case Item::Filter: {
    const int i = indexOf(kFilters, v.filter);
    list("settings.label.filter", i, 5, tr(kFilterIds[i]));
    break;
  }
  case Item::Scanlines:
    number("settings.label.scanlines", tenths(v.scanlineStrength, false), v.scanlineStrength > 0.05f,
           v.scanlineStrength < 0.95f);
    r.enabled = v.filter == ScreenFilter::Scanlines;
    break;
  case Item::Signal: {
    const int i = indexOf(kSignals, v.signal);
    list("settings.label.signal", i, 5, tr(kSignalIds[i]));
    break;
  }
  case Item::Curvature:
    number("settings.label.curvature", tenths(v.crtCurvature, false), v.crtCurvature > 0.05f,
           v.crtCurvature < 0.95f);
    r.enabled = v.filter == ScreenFilter::Crt;
    break;
  case Item::Glow:
    number("settings.label.glow", fmt::format("{:.2f}", v.crtGlow), v.crtGlow > 0.025f, v.crtGlow < 0.975f);
    r.enabled = v.filter == ScreenFilter::Crt;
    break;
  case Item::Overscan:
    onOff("settings.label.overscan", !v.overscan, "common.off", "common.on");
    break;
  case Item::DualScreen: {
#if defined(__ANDROID__)
    onOff("settings.label.dual_screen", v.dualScreen == 0, "common.off", "common.on");
#else
    static const char *kIds[] = {"common.off", "settings.value.dual_auto",
                                 "settings.value.dual_window"};
    const int i = std::clamp(v.dualScreen, 0, 2);
    list("settings.label.dual_screen", i, 3, tr(kIds[i]));
#endif
    break;
  }
  case Item::HideMinimap:
    onOff("settings.label.hide_minimap", !v.hideMinimap, "common.off", "common.on");
    r.enabled = v.dualScreen != 0; // only matters while the second screen is on
    break;
  case Item::Brightness:
    number("common.brightness", tenths(v.brightness, true), v.brightness > gpu::kBrightnessMin + 0.05f,
           v.brightness < gpu::kBrightnessMax - 0.05f);
    break;
  case Item::Gamma:
    number("common.gamma", tenths(v.gamma, false), v.gamma > gpu::kGammaMin + 0.05f,
           v.gamma < gpu::kGammaMax - 0.05f);
    break;
  case Item::Dither: {
    const int i = indexOf(kDithers, v.dithering);
    list("settings.label.dither", i, 2, tr(kDitherIds[i]));
    break;
  }
  case Item::TextureFilter:
    r.enabled = v.geometryClean && v.internalRes > 1; // nothing is filtered otherwise
    list("settings.label.texture_filter", v.textureFilter ? 1 : 0, 2,
         tr(kTexFilterIds[v.textureFilter ? 1 : 0]));
    break;
  case Item::Geometry:
    list("settings.label.geometry", v.geometryClean ? 0 : 1, 2,
         tr(kGeometryIds[v.geometryClean ? 0 : 1]));
    break;
  case Item::InternalRes: {
    // Only the multiples whose picture fits the display (its largest mode);
    // the value shows the picture's size in pixels.
    const int i = indexOf(kInternalRes, v.internalRes);
    const std::string px = fmt::format(" ({}x{})", ctx_.pictureW * v.internalRes, 240 * v.internalRes);
    list("settings.label.internal_res", i, 4,
         tr("settings.value.internal_res", {{"value", v.internalRes}, {"note", px}}));
    r.canRight = r.canRight && v.internalRes < maxInternalRes();
    break;
  }
  case Item::Downsample:
    r.enabled = v.internalRes > 1; // nothing to average at 1x
    onOff("settings.label.downsample", !v.downsample, "common.off", "common.on");
    break;
  case Item::Renderer:
    r.enabled = v.internalRes > 1; // (the 1x picture is always the CPU's)
    onOff("settings.label.renderer", v.gpuRenderer, "settings.value.renderer_gpu",
          "settings.value.renderer_cpu");
    break;
  case Item::Aspect: {
    const int i = indexOf(kAspects, v.aspectRatio);
    list("settings.label.aspect", i, 4,
         tr("settings.value.aspect",
            {{"value", std::string(gpu::aspectName(static_cast<gpu::AspectRatio>(v.aspectRatio)))},
             {"note", v.aspectRatio != ctx_.activeAspect ? tr("settings.value.on_restart")
                                                         : std::string()}}));
    break;
  }
  case Item::Cutscene43:
    r.enabled = v.aspectRatio != 0; // nothing to switch at 4:3
    onOff("settings.label.cutscene43", v.cutscene43);
    break;
  case Item::TexturePack: {
    r.kind = Row::Kind::Action;
    r.label = tr("settings.label.texture_packs");
    break;
  }
  case Item::ClassicFramerate: onOff("settings.label.classic_framerate", v.classicFramerate); break;
  case Item::Pal50: onOff("settings.label.pal_50hz", v.pal50); break;
  case Item::FrameCap: {
    const int i = indexOf(gpu::kFrameCaps, gpu::snapFrameCap(v.frameCap));
    const int cap = gpu::kFrameCaps[i];
    // Just the value: the row is narrow (BFI and Classic Framerate ignoring
    // the cap is in its help text).
    const std::string value = cap == 0 ? tr("settings.value.cap_display")
                                       : tr("settings.value.cap_hz", {{"value", cap}});
    list("settings.label.frame_cap", i, gpu::kFrameCapCount, value);
    break;
  }
  case Item::Bfi: {
    const std::string hz = fmt::format("{}", static_cast<int>(std::lround(ctx_.displayHz)));
    const int cur = std::clamp(v.bfi, 0, 2);
    bool canL = false, canR = false;
    for (int m = 0; m < 3; ++m) {
      canL = canL || (m < cur && bfiModeUsable(m));
      canR = canR || (m > cur && bfiModeUsable(m));
    }
    std::string value = tr(kBfiIds[cur]);
    if (cur == 0 && !canR) {
      // Nothing can run here: greyed, with why.
      value = ctx_.displayVrr ? tr("settings.value.bfi_needs_fixed")
              : v.classicFramerate
                  ? tr("settings.value.bfi_needs_refresh_classic", {{"hz", hz}})
                  : tr("settings.value.bfi_needs_refresh", {{"hz", hz}});
      r.enabled = false;
    } else if (cur != 0 && !bfiModeUsable(cur)) {
      value = tr("settings.value.bfi_inactive", {{"value", value}, {"hz", hz}});
    }
    number("settings.label.bfi", value, canL, canR);
    break;
  }
  case Item::BfiBoost: {
    const int i = indexOf(kBoosts, v.bfiBoost);
    list("settings.label.bfi_boost", i, 3,
         v.bfiBoost == 0 ? tr("common.off") : tr("settings.value.boost", {{"value", v.bfiBoost}}));
    r.enabled = v.bfi != 0;
    break;
  }
  case Item::BfiWarning:
    r.kind = Row::Kind::Action;
    r.label = tr("settings.label.bfi_warning");
    r.enabled = false;
    break;
  case Item::Volume:
    number("common.volume", tr("settings.value.percent", {{"value", v.volumePercent}}),
           v.volumePercent > 0,
           v.volumePercent < 100);
    break;
  case Item::SoundMode:
    onOff("settings.label.sound_mode", !v.monoSound, "settings.value.stereo",
          "settings.value.mono");
    break;
  case Item::Vibration: onOff("settings.label.vibration", v.vibration); break;
  case Item::RumbleStrength: {
    const int i = indexOf(kRumbleSteps, v.rumbleStrength);
    list("settings.label.rumble_strength", i, 5,
         v.rumbleStrength == 0 ? tr("common.off")
                               : tr("settings.value.percent", {{"value", v.rumbleStrength}}));
    break;
  }
  case Item::PromptIcons: {
    const int i = std::clamp(v.promptIcons, 0, 4);
    list("settings.label.prompt_icons", i, 5, tr(kIconSetIds[i]));
    break;
  }
  case Item::PromptsFollow: {
    const int i = std::clamp(v.promptsFollow, 0, 2);
    list("settings.label.prompts_follow", i, 3, tr(kPromptIds[i]));
    break;
  }
  case Item::FastForwardAudio:
    onOff("settings.label.ff_audio", !v.fastForwardMute, "settings.value.ff_play",
          "settings.value.ff_mute");
    break;
  case Item::Confirm:
    onOff("settings.label.confirm", v.confirmModern, "common.modern", "common.original");
    break;
  case Item::Chest:
    onOff("settings.label.chest", v.chestInstant, "settings.value.chest_instant", "common.classic");
    break;
  case Item::ChestLimits:
    onOff("settings.label.chest_limits", !v.chestModern,
          ctx_.chestHalf2Saved ? "settings.value.chest_classic_hidden" : "common.classic",
          "settings.value.chest_modern");
    break;
  case Item::SaveList:
    onOff("settings.label.save_list", v.saveList, "settings.value.save_list_50", "common.classic");
    break;
  case Item::ListPaging: onOff("settings.label.list_paging", v.listPaging); break;
  case Item::ForestMap:
    onOff("settings.label.forest_map", v.forestMap, "common.modern", "common.classic");
    break;
  case Item::HoldMap: onOff("settings.label.hold_map", v.holdMenuForMap); break;
  case Item::HoldMapMs:
    number("settings.label.hold_time", tr("settings.value.millis", {{"value", v.holdMenuForMapMs}}),
           v.holdMenuForMapMs > 100,
           v.holdMenuForMapMs < 3000);
    r.enabled = v.holdMenuForMap;
    break;
  case Item::FastForwardSpeed: {
    const int i = indexOf(kFastForwardSpeeds, v.fastForwardSpeed);
    list("settings.label.ff_speed", i, static_cast<int>(std::size(kFastForwardSpeeds)),
         tr("settings.value.times", {{"value", v.fastForwardSpeed}}));
    break;
  }
  case Item::TouchControls: onOff("settings.label.touch", v.touchControls); break;
  case Item::TouchOpacity:
    number("settings.label.touch_opacity", tr("settings.value.percent", {{"value", v.touchOpacity}}),
           v.touchOpacity > 10, v.touchOpacity < 100);
    r.enabled = v.touchControls;
    break;
  case Item::Controls:
    r.kind = Row::Kind::Action;
    r.label = tr("settings.label.controls");
    break;
  case Item::Language: {
    // Automatic first, then every language the exe carries.
    const std::vector<std::string> codes = strings::languages();
    int i = 0;
    for (int k = 0; k < static_cast<int>(codes.size()); ++k)
      if (codes[k] == v.language)
        i = k + 1;
    list("settings.label.language", i, static_cast<int>(codes.size()) + 1,
         i == 0 ? tr("settings.value.lang_auto", {{"lang", strings::languageName(ctx_.discLanguage)}})
                : strings::languageName(codes[i - 1]));
    break;
  }
  case Item::SkipLogos:
    onOff("settings.label.skip_logos", !v.skipLogos, "common.off", "common.on");
    break;
  case Item::SkipIntroMovie:
    onOff("settings.label.skip_intro_movie", !v.skipIntroMovie, "common.off", "common.on");
    break;
  case Item::RunFirstBoot:
    r.kind = Row::Kind::Action;
    r.label = tr("settings.label.first_boot");
    break;
  case Item::BackToTitle:
    r.kind = Row::Kind::Action;
    r.label = tr("settings.label.back_to_title");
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
  case Item::Glow: v.crtGlow = gpu::stepGlow(v.crtGlow, d); break;
  case Item::Overscan: v.overscan = right; break;
#if defined(__ANDROID__) // Off / On: the bottom screen when there is one
  case Item::DualScreen: v.dualScreen = right ? 1 : 0; break;
#else
  case Item::DualScreen: v.dualScreen = std::clamp(v.dualScreen + d, 0, 2); break;
#endif
  case Item::HideMinimap: v.hideMinimap = right; break;
  case Item::Brightness:
    v.brightness = gpu::stepTenthsIn(v.brightness, d, gpu::kBrightnessMin, gpu::kBrightnessMax);
    break;
  case Item::Gamma: v.gamma = gpu::stepTenthsIn(v.gamma, d, gpu::kGammaMin, gpu::kGammaMax); break;
  case Item::Dither: v.dithering = step(kDithers, v.dithering, d); break;
  case Item::TextureFilter: v.textureFilter = right; break;
  case Item::Geometry: v.geometryClean = !right; break;
  case Item::InternalRes:
    if (d < 0 || v.internalRes < maxInternalRes())
      v.internalRes = step(kInternalRes, v.internalRes, d);
    break;
  case Item::Downsample: v.downsample = right; break;
  case Item::Renderer: v.gpuRenderer = !right; break;
  case Item::Aspect: v.aspectRatio = step(kAspects, v.aspectRatio, d); break;
  case Item::Cutscene43: v.cutscene43 = !right; break;
  case Item::TexturePack: break; // an Action row: Confirm opens the screen
  case Item::ClassicFramerate: v.classicFramerate = !right; break;
  case Item::Pal50: v.pal50 = !right; break;
  case Item::FrameCap:
    v.frameCap = gpu::kFrameCaps[std::clamp(
        indexOf(gpu::kFrameCaps, gpu::snapFrameCap(v.frameCap)) + d, 0, gpu::kFrameCapCount - 1)];
    break;
  case Item::Bfi: {
    // The next mode this display can run, that way.
    for (int m = std::clamp(v.bfi, 0, 2) + d; m >= 0 && m <= 2; m += d)
      if (bfiModeUsable(m)) {
        v.bfi = m;
        break;
      }
    break;
  }
  case Item::BfiBoost: v.bfiBoost = step(kBoosts, v.bfiBoost, d); break;
  case Item::Volume: {
    const int before = v.volumePercent;
    v.volumePercent = std::clamp(v.volumePercent + 10 * d, 0, 100);
    tone_ = tone_ || v.volumePercent != before;
    break;
  }
  case Item::FastForwardAudio: v.fastForwardMute = right; break;
  case Item::SoundMode: v.monoSound = right; break;
  case Item::Vibration: v.vibration = !right; break;
  case Item::RumbleStrength: v.rumbleStrength = step(kRumbleSteps, v.rumbleStrength, d); break;
  case Item::PromptIcons: v.promptIcons = std::clamp(v.promptIcons + d, 0, 4); break;
  case Item::PromptsFollow: v.promptsFollow = std::clamp(v.promptsFollow + d, 0, 2); break;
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
  case Item::TouchControls: v.touchControls = !right; break;
  case Item::TouchOpacity: v.touchOpacity = std::clamp(v.touchOpacity + 10 * d, 10, 100); break;
  case Item::Language: {
    const std::vector<std::string> codes = strings::languages();
    int i = 0;
    for (int k = 0; k < static_cast<int>(codes.size()); ++k)
      if (codes[k] == v.language)
        i = k + 1;
    i = std::clamp(i + d, 0, static_cast<int>(codes.size()));
    v.language = i == 0 ? std::string() : codes[i - 1];
    break;
  }
  case Item::SkipLogos: v.skipLogos = right; break;
  case Item::SkipIntroMovie: v.skipIntroMovie = right; break;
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
    helpScroll_ = 0;
    return;
  case Action::HelpUp:
  case Action::HelpDown: {
    const std::string h = cursor_ >= 0 && cursor_ < static_cast<int>(its.size()) ? help(its[cursor_]) : "";
    helpScroll_ = std::clamp(helpScroll_ + (a == Action::HelpUp ? -1 : 1), 0, helpMaxScroll(h, ctx_.canvasW));
    return;
  }
  case Action::PrevPage:
  case Action::NextPage: {
    // The next page that has rows.
    const int n = static_cast<int>(Category::Count);
    int c = static_cast<int>(category_);
    do {
      c = (c + (a == Action::NextPage ? 1 : n - 1)) % n;
      category_ = static_cast<Category>(c);
    } while (items().empty());
    cursor_ = 0;
    helpScroll_ = 0;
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
    else if (its[cursor_] == Item::Controls)
      controls_ = true;
    else if (its[cursor_] == Item::TexturePack)
      texturePacks_ = true;
    else if (its[cursor_] == Item::BackToTitle)
      finished_ = true;
    else if (its[cursor_] == Item::Filter)
      preview_ = PreviewRequest::Filter;
    else if (its[cursor_] == Item::Signal)
      preview_ = PreviewRequest::Signal;
    return;
  case Action::Back: finished_ = true; return;
  default: return;
  }
}

std::string SettingsMenu::help(Item it) const {
  switch (it) {
  case Item::DisplayMode: return tr("settings.help.display");
  case Item::Scaling: return tr("settings.help.scaling");
  case Item::Filter: return tr("settings.help.filter");
  case Item::Scanlines: return tr("settings.help.scanlines");
  case Item::Signal: return tr("settings.help.signal");
  case Item::Curvature: return tr("settings.help.curvature");
  case Item::Glow: return tr("settings.help.glow");
  case Item::Overscan: return tr("settings.help.overscan");
  case Item::DualScreen: return tr("settings.help.dual_screen");
  case Item::HideMinimap: return tr("settings.help.hide_minimap");
  case Item::Brightness: return tr("settings.help.brightness");
  case Item::Gamma: return tr("settings.help.gamma");
  case Item::Dither: return tr("settings.help.dither");
  case Item::TextureFilter: return tr("settings.help.texture_filter");
  case Item::Geometry: return tr("settings.help.geometry");
  case Item::InternalRes: return tr("settings.help.internal_res");
  case Item::Downsample: return tr("settings.help.downsample");
  case Item::Renderer: return tr("settings.help.renderer");
  case Item::Aspect: return tr("settings.help.aspect");
  case Item::Cutscene43: return tr("settings.help.cutscene43");
  case Item::TexturePack: return tr("settings.help.texture_packs");
  case Item::ClassicFramerate: return tr("settings.help.classic_framerate");
  case Item::Pal50: return tr("settings.help.pal_50hz");
  case Item::FrameCap: return tr("settings.help.frame_cap");
  case Item::Bfi: return tr("settings.help.bfi");
  case Item::BfiBoost: return tr("settings.help.bfi_boost");
  case Item::BfiWarning: return "";
  case Item::Volume: return tr("settings.help.volume");
  case Item::FastForwardAudio: return tr("settings.help.ff_audio");
  case Item::SoundMode: return tr("settings.help.sound_mode");
  case Item::Vibration: return tr("settings.help.vibration");
  case Item::RumbleStrength: return tr("settings.help.rumble_strength");
  case Item::PromptsFollow: return tr("settings.help.prompts_follow");
  case Item::PromptIcons: return tr("settings.help.prompt_icons");
  case Item::Controls: return tr("settings.help.controls");
  case Item::Confirm: return tr("settings.help.confirm");
  case Item::Chest: return tr("settings.help.chest");
  case Item::SaveList: return tr("settings.help.save_list");
  case Item::ListPaging: return tr("settings.help.list_paging");
  case Item::ForestMap: return tr("settings.help.forest_map");
  case Item::HoldMap: return tr("settings.help.hold_map");
  case Item::HoldMapMs: return tr("settings.help.hold_time");
  case Item::FastForwardSpeed:
#if defined(__ANDROID__)
    return tr("settings.help.ff_speed_android");
#else
    return tr("settings.help.ff_speed");
#endif
  case Item::TouchControls: return tr("settings.help.touch");
  case Item::TouchOpacity: return tr("settings.help.touch_opacity");
  case Item::Language: {
    // A note while the language on show is an unreviewed machine translation.
    const std::string shown = values_.language.empty() ? ctx_.discLanguage : values_.language;
    std::string h = tr("settings.help.language");
    if (strings::machineTranslated(shown))
      h += " " + tr("settings.help.lang_machine", {{"lang", strings::languageName(shown)}});
    return h;
  }
  case Item::SkipLogos: return tr("settings.help.skip_logos");
  case Item::SkipIntroMovie: return tr("settings.help.skip_intro_movie");
  case Item::RunFirstBoot: return tr("settings.help.first_boot");
  case Item::BackToTitle: return tr("settings.help.back_to_title");
  case Item::ChestLimits:
    if (!values_.chestModern && ctx_.chestHalf2Saved)
      return chestHalf2Note();
    return FirstBootMenu::chestFootnote();
  }
  return "";
}

int SettingsMenu::maxInternalRes() const {
  if (ctx_.displayW <= 0 || ctx_.displayH <= 0)
    return 4; // unknown: every multiple
  int most = 1;
  for (int n : kInternalRes)
    if (240 * n <= ctx_.displayH && std::max(ctx_.pictureW, 320) * n <= ctx_.displayW)
      most = n;
  return most;
}

View SettingsMenu::view(const FirstBootIcons &icons) const {
  View v;
  v.width = ctx_.canvasW;
  v.title = tr("settings.title");
  v.heading = categoryName(category_);
  {
    // The pages as tabs across the header (only those with rows), L1/R1's
    // buttons at its ends.
    SettingsMenu probe = *this;
    for (int c = 0; c < static_cast<int>(Category::Count); ++c) {
      probe.category_ = static_cast<Category>(c);
      if (probe.items().empty())
        continue;
      if (static_cast<Category>(c) == category_)
        v.tab = static_cast<int>(v.tabs.size());
      v.tabs.push_back(categoryName(static_cast<Category>(c)));
    }
    v.pageInfo = fmt::format("{}/{}", v.tab + 1, v.tabs.size());
    v.tabIconL = icons.pageL;
    v.tabIconR = icons.pageR;
  }
  const std::vector<Item> its = items();
  for (Item it : its)
    v.rows.push_back(row(it));
  v.cursor = cursor_;
  if (cursor_ >= 0 && cursor_ < static_cast<int>(its.size()))
    v.footnote = help(its[cursor_]);
  // The help text sits in a box of fixed height (two and a quarter lines,
  // scrolled with the right stick, the wheel or a swipe), so the rows above
  // keep one pitch and place whatever the help says. A page with more rows
  // than fit scrolls, the next row peeking out under the last.
  v.fixedHelp = true;
  v.helpScroll = std::clamp(helpScroll_, 0, helpMaxScroll(v.footnote, v.width));
  {
    const int n = static_cast<int>(v.rows.size());
    const int visible = rowsAboveHelp(v);
    if (n > visible) {
      const int c = std::clamp(cursor_, 0, n - 1);
      v.maxRows = visible;
      v.firstRow = std::clamp(c - std::min(3, visible - 2), 0, n - visible);
    }
  }
  if (category_ == Category::Motion) {
    // A moving picture under the rows (the rows need the whole width).
    v.previewW = 1;
    v.previewBelow = true;
    const uint32_t tick = clock_;
    v.preview = [tick](Canvas &c, int x, int y, int w, int h) {
      drawMotionPreview(c, x, y, w, std::min(h, 72), tick);
    };
  }
  const bool picker = cursor_ >= 0 && cursor_ < static_cast<int>(v.rows.size()) &&
                      v.rows[cursor_].kind == Row::Kind::Picker;
  if (picker)
    v.prompts.push_back({{icons.left, icons.right}, tr("prompt.change")});
  if (cursor_ >= 0 && cursor_ < static_cast<int>(its.size()) &&
      (its[cursor_] == Item::Filter || its[cursor_] == Item::Signal))
    v.prompts.push_back({{icons.confirm}, tr("prompt.preview")});
  else
    v.prompts.push_back({{icons.confirm}, tr("prompt.select")});
  v.prompts.push_back({{icons.back}, tr("prompt.back")});
  return v;
}

} // namespace ps1::ui
