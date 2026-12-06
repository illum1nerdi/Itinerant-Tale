// Debug cheats: [[debug.cheats]] parsing and per-frame application.
#include <gtest/gtest.h>
#include <runtime/debug/cheats.h>

#include <map>

using ps1::debug::Cheats;

namespace {

// A byte-addressed fake RAM, little-endian like the PS1.
struct Ram {
  std::map<uint32_t, uint8_t> bytes;
  uint32_t read(uint32_t a, int size) {
    uint32_t v = 0;
    for (int i = 0; i < size; ++i)
      v |= static_cast<uint32_t>(bytes[a + i]) << (8 * i);
    return v;
  }
  void write(uint32_t a, int size, uint32_t v) {
    for (int i = 0; i < size; ++i)
      bytes[a + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  int apply(const Cheats &c) {
    return c.apply([this](uint32_t a, int s) { return read(a, s); },
                   [this](uint32_t a, int s, uint32_t v) { write(a, s, v); });
  }
};

constexpr const char *kDoc = R"(
[[debug.cheats]]
name = "invincible"
pointer = [0x800F1928, 0x3C]
offset = 0x18
size = 2
copy = 0x1A

[[debug.cheats]]
name = "risk-zero"
pointer = [0x800F1928, 0x3C]
offset = 0x20
size = 2
value = 0

[[debug.cheats]]
name = "flag"
offset = 0x80010000
size = 1
value = 7
)";

} // namespace

TEST(Cheats, ParsesTheGameList) {
  std::vector<std::string> errors;
  const Cheats c = Cheats::fromToml(kDoc, errors);
  EXPECT_TRUE(errors.empty());
  ASSERT_EQ(c.list().size(), 3u);
  EXPECT_EQ(c.list()[0].pointer.size(), 2u);
  EXPECT_TRUE(c.list()[0].copy);
  EXPECT_FALSE(c.anyEnabled());
}

TEST(Cheats, FollowThePointerChainAndHoldTheValue) {
  std::vector<std::string> errors;
  Cheats c = Cheats::fromToml(kDoc, errors);
  EXPECT_TRUE(c.enable("invincible,risk-zero").empty());
  Ram ram;
  ram.write(0x800F1928, 4, 0x8011F9F0);    // actor
  ram.write(0x8011F9F0 + 0x3C, 4, 0x8011FA40); // actor->stats
  ram.write(0x8011FA40 + 0x18, 2, 114);       // current HP
  ram.write(0x8011FA40 + 0x1A, 2, 250);       // max HP
  ram.write(0x8011FA40 + 0x20, 2, 2);         // RISK
  EXPECT_EQ(ram.apply(c), 2);
  EXPECT_EQ(ram.read(0x8011FA40 + 0x18, 2), 250u);
  EXPECT_EQ(ram.read(0x8011FA40 + 0x20, 2), 0u);
  EXPECT_EQ(ram.apply(c), 0); // already held: no writes
  EXPECT_EQ(ram.read(0x80010000, 1), 0u); // "flag" stayed off
}

TEST(Cheats, ANullPointerSkipsTheCheat) {
  std::vector<std::string> errors;
  Cheats c = Cheats::fromToml(kDoc, errors);
  c.enable("all");
  Ram ram; // vs_battle_actors[0] is 0: not in battle
  EXPECT_EQ(ram.apply(c), 1); // only the absolute "flag"
  EXPECT_EQ(ram.read(0x80010000, 1), 7u);
  EXPECT_EQ(ram.read(0x18, 2), 0u);
}

TEST(Cheats, BadEntriesAndUnknownNamesAreReported) {
  std::vector<std::string> errors;
  Cheats c = Cheats::fromToml(R"(
[[debug.cheats]]
name = "both"
offset = 0x80010000
value = 1
copy = 2

[[debug.cheats]]
name = "odd-size"
offset = 0x80010000
size = 3
value = 1

[[debug.cheats]]
name = "not-ram"
offset = 0x1F801070
value = 1

[[debug.cheats]]
name = "ok"
offset = 0x80010000
value = 1
)",
                              errors);
  EXPECT_EQ(errors.size(), 3u);
  ASSERT_EQ(c.list().size(), 1u);
  const auto unknown = c.enable("ok,nope");
  ASSERT_EQ(unknown.size(), 1u);
  EXPECT_EQ(unknown[0], "nope");
}
