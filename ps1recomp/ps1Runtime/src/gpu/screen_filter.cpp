#include "runtime/gpu/screen_filter.h"

#include <algorithm>
#include <cctype>
#include <fmt/format.h>
#include <toml.hpp>

namespace ps1::gpu {

namespace {

constexpr const char *kNames[] = {"none", "bilinear", "scanlines", "crt", "lcd"};
static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<size_t>(ScreenFilter::Count));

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
    } else if (name == "scanline_strength") {
      const double d = v.is_floating() ? v.as_floating()
                       : v.is_integer() ? static_cast<double>(v.as_integer())
                                        : -1.0;
      if (d < 0 || d > 1) {
        errors.push_back(fmt::format("{}: expected a number from 0 to 1", where));
        continue;
      }
      s.scanlineStrength.store(static_cast<float>(d), std::memory_order_relaxed);
    } else {
      errors.push_back(fmt::format("{}: unknown setting", where));
      continue;
    }
    ++applied;
  }
  return applied;
}

std::vector<ScreenFilter> parseScreenFilterList(std::string_view list,
                                                std::vector<std::string> &errors) {
  std::vector<ScreenFilter> out;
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
    if (!item.empty()) {
      ScreenFilter f;
      if (lower(item) == "all") {
        for (int i = 0; i < static_cast<int>(ScreenFilter::Count); ++i)
          out.push_back(static_cast<ScreenFilter>(i));
      } else if (parseScreenFilter(item, f)) {
        out.push_back(f);
      } else {
        errors.push_back(fmt::format("unknown screen filter \"{}\"", item));
      }
    }
    start = end + 1;
  }
  // Each filter once, in list order.
  std::vector<ScreenFilter> unique;
  for (ScreenFilter f : out)
    if (std::find(unique.begin(), unique.end(), f) == unique.end())
      unique.push_back(f);
  return unique;
}

} // namespace ps1::gpu
