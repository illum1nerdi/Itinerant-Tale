#include <gtest/gtest.h>
#include <runtime/input/load_confirm.h>

using ps1::input::LoadConfirm;

TEST(LoadConfirm, FirstPressArmsSecondConfirms) {
  LoadConfirm c;
  EXPECT_FALSE(c.press(1, 1000));
  EXPECT_TRUE(c.press(1, 1500));
  EXPECT_FALSE(c.press(1, 1600)); // consumed: asks again
}

TEST(LoadConfirm, WindowExpires) {
  LoadConfirm c;
  EXPECT_FALSE(c.press(1, 1000));
  EXPECT_FALSE(c.press(1, 1000 + LoadConfirm::kWindowMs + 1));
  EXPECT_TRUE(c.press(1, 1000 + LoadConfirm::kWindowMs + 100));
}

TEST(LoadConfirm, SlotChangeRearms) {
  LoadConfirm c;
  EXPECT_FALSE(c.press(1, 0));
  EXPECT_FALSE(c.press(2, 100));
  EXPECT_TRUE(c.press(2, 200));
}
