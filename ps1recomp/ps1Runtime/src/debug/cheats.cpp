#include "runtime/debug/cheats.h"

#include <fmt/format.h>
#include <toml.hpp>

namespace ps1::debug {

namespace {

bool isRam(uint32_t a) {
  const uint32_t phys = a & 0x1FFFFFFFu;
  const uint32_t seg = a & 0xE0000000u;
  return phys < 0x00200000u && (seg == 0x00000000u || seg == 0x80000000u || seg == 0xA0000000u);
}

} // namespace

Cheats Cheats::fromToml(const std::string &text, std::vector<std::string> &errors) {
  Cheats out;
  toml::value doc;
  try {
    doc = toml::parse_str(text);
  } catch (const std::exception &e) {
    errors.push_back(e.what());
    return out;
  }
  if (!doc.contains("debug") || !doc.at("debug").is_table() ||
      !doc.at("debug").contains("cheats"))
    return out;
  const auto &arr = doc.at("debug").at("cheats");
  if (!arr.is_array()) {
    errors.push_back("[debug] cheats: expected [[debug.cheats]] tables");
    return out;
  }
  int index = 0;
  for (const auto &t : arr.as_array()) {
    ++index;
    try {
      Cheat c;
      c.name = t.at("name").as_string();
      if (t.contains("about"))
        c.about = t.at("about").as_string();
      if (t.contains("pointer"))
        for (const auto &p : t.at("pointer").as_array())
          c.pointer.push_back(static_cast<uint32_t>(p.as_integer()));
      c.offset = static_cast<uint32_t>(t.at("offset").as_integer());
      c.size = t.contains("size") ? static_cast<int>(t.at("size").as_integer()) : 4;
      if (c.size != 1 && c.size != 2 && c.size != 4)
        throw std::runtime_error("size must be 1, 2 or 4");
      const bool hasCopy = t.contains("copy"), hasValue = t.contains("value");
      if (hasCopy == hasValue)
        throw std::runtime_error("needs exactly one of `copy` and `value`");
      if (hasCopy) {
        c.copy = true;
        c.from = static_cast<uint32_t>(t.at("copy").as_integer());
      } else {
        c.value = static_cast<uint32_t>(t.at("value").as_integer());
      }
      if (c.pointer.empty() && !isRam(c.offset))
        throw std::runtime_error("offset is not a RAM address");
      out.cheats_.push_back(std::move(c));
    } catch (const std::exception &e) {
      errors.push_back(fmt::format("[[debug.cheats]] #{}: {}", index, e.what()));
    }
  }
  return out;
}

std::vector<std::string> Cheats::enable(const std::string &names) {
  std::vector<std::string> unknown;
  std::size_t pos = 0;
  while (pos <= names.size()) {
    std::size_t comma = names.find(',', pos);
    if (comma == std::string::npos)
      comma = names.size();
    const std::string n = names.substr(pos, comma - pos);
    pos = comma + 1;
    if (n.empty())
      continue;
    bool found = false;
    for (auto &c : cheats_)
      if (n == "all" || c.name == n) {
        c.enabled = true;
        found = true;
      }
    if (!found)
      unknown.push_back(n);
  }
  return unknown;
}

void Cheats::setEnabled(const std::string &name, bool on) {
  for (auto &c : cheats_)
    if (c.name == name)
      c.enabled = on;
}

bool Cheats::anyEnabled() const {
  for (const auto &c : cheats_)
    if (c.enabled)
      return true;
  return false;
}

int Cheats::apply(const Read &read, const Write &write) const {
  int wrote = 0;
  for (const auto &c : cheats_) {
    if (!c.enabled)
      continue;
    uint32_t base = 0;
    bool ok = true;
    for (uint32_t step : c.pointer) {
      const uint32_t at = base + step;
      if (!isRam(at)) {
        ok = false;
        break;
      }
      base = read(at, 4);
    }
    if (!ok || (!c.pointer.empty() && !isRam(base)))
      continue;
    const uint32_t target = base + c.offset;
    if (!isRam(target) || (c.copy && !isRam(base + c.from)))
      continue;
    const uint32_t v = c.copy ? read(base + c.from, c.size) : c.value;
    if (read(target, c.size) != v) {
      write(target, c.size, v);
      ++wrote;
    }
  }
  return wrote;
}

} // namespace ps1::debug
