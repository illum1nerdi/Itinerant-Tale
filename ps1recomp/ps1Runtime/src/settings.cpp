// ps1Runtime -- see runtime/settings.h.

#include "runtime/settings.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <system_error>

#include <fmt/format.h>
#include <toml.hpp>

namespace ps1 {

bool SettingsFile::load(std::string &err) {
  values_.clear();
  warnings_.clear();
  existed_ = false;
  std::error_code ec;
  if (path_.empty() || !std::filesystem::exists(path_, ec))
    return true;
  std::ifstream f(path_, std::ios::binary);
  if (!f) {
    err = fmt::format("{}: cannot be read", path_.string());
    return false;
  }
  existed_ = true;
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return loadText(text, err);
}

bool SettingsFile::loadText(const std::string &text, std::string &err) {
  values_.clear();
  warnings_.clear();
  try {
    std::istringstream in(text);
    const auto doc = toml::parse(in, path_.empty() ? "settings.toml" : path_.string());
    if (!doc.is_table())
      return true;
    for (const auto &[section, table] : doc.as_table()) {
      if (!table.is_table()) {
        warnings_.push_back(fmt::format("{}: not a [section]; skipped", section));
        continue;
      }
      for (const auto &[key, v] : table.as_table()) {
        if (v.is_boolean())
          values_[section][key] = v.as_boolean();
        else if (v.is_integer())
          values_[section][key] = static_cast<int64_t>(v.as_integer());
        else if (v.is_floating())
          values_[section][key] = static_cast<double>(v.as_floating());
        else if (v.is_string())
          values_[section][key] = std::string(v.as_string());
        else
          warnings_.push_back(fmt::format("[{}] {}: unsupported value type; skipped", section, key));
      }
    }
  } catch (const std::exception &e) {
    values_.clear();
    err = e.what();
    return false;
  }
  return true;
}

namespace {
std::string quote(const std::string &s) {
  std::string out = "\"";
  for (const char c : s) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\t': out += "\\t"; break;
    case '\r': out += "\\r"; break;
    default:
      if (static_cast<unsigned char>(c) < 0x20)
        out += fmt::format("\\u{:04X}", static_cast<unsigned>(c));
      else
        out += c;
    }
  }
  return out + "\"";
}

bool bareKey(const std::string &k) {
  if (k.empty())
    return false;
  for (const char c : k)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'))
      return false;
  return true;
}

std::string formatValue(const SettingsFile::Value &v) {
  if (const auto *b = std::get_if<bool>(&v))
    return *b ? "true" : "false";
  if (const auto *i = std::get_if<int64_t>(&v))
    return std::to_string(*i);
  if (const auto *d = std::get_if<double>(&v)) {
    if (!std::isfinite(*d))
      return "0.0";
    // Shortest text that reads back as the same double, always with a '.'
    // or exponent so TOML keeps it a float.
    std::string s = fmt::format("{}", *d);
    if (s.find_first_of(".eE") == std::string::npos)
      s += ".0";
    return s;
  }
  return quote(std::get<std::string>(v));
}
} // namespace

std::string SettingsFile::text() const {
  std::string out = "# Itinerant-Tale settings, written by the in-game menus (First Boot,\n"
                    "# Settings). Same sections and keys as controls.toml; a key here wins\n"
                    "# over controls.toml, and PS1_* variables and the command line win over\n"
                    "# both. Delete this file to see the First Boot menu again.\n";
  for (const auto &[section, table] : values_) {
    if (table.empty())
      continue;
    out += fmt::format("\n[{}]\n", bareKey(section) ? section : quote(section));
    for (const auto &[key, v] : table)
      out += fmt::format("{} = {}\n", bareKey(key) ? key : quote(key), formatValue(v));
  }
  return out;
}

bool SettingsFile::save(std::string &err) const {
  if (path_.empty()) {
    err = "no settings path";
    return false;
  }
  std::error_code ec;
  if (path_.has_parent_path())
    std::filesystem::create_directories(path_.parent_path(), ec);
  std::filesystem::path tmp = path_;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) {
      err = fmt::format("{}: cannot be written", tmp.string());
      return false;
    }
    const std::string t = text();
    f.write(t.data(), static_cast<std::streamsize>(t.size()));
    f.flush();
    if (!f) {
      err = fmt::format("{}: write failed", tmp.string());
      return false;
    }
  }
  std::filesystem::rename(tmp, path_, ec);
  if (ec) {
    // Some filesystems refuse a rename over an existing file.
    std::filesystem::remove(path_, ec);
    std::filesystem::rename(tmp, path_, ec);
    if (ec) {
      err = fmt::format("{}: {}", path_.string(), ec.message());
      return false;
    }
  }
  return true;
}

bool SettingsFile::has(const std::string &section, const std::string &key) const {
  return get(section, key).has_value();
}

std::optional<SettingsFile::Value> SettingsFile::get(const std::string &section,
                                                     const std::string &key) const {
  const auto s = values_.find(section);
  if (s == values_.end())
    return std::nullopt;
  const auto k = s->second.find(key);
  if (k == s->second.end())
    return std::nullopt;
  return k->second;
}

bool SettingsFile::getBool(const std::string &section, const std::string &key,
                           bool fallback) const {
  const auto v = get(section, key);
  if (!v)
    return fallback;
  if (const auto *b = std::get_if<bool>(&*v))
    return *b;
  return fallback;
}

double SettingsFile::getNumber(const std::string &section, const std::string &key,
                               double fallback) const {
  const auto v = get(section, key);
  if (!v)
    return fallback;
  if (const auto *d = std::get_if<double>(&*v))
    return *d;
  if (const auto *i = std::get_if<int64_t>(&*v))
    return static_cast<double>(*i);
  return fallback;
}

std::string SettingsFile::getString(const std::string &section, const std::string &key,
                                    const std::string &fallback) const {
  const auto v = get(section, key);
  if (!v)
    return fallback;
  if (const auto *s = std::get_if<std::string>(&*v))
    return *s;
  return fallback;
}

void SettingsFile::set(const std::string &section, const std::string &key, Value v) {
  values_[section][key] = std::move(v);
}

void SettingsFile::erase(const std::string &section, const std::string &key) {
  const auto s = values_.find(section);
  if (s == values_.end())
    return;
  s->second.erase(key);
  if (s->second.empty())
    values_.erase(s);
}

std::filesystem::path settingsPathFor(const std::filesystem::path &memcardDir,
                                      const char *envOverride) {
  if (envOverride && *envOverride)
    return envOverride;
  // "memcards/" (a trailing slash) has the folder itself as parent_path.
  std::filesystem::path dir = memcardDir;
  if (!dir.empty() && !dir.has_filename())
    dir = dir.parent_path();
  return dir.parent_path() / "settings.toml";
}

bool shouldShowFirstBoot(const FirstBootGate &g) {
  if (g.forced)
    return true;
  if (g.disabled || g.debug || g.scripted)
    return false;
  return !g.done;
}

} // namespace ps1
