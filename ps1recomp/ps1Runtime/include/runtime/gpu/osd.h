#pragma once
// On-screen indicators the host draws over the game picture: never in VRAM,
// so the game can't see or overwrite them. They are painted into the
// composed display image (RGB888, PS1 resolution) right before it is shown,
// so they scale with the picture and keep its pixel look. The display
// snapshot dumps (disp_*.ppm) get them too: shots show what the window shows.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace ps1::gpu {

/// A one-line message in the top-left corner (the bug-report hotkey's
/// confirmation, runtime/debug/bug_report.h).
enum class OsdBanner : int {
  None,
  ReportSaving, // "SAVING BUG REPORT"
  ReportSaved,  // "BUG REPORT SAVED"
  ReportFailed, // "BUG REPORT FAILED"
  ReportBusy,   // "BUG REPORT BUSY": the previous one is still being written
  Brightness,   // "BRIGHTNESS +0.3" (Osd::showValue: the number shown, in tenths)
  Gamma,        // "GAMMA 1.2"
};

/// A small picture for the bottom-right corner (the title screen's
/// "Settings" hint): RGBA, alpha < 128 transparent, at the 320x240 scale.
struct OsdPicture {
  std::vector<uint8_t> rgba;
  int w = 0, h = 0;
};

struct Osd {
  /// The game runs faster than real time (the fast-forward button is held).
  std::atomic<bool> fastForward{false};

  /// Shows `p` in the bottom-right corner until hideHint() (replacing any).
  void showHint(OsdPicture p) {
    std::lock_guard<std::mutex> lock(hintMu_);
    hint_ = std::move(p);
    hintOn_.store(!hint_.rgba.empty(), std::memory_order_release);
  }
  void hideHint() { hintOn_.store(false, std::memory_order_release); }
  bool hintShown() const { return hintOn_.load(std::memory_order_acquire); }
  /// The hint on show, if any (a copy).
  bool hint(OsdPicture &out) const {
    if (!hintShown())
      return false;
    std::lock_guard<std::mutex> lock(hintMu_);
    out = hint_;
    return !out.rgba.empty();
  }

  /// Shows `banner` for `ms` milliseconds of wall time (replacing any other).
  void showBanner(OsdBanner banner, uint32_t ms);
  /// Shows a Brightness or Gamma banner with `tenths` (tenths of the setting).
  void showValue(OsdBanner banner, int tenths, uint32_t ms) {
    valueTenths_.store(tenths, std::memory_order_relaxed);
    showBanner(banner, ms);
  }
  int valueTenths() const { return valueTenths_.load(std::memory_order_relaxed); }
  /// The banner on show now, or None once its time is up.
  OsdBanner banner() const;

private:
  std::atomic<int> banner_{0};
  std::atomic<int> valueTenths_{0};
  std::atomic<int64_t> bannerUntilMs_{0};
  mutable std::mutex hintMu_;
  OsdPicture hint_;
  std::atomic<bool> hintOn_{false};
};

/// The process-wide indicator state: the host sets it, the presenters read it.
Osd &osd();

/// Paints the active indicators into `rgb` (w x h, 3 bytes a pixel).
/// Fast forward: a ">>" glyph in the top-right corner, light with a dark
/// outline, sized for a 320x240 picture and scaled up for wider or
/// interlaced modes so it keeps its shape once the image is stretched to 4:3.
/// A banner: light capitals on a darkened box in the top-left corner, scaled
/// like the glyph. The hint (Osd::showHint, read from osd()): in the
/// bottom-right corner, scaled the same way.
void drawOsd(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, bool fastForward,
             OsdBanner banner = OsdBanner::None);
/// The banner's text ("" for None). Value banners read osd().valueTenths();
/// the pointer stays valid until the next call on the same thread.
const char *osdBannerText(OsdBanner banner);

} // namespace ps1::gpu
