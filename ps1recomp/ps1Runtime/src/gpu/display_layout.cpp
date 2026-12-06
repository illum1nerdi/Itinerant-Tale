#include "runtime/gpu/display_layout.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace ps1::gpu {

namespace {

constexpr const char *kScalingNames[] = {"integer", "fit", "stretch"};
static_assert(sizeof(kScalingNames) / sizeof(kScalingNames[0]) ==
              static_cast<size_t>(Scaling::Count));
constexpr const char *kModeNames[] = {"fullscreen", "windowed"};
static_assert(sizeof(kModeNames) / sizeof(kModeNames[0]) ==
              static_cast<size_t>(WindowMode::Count));

std::string lower(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

Viewport centred(int outW, int outH, int w, int h) {
  return {(outW - w) / 2, (outH - h) / 2, w, h};
}

} // namespace

const char *scalingName(Scaling s) {
  const int i = static_cast<int>(s);
  return i >= 0 && i < static_cast<int>(Scaling::Count) ? kScalingNames[i] : "integer";
}

bool parseScaling(std::string_view name, Scaling &out) {
  const std::string n = lower(name);
  if (n == "pixel" || n == "pixel-perfect" || n == "int") {
    out = Scaling::Integer;
    return true;
  }
  if (n == "aspect" || n == "4:3") {
    out = Scaling::Fit;
    return true;
  }
  if (n == "fill") {
    out = Scaling::Stretch;
    return true;
  }
  for (int i = 0; i < static_cast<int>(Scaling::Count); ++i)
    if (n == kScalingNames[i]) {
      out = static_cast<Scaling>(i);
      return true;
    }
  return false;
}

Scaling cycleScaling(Scaling s, int step) {
  const int n = static_cast<int>(Scaling::Count);
  return static_cast<Scaling>(((static_cast<int>(s) + step) % n + n) % n);
}

const char *windowModeName(WindowMode m) {
  const int i = static_cast<int>(m);
  return i >= 0 && i < static_cast<int>(WindowMode::Count) ? kModeNames[i] : "fullscreen";
}

bool parseWindowMode(std::string_view name, WindowMode &out) {
  const std::string n = lower(name);
  if (n == "borderless" || n == "full" || n == "full-screen" || n == "full screen") {
    out = WindowMode::Fullscreen;
    return true;
  }
  if (n == "window") {
    out = WindowMode::Windowed;
    return true;
  }
  for (int i = 0; i < static_cast<int>(WindowMode::Count); ++i)
    if (n == kModeNames[i]) {
      out = static_cast<WindowMode>(i);
      return true;
    }
  return false;
}

PictureSize logicalPictureSize(int srcW, int srcH) {
  // GPU clocks per pixel for each horizontal resolution; 320 (8) is the base.
  int w = srcW;
  switch (srcW) {
  case 256: w = 320; break; // 256 * 10 / 8
  case 368: w = 322; break; // 368 * 7 / 8
  case 512: w = 320; break; // 512 * 5 / 8
  case 640: w = 320; break; // 640 * 4 / 8
  default: break;
  }
  // 480-line modes are interlaced: two fields of half-height lines. The
  // display range can crop them (448), so anything past a progressive
  // frame's 288 lines (PAL) counts as interlaced.
  const int h = srcH > 288 ? (srcH + 1) / 2 : srcH;
  return {w, h};
}

Viewport fitViewport(int w, int h) {
  int vh = h;
  int vw = vh * 4 / 3;
  if (vw > w) {
    vw = w;
    vh = w * 3 / 4;
  }
  return centred(w, h, vw, vh);
}

int integerScale(int outW, int outH, int srcW, int srcH) {
  const PictureSize p = logicalPictureSize(srcW, srcH);
  if (outW <= 0 || outH <= 0 || p.w <= 0 || p.h <= 0)
    return 0;
  return std::min(outW / p.w, outH / p.h);
}

Viewport layoutPicture(int outW, int outH, int srcW, int srcH, Scaling s) {
  if (outW <= 0 || outH <= 0 || srcW <= 0 || srcH <= 0)
    return {0, 0, 0, 0};
  switch (s) {
  case Scaling::Stretch:
    return {0, 0, outW, outH};
  case Scaling::Fit:
    return fitViewport(outW, outH);
  case Scaling::Integer:
  default: {
    const PictureSize p = logicalPictureSize(srcW, srcH);
    if (const int k = integerScale(outW, outH, srcW, srcH); k >= 1)
      return centred(outW, outH, p.w * k, p.h * k);
    // Smaller than 1x: the largest box of the picture's shape.
    if (static_cast<long long>(outW) * p.h <= static_cast<long long>(outH) * p.w)
      return centred(outW, outH, outW,
                     std::max(1, static_cast<int>(static_cast<long long>(outW) * p.h / p.w)));
    return centred(outW, outH,
                   std::max(1, static_cast<int>(static_cast<long long>(outH) * p.w / p.h)), outH);
  }
  }
}

} // namespace ps1::gpu
