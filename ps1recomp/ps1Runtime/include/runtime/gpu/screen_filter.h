#pragma once
// Screen filters: how the presenters turn the composed PS1 picture into
// window pixels, applied after scaling to the window (shaders/
// screen_filters.glsl). Selected with --filter / PS1_FILTER / controls.toml
// [display] filter, and cycled at runtime with F3 (Shift+F3 backwards); F4
// steps the scanline strength, F5 the CRT curvature. The presenters read the
// current choice every frame.

#include "runtime/gpu/display_layout.h"
#include "runtime/gpu/gpu.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ps1::gpu {

enum class ScreenFilter : int {
  None = 0,  // the default look: sharp bilinear (flat PS1 pixels, even widths)
  Bilinear,  // plain bilinear: smooth, soft
  Scanlines, // dark lines between the picture's lines, adjustable strength
  Crt,       // Lottes-style CRT: beam-shaped scanlines, bloom, shadow mask, curvature
  Lcd,       // handheld LCD: RGB subpixel stripes and a pixel grid
  Count
};

/// "none", "bilinear", "scanlines", "crt", "lcd".
const char *screenFilterName(ScreenFilter f);
/// Parses a name (case-insensitive; "sharp" and "off" also mean none).
bool parseScreenFilter(std::string_view name, ScreenFilter &out);
/// The next filter (`step` = +1) or the previous one (-1), wrapping.
ScreenFilter cycleScreenFilter(ScreenFilter f, int step);
/// The shader's mode number (uMode in screen_filters.glsl).
inline int screenFilterMode(ScreenFilter f) { return static_cast<int>(f); }

/// The video connection being emulated, applied to the picture before the
/// screen filter (stacks with any of them). Best to worst; the shader's
/// uSignal number is the enum value.
enum class VideoSignal : int {
  Rgb = 0,   // the default: the picture unchanged
  Component, // nearly clean: a very slight horizontal softness
  SVideo,    // sharp luma, band-limited chroma (horizontal colour smear)
  Composite, // "RCA": chroma bleed, fringing, dot crawl, slightly soft luma
  Rf,        // composite through an RF modulator: the most crosstalk, ghost, noise
  Count
};

/// "rgb", "component", "svideo", "composite", "rf".
const char *videoSignalName(VideoSignal s);
/// Parses a name (case-insensitive; also "rca" and "av" for composite,
/// "s-video" for svideo, "ypbpr" for component).
bool parseVideoSignal(std::string_view name, VideoSignal &out);
/// The next signal (`step` = +1, towards rf) or the previous one, wrapping.
VideoSignal cycleVideoSignal(VideoSignal s, int step);

/// "auto", "on", "off" (DitherMode, gpu.h).
const char *ditherModeName(DitherMode m);
/// Parses a dither mode (case-insensitive; also "true"/"false", "1"/"0").
bool parseDitherMode(std::string_view name, DitherMode &out);
/// The Settings menu's "Dithering": how shading gradients look. One choice
/// over the GPU's colour options (setTrueColor, setDither, setHiResDither).
enum class DitherStyle : int {
  Original = 0, // the PS1's 4x4 dither at its original pixel size, also at 2x-4x
  HighRes,      // the same pattern at the output pixel size (finer at 2x-4x)
  Count
};
/// "original", "high_res".
const char *ditherStyleName(DitherStyle s);
/// Parses a name (case-insensitive; "-" for "_" too). The retired
/// "true_gradient" / "true_colour" names parse as Original.
bool parseDitherStyle(std::string_view name, DitherStyle &out);

/// Parses an on/off switch: "on"/"off", "true"/"false", "1"/"0", "yes"/"no".
bool parseOnOff(std::string_view name, bool &out);

/// Clamps a setting to 0..1 (NaN gives 0).
float clampUnit(float v);
/// `v` moved by `steps` tenths, rounded to a tenth and clamped to 0..1 (the
/// F5 curvature hotkey).
float stepTenths(float v, int steps);
/// Phosphor glow steps in 0.05 (0..1): the 0.05 default shows exactly.
float stepGlow(float v, int steps);

/// Brightness and gamma, applied last in the presenter (both backends).
/// Brightness is -1..1 (0 = neutral): a gain of 2^brightness. Gamma is
/// 0.5..2 (1 = neutral; above 1 is brighter midtones): out = in^(1/gamma).
/// Neutral settings are an exact identity (the shaders skip the step).
constexpr float kBrightnessMin = -1.0f, kBrightnessMax = 1.0f;
constexpr float kGammaMin = 0.5f, kGammaMax = 2.0f;
float clampBrightness(float v); // NaN gives 0
float clampGamma(float v);      // NaN gives 1
/// The shader's linear gain for a brightness (exactly 1 at 0).
float brightnessGain(float brightness);
/// The shader's exponent for a gamma (exactly 1 at 1).
float gammaExponent(float gamma);
/// One colour channel, 0..1, through both (what adjustColor does).
float adjustChannel(float c, float brightness, float gamma);
/// `v` moved by `steps` tenths, rounded to a tenth and clamped to [lo, hi].
float stepTenthsIn(float v, int steps, float lo, float hi);

/// Everything a presenter needs to draw one frame through a filter.
struct FilterParams {
  ScreenFilter filter = ScreenFilter::None;
  float scanlineStrength = 0.5f; // scanlines mode: 0 (none) to 1 (black lines)
  float crtCurvature = 0.0f;     // CRT mode: 0 (flat glass) to 1 (full curve)
  VideoSignal signal = VideoSignal::Rgb;
  /// Presented-frame counter: the composite subcarrier's phase alternates
  /// every frame (dot crawl). Captures use 0.
  uint32_t frame = 0;
  /// Where the picture goes in the output (display_layout.h).
  Scaling scaling = Scaling::Integer;
  float brightness = 0.0f; // -1..1, 0 neutral
  float gamma = 1.0f;      // 0.5..2, 1 neutral
  /// CRT mode: phosphor glow / afterglow, 0 (off: the picture as before)
  /// to 1. Bright pixels bloom into their neighbours, and a decaying
  /// per-output-pixel history leaves a short trail behind bright moving
  /// things (crtAfterglowDecay).
  float crtGlow = 0.0f;
  /// Crop the border a TV's overscan hid (overscanCrop, display_layout.h),
  /// the rest scaled up uniformly to fill.
  bool overscan = false;
};

/// The Phosphor glow setting's default: a faint glow (0.3, then 0.15, were
/// too bloomy; illuminerdi, 2026-12-19).
constexpr float kCrtGlowDefault = 0.05f;
/// The afterglow's per-picture decay, in the presenters' gamma-encoded
/// colour (0 when the glow is off): the history at a pixel is multiplied by
/// this each new picture, and the screen shows max(picture, history).
float crtAfterglowDecay(float glow);

struct FilterSettings {
  std::atomic<int> filter{static_cast<int>(ScreenFilter::None)};
  /// Scanlines mode: how dark the lines get, 0 (none) to 1 (black).
  std::atomic<float> scanlineStrength{0.5f};
  /// CRT mode: how curved the glass is, 0 (flat: the picture fills its
  /// rectangle) to 1 (a strong barrel curve with rounded corners).
  std::atomic<float> crtCurvature{0.0f};
  /// CRT mode: phosphor glow / afterglow, 0 (off) to 1 (FilterParams).
  std::atomic<float> crtGlow{kCrtGlowDefault};
  /// Overscan crop (FilterParams::overscan); live.
  std::atomic<bool> overscan{false};
  std::atomic<int> signal{static_cast<int>(VideoSignal::Rgb)};
  /// How the picture is scaled to the window (a Scaling).
  std::atomic<int> scaling{static_cast<int>(Scaling::Integer)};
  /// Full screen or windowed (a WindowMode). The host applies it to the
  /// window at start-up and on F11 / Alt+Enter; the presenters don't read it.
  std::atomic<int> windowMode{static_cast<int>(WindowMode::Fullscreen)};
  /// The GPU's colour options (GPU::setDither / setTrueColor): the host
  /// hands them to the GPU at start-up and keeps them in step with the Dithering setting. Dither Auto and
  /// trueColor are debug only (PS1_DITHER, PS1_TRUE_COLOR).
  std::atomic<int> dither{static_cast<int>(DitherMode::Auto)};
  std::atomic<bool> trueColor{false};
  /// GPU::setHiResDither (the "High-res dither" style).
  std::atomic<bool> hiResDither{false};
  /// The Geometry setting (GPU::setPreciseGeometry): Clean (true, the
  /// default) or Original. Switches live.
  std::atomic<bool> preciseGeometry{true};
  /// Texture filtering (GPU::setTextureFilter): false = Off (nearest, the
  /// original look), true = Bilinear on 3D polygons at an internal resolution
  /// above 1x. Switches live.
  std::atomic<bool> textureFilter{false};
  /// The internal resolution, 1..4 (GPU::setInternalRes): read at start-up
  /// only (PS1_INTERNAL_RES overrides it).
  std::atomic<int> internalRes{1};
  /// Downsample (supersampling; live): at an internal resolution above 1x,
  /// the N x picture is box-averaged back to the PS1's own resolution before
  /// it is presented (downsampleRgb, vram_dump.h). Smooth polygon edges, the
  /// original pixel size. PS1_DOWNSAMPLE=0/1 overrides it.
  std::atomic<bool> downsample{false};
  /// What draws the picture above 1x (GPU::setGpuReplay; live): the graphics
  /// card (the default), or the CPU's own pass. settings.toml [display]
  /// renderer = "gpu" | "cpu"; PS1_GPU_REPLAY=0/1 overrides it.
  std::atomic<bool> gpuRenderer{true};
  /// The aspect ratio (an AspectRatio, widescreen.h; 0 = 4:3): read at
  /// start-up only (PS1_ASPECT overrides it).
  std::atomic<int> aspectRatio{0};
  /// 4:3 cutscenes (widescreen only; live): true (the default) shows scripted
  /// cutscenes pillarboxed 4:3, false leaves them widened. PS1_CUTSCENES_43=0/1
  /// overrides it.
  std::atomic<bool> cutscene43{true};
  /// Brightness (-1..1) and gamma (0.5..2); neutral 0 and 1 (F8 / F10).
  std::atomic<float> brightness{0.0f};
  std::atomic<float> gamma{1.0f};
  /// Black frame insertion (a BfiMode, frame_pacing.h; live), lit
  /// refreshes per 60 Hz at 240 Hz in Full frame (1: 1+3, 2: 2+2), the
  /// brightness boost (percent: 0, 25, 50) and Classic Framerate (30 fps
  /// output). Any of BFI / Classic on paces presents to the display.
  std::atomic<int> bfi{0};
  std::atomic<int> bfiBoost{0};
  std::atomic<bool> classicFramerate{false};
  /// Frame-rate cap (frame_pacing.h kFrameCaps; live): 0 = display, else the
  /// most pictures per second the host presents (unpaced path).
  std::atomic<int> frameCap{0};

  ScreenFilter current() const {
    return static_cast<ScreenFilter>(filter.load(std::memory_order_relaxed));
  }
  void set(ScreenFilter f) { filter.store(static_cast<int>(f), std::memory_order_relaxed); }
  VideoSignal currentSignal() const {
    return static_cast<VideoSignal>(signal.load(std::memory_order_relaxed));
  }
  void setSignal(VideoSignal s) { signal.store(static_cast<int>(s), std::memory_order_relaxed); }
  Scaling currentScaling() const {
    return static_cast<Scaling>(scaling.load(std::memory_order_relaxed));
  }
  void setScaling(Scaling s) { scaling.store(static_cast<int>(s), std::memory_order_relaxed); }
  WindowMode currentWindowMode() const {
    return static_cast<WindowMode>(windowMode.load(std::memory_order_relaxed));
  }
  void setWindowMode(WindowMode m) {
    windowMode.store(static_cast<int>(m), std::memory_order_relaxed);
  }
  DitherMode currentDither() const {
    return static_cast<DitherMode>(dither.load(std::memory_order_relaxed));
  }
  void setDither(DitherMode m) { dither.store(static_cast<int>(m), std::memory_order_relaxed); }
  /// The Dithering style the colour options make (anything without the
  /// high-res dither, true colour included, counts as Original).
  DitherStyle currentDitherStyle() const {
    return hiResDither.load(std::memory_order_relaxed) ? DitherStyle::HighRes
                                                       : DitherStyle::Original;
  }
  /// Sets the colour options for a style (dither Auto: on in 15-bit colour).
  void setDitherStyle(DitherStyle s) {
    trueColor.store(false, std::memory_order_relaxed);
    hiResDither.store(s == DitherStyle::HighRes, std::memory_order_relaxed);
    setDither(DitherMode::Auto);
  }
  FilterParams params() const {
    return {current(),       scanlineStrength.load(std::memory_order_relaxed),
            crtCurvature.load(std::memory_order_relaxed), currentSignal(), 0,
            currentScaling(), brightness.load(std::memory_order_relaxed),
            gamma.load(std::memory_order_relaxed), crtGlow.load(std::memory_order_relaxed),
            overscan.load(std::memory_order_relaxed)};
  }
};

/// The process-wide choice: the host sets it, the presenters read it.
FilterSettings &filterSettings();

/// Applies controls.toml's [display] table (`filter`, `scanline_strength`,
/// `crt_curvature`, `crt_glow`, `overscan`, `brightness`, `gamma`, `signal`, `mode`, `scaling`, `dithering`, `geometry`, `internal_resolution`, `aspect_ratio`, `cutscenes_4_3`, `black_frame_insertion`, `bfi_boost`,
/// `classic_framerate`, `frame_cap` (0 or "display", 60, 90, 120, 144, 240); the retired `true_color`
/// and `dither` keys are accepted and ignored) to `s`. Bad entries are described in `errors` and
/// skipped. Returns the number of entries applied.
int applyDisplayToml(std::string_view text, FilterSettings &s, std::vector<std::string> &errors);

/// One screenshot of PS1_SHOT_FILTERS: a filter, and for the CRT optionally
/// its own curvature ("crt@0.5"); otherwise the current settings apply.
struct FilterShot {
  ScreenFilter filter = ScreenFilter::None;
  float crtCurvature = -1.0f; // < 0: the current setting
  int signal = -1;            // a VideoSignal; < 0: the current setting
  float crtGlow = -1.0f; // CRT phosphor glow; < 0: the current setting
  /// The file-name part: "crt", "crt-c0.5" with a curvature of its own
  /// ("crt-c0.5-g0.3" with a glow too),
  /// and "+composite" etc. with a signal of its own.
  std::string name() const;
  /// `base` (the current settings) with this shot's filter and overrides.
  FilterParams params(const FilterParams &base) const;
};

/// A list like "crt,lcd", "all" (every filter, none included) or
/// "crt@0,crt@0.5,crt@1" (the CRT at those curvatures, 0..1; "crt@0.5:1" also
/// at phosphor glow 1). Unknown or bad
/// entries are described in `errors` and skipped.
std::vector<FilterShot> parseScreenFilterList(std::string_view list,
                                              std::vector<std::string> &errors);

/// A list like "rgb,composite" or "all" (PS1_SHOT_SIGNALS); unknown names
/// are described in `errors` and skipped.
std::vector<VideoSignal> parseVideoSignalList(std::string_view list,
                                              std::vector<std::string> &errors);

} // namespace ps1::gpu
