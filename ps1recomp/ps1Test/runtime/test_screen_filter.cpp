// Tests for ps1Runtime -- screen-filter settings (runtime/gpu/screen_filter.h):
// names, cycling, controls.toml [display] and the shot list.

#include <gtest/gtest.h>
#include <runtime/gpu/screen_filter.h>

#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace ps1::gpu;

TEST(ScreenFilter, NamesRoundTrip) {
  for (int i = 0; i < static_cast<int>(ScreenFilter::Count); ++i) {
    const auto f = static_cast<ScreenFilter>(i);
    ScreenFilter back = ScreenFilter::Count;
    ASSERT_TRUE(parseScreenFilter(screenFilterName(f), back)) << screenFilterName(f);
    EXPECT_EQ(back, f);
  }
  ScreenFilter f;
  EXPECT_TRUE(parseScreenFilter("CRT", f));
  EXPECT_EQ(f, ScreenFilter::Crt);
  EXPECT_TRUE(parseScreenFilter("off", f));
  EXPECT_EQ(f, ScreenFilter::None);
  EXPECT_FALSE(parseScreenFilter("hq4x", f));
}

TEST(ScreenFilter, CycleWrapsBothWays) {
  EXPECT_EQ(cycleScreenFilter(ScreenFilter::None, 1), ScreenFilter::Bilinear);
  EXPECT_EQ(cycleScreenFilter(ScreenFilter::Lcd, 1), ScreenFilter::None);
  EXPECT_EQ(cycleScreenFilter(ScreenFilter::None, -1), ScreenFilter::Lcd);
}

TEST(ScreenFilter, DisplayTomlApplies) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\nfilter = \"Scanlines\"\nscanline_strength = 0.75\n", s,
                             errors),
            2);
  EXPECT_TRUE(errors.empty());
  EXPECT_EQ(s.current(), ScreenFilter::Scanlines);
  EXPECT_FLOAT_EQ(s.scanlineStrength.load(), 0.75f);
}

TEST(ScreenFilter, DisplayTomlRejectsBadEntries) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\nfilter = \"vhs\"\nscanline_strength = 2\nfoo = 1\n", s,
                             errors),
            0);
  EXPECT_EQ(errors.size(), 3u);
  EXPECT_EQ(s.current(), ScreenFilter::None);
  EXPECT_FLOAT_EQ(s.scanlineStrength.load(), 0.5f);
}

TEST(ScreenFilter, NoDisplayTableIsFine) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[keyboard]\nZ = \"cross\"\n", s, errors), 0);
  EXPECT_TRUE(errors.empty());
}

TEST(ScreenFilter, ShotList) {
  std::vector<std::string> errors;
  auto all = parseScreenFilterList("all", errors);
  EXPECT_EQ(all.size(), static_cast<size_t>(ScreenFilter::Count));
  auto two = parseScreenFilterList(" crt , lcd,crt,bogus", errors);
  ASSERT_EQ(two.size(), 2u);
  EXPECT_EQ(two[0].filter, ScreenFilter::Crt);
  EXPECT_LT(two[0].crtCurvature, 0.0f); // the current setting
  EXPECT_EQ(two[0].name(), "crt");
  EXPECT_EQ(two[1].filter, ScreenFilter::Lcd);
  EXPECT_EQ(errors.size(), 1u);
}

TEST(ScreenFilter, ShotListCrtCurvatures) {
  std::vector<std::string> errors;
  auto shots = parseScreenFilterList("crt@0,crt@0.5,CRT@1,crt", errors);
  EXPECT_TRUE(errors.empty());
  ASSERT_EQ(shots.size(), 4u);
  EXPECT_FLOAT_EQ(shots[0].crtCurvature, 0.0f);
  EXPECT_FLOAT_EQ(shots[1].crtCurvature, 0.5f);
  EXPECT_FLOAT_EQ(shots[2].crtCurvature, 1.0f);
  EXPECT_EQ(shots[0].name(), "crt-c0");
  EXPECT_EQ(shots[1].name(), "crt-c0.5");
  EXPECT_EQ(shots[2].name(), "crt-c1");
  EXPECT_EQ(shots[3].name(), "crt");

  // The shot's curvature overrides the current one; the rest is kept.
  const FilterParams base{ScreenFilter::None, 0.25f, 0.8f};
  const FilterParams p = shots[1].params(base);
  EXPECT_EQ(p.filter, ScreenFilter::Crt);
  EXPECT_FLOAT_EQ(p.crtCurvature, 0.5f);
  EXPECT_FLOAT_EQ(p.scanlineStrength, 0.25f);
  EXPECT_FLOAT_EQ(shots[3].params(base).crtCurvature, 0.8f);
}

TEST(ScreenFilter, ShotListRejectsBadCurvatures) {
  std::vector<std::string> errors;
  auto shots = parseScreenFilterList("crt@2,crt@-1,crt@x,crt@,lcd@0.5,crt@0.3", errors);
  ASSERT_EQ(shots.size(), 1u);
  EXPECT_FLOAT_EQ(shots[0].crtCurvature, 0.3f);
  EXPECT_EQ(errors.size(), 5u);
}

TEST(ScreenFilter, CurvatureDefaultsFlatAndParses) {
  FilterSettings s;
  EXPECT_FLOAT_EQ(s.crtCurvature.load(), 0.0f);
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\ncrt_curvature = 0.6\n", s, errors), 1);
  EXPECT_TRUE(errors.empty());
  EXPECT_FLOAT_EQ(s.crtCurvature.load(), 0.6f);
  EXPECT_FLOAT_EQ(s.params().crtCurvature, 0.6f);
  EXPECT_EQ(applyDisplayToml("[display]\ncrt_curvature = 1\n", s, errors), 1);
  EXPECT_FLOAT_EQ(s.crtCurvature.load(), 1.0f);
}

TEST(ScreenFilter, CurvatureOutOfRangeIsRejected) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\ncrt_curvature = 1.5\n", s, errors), 0);
  EXPECT_EQ(applyDisplayToml("[display]\ncrt_curvature = -0.1\n", s, errors), 0);
  EXPECT_EQ(applyDisplayToml("[display]\ncrt_curvature = \"max\"\n", s, errors), 0);
  EXPECT_EQ(errors.size(), 3u);
  EXPECT_FLOAT_EQ(s.crtCurvature.load(), 0.0f);
}

TEST(ScreenFilter, ClampAndTenthSteps) {
  EXPECT_FLOAT_EQ(clampUnit(-0.5f), 0.0f);
  EXPECT_FLOAT_EQ(clampUnit(0.25f), 0.25f);
  EXPECT_FLOAT_EQ(clampUnit(7.0f), 1.0f);
  EXPECT_FLOAT_EQ(clampUnit(std::nanf("")), 0.0f);
  EXPECT_FLOAT_EQ(stepTenths(0.0f, 1), 0.1f);
  EXPECT_FLOAT_EQ(stepTenths(0.0f, -1), 0.0f); // stays flat
  EXPECT_FLOAT_EQ(stepTenths(1.0f, 1), 1.0f);  // stays at the full curve
  EXPECT_FLOAT_EQ(stepTenths(0.94f, 1), 1.0f); // rounds to a tenth first
  EXPECT_FLOAT_EQ(stepTenths(0.5f, -1), 0.4f);
}

TEST(ScreenFilter, TheExampleFileLoadsCleanly) {
  // This file is ps1recomp/ps1Test/runtime/; the example is in configs/.
  std::string path = __FILE__;
  for (int i = 0; i < 4; ++i)
    path = path.substr(0, path.find_last_of("/\\"));
  std::ifstream f(path + "/configs/controls.example.toml");
  if (!f)
    GTEST_SKIP() << "configs/controls.example.toml not found";
  std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml(text, s, errors), 10);
  EXPECT_TRUE(errors.empty()) << errors.front();
  EXPECT_EQ(s.current(), ScreenFilter::None);
  EXPECT_FLOAT_EQ(s.crtCurvature.load(), 0.0f);
  EXPECT_EQ(s.currentSignal(), VideoSignal::Rgb);
  EXPECT_EQ(s.currentWindowMode(), WindowMode::Fullscreen);
  EXPECT_EQ(s.currentScaling(), Scaling::Integer);
  EXPECT_FALSE(s.trueColor.load());
  EXPECT_EQ(s.currentDither(), DitherMode::Auto);
}

// The retired true_color / dither keys (older settings files) load without
// an error and change nothing: some dither is always on.
TEST(ColourOptions, DisplayTomlApplies) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\ntrue_color = true\ndither = \"Off\"\n", s, errors), 2);
  EXPECT_TRUE(errors.empty());
  EXPECT_FALSE(s.trueColor.load());
  EXPECT_EQ(s.currentDither(), DitherMode::Auto);
  EXPECT_EQ(applyDisplayToml("[display]\ntrue_color = \"off\"\ndither = true\n", s, errors), 2);
  EXPECT_FALSE(s.trueColor.load());
  EXPECT_EQ(s.currentDither(), DitherMode::Auto);
}

TEST(ColourOptions, BadValuesKeepTheSetting) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\ndithering = \"sometimes\"\ninternal_resolution = 9\n",
                             s, errors),
            0);
  EXPECT_EQ(errors.size(), 2u);
  EXPECT_FALSE(s.trueColor.load());
  EXPECT_EQ(s.currentDither(), DitherMode::Auto);
}

TEST(ColourOptions, Names) {
  for (int i = 0; i < static_cast<int>(DitherMode::Count); ++i) {
    const auto m = static_cast<DitherMode>(i);
    DitherMode back = DitherMode::Count;
    ASSERT_TRUE(parseDitherMode(ditherModeName(m), back));
    EXPECT_EQ(back, m);
  }
  bool on = false;
  EXPECT_TRUE(parseOnOff("1", on));
  EXPECT_TRUE(on);
  EXPECT_TRUE(parseOnOff("OFF", on));
  EXPECT_FALSE(on);
  EXPECT_FALSE(parseOnOff("maybe", on));
}

TEST(VideoSignal, NamesRoundTrip) {
  for (int i = 0; i < static_cast<int>(VideoSignal::Count); ++i) {
    const auto v = static_cast<VideoSignal>(i);
    VideoSignal back = VideoSignal::Count;
    ASSERT_TRUE(parseVideoSignal(videoSignalName(v), back)) << videoSignalName(v);
    EXPECT_EQ(back, v);
  }
  VideoSignal v = VideoSignal::Rgb;
  EXPECT_TRUE(parseVideoSignal("RCA", v));
  EXPECT_EQ(v, VideoSignal::Composite);
  EXPECT_TRUE(parseVideoSignal("S-Video", v));
  EXPECT_EQ(v, VideoSignal::SVideo);
  EXPECT_TRUE(parseVideoSignal("ypbpr", v));
  EXPECT_EQ(v, VideoSignal::Component);
  EXPECT_TRUE(parseVideoSignal("RF", v));
  EXPECT_EQ(v, VideoSignal::Rf);
  v = VideoSignal::SVideo;
  EXPECT_FALSE(parseVideoSignal("vga", v));
  EXPECT_FALSE(parseVideoSignal("", v));
  EXPECT_EQ(v, VideoSignal::SVideo); // untouched
}

TEST(VideoSignal, DefaultIsRgbAndCycles) {
  FilterSettings s;
  EXPECT_EQ(s.currentSignal(), VideoSignal::Rgb);
  EXPECT_EQ(s.params().signal, VideoSignal::Rgb);
  EXPECT_EQ(s.params().frame, 0u);
  // Best to worst, wrapping both ways.
  EXPECT_EQ(cycleVideoSignal(VideoSignal::Rgb, 1), VideoSignal::Component);
  EXPECT_EQ(cycleVideoSignal(VideoSignal::Composite, 1), VideoSignal::Rf);
  EXPECT_EQ(cycleVideoSignal(VideoSignal::Rf, 1), VideoSignal::Rgb);
  EXPECT_EQ(cycleVideoSignal(VideoSignal::Rgb, -1), VideoSignal::Rf);
}

TEST(VideoSignal, DisplayTomlApplies) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\nsignal = \"composite\"\nfilter = \"crt\"\n", s, errors),
            2);
  EXPECT_TRUE(errors.empty());
  EXPECT_EQ(s.currentSignal(), VideoSignal::Composite);
  EXPECT_EQ(s.params().signal, VideoSignal::Composite);
  EXPECT_EQ(s.current(), ScreenFilter::Crt);
}

TEST(VideoSignal, DisplayTomlBadValuesKeepTheSetting) {
  FilterSettings s;
  s.setSignal(VideoSignal::SVideo);
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\nsignal = \"hdmi\"\n", s, errors), 0);
  EXPECT_EQ(applyDisplayToml("[display]\nsignal = 3\n", s, errors), 0);
  EXPECT_EQ(errors.size(), 2u);
  EXPECT_NE(errors[0].find("[display] signal"), std::string::npos) << errors[0];
  EXPECT_EQ(s.currentSignal(), VideoSignal::SVideo);
}

TEST(VideoSignal, ShotLists) {
  std::vector<std::string> errors;
  auto sigs = parseVideoSignalList("rf, composite,rf,,bogus", errors);
  ASSERT_EQ(sigs.size(), 2u);
  EXPECT_EQ(sigs[0], VideoSignal::Rf);
  EXPECT_EQ(sigs[1], VideoSignal::Composite);
  EXPECT_EQ(errors.size(), 1u);
  errors.clear();
  sigs = parseVideoSignalList("all", errors);
  EXPECT_EQ(sigs.size(), static_cast<size_t>(VideoSignal::Count));
  EXPECT_TRUE(errors.empty());

  FilterShot shot{ScreenFilter::Crt, 0.5f, static_cast<int>(VideoSignal::Rf)};
  EXPECT_EQ(shot.name(), "crt-c0.5+rf");
  FilterShot plain{ScreenFilter::None, -1.0f, static_cast<int>(VideoSignal::Composite)};
  EXPECT_EQ(plain.name(), "none+composite");
  FilterParams base;
  base.signal = VideoSignal::SVideo;
  EXPECT_EQ(plain.params(base).signal, VideoSignal::Composite);
  EXPECT_EQ(FilterShot{ScreenFilter::Lcd}.params(base).signal, VideoSignal::SVideo);
  EXPECT_EQ(FilterShot{ScreenFilter::Lcd}.name(), "lcd");
}

TEST(ScreenFilter, BrightnessGammaNeutralIsExactIdentity) {
  EXPECT_EQ(brightnessGain(0.0f), 1.0f);
  EXPECT_EQ(gammaExponent(1.0f), 1.0f);
  for (int i = 0; i <= 255; ++i) {
    const float c = static_cast<float>(i) / 255.0f;
    EXPECT_EQ(adjustChannel(c, 0.0f, 1.0f), c);
  }
  FilterSettings s;
  EXPECT_EQ(s.params().brightness, 0.0f);
  EXPECT_EQ(s.params().gamma, 1.0f);
}

TEST(ScreenFilter, BrightnessGammaMonotonicAndClamped) {
  const float bs[] = {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f};
  const float gs[] = {0.5f, 1.0f, 2.0f};
  for (float b : bs)
    for (float g : gs) {
      float prev = -1.0f;
      for (int i = 0; i <= 255; ++i) {
        const float o = adjustChannel(static_cast<float>(i) / 255.0f, b, g);
        EXPECT_GE(o, prev);
        EXPECT_GE(o, 0.0f);
        EXPECT_LE(o, 1.0f);
        prev = o;
      }
    }
  // brighter / higher gamma lifts the midtones
  EXPECT_GT(adjustChannel(0.5f, 0.5f, 1.0f), 0.5f);
  EXPECT_LT(adjustChannel(0.5f, -0.5f, 1.0f), 0.5f);
  EXPECT_GT(adjustChannel(0.5f, 0.0f, 1.5f), 0.5f);
  EXPECT_LT(adjustChannel(0.5f, 0.0f, 0.7f), 0.5f);
  // black stays black; out-of-range settings clamp
  EXPECT_EQ(adjustChannel(0.0f, 1.0f, 2.0f), 0.0f);
  EXPECT_EQ(adjustChannel(1.0f, 0.0f, 2.0f), 1.0f);
  EXPECT_EQ(clampBrightness(5.0f), 1.0f);
  EXPECT_EQ(clampBrightness(std::nanf("")), 0.0f);
  EXPECT_EQ(clampGamma(0.0f), 0.5f);
  EXPECT_EQ(clampGamma(9.0f), 2.0f);
  EXPECT_EQ(clampGamma(std::nanf("")), 1.0f);
  EXPECT_FLOAT_EQ(adjustChannel(0.3f, 9.0f, 1.0f), adjustChannel(0.3f, 1.0f, 1.0f));
}

TEST(ScreenFilter, BrightnessGammaTomlAndSteps) {
  FilterSettings s;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\nbrightness = -0.3\ngamma = 1.4\n", s, errors), 2);
  EXPECT_TRUE(errors.empty());
  EXPECT_FLOAT_EQ(s.params().brightness, -0.3f);
  EXPECT_FLOAT_EQ(s.params().gamma, 1.4f);
  EXPECT_EQ(applyDisplayToml("[display]\nbrightness = 2\ngamma = 0.1\n", s, errors), 0);
  EXPECT_EQ(errors.size(), 2u);
  EXPECT_FLOAT_EQ(stepTenthsIn(0.95f, 1, -1.0f, 1.0f), 1.0f);
  EXPECT_FLOAT_EQ(stepTenthsIn(1.0f, 1, -1.0f, 1.0f), 1.0f);
  EXPECT_FLOAT_EQ(stepTenthsIn(0.5f, -1, 0.5f, 2.0f), 0.5f);
  EXPECT_FLOAT_EQ(stepTenthsIn(1.0f, 1, 0.5f, 2.0f), 1.1f);
}

// Phosphor glow and overscan: settings, shots, the afterglow's decay.
TEST(ScreenFilter, GlowAndOverscanSettings) {
  FilterSettings s;
  EXPECT_FLOAT_EQ(s.crtGlow.load(), kCrtGlowDefault);
  EXPECT_FALSE(s.overscan.load());
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\ncrt_glow = 0.7\noverscan = \"on\"\n", s, errors), 2);
  EXPECT_TRUE(errors.empty());
  EXPECT_FLOAT_EQ(s.crtGlow.load(), 0.7f);
  EXPECT_TRUE(s.overscan.load());
  EXPECT_FLOAT_EQ(s.params().crtGlow, 0.7f);
  EXPECT_TRUE(s.params().overscan);
  EXPECT_EQ(applyDisplayToml("[display]\ncrt_glow = 2\noverscan = \"maybe\"\n", s, errors), 0);
  EXPECT_EQ(errors.size(), 2u);
  EXPECT_FLOAT_EQ(s.crtGlow.load(), 0.7f);
  EXPECT_TRUE(s.overscan.load());
}

TEST(ScreenFilter, AfterglowDecay) {
  EXPECT_EQ(crtAfterglowDecay(0.0f), 0.0f);
  EXPECT_EQ(crtAfterglowDecay(-1.0f), 0.0f);
  float last = 0.0f;
  for (int t = 1; t <= 10; ++t) {
    const float d = crtAfterglowDecay(t / 10.0f);
    EXPECT_GT(d, last);
    EXPECT_LT(d, 1.0f);
    last = d;
  }
}

TEST(ScreenFilter, ShotListCrtGlow) {
  std::vector<std::string> errors;
  const auto shots = parseScreenFilterList("crt@0:0,crt@0:0.3,crt@0.5:1,crt@0", errors);
  EXPECT_TRUE(errors.empty());
  ASSERT_EQ(shots.size(), 4u);
  EXPECT_EQ(shots[0].name(), "crt-c0-g0");
  EXPECT_EQ(shots[2].name(), "crt-c0.5-g1");
  EXPECT_EQ(shots[3].name(), "crt-c0");
  EXPECT_FLOAT_EQ(shots[1].params(FilterParams{}).crtGlow, 0.3f);
  EXPECT_FLOAT_EQ(shots[3].params(FilterParams{}).crtGlow, 0.0f); // the base's
  parseScreenFilterList("crt@0:2,lcd@0:1", errors);
  EXPECT_EQ(errors.size(), 2u);
}
