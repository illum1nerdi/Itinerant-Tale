#pragma once
// Screen filters: how the presenters turn the composed PS1 picture into
// window pixels, applied after scaling to the window (shaders/
// screen_filters.glsl). Selected with --filter / PS1_FILTER / controls.toml
// [display] filter, and cycled at runtime with F3 (Shift+F3 backwards); F4
// steps the scanline strength. The presenters read the current choice every
// frame.

#include <atomic>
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

struct FilterSettings {
  std::atomic<int> filter{static_cast<int>(ScreenFilter::None)};
  /// Scanlines mode: how dark the lines get, 0 (none) to 1 (black).
  std::atomic<float> scanlineStrength{0.5f};

  ScreenFilter current() const {
    return static_cast<ScreenFilter>(filter.load(std::memory_order_relaxed));
  }
  void set(ScreenFilter f) { filter.store(static_cast<int>(f), std::memory_order_relaxed); }
};

/// The process-wide choice: the host sets it, the presenters read it.
FilterSettings &filterSettings();

/// Applies controls.toml's [display] table (`filter`, `scanline_strength`)
/// to `s`. Bad entries are described in `errors` and skipped. Returns the
/// number of entries applied.
int applyDisplayToml(std::string_view text, FilterSettings &s, std::vector<std::string> &errors);

/// A list like "crt,lcd" or "all" (every filter, none included); unknown
/// names are described in `errors`.
std::vector<ScreenFilter> parseScreenFilterList(std::string_view list,
                                                std::vector<std::string> &errors);

} // namespace ps1::gpu
