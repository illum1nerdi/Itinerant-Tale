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
  EXPECT_EQ(applyDisplayToml(text, s, errors), 3);
  EXPECT_TRUE(errors.empty()) << errors.front();
  EXPECT_EQ(s.current(), ScreenFilter::None);
  EXPECT_FLOAT_EQ(s.crtCurvature.load(), 0.0f);
}
