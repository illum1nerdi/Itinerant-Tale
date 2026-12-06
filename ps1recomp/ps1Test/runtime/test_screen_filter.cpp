// Tests for ps1Runtime -- screen-filter settings (runtime/gpu/screen_filter.h):
// names, cycling, controls.toml [display] and the shot list.

#include <gtest/gtest.h>
#include <runtime/gpu/screen_filter.h>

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
  EXPECT_EQ(two[0], ScreenFilter::Crt);
  EXPECT_EQ(two[1], ScreenFilter::Lcd);
  EXPECT_EQ(errors.size(), 1u);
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
  EXPECT_EQ(applyDisplayToml(text, s, errors), 2);
  EXPECT_TRUE(errors.empty()) << errors.front();
  EXPECT_EQ(s.current(), ScreenFilter::None);
}
