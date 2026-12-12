// Release selection and per-release address table (runtime/release.h).

#include "runtime/release.h"

#include <fmt/format.h>
#include <toml.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ps1::release {
namespace {

struct Known {
  const char *serial, *id, *name, *video, *language;
};
// configs/vagrant_story_dumps.toml has their redump hashes.
constexpr Known kKnown[] = {
    {"SLUS-01040", "us", "Vagrant Story (USA)", "ntsc", "en"},
    {"SLES-02754", "eu", "Vagrant Story (Europe)", "pal", "en"},
    {"SLES-02755", "fr", "Vagrant Story (France)", "pal", "fr"},
    {"SLES-02756", "de", "Vagrant Story (Germany)", "pal", "de"},
    {"SLPS-02377", "jp", "Vagrant Story (Japan)", "ntsc", "ja"},
    // Same disc as SLPS-02377 (redump: one hash for all four editions).
    {"SLPS-91457", "jp", "Vagrant Story (Japan)", "ntsc", "ja"},
    {"SLPM-87393", "jp", "Vagrant Story (Japan)", "ntsc", "ja"},
    {"SCPS-45486", "jp", "Vagrant Story (Japan)", "ntsc", "ja"},
};

Info g_info;
std::unordered_map<std::string, uint32_t> g_addrs;
std::unordered_set<std::string> g_hooks;

const Known *find(const std::string &serial) {
  for (const auto &k : kKnown)
    if (serial == k.serial)
      return &k;
  return nullptr;
}

uint32_t parseAddr(const toml::value &v) {
  if (v.is_integer())
    return static_cast<uint32_t>(v.as_integer());
  if (v.is_string())
    return static_cast<uint32_t>(std::stoul(v.as_string(), nullptr, 0));
  throw std::runtime_error("expected an address");
}

} // namespace

void reset() {
  g_info = Info{};
  g_addrs.clear();
  g_hooks.clear();
}

bool loadTable(const std::string &serial, const std::string &text, std::string &err) {
  g_addrs.clear();
  g_hooks.clear();
  g_info.tableLoaded = false;
  try {
    const auto doc = toml::parse_str(text);
    if (doc.contains("release")) {
      const auto &r = doc.at("release");
      const auto s = toml::find_or<std::string>(r, "serial", "");
      if (!s.empty() && s != serial) {
        err = fmt::format("the table is for {}, not {}", s, serial);
        return false;
      }
    }
    if (doc.contains("addresses"))
      for (const auto &[k, v] : doc.at("addresses").as_table())
        g_addrs[k] = parseAddr(v);
    if (doc.contains("entry_hooks"))
      for (const auto &h : doc.at("entry_hooks").as_array())
        g_hooks.insert(h.at("name").as_string());
  } catch (const std::exception &e) {
    g_addrs.clear();
    g_hooks.clear();
    err = e.what();
    return false;
  }
  g_info.tableLoaded = true;
  return true;
}

bool select(const std::string &serial, const std::string &generatedDir, std::string &err) {
  reset();
  g_info.serial = serial;
  if (const Known *k = find(serial)) {
    g_info.id = k->id;
    g_info.name = k->name;
    g_info.video = k->video;
    g_info.language = k->language;
  }
  // A serial that isn't a Vagrant Story release (another game on this
  // runtime) is not gated: only the known non-base releases are.
  g_info.base = serial.empty() || serial == kBaseSerial || !find(serial);
  if (g_info.base)
    return true;
  // The four Japanese serials share one disc: one table, under SLPS-02377.
  const std::string tableSerial = g_info.id == "jp" ? "SLPS-02377" : serial;
  const auto path = std::filesystem::path(generatedDir) / (tableSerial + ".toml");
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    err = fmt::format("no address table {} (tools/port_release.py {})", path.string(),
                      tableSerial);
    return false;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  if (!loadTable(tableSerial, ss.str(), err))
    return false;
  g_info.table = path.string();
  return true;
}

const Info &current() { return g_info; }

bool isBase() { return g_info.base; }

uint32_t addr(const char *name, uint32_t usAddr) {
  if (g_info.base)
    return usAddr;
  auto it = g_addrs.find(name);
  return it == g_addrs.end() ? 0u : it->second;
}

uint32_t at(const char *module, uint32_t usAddr) {
  if (g_info.base)
    return usAddr;
  char key[48];
  std::snprintf(key, sizeof key, "%s:0x%08X", module, static_cast<unsigned>(usAddr));
  auto it = g_addrs.find(key);
  return it == g_addrs.end() ? 0u : it->second;
}

uint32_t port(uint32_t usAddr) {
  if (g_info.base)
    return usAddr;
  char suffix[16];
  std::snprintf(suffix, sizeof suffix, ":0x%08X", static_cast<unsigned>(usAddr));
  for (const auto &[k, v] : g_addrs)
    if (k.size() > 11 && k.compare(k.size() - 11, 11, suffix) == 0)
      return v;
  return 0;
}

bool allPorted(const char *module, std::initializer_list<uint32_t> usAddrs) {
  for (const uint32_t a : usAddrs)
    if (!at(module, a))
      return false;
  return true;
}

uint32_t scriptAddr(uint32_t usAddr, const char **unported) {
  struct Marker {
    const char *name;
    uint32_t us;
  };
  static constexpr Marker kMarkers[] = {
      {"vs.menu_state", 0x800F51C0},     {"vs.control_mode", 0x800F196C},
      {"vs.submenu_cursor", 0x800F4E70}, {"vs.zone_id", 0x800F1880},
      {"vs.arts_learned", 0x80060040},
  };
  if (unported)
    *unported = nullptr;
  // Struct members the game never addresses on their own: a ported base
  // plus the member's offset (the layouts match across releases).
  struct Member {
    uint32_t us, base;
    const char *name;
  };
  static constexpr Member kMembers[] = {
      {0x800F18B4, 0x800F1880, "zoneContext.mapId"},
      {0x8006002A, 0x80060020, "vs_main_settings.monoSound"},
      {0x8006002B, 0x80060020, "vs_main_settings.vibrationOn"},
      {0x80061064, 0x80060168, "vs_main_inventory.misc[63].id"},
  };
  if (g_info.base)
    return usAddr;
  for (const auto &m : kMarkers)
    if (m.us == usAddr) {
      if (const uint32_t a = addr(m.name, m.us))
        return a;
      if (unported)
        *unported = m.name;
      return usAddr;
    }
  for (const auto &m : kMembers)
    if (m.us == usAddr) {
      if (const uint32_t b = port(m.base))
        return b + (m.us - m.base);
      if (unported)
        *unported = m.name;
      return usAddr;
    }
  // Any other address a [groups] table ported ([groups.script_markers]).
  if (const uint32_t a = port(usAddr))
    return a;
  return usAddr;
}

bool hookAllowed(const std::string &name) { return g_info.base || g_hooks.count(name) != 0; }

const char *languageOf(const std::string &serial) {
  const Known *k = find(serial);
  return k ? k->language : "";
}

} // namespace ps1::release
