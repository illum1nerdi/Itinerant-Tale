#include "runtime/gpu/display_layout.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>

namespace ps1::gpu {

namespace {

constexpr const char *kScalingNames[] = {"integer", "fit"};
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
  if (n == "aspect" || n == "4:3" || n == "fill" || n == "stretch") {
    out = Scaling::Fit;
    return true;
  }
  for (int i = 0; i < static_cast<int>(Scaling::Count); ++i)
    if (n == kScalingNames[i]) {
      out = static_cast<Scaling>(i);
      return true;
    }
  return false;
}

bool isRetiredStretch(std::string_view name) { return lower(name) == "stretch"; }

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

PictureSize logicalPictureSize(int srcW, int srcH, bool interlaced) {
  // GPU clocks per pixel for each horizontal resolution; 320 (8) is the base.
  int w = srcW;
  switch (srcW) {
  case 256: w = 320; break; // 256 * 10 / 8
  case 368: w = 322; break; // 368 * 7 / 8
  case 512: w = 320; break; // 512 * 5 / 8
  case 640: w = 320; break; // 640 * 4 / 8
  default: break;
  }
  // 480-line modes are interlaced: two fields of half-height lines (the
  // display range can crop them, e.g. to 448).
  const int h = interlaced ? (srcH + 1) / 2 : srcH;
  return {w, h};
}

PictureSize scaleEnvelope(const PictureSize &logical) {
  return {std::max(320, logical.w), std::max(240, logical.h)};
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

int integerScale(int outW, int outH, int srcW, int srcH, bool interlaced) {
  const PictureSize p = logicalPictureSize(srcW, srcH, interlaced);
  if (outW <= 0 || outH <= 0 || p.w <= 0 || p.h <= 0)
    return 0;
  const PictureSize e = scaleEnvelope(p);
  return std::min(outW / e.w, outH / e.h);
}

Viewport layoutPicture(int outW, int outH, int srcW, int srcH, bool interlaced, Scaling s,
                       int boxW) {
  if (outW <= 0 || outH <= 0 || srcW <= 0 || srcH <= 0)
    return {0, 0, 0, 0};
  const PictureSize p = logicalPictureSize(srcW, srcH, interlaced);
  switch (s) {
  case Scaling::Fit: {
    if (boxW <= 320)
      return fitViewport(outW, outH);
    // The largest box of the wide shape (4:3 widened by boxW / 320); the
    // picture spans its own share of it: a 4:3 picture 320 of boxW columns.
    const int64_t bw = std::max({boxW, p.w, 320});
    int64_t vh = outH;
    if (vh * 4 * bw > static_cast<int64_t>(outW) * 3 * 320)
      vh = static_cast<int64_t>(outW) * 3 * 320 / (4 * bw);
    const int64_t pw = std::max(p.w, 320);
    const int64_t vw = vh * 4 * pw / (3 * 320);
    return centred(outW, outH, std::clamp(static_cast<int>(vw), 1, outW),
                   std::clamp(static_cast<int>(vh), 1, outH));
  }
  case Scaling::Integer:
  default: {
    PictureSize e = scaleEnvelope(p);
    e.w = std::max(e.w, boxW);
    if (const int k = std::min(outW / e.w, outH / e.h); k >= 1)
      return centred(outW, outH, p.w * k, p.h * k);
    // Smaller than the envelope at 1x: shrink the envelope to fit (keeping
    // its shape), and the picture by the same fraction.
    const double f = std::min(static_cast<double>(outW) / e.w, static_cast<double>(outH) / e.h);
    return centred(outW, outH, std::clamp(static_cast<int>(p.w * f), 1, outW),
                   std::clamp(static_cast<int>(p.h * f), 1, outH));
  }
  }
}

Overscan overscanCrop(int logicalW, int boxW) {
  Overscan o;
  o.t = o.b = kOverscanLines;
  // A wide picture fills the wide box: only top and bottom go.
  if (!(boxW > 320 && logicalW > 320))
    o.l = o.r = kOverscanSide;
  return o;
}

PictureLayout layoutPictureOverscan(int outW, int outH, int srcW, int srcH, bool interlaced,
                                    Scaling s, int boxW, bool overscan) {
  PictureLayout L;
  if (!overscan) {
    L.vp = L.full = layoutPicture(outW, outH, srcW, srcH, interlaced, s, boxW);
    return L;
  }
  L.vp = L.full = {0, 0, 0, 0};
  if (outW <= 0 || outH <= 0 || srcW <= 0 || srcH <= 0)
    return L;
  const PictureSize p = logicalPictureSize(srcW, srcH, interlaced);
  const Overscan o = overscanCrop(p.w, boxW);
  const int vw = p.w - o.l - o.r, vh = p.h - o.t - o.b;
  if (vw <= 0 || vh <= 0 || p.w <= 0 || p.h <= 0)
    return L;
  // The envelope the scale is chosen for: the box's visible width (a wide
  // box keeps its sides) and at least 216 lines (224 less the crop), so a
  // 4:3 and a wide picture, or 224 and 216 lines, share one scale.
  const int boxVisW = boxW > 320 ? boxW : 320 - o.l - o.r;
  const int ew = std::max(boxVisW, vw);
  const int eh = std::max(224 - o.t - o.b, vh);
  double f = std::min(static_cast<double>(outW) / ew, static_cast<double>(outH) / eh);
  if (s != Scaling::Fit && f >= 1.0)
    f = std::floor(f);
  const int w = std::clamp(static_cast<int>(vw * f), 1, outW);
  const int h = std::clamp(static_cast<int>(vh * f), 1, outH);
  L.vp = centred(outW, outH, w, h);
  // The whole picture at that scale, placed so its visible part is vp.
  const double sx = static_cast<double>(w) / vw, sy = static_cast<double>(h) / vh;
  L.full = {L.vp.x - static_cast<int>(std::lround(o.l * sx)),
            L.vp.y - static_cast<int>(std::lround(o.t * sy)),
            static_cast<int>(std::lround(p.w * sx)), static_cast<int>(std::lround(p.h * sy))};
  L.crop[0] = static_cast<float>(o.l) / p.w;
  L.crop[1] = static_cast<float>(o.t) / p.h;
  L.crop[2] = static_cast<float>(vw) / p.w;
  L.crop[3] = static_cast<float>(vh) / p.h;
  return L;
}

WindowSize chooseWindowSize(double userScale, double dpiScale, int areaW, int areaH) {
  userScale = std::max(0.25, userScale);
  dpiScale = std::max(1.0, dpiScale);
  if (dpiScale < 1.01) {
    int w = static_cast<int>(800 * userScale), h = static_cast<int>(600 * userScale);
    if (areaW > 0 && areaH > 0) {
      const double fit =
          std::min({1.0, static_cast<double>(areaW) / w, static_cast<double>(areaH) / h});
      w = static_cast<int>(w * fit);
      h = static_cast<int>(h * fit);
    }
    return {std::max(w, 1), std::max(h, 1)};
  }
  // 800x600 is 2.5 multiples of the 320x240 envelope.
  int k = std::max(1, static_cast<int>(std::lround(userScale * 2.5 * dpiScale)));
  if (areaW > 0 && areaH > 0)
    while (k > 1 && (320 * k > areaW || 240 * k > areaH))
      --k;
  return {320 * k, 240 * k};
}

} // namespace ps1::gpu
