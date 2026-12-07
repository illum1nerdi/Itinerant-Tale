// Tests for ps1Runtime -- the settings file (runtime/settings.h).

#include <gtest/gtest.h>
#include <runtime/settings.h>

#include <chrono>
#include <filesystem>
#include <fstream>

using ps1::SettingsFile;

namespace {
std::filesystem::path scratchDir(const char *name) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  auto d = std::filesystem::temp_directory_path() /
           ("ps1_settings_" + std::string(name) + "_" + std::to_string(stamp));
  std::filesystem::create_directories(d);
  return d;
}
std::string readAll(const std::filesystem::path &p) {
  std::ifstream f(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
} // namespace

TEST(Settings, MissingFileIsEmptyAndNotDone) {
  const auto dir = scratchDir("missing");
  SettingsFile s(dir / "settings.toml");
  std::string err;
  EXPECT_TRUE(s.load(err)) << err;
  EXPECT_FALSE(s.existed());
  EXPECT_TRUE(s.empty());
  EXPECT_FALSE(s.firstBootDone());
  std::filesystem::remove_all(dir);
}

TEST(Settings, RoundTripsEveryType) {
  const auto dir = scratchDir("roundtrip");
  {
    SettingsFile s(dir / "sub" / "settings.toml");
    s.setFirstBootDone(true);
    s.set("display", "scaling", std::string("fit"));
    s.set("display", "brightness", 0.3);
    s.set("display", "gamma", 1.0);
    s.set("audio", "volume", 0.7);
    s.set("game", "count", int64_t{42});
    s.set("menus", "confirm", std::string("original \"quoted\" \\ path"));
    std::string err;
    ASSERT_TRUE(s.save(err)) << err; // creates sub/
  }
  SettingsFile r(dir / "sub" / "settings.toml");
  std::string err;
  ASSERT_TRUE(r.load(err)) << err;
  EXPECT_TRUE(r.existed());
  EXPECT_TRUE(r.firstBootDone());
  EXPECT_EQ(r.getString("display", "scaling", ""), "fit");
  EXPECT_DOUBLE_EQ(r.getNumber("display", "brightness", 9), 0.3);
  // 1.0 must stay a float (TOML "1" would read back as an integer).
  ASSERT_TRUE(r.get("display", "gamma"));
  EXPECT_TRUE(std::holds_alternative<double>(*r.get("display", "gamma")));
  EXPECT_DOUBLE_EQ(r.getNumber("audio", "volume", 0), 0.7);
  EXPECT_DOUBLE_EQ(r.getNumber("game", "count", 0), 42.0);
  EXPECT_EQ(r.getString("menus", "confirm", ""), "original \"quoted\" \\ path");
  EXPECT_FALSE(std::filesystem::exists(dir / "sub" / "settings.toml.tmp"));
  std::filesystem::remove_all(dir);
}

TEST(Settings, SaveKeepsKeysItDidNotSet) {
  const auto dir = scratchDir("keep");
  const auto path = dir / "settings.toml";
  {
    std::ofstream f(path);
    f << "[display]\nfilter = \"crt\"\ncrt_curvature = 0.5\n[custom]\nflag = true\n";
  }
  SettingsFile s(path);
  std::string err;
  ASSERT_TRUE(s.load(err)) << err;
  s.set("display", "filter", std::string("lcd"));
  ASSERT_TRUE(s.save(err)) << err;
  const std::string text = readAll(path);
  EXPECT_NE(text.find("filter = \"lcd\""), std::string::npos) << text;
  EXPECT_NE(text.find("crt_curvature = 0.5"), std::string::npos) << text;
  EXPECT_NE(text.find("[custom]"), std::string::npos) << text;
  EXPECT_NE(text.find("flag = true"), std::string::npos) << text;
  std::filesystem::remove_all(dir);
}

TEST(Settings, MalformedFileFailsAndLoadsNothing) {
  SettingsFile s;
  std::string err;
  EXPECT_FALSE(s.loadText("[display\nfilter = ", err));
  EXPECT_FALSE(err.empty());
  EXPECT_TRUE(s.empty());
  EXPECT_FALSE(s.firstBootDone());
}

TEST(Settings, WrongTypesFallBack) {
  SettingsFile s;
  std::string err;
  ASSERT_TRUE(s.loadText("[setup]\nfirst_boot_done = \"yes\"\n[audio]\nvolume = \"loud\"\n"
                         "[x]\narr = [1, 2]\n",
                         err))
      << err;
  EXPECT_FALSE(s.firstBootDone());
  EXPECT_DOUBLE_EQ(s.getNumber("audio", "volume", 0.5), 0.5);
  EXPECT_FALSE(s.has("x", "arr"));
  EXPECT_EQ(s.warnings().size(), 1u);
}

TEST(Settings, EraseDropsEmptySections) {
  SettingsFile s;
  s.set("a", "b", true);
  s.erase("a", "b");
  EXPECT_TRUE(s.empty());
  EXPECT_EQ(s.text().find("[a]"), std::string::npos);
}

TEST(Settings, PathSitsBesideTheMemcardFolder) {
  namespace fs = std::filesystem;
  EXPECT_EQ(ps1::settingsPathFor("memcards", nullptr), fs::path("settings.toml"));
  EXPECT_EQ(ps1::settingsPathFor("memcards/", nullptr), fs::path("settings.toml"));
  EXPECT_EQ(ps1::settingsPathFor(fs::path("runs") / "x" / "memcards", ""),
            fs::path("runs") / "x" / "settings.toml");
  EXPECT_EQ(ps1::settingsPathFor("memcards", "C:/elsewhere/s.toml"),
            fs::path("C:/elsewhere/s.toml"));
}

TEST(Settings, FirstBootGate) {
  ps1::FirstBootGate g;
  EXPECT_TRUE(ps1::shouldShowFirstBoot(g)); // a fresh install
  g.done = true;
  EXPECT_FALSE(ps1::shouldShowFirstBoot(g));
  g.done = false;
  g.debug = true;
  EXPECT_FALSE(ps1::shouldShowFirstBoot(g)); // --debug skips it
  g.forced = true;
  EXPECT_TRUE(ps1::shouldShowFirstBoot(g)); // --first-boot wins even with --debug
  g = {};
  g.scripted = true;
  EXPECT_FALSE(ps1::shouldShowFirstBoot(g));
  g = {};
  g.disabled = true;
  EXPECT_FALSE(ps1::shouldShowFirstBoot(g));
  g.done = true;
  g.forced = true;
  EXPECT_TRUE(ps1::shouldShowFirstBoot(g)); // reopened on purpose
}
