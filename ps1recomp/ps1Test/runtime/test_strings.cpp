// Tests for ps1Runtime -- the host string table (runtime/ui/strings.h).

#include <gtest/gtest.h>
#include <runtime/ui/strings.h>

using namespace ps1::ui;

class StringsTest : public ::testing::Test {
protected:
  void SetUp() override { strings::reset(); }
  void TearDown() override { strings::reset(); }
};

TEST_F(StringsTest, EmbeddedEnglishIsThere) {
  EXPECT_EQ(tr("settings.title"), "SETTINGS");
  EXPECT_EQ(tr("video.filter.crt"), "CRT TV");
  EXPECT_TRUE(strings::has("prompt.back"));
}

TEST_F(StringsTest, FillsNamedPlaceholders) {
  EXPECT_EQ(tr("debug.warp.room_row", {{"zone", 9}, {"map", 3}, {"name", "Cellar"}}),
            "9:3  Cellar");
  EXPECT_EQ(tr("game_files.not_found", {{"path", "C:/x/y.bin"}}), "Not found: C:/x/y.bin");
}

TEST_F(StringsTest, UnknownPlaceholderIsLeftAsWritten) {
  EXPECT_EQ(strings::fill("a {nope} b", {}), "a {nope} b");
  EXPECT_EQ(strings::fill("{{literal}} {x}", {{"x", 1}}), "{literal} 1");
  EXPECT_EQ(strings::fill("open { brace", {}), "open { brace");
}

TEST_F(StringsTest, PluralsPickOneOrOther) {
  EXPECT_EQ(trn("chest.kept", 1), "1 ITEM KEPT IN THE MODERN HALF");
  EXPECT_EQ(trn("chest.kept", 0), "0 ITEMS KEPT IN THE MODERN HALF");
  EXPECT_EQ(trn("chest.kept", 5), "5 ITEMS KEPT IN THE MODERN HALF");
}

// French counts zero as singular ("0 objet"); the others use the plural.
TEST_F(StringsTest, FrenchZeroTakesTheSingular) {
  ASSERT_TRUE(strings::setLanguage("fr"));
  EXPECT_EQ(trn("chest.kept", 0), trn("chest.kept", 1).replace(0, 1, "0"));
  EXPECT_NE(trn("chest.kept", 2), trn("chest.kept", 1).replace(0, 1, "2"));
  ASSERT_TRUE(strings::setLanguage("de"));
  EXPECT_NE(trn("chest.kept", 0), trn("chest.kept", 1).replace(0, 1, "0"));
  strings::setLanguage("en");
}

TEST_F(StringsTest, MissingIdFallsBackToTheIdItself) {
  EXPECT_FALSE(strings::has("no.such.id"));
  EXPECT_EQ(tr("no.such.id"), "no.such.id");
  EXPECT_EQ(tr("no.such.id"), "no.such.id"); // the warning is logged once, not per call
}

TEST_F(StringsTest, MergedTextOverridesAndKeepsTheRest) {
  std::string err;
  ASSERT_TRUE(strings::loadText("[settings]\ntitle = \"EINSTELLUNGEN\"\n\n[extra]\nnew = \"x\"\n",
                                err))
      << err;
  EXPECT_EQ(tr("settings.title"), "EINSTELLUNGEN");
  EXPECT_EQ(tr("extra.new"), "x");
  EXPECT_EQ(tr("prompt.back"), "Back"); // untouched
  strings::reset();
  EXPECT_EQ(tr("settings.title"), "SETTINGS");
}

TEST_F(StringsTest, BadTomlChangesNothing) {
  std::string err;
  EXPECT_FALSE(strings::loadText("[broken\n", err));
  EXPECT_FALSE(err.empty());
  EXPECT_EQ(tr("settings.title"), "SETTINGS");
}

TEST_F(StringsTest, Utf8Survives) {
  std::string err;
  ASSERT_TRUE(strings::loadText("[t]\nja = \"\xE8\xA8\xAD\xE5\xAE\x9A\"\n", err)) << err;
  EXPECT_EQ(tr("t.ja"), "\xE8\xA8\xAD\xE5\xAE\x9A");
}

TEST_F(StringsTest, EveryEmbeddedLanguageHasEveryEnglishId) {
  const auto english = strings::ids();
  const auto langs = strings::languages();
  ASSERT_EQ(langs.front(), "en");
  EXPECT_GE(langs.size(), 5u); // en fr it de es
  for (const auto &code : langs) {
    ASSERT_TRUE(strings::setLanguage(code)) << code;
    EXPECT_EQ(strings::language(), code);
    for (const auto &id : english) {
      const std::string text = tr(id);
      EXPECT_FALSE(text.empty()) << code << ' ' << id;
    }
  }
}

TEST_F(StringsTest, SettingTheLanguageSwitchesTheText) {
  EXPECT_EQ(tr("settings.title"), "SETTINGS");
  ASSERT_TRUE(strings::setLanguage("de"));
  EXPECT_EQ(tr("settings.title"), "EINSTELLUNGEN");
  EXPECT_EQ(trn("chest.kept", 1), "1 GEGENSTAND IN DER MODERNEN HAELFTE");
  EXPECT_FALSE(strings::setLanguage("xx")); // unknown: nothing changes
  EXPECT_EQ(strings::language(), "de");
  ASSERT_TRUE(strings::setLanguage("en"));
  EXPECT_EQ(tr("settings.title"), "SETTINGS");
  strings::setLanguage("fr");
  strings::reset();
  EXPECT_EQ(strings::language(), "en");
}
