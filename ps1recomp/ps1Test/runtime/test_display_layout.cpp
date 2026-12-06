// Tests for ps1Runtime -- where the picture goes in the window
// (runtime/gpu/display_layout.h): integer, fit and stretch scaling, the
// logical picture size of each PS1 mode, names, and controls.toml [display]
// mode / scaling.

#include <gtest/gtest.h>
#include <runtime/gpu/display_layout.h>
#include <runtime/gpu/screen_filter.h>

#include <string>
#include <vector>

using namespace ps1::gpu;

namespace {
void expectRect(const Viewport &vp, int x, int y, int w, int h) {
  EXPECT_EQ(vp.x, x);
  EXPECT_EQ(vp.y, y);
  EXPECT_EQ(vp.w, w);
  EXPECT_EQ(vp.h, h);
}
} // namespace

// The user's numbers: 320x224 gameplay is 4x on 1080p and 6x on 1440p.
TEST(DisplayLayout, IntegerGameplayOn1080pIs4x) {
  EXPECT_EQ(integerScale(1920, 1080, 320, 224), 4);
  expectRect(layoutPicture(1920, 1080, 320, 224, Scaling::Integer), 320, 92, 1280, 896);
}

TEST(DisplayLayout, IntegerGameplayOn1440pIs6x) {
  EXPECT_EQ(integerScale(2560, 1440, 320, 224), 6);
  expectRect(layoutPicture(2560, 1440, 320, 224, Scaling::Integer), 320, 48, 1920, 1344);
}

TEST(DisplayLayout, IntegerOn4kAndHandhelds) {
  // 2160 / 224 = 9.6 -> 9x; 3840 / 320 = 12, so height decides.
  expectRect(layoutPicture(3840, 2160, 320, 224, Scaling::Integer), 480, 72, 2880, 2016);
  // Steam Deck 1280x800: 3x (960x672).
  expectRect(layoutPicture(1280, 800, 320, 224, Scaling::Integer), 160, 64, 960, 672);
  // A 1920x1200 handheld: 5x.
  expectRect(layoutPicture(1920, 1200, 320, 224, Scaling::Integer), 160, 40, 1600, 1120);
}

TEST(DisplayLayout, IntegerPortraitPanelIsLimitedByWidth) {
  // A portrait 1080x1920 panel: 1080 / 320 = 3.
  expectRect(layoutPicture(1080, 1920, 320, 224, Scaling::Integer), 60, 624, 960, 672);
}

TEST(DisplayLayout, IntegerTestWindow800x600Is2x) {
  expectRect(layoutPicture(800, 600, 320, 224, Scaling::Integer), 80, 76, 640, 448);
  expectRect(layoutPicture(800, 600, 320, 240, Scaling::Integer), 80, 60, 640, 480);
}

// Every PS1 mode spans the same TV area, so the 512x448 interlaced title and
// 640x480 get the same rectangle as the 320-wide modes: no jump on a switch.
TEST(DisplayLayout, LogicalSizeOfEachMode) {
  auto eq = [](PictureSize p, int w, int h) {
    EXPECT_EQ(p.w, w);
    EXPECT_EQ(p.h, h);
  };
  eq(logicalPictureSize(320, 224), 320, 224);
  eq(logicalPictureSize(320, 240), 320, 240);
  eq(logicalPictureSize(512, 448), 320, 224);
  eq(logicalPictureSize(512, 480), 320, 240);
  eq(logicalPictureSize(640, 480), 320, 240);
  eq(logicalPictureSize(256, 240), 320, 240);
  eq(logicalPictureSize(368, 240), 322, 240);
  eq(logicalPictureSize(300, 200), 300, 200); // unknown width: as is
}

TEST(DisplayLayout, ModeChangeKeepsTheRectangle) {
  const Viewport game = layoutPicture(1920, 1080, 320, 224, Scaling::Integer);
  const Viewport title = layoutPicture(1920, 1080, 512, 448, Scaling::Integer);
  expectRect(title, game.x, game.y, game.w, game.h);
  // 320x240 (boot) is 4x too: 1280x960.
  expectRect(layoutPicture(1920, 1080, 320, 240, Scaling::Integer), 320, 60, 1280, 960);
}

TEST(DisplayLayout, TinyWindowFallsBackToTheLargestBoxOfTheShape) {
  // Exactly 1x.
  expectRect(layoutPicture(320, 224, 320, 224, Scaling::Integer), 0, 0, 320, 224);
  // Smaller than 1x: shrink, keeping 320:224, never empty.
  EXPECT_EQ(integerScale(200, 300, 320, 224), 0);
  const Viewport vp = layoutPicture(200, 300, 320, 224, Scaling::Integer);
  EXPECT_EQ(vp.w, 200);
  EXPECT_EQ(vp.h, 140);
  EXPECT_EQ(vp.y, 80);
  const Viewport wide = layoutPicture(1000, 100, 320, 224, Scaling::Integer);
  EXPECT_EQ(wide.h, 100);
  EXPECT_EQ(wide.w, 142);
  EXPECT_EQ(wide.x, (1000 - 142) / 2);
  const Viewport dot = layoutPicture(1, 1, 320, 224, Scaling::Integer);
  EXPECT_GE(dot.w, 1);
  EXPECT_GE(dot.h, 1);
}

TEST(DisplayLayout, FitIsTheFourThreeBox) {
  expectRect(layoutPicture(1920, 1080, 320, 224, Scaling::Fit), 240, 0, 1440, 1080);
  expectRect(layoutPicture(1920, 1080, 512, 448, Scaling::Fit), 240, 0, 1440, 1080);
  expectRect(layoutPicture(400, 1000, 320, 224, Scaling::Fit), 0, 350, 400, 300);
}

TEST(DisplayLayout, StretchFillsTheWindow) {
  expectRect(layoutPicture(1920, 1080, 320, 224, Scaling::Stretch), 0, 0, 1920, 1080);
}

TEST(DisplayLayout, EmptyInputsGiveAnEmptyRect) {
  expectRect(layoutPicture(0, 1080, 320, 224, Scaling::Integer), 0, 0, 0, 0);
  expectRect(layoutPicture(1920, 1080, 0, 0, Scaling::Fit), 0, 0, 0, 0);
}

TEST(DisplayLayout, NamesRoundTripAndCycle) {
  for (int i = 0; i < static_cast<int>(Scaling::Count); ++i) {
    Scaling back = Scaling::Count;
    ASSERT_TRUE(parseScaling(scalingName(static_cast<Scaling>(i)), back));
    EXPECT_EQ(back, static_cast<Scaling>(i));
  }
  for (int i = 0; i < static_cast<int>(WindowMode::Count); ++i) {
    WindowMode back = WindowMode::Count;
    ASSERT_TRUE(parseWindowMode(windowModeName(static_cast<WindowMode>(i)), back));
    EXPECT_EQ(back, static_cast<WindowMode>(i));
  }
  Scaling s;
  EXPECT_TRUE(parseScaling("Pixel-Perfect", s));
  EXPECT_EQ(s, Scaling::Integer);
  EXPECT_FALSE(parseScaling("hq2x", s));
  WindowMode m;
  EXPECT_TRUE(parseWindowMode("Borderless", m));
  EXPECT_EQ(m, WindowMode::Fullscreen);
  EXPECT_FALSE(parseWindowMode("exclusive", m));
  EXPECT_EQ(cycleScaling(Scaling::Integer, 1), Scaling::Fit);
  EXPECT_EQ(cycleScaling(Scaling::Integer, -1), Scaling::Stretch);
}

TEST(DisplayLayout, DefaultsAreFullscreenInteger) {
  FilterSettings s;
  EXPECT_EQ(s.currentWindowMode(), WindowMode::Fullscreen);
  EXPECT_EQ(s.currentScaling(), Scaling::Integer);
  EXPECT_EQ(s.params().scaling, Scaling::Integer);
}

TEST(DisplayLayout, DisplayTomlModeAndScaling) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\nmode = \"windowed\"\nscaling = \"fit\"\n", s, errors), 2);
  EXPECT_TRUE(errors.empty());
  EXPECT_EQ(s.currentWindowMode(), WindowMode::Windowed);
  EXPECT_EQ(s.currentScaling(), Scaling::Fit);
  EXPECT_EQ(s.params().scaling, Scaling::Fit);

  FilterSettings bad;
  errors.clear();
  EXPECT_EQ(applyDisplayToml("[display]\nmode = \"exclusive\"\nscaling = 3\n", bad, errors), 0);
  EXPECT_EQ(errors.size(), 2u);
  EXPECT_EQ(bad.currentWindowMode(), WindowMode::Fullscreen);
  EXPECT_EQ(bad.currentScaling(), Scaling::Integer);
}
