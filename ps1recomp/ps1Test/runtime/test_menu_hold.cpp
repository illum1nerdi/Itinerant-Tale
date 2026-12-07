// MenuHold: tap for the menu, hold for the map (runtime/input/menu_hold.h).
#include <gtest/gtest.h>
#include <runtime/input/input.h>
#include <runtime/input/menu_hold.h>

using namespace ps1::input;

namespace {
constexpr uint16_t kUp = 0xFFFF;
constexpr uint16_t kTri = static_cast<uint16_t>(0xFFFF & ~BTN_TRIANGLE);
bool shows(uint16_t w) { return (w & BTN_TRIANGLE) == 0; }

// One read per game frame unless `frame` is given.
struct Pad {
  MenuHold h{BTN_TRIANGLE, 500, 4};
  uint32_t frame = 0;
  bool read(uint16_t s, bool field, uint64_t ms, bool hold = true, bool map = false) {
    return shows(h.apply(s, field, hold, map, ms, frame++));
  }
};
} // namespace

TEST(MenuHold, TapSendsPressOnRelease) {
  Pad p;
  EXPECT_FALSE(p.read(kTri, true, 0));
  EXPECT_FALSE(p.read(kTri, true, 200));
  EXPECT_TRUE(p.read(kUp, true, 300));
  EXPECT_FALSE(p.h.takeMapRequest());
  for (int i = 0; i < 3; ++i)
    EXPECT_TRUE(p.read(kUp, false, 316 + i));
  EXPECT_FALSE(p.read(kUp, false, 400));
}

TEST(MenuHold, PressLastsTwoGameFrames) {
  MenuHold h(BTN_TRIANGLE, 500, 4);
  h.apply(kTri, true, true, false, 0, 7);
  EXPECT_TRUE(shows(h.apply(kUp, true, true, false, 100, 7))); // tap
  for (int i = 0; i < 10; ++i) // the game is slow: still frame 8
    EXPECT_TRUE(shows(h.apply(kUp, false, true, false, 110 + i, 8)));
  EXPECT_FALSE(shows(h.apply(kUp, false, true, false, 130, 9))); // seen in 7 and 8
}

TEST(MenuHold, HoldRequestsMap) {
  Pad p;
  p.read(kTri, true, 0);
  EXPECT_FALSE(p.read(kTri, true, 499));
  EXPECT_TRUE(p.read(kTri, true, 500));
  EXPECT_TRUE(p.h.takeMapRequest());
  EXPECT_FALSE(p.h.takeMapRequest());
  for (int i = 0; i < 3; ++i)
    p.read(kTri, false, 520 + i);
  // Still held after the press: hidden until let go.
  EXPECT_FALSE(p.read(kTri, false, 600));
  EXPECT_FALSE(p.read(kUp, false, 700));
  EXPECT_TRUE(p.read(kTri, false, 800)); // in a menu: passes
}

TEST(MenuHold, OutsideFieldOrDisabledPassesThrough) {
  Pad p;
  EXPECT_TRUE(p.read(kTri, false, 0));
  EXPECT_TRUE(p.read(kTri, true, 900)); // went down outside the field
  p.read(kUp, true, 1000);
  EXPECT_TRUE(p.read(kTri, true, 1100, false));
}

TEST(MenuHold, MapButtonRequestsAtOnce) {
  Pad p;
  EXPECT_TRUE(p.read(kUp, true, 0, true, true));
  EXPECT_TRUE(p.h.takeMapRequest());
  EXPECT_TRUE(p.read(kUp, false, 16, true, true));
  Pad q; // not in the field: nothing
  EXPECT_FALSE(q.read(kUp, false, 0, true, true));
  EXPECT_FALSE(q.h.takeMapRequest());
}

TEST(MenuHold, FieldEndsMidPressDropsIt) {
  Pad p;
  EXPECT_FALSE(p.read(kTri, true, 0));
  EXPECT_FALSE(p.read(kTri, false, 100)); // a cutscene starts: hidden, no press
  EXPECT_FALSE(p.read(kTri, false, 600));
  EXPECT_FALSE(p.h.takeMapRequest());
  EXPECT_FALSE(p.read(kUp, false, 700)); // released: no late press
  EXPECT_TRUE(p.read(kTri, false, 800)); // a new press passes
}
