// Tests for ps1Runtime -- where the picture goes in the window
// (runtime/gpu/display_layout.h): integer and fit scaling, the default window size, the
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

constexpr Scaling kInt = Scaling::Integer;

// The user's numbers: 320x224 gameplay is 4x on 1080p and 6x on 1440p.
TEST(DisplayLayout, IntegerGameplayOn1080pIs4x) {
  EXPECT_EQ(integerScale(1920, 1080, 320, 224, false), 4);
  expectRect(layoutPicture(1920, 1080, 320, 224, false, kInt), 320, 92, 1280, 896);
}

TEST(DisplayLayout, IntegerGameplayOn1440pIs6x) {
  EXPECT_EQ(integerScale(2560, 1440, 320, 224, false), 6);
  expectRect(layoutPicture(2560, 1440, 320, 224, false, kInt), 320, 48, 1920, 1344);
}

TEST(DisplayLayout, IntegerOn4kAndHandhelds) {
  // 2160 / 240 = 9; 3840 / 320 = 12, so height decides.
  expectRect(layoutPicture(3840, 2160, 320, 224, false, kInt), 480, 72, 2880, 2016);
  // Steam Deck 1280x800: 3x (960x672).
  expectRect(layoutPicture(1280, 800, 320, 224, false, kInt), 160, 64, 960, 672);
  // A 1920x1200 handheld: 5x.
  expectRect(layoutPicture(1920, 1200, 320, 224, false, kInt), 160, 40, 1600, 1120);
}

TEST(DisplayLayout, IntegerPortraitPanelIsLimitedByWidth) {
  // A portrait 1080x1920 panel: 1080 / 320 = 3.
  expectRect(layoutPicture(1080, 1920, 320, 224, false, kInt), 60, 624, 960, 672);
}

TEST(DisplayLayout, IntegerTestWindow800x600Is2x) {
  expectRect(layoutPicture(800, 600, 320, 224, false, kInt), 80, 76, 640, 448);
  expectRect(layoutPicture(800, 600, 320, 240, false, kInt), 80, 60, 640, 480);
}

// Every PS1 mode spans the same TV area, so the 512x448 interlaced title and
// 640x480 get the same rectangle as the 320-wide modes. Interlace is the
// GPU's 480-line flag, not a guess from the height.
TEST(DisplayLayout, LogicalSizeOfEachMode) {
  auto eq = [](PictureSize p, int w, int h) {
    EXPECT_EQ(p.w, w);
    EXPECT_EQ(p.h, h);
  };
  eq(logicalPictureSize(320, 224, false), 320, 224);
  eq(logicalPictureSize(320, 240, false), 320, 240);
  eq(logicalPictureSize(512, 448, true), 320, 224);
  eq(logicalPictureSize(512, 480, true), 320, 240);
  eq(logicalPictureSize(640, 480, true), 320, 240);
  eq(logicalPictureSize(256, 240, false), 320, 240);
  eq(logicalPictureSize(368, 240, false), 322, 240);
  eq(logicalPictureSize(300, 200, false), 300, 200); // unknown width: as is
  // A tall progressive picture is not halved.
  eq(logicalPictureSize(320, 300, false), 320, 300);
}

TEST(DisplayLayout, ScaleEnvelopeIsAtLeast320x240) {
  auto eq = [](PictureSize p, int w, int h) {
    EXPECT_EQ(p.w, w);
    EXPECT_EQ(p.h, h);
  };
  eq(scaleEnvelope({320, 224}), 320, 240);
  eq(scaleEnvelope({320, 240}), 320, 240);
  eq(scaleEnvelope({322, 240}), 322, 240);
  eq(scaleEnvelope({320, 256}), 320, 256); // PAL
}

// The scale never changes when the game switches between 224-line, 240-line
// and 448-line interlaced modes: the picture keeps its width and scale, and
// only its height (and bars) differ. Displays where 224 lines alone would
// fit one more multiple (2560x1600, 1600x900) are the ones that used to jump.
struct ModeSwitchCase {
  int outW, outH, k;
};

class ModeSwitch : public ::testing::TestWithParam<ModeSwitchCase> {};

TEST_P(ModeSwitch, ScaleStaysPut) {
  const auto c = GetParam();
  const int x = (c.outW - 320 * c.k) / 2;
  EXPECT_EQ(integerScale(c.outW, c.outH, 320, 224, false), c.k);
  EXPECT_EQ(integerScale(c.outW, c.outH, 320, 240, false), c.k);
  EXPECT_EQ(integerScale(c.outW, c.outH, 512, 448, true), c.k);
  const int y224 = (c.outH - 224 * c.k) / 2, y240 = (c.outH - 240 * c.k) / 2;
  expectRect(layoutPicture(c.outW, c.outH, 320, 224, false, kInt), x, y224, 320 * c.k,
             224 * c.k);
  expectRect(layoutPicture(c.outW, c.outH, 320, 240, false, kInt), x, y240, 320 * c.k,
             240 * c.k);
  expectRect(layoutPicture(c.outW, c.outH, 512, 448, true, kInt), x, y224, 320 * c.k,
             224 * c.k);
  expectRect(layoutPicture(c.outW, c.outH, 640, 480, true, kInt), x, y240, 320 * c.k,
             240 * c.k);
}

INSTANTIATE_TEST_SUITE_P(DisplayLayout, ModeSwitch,
                         ::testing::Values(ModeSwitchCase{1920, 1080, 4},
                                           ModeSwitchCase{2560, 1440, 6},
                                           ModeSwitchCase{2560, 1600, 6}, // 224 alone: 7
                                           ModeSwitchCase{1600, 900, 3},  // 224 alone: 4
                                           ModeSwitchCase{1440, 900, 3},  // 224 alone: 4
                                           ModeSwitchCase{5120, 1440, 6},
                                           ModeSwitchCase{800, 600, 2}));

TEST(DisplayLayout, TinyWindowScalesTheEnvelopeDown) {
  // The envelope (320x240) at exactly 1x.
  expectRect(layoutPicture(320, 240, 320, 224, false, kInt), 0, 8, 320, 224);
  // Smaller: the envelope shrinks to fit, the picture by the same fraction
  // (never empty).
  EXPECT_EQ(integerScale(200, 300, 320, 224, false), 0);
  expectRect(layoutPicture(200, 300, 320, 224, false, kInt), 0, 80, 200, 140);
  // 1000x100: 100 / 240 of the envelope; 133x93 for 320x224.
  expectRect(layoutPicture(1000, 100, 320, 224, false, kInt), 433, 3, 133, 93);
  const Viewport dot = layoutPicture(1, 1, 320, 224, false, kInt);
  EXPECT_GE(dot.w, 1);
  EXPECT_GE(dot.h, 1);
}

TEST(DisplayLayout, FitIsTheFourThreeBox) {
  expectRect(layoutPicture(1920, 1080, 320, 224, false, Scaling::Fit), 240, 0, 1440, 1080);
  expectRect(layoutPicture(1920, 1080, 512, 448, true, Scaling::Fit), 240, 0, 1440, 1080);
  expectRect(layoutPicture(400, 1000, 320, 224, false, Scaling::Fit), 0, 350, 400, 300);
}

TEST(DisplayLayout, StretchIsRetiredAndMapsToFit) {
  Scaling s = Scaling::Integer;
  EXPECT_TRUE(parseScaling("stretch", s));
  EXPECT_EQ(s, Scaling::Fit);
  EXPECT_TRUE(isRetiredStretch("Stretch"));
  EXPECT_FALSE(isRetiredStretch("fit"));
  expectRect(layoutPicture(1920, 1080, 320, 224, false, s), 240, 0, 1440, 1080);
}

TEST(DisplayLayout, EmptyInputsGiveAnEmptyRect) {
  expectRect(layoutPicture(0, 1080, 320, 224, false, kInt), 0, 0, 0, 0);
  expectRect(layoutPicture(1920, 1080, 0, 0, false, Scaling::Fit), 0, 0, 0, 0);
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
  EXPECT_EQ(cycleScaling(Scaling::Integer, -1), Scaling::Fit);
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

TEST(DisplayLayout, WindowSizeAt100PercentKeepsTheOldBehaviour) {
  auto a = chooseWindowSize(2.0, 1.0, 3456, 1944); // 90% of 3840x2160
  EXPECT_EQ(a.w, 1600);
  EXPECT_EQ(a.h, 1200);
  auto b = chooseWindowSize(2.0, 1.0, 1728, 972); // 90% of 1080p: shrunk, still 4:3
  EXPECT_EQ(b.h, 972);
  EXPECT_EQ(b.w, 1296);
  auto c = chooseWindowSize(1.0, 1.0, 640, 1080); // left third of 1080p
  EXPECT_EQ(c.w, 640);
  EXPECT_EQ(c.h, 480);
}

TEST(DisplayLayout, WindowSizeGrowsWithDesktopScaleInWholeMultiples) {
  EXPECT_EQ(chooseWindowSize(2.0, 1.25, 4000, 3200).w, 320 * 6);
  EXPECT_EQ(chooseWindowSize(2.0, 1.5, 4000, 3200).w, 320 * 8);
  EXPECT_EQ(chooseWindowSize(2.0, 2.0, 4000, 3200).w, 320 * 10);
  for (double s : {1.25, 1.5, 1.75, 2.0}) {
    const auto w = chooseWindowSize(2.0, s, 4000, 3200);
    EXPECT_EQ(w.w % 320, 0);
    EXPECT_EQ(w.h, w.w * 3 / 4);
    EXPECT_NEAR(w.w, 1600 * s, 320);
  }
}

TEST(DisplayLayout, WindowSizeStepsDownToFitTheArea) {
  // 2304x1440 room: 8x would be 2560x1920, so it drops to 6x (1920x1440).
  const auto w = chooseWindowSize(2.0, 1.5, 2304, 1440);
  EXPECT_EQ(w.w, 1920);
  EXPECT_EQ(w.h, 1440);
  // Left third of a 3840x2160 desktop at 200%: 1280 wide -> 4x.
  EXPECT_EQ(chooseWindowSize(1.0, 2.0, 1280, 2160).w, 1280);
  // Never below 1x.
  EXPECT_EQ(chooseWindowSize(2.0, 1.5, 100, 100).w, 320);
}

// Overscan off is exactly layoutPicture(), with the whole picture showing.
TEST(Overscan, OffIsTheLayoutAsBefore) {
  for (Scaling s : {Scaling::Integer, Scaling::Fit})
    for (int boxW : {320, 428})
      for (auto [ow, oh] : {std::pair{1920, 1080}, {2560, 1440}, {800, 600}, {3840, 2160}}) {
        const PictureLayout L = layoutPictureOverscan(ow, oh, 320, 224, false, s, boxW, false);
        const Viewport vp = layoutPicture(ow, oh, 320, 224, false, s, boxW);
        expectRect(L.vp, vp.x, vp.y, vp.w, vp.h);
        expectRect(L.full, vp.x, vp.y, vp.w, vp.h);
        EXPECT_EQ(L.crop[0], 0.0f);
        EXPECT_EQ(L.crop[1], 0.0f);
        EXPECT_EQ(L.crop[2], 1.0f);
        EXPECT_EQ(L.crop[3], 1.0f);
      }
}

// On at 4:3: 8 columns and 4 lines off each side; the 304x216 left is a
// whole multiple (5x at 1080p, filling the height), never stretched.
TEST(Overscan, CropsAndFillsUniformly) {
  const PictureLayout L =
      layoutPictureOverscan(1920, 1080, 320, 224, false, Scaling::Integer, 320, true);
  expectRect(L.vp, 200, 0, 1520, 1080);
  expectRect(L.full, 160, -20, 1600, 1120);
  EXPECT_FLOAT_EQ(L.crop[0], 8.0f / 320);
  EXPECT_FLOAT_EQ(L.crop[1], 4.0f / 224);
  EXPECT_FLOAT_EQ(L.crop[2], 304.0f / 320);
  EXPECT_FLOAT_EQ(L.crop[3], 216.0f / 224);
  // The same scale on both axes.
  EXPECT_EQ(L.vp.w * 216, L.vp.h * 304);
  // Fit: the largest scale that fits (here the same 5x).
  const PictureLayout F =
      layoutPictureOverscan(1920, 1080, 320, 224, false, Scaling::Fit, 320, true);
  expectRect(F.vp, 200, 0, 1520, 1080);
  // The 512x448 interlaced title has the same logical size: the same layout.
  const PictureLayout T =
      layoutPictureOverscan(1920, 1080, 512, 448, true, Scaling::Integer, 320, true);
  expectRect(T.vp, 200, 0, 1520, 1080);
}

// Widescreen: a wide picture keeps its sides, a 4:3 one (cutscenes, menus)
// loses them, at the same scale.
TEST(Overscan, WidescreenCropsOnlyTopAndBottomOfTheWidePicture) {
  EXPECT_EQ(overscanCrop(428, 428).l, 0);
  EXPECT_EQ(overscanCrop(428, 428).t, kOverscanLines);
  EXPECT_EQ(overscanCrop(320, 428).l, kOverscanSide);
  EXPECT_EQ(overscanCrop(320, 320).r, kOverscanSide);
  const PictureLayout wide =
      layoutPictureOverscan(2560, 1440, 428, 224, false, Scaling::Integer, 428, true);
  const PictureLayout narrow =
      layoutPictureOverscan(2560, 1440, 320, 224, false, Scaling::Integer, 428, true);
  EXPECT_EQ(wide.vp.h, narrow.vp.h);
  EXPECT_EQ(wide.vp.w, 428 * wide.vp.h / 216);
  EXPECT_EQ(narrow.vp.w, 304 * narrow.vp.h / 216);
  EXPECT_EQ(wide.crop[0], 0.0f);
  EXPECT_EQ(wide.crop[2], 1.0f);
}
