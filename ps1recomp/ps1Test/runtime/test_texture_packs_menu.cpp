// Tests for ps1Runtime -- the texture pack list (runtime/gpu/texture_pack_list.h),
// its settings.toml round trip and migration, and the Texture packs screen
// (runtime/ui/texture_packs_menu.h).

#include <gtest/gtest.h>
#include <runtime/gpu/texture_pack_list.h>
#include <runtime/settings.h>
#include <runtime/ui/menu.h>
#include <runtime/ui/settings_menu.h>
#include <runtime/ui/strings.h>
#include <runtime/ui/texture_packs_menu.h>

#include <algorithm>
#include <string>
#include <vector>

using namespace ps1::gpu::texrep;
using ps1::ui::Action;
using ps1::ui::TexturePacksMenu;
using Names = std::vector<std::string>;

namespace {
PackList list(Names order, Names on) {
  PackList l;
  l.order = std::move(order);
  l.on = std::move(on);
  return l;
}
} // namespace

TEST(PackList, ActiveIsTheEnabledPacksInPriorityOrder) {
  const PackList l = list({"c", "a", "b"}, {"b", "c"});
  EXPECT_EQ(l.active(), (Names{"c", "b"}));
  EXPECT_TRUE(l.isOn("b"));
  EXPECT_FALSE(l.isOn("a"));
}

TEST(PackList, ToggleAndMove) {
  PackList l = list({"a", "b", "c"}, {});
  EXPECT_TRUE(l.toggle(1));
  EXPECT_EQ(l.active(), (Names{"b"}));
  EXPECT_TRUE(l.toggle(1));
  EXPECT_TRUE(l.active().empty());
  EXPECT_FALSE(l.toggle(3));
  EXPECT_FALSE(l.toggle(-1));
  l.toggle(0);
  l.toggle(2);
  EXPECT_EQ(l.move(2, -1), 1); // c above b
  EXPECT_EQ(l.order, (Names{"a", "c", "b"}));
  EXPECT_EQ(l.active(), (Names{"a", "c"}));
  EXPECT_EQ(l.move(0, -1), -1) << "already first";
  EXPECT_EQ(l.move(2, +1), -1) << "already last";
  EXPECT_EQ(l.move(0, +1), 1);
  EXPECT_EQ(l.active(), (Names{"c", "a"})) << "moving a pack changes who wins";
}

TEST(PackList, SplitAndJoin) {
  EXPECT_EQ(joinPacks({"a", "b"}), "a|b");
  EXPECT_EQ(splitPacks("a|b||c"), (Names{"a", "b", "c"}));
  EXPECT_TRUE(splitPacks("").empty());
}

TEST(PackList, SettingsRoundTrip) {
  const PackList l = list({"c", "a", "b"}, {"b", "c"});
  ps1::SettingsFile f;
  f.set("display", "texture_packs", joinPacks(l.active()));
  f.set("display", "texture_pack_order", joinPacks(l.order));
  std::string err;
  ps1::SettingsFile g;
  ASSERT_TRUE(g.loadText(f.text(), err)) << err;
  const bool haveNew = g.has("display", "texture_packs") || g.has("display", "texture_pack_order");
  EXPECT_TRUE(haveNew);
  const PackList back = makePackList(g.getString("display", "texture_pack_order", ""),
                                     g.getString("display", "texture_packs", ""),
                                     g.getString("display", "texture_pack", ""), {"a", "b", "c"},
                                     haveNew);
  EXPECT_EQ(back.order, l.order);
  EXPECT_EQ(back.active(), (Names{"c", "b"}));
  EXPECT_FALSE(back.isOn("a"));
}

TEST(PackList, OldSinglePackSettingMigratesToEnabledAndFirst) {
  ps1::SettingsFile f;
  std::string err;
  ASSERT_TRUE(f.loadText("[display]\ntexture_pack = \"b\"\n", err)) << err;
  const bool haveNew = f.has("display", "texture_packs") || f.has("display", "texture_pack_order");
  EXPECT_FALSE(haveNew);
  const PackList l = makePackList("", "", f.getString("display", "texture_pack", ""),
                                  {"a", "b", "c"}, haveNew);
  EXPECT_EQ(l.order, (Names{"b", "a", "c"})) << "b first, the others after, off";
  EXPECT_EQ(l.active(), (Names{"b"}));
  // "none" and an empty setting migrate to nothing enabled.
  EXPECT_TRUE(makePackList("", "", "none", {"a", "b"}, false).active().empty());
  EXPECT_TRUE(makePackList("", "", "", {"a", "b"}, false).active().empty());
  // The new keys win over a left-behind old one.
  EXPECT_EQ(makePackList("a|b", "a", "b", {"a", "b"}, true).active(), (Names{"a"}));
}

TEST(PackList, NewAndMissingPacksAreHandled) {
  // A pack found now but unknown to the file goes last, off; an enabled pack
  // that is no longer found stays (it may be a folder path); a disabled one
  // that is gone drops out.
  const PackList l = makePackList("z|a|gone", "a|ghost", "", {"a", "n"}, true);
  EXPECT_EQ(l.active(), (Names{"a", "ghost"}));
  EXPECT_FALSE(l.isOn("n"));
  EXPECT_EQ(std::find(l.order.begin(), l.order.end(), "gone"), l.order.end());
  EXPECT_EQ(l.order.back(), "n");
  // Enabled order without a saved full order: the enabled order stands.
  EXPECT_EQ(makePackList("", "b|a", "", {"a", "b"}, true).order, (Names{"b", "a"}));
}

TEST(TexturePacksMenu, TogglesWithLeftRightAndConfirm) {
  TexturePacksMenu m(list({"a", "b"}, {}));
  EXPECT_FALSE(m.takeChanged());
  m.handle(Action::Right); // already off: nothing
  EXPECT_FALSE(m.takeChanged());
  m.handle(Action::Left); // on is on the left
  EXPECT_TRUE(m.takeChanged());
  EXPECT_TRUE(m.list().isOn("a"));
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.takeChanged());
  EXPECT_FALSE(m.list().isOn("a"));
  m.handle(Action::Down);
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.list().isOn("b"));
  EXPECT_FALSE(m.finished());
  m.handle(Action::Down); // Back
  EXPECT_EQ(m.cursor(), 2);
  m.takeChanged();
  m.handle(Action::Left); // nothing to switch on the Back row
  EXPECT_FALSE(m.takeChanged());
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.finished());
}

TEST(TexturePacksMenu, L2R2MoveThePackAndTheCursorFollowsIt) {
  TexturePacksMenu m(list({"a", "b", "c"}, {"a", "b"}));
  m.handle(Action::NextStill); // a below b
  EXPECT_TRUE(m.takeChanged());
  EXPECT_EQ(m.list().order, (Names{"b", "a", "c"}));
  EXPECT_EQ(m.cursor(), 1);
  EXPECT_EQ(m.list().active(), (Names{"b", "a"})) << "b now wins over a";
  m.handle(Action::PrevStill);
  m.handle(Action::PrevStill); // at the top
  EXPECT_EQ(m.cursor(), 0);
  EXPECT_FALSE(m.status().empty());
  m.handle(Action::Down);
  m.handle(Action::Down);
  m.handle(Action::NextStill); // c is last
  EXPECT_EQ(m.list().order, (Names{"a", "b", "c"}));
  m.takeChanged();
  m.handle(Action::Down); // Back: L2/R2 do nothing
  m.handle(Action::NextStill);
  EXPECT_FALSE(m.takeChanged());
}

TEST(TexturePacksMenu, BackLeavesAndNoPacksStillHasBack) {
  TexturePacksMenu m(list({}, {}));
  EXPECT_EQ(m.rows(), 1);
  EXPECT_FALSE(m.view({}).footnote.empty());
  m.handle(Action::Back);
  EXPECT_TRUE(m.finished());
}

// Every state of the screen fits its window, in every language.
TEST(TexturePacksMenu, EveryStateFitsInEveryLanguage) {
  for (const std::string &code : ps1::ui::strings::languages()) {
    ASSERT_TRUE(ps1::ui::strings::setLanguage(code));
    auto fits = [&code](const TexturePacksMenu &m, const char *what) {
      for (const auto &p : ps1::ui::layoutProblems(m.view({})))
        ADD_FAILURE() << code << " " << what << ": " << p;
    };
    TexturePacksMenu none(list({}, {}));
    fits(none, "no packs");
    TexturePacksMenu m(list({"hd-characters-and-weapons", "test-checker", "test-checker-b"},
                            {"test-checker"}));
    fits(m, "browse");
    m.handle(Action::NextStill);
    fits(m, "moved");
    m.handle(Action::PrevStill);
    m.handle(Action::PrevStill);
    fits(m, "already first");
    for (int i = 0; i < 3; ++i)
      m.handle(Action::Down);
    fits(m, "back row");
  }
  ps1::ui::strings::setLanguage("en");
}

TEST(TexturePacksMenu, SettingsRowOpensTheScreen) {
  using ps1::ui::SettingsMenu;
  SettingsMenu sm({}, {});
  const auto items = sm.items();
  int i = 0;
  while (i < static_cast<int>(items.size()) && items[i] != SettingsMenu::Item::TexturePack)
    ++i;
  ASSERT_LT(i, static_cast<int>(items.size()));
  for (int k = 0; k < 40 && sm.cursor() != i; ++k) // disabled rows are skipped
    sm.handle(Action::Down);
  ASSERT_EQ(sm.cursor(), i);
  EXPECT_FALSE(sm.takeTexturePacksRequest());
  sm.handle(Action::Confirm);
  EXPECT_TRUE(sm.takeTexturePacksRequest());
  EXPECT_FALSE(sm.takeTexturePacksRequest());
}
