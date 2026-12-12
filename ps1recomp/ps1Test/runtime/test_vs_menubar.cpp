// The in-game COMMAND menu's Settings bar (src/psyq/vs_menubar.cpp): the
// cursor logic, with made-up row masks (no game data).

#include "runtime/psyq/psyq_registry.h"
#include "runtime/psyq/vs_text_codec.h"

#include <gtest/gtest.h>

namespace {

constexpr uint16_t kEarly = 0x2D8; // rows 3, 4, 6, 7, 9 (a new game's menuFlags)

BarIn at(int sel, bool onBar = false, uint16_t flags = kEarly) {
  BarIn in;
  in.flags = flags;
  in.sel = sel;
  in.onBar = onBar;
  return in;
}

} // namespace

TEST(VsMenubar, DownFromTheLastRowReachesTheBar) {
  BarIn in = at(9);
  in.down = true;
  const BarStep s = vs_menubar_step(in);
  EXPECT_TRUE(s.onBar);
  EXPECT_TRUE(s.takeDirections);
  EXPECT_TRUE(s.change);
  EXPECT_FALSE(s.open);
}

TEST(VsMenubar, UpFromTheFirstRowReachesTheBar) {
  BarIn in = at(3);
  in.up = true;
  EXPECT_TRUE(vs_menubar_step(in).onBar);
}

TEST(VsMenubar, MiddleRowsAreTheGamesOwn) {
  for (int sel : {4, 6, 7}) {
    BarIn in = at(sel);
    in.down = true;
    BarStep s = vs_menubar_step(in);
    EXPECT_FALSE(s.onBar);
    EXPECT_FALSE(s.takeDirections);
    in.down = false;
    in.up = true;
    s = vs_menubar_step(in);
    EXPECT_FALSE(s.onBar);
    EXPECT_FALSE(s.takeDirections);
  }
}

TEST(VsMenubar, UpAndDownLeaveTheBarForTheEnds) {
  BarIn in = at(9, true);
  in.up = true;
  BarStep s = vs_menubar_step(in);
  EXPECT_FALSE(s.onBar);
  EXPECT_EQ(s.sel, 9);
  EXPECT_TRUE(s.takeDirections);
  in.up = false;
  in.down = true;
  s = vs_menubar_step(in);
  EXPECT_FALSE(s.onBar);
  EXPECT_EQ(s.sel, 3); // wraps to the first row, as the list does
}

TEST(VsMenubar, ConfirmOpensSettingsAndIsHiddenFromTheGame) {
  BarIn in = at(9, true);
  in.confirm = true;
  const BarStep s = vs_menubar_step(in);
  EXPECT_TRUE(s.open);
  EXPECT_TRUE(s.select);
  EXPECT_TRUE(s.takeConfirm);
  EXPECT_TRUE(s.onBar); // Back returns to the menu with the bar still selected
}

TEST(VsMenubar, CancelLeavesTheGameToCloseTheMenu) {
  BarIn in = at(9, true);
  in.cancel = true;
  in.up = true; // even with a direction in the same frame
  const BarStep s = vs_menubar_step(in);
  EXPECT_FALSE(s.open);
  EXPECT_TRUE(s.takeConfirm); // so a same-frame confirm can't open the parked row
  EXPECT_FALSE(s.takeDirections);
}

TEST(VsMenubar, CancelWithConfirmClosesTheMenuNotTheParkedRow) {
  BarIn in = at(9, true);
  in.cancel = true;
  in.confirm = true;
  const BarStep s = vs_menubar_step(in);
  EXPECT_FALSE(s.open);     // cancel wins: Settings doesn't open
  EXPECT_TRUE(s.takeConfirm); // and the game never sees the confirm
}

TEST(VsMenubar, ConfirmOnARowIsTheGamesOwn) {
  BarIn in = at(9);
  in.confirm = true;
  in.down = true;
  const BarStep s = vs_menubar_step(in);
  EXPECT_FALSE(s.onBar);
  EXPECT_FALSE(s.open);
}

TEST(VsMenubar, AllTenRowsLive) {
  BarIn in = at(9, false, 0x3FF);
  in.down = true;
  EXPECT_TRUE(vs_menubar_step(in).onBar);
  in = at(0, false, 0x3FF);
  in.up = true;
  EXPECT_TRUE(vs_menubar_step(in).onBar);
  in = at(0, true, 0x3FF);
  in.down = true;
  EXPECT_EQ(vs_menubar_step(in).sel, 0);
}

TEST(VsMenubar, LabelIsEnglishWithoutAPack) {
  vs_text_install_test_pack({});
  std::vector<uint8_t> plain;
  ASSERT_TRUE(vs_text::encode("SETTINGS", 0, plain));
  plain.push_back(0xFF);
  EXPECT_EQ(vs_menubar_label(), plain);
}

TEST(VsMenubar, LabelGoesThroughTheTextPack) {
  std::vector<uint8_t> orig, tr;
  ASSERT_TRUE(vs_text::encode("SETTINGS", 0, orig));
  ASSERT_TRUE(vs_text::encode("OPTIONEN", 0, tr));
  vs_text_install_test_pack({{orig, tr}});
  std::vector<uint8_t> want = tr;
  want.push_back(0xFF);
  EXPECT_EQ(vs_menubar_label(), want);
  vs_text_install_test_pack({}); // leave no pack behind for other tests
}

TEST(VsMenubar, LongTranslationFitsTheItem) {
  std::vector<uint8_t> orig, tr;
  ASSERT_TRUE(vs_text::encode("SETTINGS", 0, orig));
  ASSERT_TRUE(vs_text::encode("EINSTELLUNGEN UND NOCH VIEL MEHR TEXT DAZU", 0, tr));
  vs_text_install_test_pack({{orig, tr}});
  EXPECT_LE(vs_menubar_label().size(), 31u);
  vs_text_install_test_pack({});
}

TEST(VsMenubar, NoRowsNoBar) {
  BarIn in = at(0, false, 0);
  in.down = true;
  EXPECT_FALSE(vs_menubar_step(in).onBar);
}

// Two extra rows (BESTIARY above SETTINGS): rows -> bar 0 -> bar 1 -> rows.
TEST(VsMenubar, TwoBarsDownWalksThroughBoth) {
  BarIn in = at(9);
  in.bars = 2;
  in.down = true;
  BarStep s = vs_menubar_step(in);
  ASSERT_TRUE(s.onBar);
  EXPECT_EQ(s.bar, 0);
  in.onBar = true;
  in.bar = 0;
  s = vs_menubar_step(in);
  EXPECT_TRUE(s.onBar);
  EXPECT_EQ(s.bar, 1);
  EXPECT_TRUE(s.change);
  EXPECT_TRUE(s.takeDirections);
  in.bar = 1;
  s = vs_menubar_step(in);
  EXPECT_FALSE(s.onBar);
  EXPECT_EQ(s.sel, 3); // round to the first row
}

TEST(VsMenubar, TwoBarsUpFromTheTopGoesToTheLowerBar) {
  BarIn in = at(3);
  in.bars = 2;
  in.up = true;
  BarStep s = vs_menubar_step(in);
  ASSERT_TRUE(s.onBar);
  EXPECT_EQ(s.bar, 1);
  in.onBar = true;
  in.bar = 1;
  s = vs_menubar_step(in);
  EXPECT_EQ(s.bar, 0);
  EXPECT_TRUE(s.onBar);
  in.bar = 0;
  s = vs_menubar_step(in);
  EXPECT_FALSE(s.onBar);
  EXPECT_EQ(s.sel, 9);
}

TEST(VsMenubar, TwoBarsConfirmOpensTheOneUnderTheCursor) {
  BarIn in = at(9, true);
  in.bars = 2;
  in.bar = 0;
  in.confirm = true;
  BarStep s = vs_menubar_step(in);
  EXPECT_TRUE(s.open);
  EXPECT_EQ(s.bar, 0);
  in.bar = 1;
  s = vs_menubar_step(in);
  EXPECT_TRUE(s.open);
  EXPECT_EQ(s.bar, 1);
}

TEST(VsMenubar, BestiaryLabelIsCapitalsInTheGamesFont) {
  std::vector<uint8_t> want;
  ASSERT_TRUE(vs_text::encode("BESTIARY", 0, want));
  want.push_back(0xFF);
  EXPECT_EQ(vs_bestiary_label(), want);
}
