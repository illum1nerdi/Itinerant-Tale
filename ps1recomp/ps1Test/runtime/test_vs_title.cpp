// The title menu's CONFIG label (the wheel's third entry, SETTINGS inside) (src/psyq/vs_title.cpp). The pictures here
// are made up (patterns with the right texel counts), never the game's art.

#include "runtime/psyq/psyq_registry.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

// A 128x32 picture with exactly `n` non-zero texels, filled row by row.
std::vector<uint8_t> fill(int n) {
  std::vector<uint8_t> img(128 * 32, 0);
  for (int i = 0; i < n; ++i)
    img[i] = static_cast<uint8_t>(1 + (i % 15));
  return img;
}

} // namespace

TEST(VsTitle, RefusesPicturesThatAreNotTheGamesOwn) {
  uint8_t out[128 * 32];
  const auto blank = fill(0);
  EXPECT_FALSE(vs_title_compose_settings(blank.data(), blank.data(), blank.data(), out));
  const auto a = fill(1108), b = fill(953), c = fill(691);
  EXPECT_FALSE(vs_title_compose_settings(a.data(), a.data(), c.data(), out)); // wrong count
  EXPECT_TRUE(vs_title_compose_settings(a.data(), b.data(), c.data(), out));
}

TEST(VsTitle, ComposedLabelStaysInsideItsCell) {
  uint8_t out[128 * 32];
  const auto a = fill(1108), b = fill(953), c = fill(691);
  ASSERT_TRUE(vs_title_compose_settings(a.data(), b.data(), c.data(), out));
  int ink = 0, minX = 128, maxX = -1;
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 128; ++x)
      if (out[y * 128 + x]) {
        ++ink;
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        EXPECT_LE(out[y * 128 + x], 15);
      }
  EXPECT_GT(ink, 0);
  EXPECT_GE(minX, 20); // the labels are centred in their 128-texel cell
  EXPECT_LE(maxX, 108);
  EXPECT_LE(std::abs((minX + maxX) / 2 - 64), 2);
  uint8_t again[128 * 32];
  ASSERT_TRUE(vs_title_compose_settings(a.data(), b.data(), c.data(), again));
  EXPECT_EQ(0, std::memcmp(out, again, sizeof out));
}

TEST(VsTitle, QuietWindowIsBounded) {
  EXPECT_TRUE(vs_title_quiet_active(120, 110));
  EXPECT_TRUE(vs_title_quiet_active(130, 110));  // exactly 20 ahead
  EXPECT_FALSE(vs_title_quiet_active(131, 110)); // a restored older clock
  EXPECT_FALSE(vs_title_quiet_active(300000, 100));
  EXPECT_FALSE(vs_title_quiet_active(100, 110)); // expired
  EXPECT_FALSE(vs_title_quiet_active(110, 110));
}

TEST(VsTitle, SwapIsDerivedFromTheTextUvTable) {
  EXPECT_FALSE(vs_title_ram_swapped(0x601EE080, 0x621EE080)); // as the game has it
  EXPECT_TRUE(vs_title_ram_swapped(0x621EE080, 0x601EE080));
  EXPECT_FALSE(vs_title_ram_swapped(0, 0));
}

TEST(VsTitle, LoadStateDropsTheHostState) {
  vs_title_test_set(true, true, 99999);
  bool sw, rs, act;
  uint32_t q;
  vs_title_test_get(&sw, &rs, &q, &act);
  EXPECT_TRUE(sw && rs && act);
  vs_title_load_state();
  vs_title_test_get(&sw, &rs, &q, &act);
  EXPECT_FALSE(sw);
  EXPECT_FALSE(rs);
  EXPECT_FALSE(act);
  EXPECT_EQ(0u, q);
}
