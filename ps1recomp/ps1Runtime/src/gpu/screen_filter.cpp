#include "runtime/gpu/screen_filter.h"
#include "runtime/gpu/widescreen.h"
#include "runtime/gpu/frame_pacing.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fmt/format.h>
#include <toml.hpp>

namespace ps1::gpu {

namespace {

constexpr const char *kNames[] = {"none", "bilinear", "scanlines", "crt", "lcd"};
static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<size_t>(ScreenFilter::Count));
constexpr const char *kSignalNames[] = {"rgb", "component", "svideo", "composite", "rf"};
static_assert(sizeof(kSignalNames) / sizeof(kSignalNames[0]) ==
              static_cast<size_t>(VideoSignal::Count));

std::string lower(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

} // namespace

FilterSettings &filterSettings() {
  static FilterSettings s;
  return s;
}

const char *screenFilterName(ScreenFilter f) {
  const int i = static_cast<int>(f);
  return i >= 0 && i < static_cast<int>(ScreenFilter::Count) ? kNames[i] : "none";
}

bool parseScreenFilter(std::string_view name, ScreenFilter &out) {
  const std::string n = lower(name);
  if (n == "sharp" || n == "off" || n == "default") {
    out = ScreenFilter::None;
    return true;
  }
  for (int i = 0; i < static_cast<int>(ScreenFilter::Count); ++i)
    if (n == kNames[i]) {
      out = static_cast<ScreenFilter>(i);
      return true;
    }
  return false;
}

ScreenFilter cycleScreenFilter(ScreenFilter f, int step) {
  const int n = static_cast<int>(ScreenFilter::Count);
  return static_cast<ScreenFilter>(((static_cast<int>(f) + step) % n + n) % n);
}

const char *videoSignalName(VideoSignal s) {
  const int i = static_cast<int>(s);
  return i >= 0 && i < static_cast<int>(VideoSignal::Count) ? kSignalNames[i] : "rgb";
}

bool parseVideoSignal(std::string_view name, VideoSignal &out) {
  const std::string n = lower(name);
  if (n == "rca" || n == "av") {
    out = VideoSignal::Composite;
    return true;
  }
  if (n == "s-video") {
    out = VideoSignal::SVideo;
    return true;
  }
  if (n == "ypbpr") {
    out = VideoSignal::Component;
    return true;
  }
  for (int i = 0; i < static_cast<int>(VideoSignal::Count); ++i)
    if (n == kSignalNames[i]) {
      out = static_cast<VideoSignal>(i);
      return true;
    }
  return false;
}

VideoSignal cycleVideoSignal(VideoSignal s, int step) {
  const int n = static_cast<int>(VideoSignal::Count);
  return static_cast<VideoSignal>(((static_cast<int>(s) + step) % n + n) % n);
}

const char *ditherModeName(DitherMode m) {
  switch (m) {
  case DitherMode::On: return "on";
  case DitherMode::Off: return "off";
  default: return "auto";
  }
}

bool parseOnOff(std::string_view name, bool &out) {
  const std::string n = lower(name);
  if (n == "on" || n == "true" || n == "1" || n == "yes") {
    out = true;
    return true;
  }
  if (n == "off" || n == "false" || n == "0" || n == "no") {
    out = false;
    return true;
  }
  return false;
}

const char *ditherStyleName(DitherStyle s) {
  switch (s) {
  case DitherStyle::HighRes: return "high_res";
  default: return "original";
  }
}

bool parseDitherStyle(std::string_view name, DitherStyle &out) {
  std::string n = lower(name);
  std::replace(n.begin(), n.end(), '-', '_');
  // Retired choice: a settings file from before it was removed.
  if (n == "true_gradient" || n == "true_colour" || n == "true_color") {
    out = DitherStyle::Original;
    return true;
  }
  for (int i = 0; i < static_cast<int>(DitherStyle::Count); ++i)
    if (n == ditherStyleName(static_cast<DitherStyle>(i))) {
      out = static_cast<DitherStyle>(i);
      return true;
    }
  return false;
}

bool parseDitherMode(std::string_view name, DitherMode &out) {
  if (lower(name) == "auto") {
    out = DitherMode::Auto;
    return true;
  }
  bool on = false;
  if (!parseOnOff(name, on))
    return false;
  out = on ? DitherMode::On : DitherMode::Off;
  return true;
}

int applyDisplayToml(std::string_view text, FilterSettings &s, std::vector<std::string> &errors) {
  toml::value doc;
  try {
    doc = toml::parse_str(std::string(text));
  } catch (const std::exception &e) {
    errors.push_back(e.what());
    return 0;
  }
  if (!doc.contains("display") || !doc.at("display").is_table())
    return 0;
  int applied = 0;
  // "dithering" sets true_color and dither too: applied after the loop, so
  // it wins over them whatever order the table iterates in.
  bool haveStyle = false;
  DitherStyle style = DitherStyle::Original;
  for (const auto &[name, v] : doc.at("display").as_table()) {
    const std::string where = "[display] " + name;
    if (name == "filter") {
      ScreenFilter f;
      if (!v.is_string() || !parseScreenFilter(v.as_string(), f)) {
        errors.push_back(fmt::format(
            "{}: expected \"none\", \"bilinear\", \"scanlines\", \"crt\" or \"lcd\"", where));
        continue;
      }
      s.set(f);
    } else if (name == "signal") {
      VideoSignal sig;
      if (!v.is_string() || !parseVideoSignal(v.as_string(), sig)) {
        errors.push_back(fmt::format(
            "{}: expected \"rgb\", \"component\", \"svideo\", \"composite\" or \"rf\"",
            where));
        continue;
      }
      s.setSignal(sig);
    } else if (name == "mode") {
      WindowMode m;
      if (!v.is_string() || !parseWindowMode(v.as_string(), m)) {
        errors.push_back(fmt::format("{}: expected \"fullscreen\" or \"windowed\"", where));
        continue;
      }
      s.setWindowMode(m);
    } else if (name == "scaling") {
      Scaling sc;
      if (!v.is_string() || !parseScaling(v.as_string(), sc)) {
        errors.push_back(
            fmt::format("{}: expected \"integer\" or \"fit\"", where));
        continue;
      }
      s.setScaling(sc);
    } else if (name == "black_frame_insertion") {
      BfiMode m;
      if (!v.is_string() || !parseBfiMode(v.as_string(), m)) {
        errors.push_back(fmt::format("{}: expected \"off\", \"full\" or \"beam\"", where));
        continue;
      }
      s.bfi.store(static_cast<int>(m), std::memory_order_relaxed);
    } else if (name == "bfi_ratio") {
      // Retired (Full frame is always half lit, half black): older settings
      // files may still have it.
    } else if (name == "bfi_boost") {
      if (!v.is_integer() || (v.as_integer() != 0 && v.as_integer() != 25 && v.as_integer() != 50)) {
        errors.push_back(fmt::format("{}: expected 0, 25 or 50 (percent)", where));
        continue;
      }
      s.bfiBoost.store(static_cast<int>(v.as_integer()), std::memory_order_relaxed);
    } else if (name == "frame_cap") {
      int cap = -1;
      if (v.is_string() && v.as_string() == "display")
        cap = 0;
      else if (v.is_integer())
        cap = static_cast<int>(v.as_integer());
      if (cap < 0 || snapFrameCap(cap) != cap) {
        errors.push_back(fmt::format("{}: expected \"display\", 60, 90, 120, 144 or 240", where));
        continue;
      }
      s.frameCap.store(cap, std::memory_order_relaxed);
    } else if (name == "classic_framerate") {
      if (!v.is_boolean()) {
        errors.push_back(fmt::format("{}: expected true or false", where));
        continue;
      }
      s.classicFramerate.store(v.as_boolean(), std::memory_order_relaxed);
    } else if (name == "true_color" || name == "dither") {
      // Retired keys (older settings files): the Dithering setting replaces them.
    } else if (name == "dithering") {
      DitherStyle st;
      if (!v.is_string() || !parseDitherStyle(v.as_string(), st)) {
        errors.push_back(fmt::format(
            "{}: expected \"original\" or \"high_res\"", where));
        continue;
      }
      haveStyle = true;
      style = st;
    } else if (name == "texture_filtering") {
      const std::string g = v.is_string() ? v.as_string() : std::string();
      if (g != "off" && g != "bilinear") {
        errors.push_back(fmt::format("{}: expected \"off\" or \"bilinear\"", where));
        continue;
      }
      s.textureFilter.store(g == "bilinear", std::memory_order_relaxed);
    } else if (name == "geometry") {
      const std::string g = v.is_string() ? v.as_string() : std::string();
      // The menu shows these as Modern / Classic; both spellings are read,
      // and "clean" / "original" stay what is written (older builds read it).
      if (g != "clean" && g != "original" && g != "modern" && g != "classic") {
        errors.push_back(fmt::format("{}: expected \"clean\" or \"original\"", where));
        continue;
      }
      s.preciseGeometry.store(g == "clean" || g == "modern", std::memory_order_relaxed);
    } else if (name == "internal_resolution") {
      if (!v.is_integer() || v.as_integer() < 1 || v.as_integer() > 4) {
        errors.push_back(fmt::format("{}: expected 1, 2, 3 or 4", where));
        continue;
      }
      s.internalRes.store(static_cast<int>(v.as_integer()), std::memory_order_relaxed);
    } else if (name == "downsample") {
      bool on = false;
      if (v.is_boolean())
        on = v.as_boolean();
      else if (!v.is_string() || !parseOnOff(v.as_string(), on)) {
        errors.push_back(fmt::format("{}: expected true or false", where));
        continue;
      }
      s.downsample.store(on, std::memory_order_relaxed);
    } else if (name == "renderer") {
      const std::string r = v.is_string() ? v.as_string() : std::string();
      if (r != "gpu" && r != "cpu") {
        errors.push_back(fmt::format("{}: expected \"gpu\" or \"cpu\"", where));
        continue;
      }
      s.gpuRenderer.store(r == "gpu", std::memory_order_relaxed);
    } else if (name == "aspect_ratio") {
      AspectRatio a;
      if (!v.is_string() || !parseAspect(v.as_string(), a)) {
        errors.push_back(
            fmt::format("{}: expected \"4:3\", \"16:9\", \"16:10\" or \"21:9\"", where));
        continue;
      }
      s.aspectRatio.store(static_cast<int>(a), std::memory_order_relaxed);
    } else if (name == "brightness" || name == "gamma") {
      const double d = v.is_floating() ? v.as_floating()
                       : v.is_integer() ? static_cast<double>(v.as_integer())
                                        : std::nan("");
      const bool b = name == "brightness";
      if (!(d >= (b ? kBrightnessMin : kGammaMin) && d <= (b ? kBrightnessMax : kGammaMax))) {
        errors.push_back(b ? fmt::format("{}: expected a number from -1 to 1", where)
                           : fmt::format("{}: expected a number from 0.5 to 2", where));
        continue;
      }
      (b ? s.brightness : s.gamma).store(static_cast<float>(d), std::memory_order_relaxed);
    } else if (name == "cutscenes_4_3") {
      bool on = true;
      if (v.is_boolean())
        on = v.as_boolean();
      else if (!v.is_string() || !parseOnOff(v.as_string(), on)) {
        errors.push_back(fmt::format("{}: expected \"on\" or \"off\"", where));
        continue;
      }
      s.cutscene43.store(on, std::memory_order_relaxed);
    } else if (name == "overscan") {
      bool on = false;
      if (v.is_boolean())
        on = v.as_boolean();
      else if (!v.is_string() || !parseOnOff(v.as_string(), on)) {
        errors.push_back(fmt::format("{}: expected \"on\" or \"off\"", where));
        continue;
      }
      s.overscan.store(on, std::memory_order_relaxed);
    } else if (name == "scanline_strength" || name == "crt_curvature" || name == "crt_glow") {
      const double d = v.is_floating() ? v.as_floating()
                       : v.is_integer() ? static_cast<double>(v.as_integer())
                                        : -1.0;
      if (!(d >= 0 && d <= 1)) {
        errors.push_back(fmt::format("{}: expected a number from 0 to 1", where));
        continue;
      }
      (name == "crt_curvature" ? s.crtCurvature
       : name == "crt_glow"    ? s.crtGlow
                               : s.scanlineStrength)
          .store(static_cast<float>(d), std::memory_order_relaxed);
    } else if (name == "texture_pack" || name == "texture_packs" || name == "texture_pack_order") {
      // A pack folder's name (runtime/gpu/texture_replace.h); main_host
      // reads it.
      if (!v.is_string()) {
        errors.push_back(fmt::format("{}: expected a pack name", where));
        continue;
      }
    } else {
      errors.push_back(fmt::format("{}: unknown setting", where));
      continue;
    }
    ++applied;
  }
  if (haveStyle)
    s.setDitherStyle(style);
  return applied;
}

float crtAfterglowDecay(float glow) {
  const float g = clampUnit(glow);
  // In linear light a pixel keeps 0.35 x the glow amount of its light per
  // picture (a short trail); the presenters keep gamma-encoded colour.
  return g > 0.0f ? std::pow(0.35f * g, 1.0f / 2.2f) : 0.0f;
}

float clampUnit(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }

float clampBrightness(float v) {
  return std::isnan(v) ? 0.0f : std::clamp(v, kBrightnessMin, kBrightnessMax);
}
float clampGamma(float v) { return std::isnan(v) ? 1.0f : std::clamp(v, kGammaMin, kGammaMax); }
float brightnessGain(float brightness) {
  const float b = clampBrightness(brightness);
  return b == 0.0f ? 1.0f : std::exp2(b);
}
float gammaExponent(float gamma) {
  const float g = clampGamma(gamma);
  return g == 1.0f ? 1.0f : 1.0f / g;
}
float adjustChannel(float c, float brightness, float gamma) {
  const float gain = brightnessGain(brightness), e = gammaExponent(gamma);
  if (gain == 1.0f && e == 1.0f)
    return c;
  return std::pow(clampUnit(c * gain), e);
}
float stepTenthsIn(float v, int steps, float lo, float hi) {
  const int tenths = static_cast<int>(std::lround(std::clamp(v, lo, hi) * 10.0f)) + steps;
  return static_cast<float>(std::clamp(tenths, static_cast<int>(std::lround(lo * 10.0f)),
                                       static_cast<int>(std::lround(hi * 10.0f)))) /
         10.0f;
}

float stepGlow(float v, int steps) {
  const int n = static_cast<int>(std::lround(clampUnit(v) * 20.0f)) + steps;
  return static_cast<float>(std::clamp(n, 0, 20)) / 20.0f;
}

float stepTenths(float v, int steps) {
  const int tenths = static_cast<int>(std::lround(clampUnit(v) * 10.0f)) + steps;
  return static_cast<float>(std::clamp(tenths, 0, 10)) / 10.0f;
}

std::string FilterShot::name() const {
  std::string n = screenFilterName(filter);
  if (crtCurvature >= 0.0f)
    n += fmt::format("-c{:g}", crtCurvature);
  if (crtGlow >= 0.0f)
    n += fmt::format("-g{:g}", crtGlow);
  if (signal >= 0)
    n += fmt::format("+{}", videoSignalName(static_cast<VideoSignal>(signal)));
  return n;
}

FilterParams FilterShot::params(const FilterParams &base) const {
  FilterParams p = base;
  p.filter = filter;
  if (crtCurvature >= 0.0f)
    p.crtCurvature = crtCurvature;
  if (crtGlow >= 0.0f)
    p.crtGlow = crtGlow;
  if (signal >= 0)
    p.signal = static_cast<VideoSignal>(signal);
  return p;
}

std::vector<VideoSignal> parseVideoSignalList(std::string_view list,
                                              std::vector<std::string> &errors) {
  std::vector<VideoSignal> out;
  size_t start = 0;
  while (start <= list.size()) {
    size_t end = list.find(',', start);
    if (end == std::string_view::npos)
      end = list.size();
    std::string_view item = list.substr(start, end - start);
    start = end + 1;
    while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front())))
      item.remove_prefix(1);
    while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back())))
      item.remove_suffix(1);
    if (item.empty())
      continue;
    VideoSignal sig;
    std::vector<VideoSignal> add;
    if (lower(item) == "all")
      for (int i = 0; i < static_cast<int>(VideoSignal::Count); ++i)
        add.push_back(static_cast<VideoSignal>(i));
    else if (parseVideoSignal(item, sig))
      add.push_back(sig);
    else
      errors.push_back(fmt::format("unknown video signal \"{}\"", item));
    for (VideoSignal a : add)
      if (std::find(out.begin(), out.end(), a) == out.end())
        out.push_back(a);
  }
  return out;
}

std::vector<FilterShot> parseScreenFilterList(std::string_view list,
                                              std::vector<std::string> &errors) {
  std::vector<FilterShot> out;
  size_t start = 0;
  while (start <= list.size()) {
    size_t end = list.find(',', start);
    if (end == std::string_view::npos)
      end = list.size();
    std::string_view item = list.substr(start, end - start);
    while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front())))
      item.remove_prefix(1);
    while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back())))
      item.remove_suffix(1);
    start = end + 1;
    if (item.empty())
      continue;
    // "crt@0.5": a curvature of its own (CRT only); "crt@0.5:1" a phosphor
    // glow too.
    float curvature = -1.0f, glow = -1.0f;
    if (const size_t at = item.find('@'); at != std::string_view::npos) {
      std::string num(item.substr(at + 1)), glowNum;
      if (const size_t colon = num.find(':'); colon != std::string::npos) {
        glowNum = num.substr(colon + 1);
        num = num.substr(0, colon);
      }
      char *stop = nullptr;
      const float c = std::strtof(num.c_str(), &stop);
      bool ok = !num.empty() && *stop == '\0' && c >= 0.0f && c <= 1.0f;
      float g = -1.0f;
      if (ok && !glowNum.empty()) {
        g = std::strtof(glowNum.c_str(), &stop);
        ok = *stop == '\0' && g >= 0.0f && g <= 1.0f;
      }
      item = item.substr(0, at);
      ScreenFilter f;
      if (!ok || !parseScreenFilter(item, f) || f != ScreenFilter::Crt) {
        errors.push_back(fmt::format("bad screen filter shot \"{}@{}{}{}\" (crt@<0..1>[:<0..1>])",
                                     item, num, glowNum.empty() ? "" : ":", glowNum));
        continue;
      }
      curvature = c;
      glow = g;
    }
    ScreenFilter f;
    if (lower(item) == "all" && curvature < 0.0f) {
      for (int i = 0; i < static_cast<int>(ScreenFilter::Count); ++i)
        out.push_back({static_cast<ScreenFilter>(i)});
    } else if (parseScreenFilter(item, f)) {
      out.push_back({f, curvature, -1, glow});
    } else {
      errors.push_back(fmt::format("unknown screen filter \"{}\"", item));
    }
  }
  // Each shot once, in list order.
  std::vector<FilterShot> unique;
  for (const FilterShot &s : out)
    if (std::none_of(unique.begin(), unique.end(), [&](const FilterShot &u) {
          return u.filter == s.filter && u.crtCurvature == s.crtCurvature &&
                 u.crtGlow == s.crtGlow && u.signal == s.signal;
        }))
      unique.push_back(s);
  return unique;
}

} // namespace ps1::gpu
