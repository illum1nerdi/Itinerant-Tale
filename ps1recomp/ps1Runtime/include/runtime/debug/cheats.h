#pragma once
// Debug cheats: guest RAM values held every VBlank (invincibility, full MP,
// RISK at zero...). Game-neutral: each game lists its cheats in its config
// TOML, as `[[debug.cheats]]` tables:
//
//   [[debug.cheats]]
//   name = "invincible"
//   about = "Ashley's HP stays at its maximum"
//   pointer = [0x800F1928, 0x3C]  # p = *(0x800F1928); p = *(p + 0x3C)
//   offset = 0x18                 # target = p + 0x18
//   size = 2                      # bytes: 1, 2 or 4
//   copy = 0x1A                   # take the value from p + 0x1A ...
//   # value = 0                   # ... or write this constant
//
// Without `pointer`, `offset` is the address itself. A pointer that isn't a
// RAM address (0x80000000..0x801FFFFF, or its KUSEG/KSEG1 mirrors) skips the
// cheat for that frame: the structure doesn't exist yet (not in battle).
// Only cheats that are switched on run, and only in debug mode (the host
// decides; see main_host.cpp).

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps1::debug {

struct Cheat {
  std::string name;
  std::string about;
  std::vector<uint32_t> pointer; // empty: `offset` is an absolute address
  uint32_t offset = 0;
  int size = 4;
  bool copy = false;      // copy from `pointer target + from`
  uint32_t from = 0;
  uint32_t value = 0;     // otherwise write this
  bool enabled = false;
};

class Cheats {
public:
  using Read = std::function<uint32_t(uint32_t addr, int size)>;
  using Write = std::function<void(uint32_t addr, int size, uint32_t value)>;

  /// Reads `[[debug.cheats]]` from a TOML document; a bad entry is skipped
  /// and described in `errors`.
  static Cheats fromToml(const std::string &text, std::vector<std::string> &errors);

  /// Switches on the cheats named in a comma-separated list ("all" for every
  /// one); returns the names it didn't know.
  std::vector<std::string> enable(const std::string &names);
  void setEnabled(const std::string &name, bool on);

  /// Applies every enabled cheat once; returns how many wrote a value.
  int apply(const Read &read, const Write &write) const;

  const std::vector<Cheat> &list() const { return cheats_; }

  /// Moves each cheat's base address (its pointer's first word, or its
  /// absolute address) through `map`, for another release of the game. A
  /// cheat whose base maps to 0 is removed; returns the removed names.
  template <typename F> std::vector<std::string> remap(F &&map) {
    std::vector<std::string> gone;
    std::vector<Cheat> kept;
    for (auto &c : cheats_) {
      uint32_t &base = c.pointer.empty() ? c.offset : c.pointer[0];
      base = map(base);
      if (base)
        kept.push_back(c);
      else
        gone.push_back(c.name);
    }
    cheats_ = std::move(kept);
    return gone;
  }
  bool anyEnabled() const;

private:
  std::vector<Cheat> cheats_;
};

} // namespace ps1::debug
