#pragma once
// The texture packs the player has: every pack folder known, in priority
// order (first wins), and which are enabled (ROADMAP "Texture and model
// replacement", enabling and ordering packs). Pure logic, header only; the
// Settings > Video > Texture packs screen edits it, settings.toml stores it,
// and texrep::Controller::setPacks takes the enabled ones in order.
//
// settings.toml [display]:
//   texture_packs      = "a|b"      the enabled packs, highest priority first
//   texture_pack_order = "a|b|c"    every pack, in the player's order
// The older single `texture_pack = "a"` migrates: a is enabled and first.

#include <algorithm>
#include <string>
#include <vector>

namespace ps1::gpu::texrep {

struct PackList {
  std::vector<std::string> order; // every pack, highest priority first
  std::vector<std::string> on;    // the enabled ones (any order)

  bool isOn(const std::string &name) const {
    return std::find(on.begin(), on.end(), name) != on.end();
  }
  /// The enabled packs, highest priority first: what the controller loads.
  std::vector<std::string> active() const {
    std::vector<std::string> out;
    for (const std::string &n : order)
      if (isOn(n))
        out.push_back(n);
    return out;
  }
  /// Switches pack `i` on or off. False if there is no such row.
  bool toggle(int i) {
    if (i < 0 || i >= static_cast<int>(order.size()))
      return false;
    const auto it = std::find(on.begin(), on.end(), order[i]);
    if (it == on.end())
      on.push_back(order[i]);
    else
      on.erase(it);
    return true;
  }
  /// Moves pack `i` toward the top (d < 0) or the bottom (d > 0). Returns
  /// the new row, or -1 when it can't move that way.
  int move(int i, int d) {
    const int j = i + (d < 0 ? -1 : 1);
    if (i < 0 || i >= static_cast<int>(order.size()) || j < 0 || j >= static_cast<int>(order.size()))
      return -1;
    std::swap(order[i], order[j]);
    return j;
  }
  bool operator==(const PackList &) const = default;
};

constexpr char kPackSep = '|';

inline std::string joinPacks(const std::vector<std::string> &v) {
  std::string s;
  for (const std::string &n : v) {
    if (!s.empty())
      s += kPackSep;
    s += n;
  }
  return s;
}

inline std::vector<std::string> splitPacks(const std::string &s) {
  std::vector<std::string> out;
  size_t p = 0;
  while (p <= s.size()) {
    size_t q = s.find(kPackSep, p);
    if (q == std::string::npos)
      q = s.size();
    if (q > p)
      out.push_back(s.substr(p, q - p));
    p = q + 1;
  }
  return out;
}

/// The list from settings.toml's strings and the packs found on disk.
/// `legacy`: the old single `texture_pack` ("" or "none": no pack), used only
/// when `haveNewKeys` is false (neither new key is in the file). A pack in
/// the file but no longer found stays only if enabled (it may be a folder
/// path); packs found but new go to the end, disabled.
inline PackList makePackList(const std::string &orderStr, const std::string &enabledStr,
                             const std::string &legacy, const std::vector<std::string> &found,
                             bool haveNewKeys) {
  PackList l;
  std::vector<std::string> order = splitPacks(orderStr);
  const std::vector<std::string> enabled = splitPacks(enabledStr);
  if (!haveNewKeys) {
    if (!legacy.empty() && legacy != "none") { // the migration
      order = {legacy};
      l.on = {legacy};
    }
  } else {
    l.on = enabled;
  }
  std::vector<std::string> ord;
  auto add = [&](const std::string &n) {
    if (std::find(ord.begin(), ord.end(), n) == ord.end())
      ord.push_back(n);
  };
  // The file's order, minus packs that are gone and off; then the enabled
  // packs it forgot (in their own order); then new packs, off.
  for (const std::string &n : order)
    if (l.isOn(n) || std::find(found.begin(), found.end(), n) != found.end())
      add(n);
  for (const std::string &n : l.on)
    add(n);
  for (const std::string &n : found)
    add(n);
  l.order = std::move(ord);
  std::vector<std::string> on;
  for (const std::string &n : l.on)
    if (std::find(on.begin(), on.end(), n) == on.end())
      on.push_back(n);
  l.on = std::move(on);
  return l;
}

} // namespace ps1::gpu::texrep
