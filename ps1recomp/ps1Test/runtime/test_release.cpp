// Release selection and hook gating (runtime/release.h,
// docs/notes/international.md): USA addresses never reach another release.

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/release.h"

#include <gtest/gtest.h>

namespace {

int g_calls = 0;
void countingHook(recomp_context *) { ++g_calls; }

const char *kTable = R"(
[release]
serial = "SLES-02754"
[addresses]
"vs.menu_state" = "0x800F51B8"
"load_turbo.busy_word" = 0x800509D8
"MENU7:0x80106E70" = "0x80106E80"
[[entry_hooks]]
name = "rel_test_ported"
address = "0x80043940"
)";

class ReleaseTest : public ::testing::Test {
protected:
  void TearDown() override { ps1::release::reset(); }
};

TEST_F(ReleaseTest, BaseByDefault) {
  ps1::release::reset();
  EXPECT_TRUE(ps1::release::isBase());
  EXPECT_EQ(ps1::release::addr("vs.menu_state", 0x800F51C0), 0x800F51C0u);
  EXPECT_TRUE(ps1::release::hookAllowed("anything"));
}

TEST_F(ReleaseTest, UsaSerialIsBase) {
  std::string err;
  EXPECT_TRUE(ps1::release::select("SLUS-01040", "does-not-exist", err));
  EXPECT_TRUE(ps1::release::isBase());
  EXPECT_EQ(ps1::release::current().id, "us");
}

TEST_F(ReleaseTest, MissingTableTurnsEverythingOff) {
  std::string err;
  EXPECT_FALSE(ps1::release::select("SLES-02754", "does-not-exist", err));
  EXPECT_FALSE(err.empty());
  EXPECT_FALSE(ps1::release::isBase());
  EXPECT_EQ(ps1::release::current().video, "pal");
  EXPECT_EQ(ps1::release::addr("vs.menu_state", 0x800F51C0), 0u);
  EXPECT_FALSE(ps1::release::hookAllowed("vs_pad_read"));
}

TEST_F(ReleaseTest, TableAddressesAndHooks) {
  std::string err;
  ps1::release::select("SLES-02754", "does-not-exist", err);
  ASSERT_TRUE(ps1::release::loadTable("SLES-02754", kTable, err)) << err;
  EXPECT_EQ(ps1::release::addr("vs.menu_state", 0x800F51C0), 0x800F51B8u);
  EXPECT_EQ(ps1::release::addr("load_turbo.busy_word", 0x80050460), 0x800509D8u);
  EXPECT_EQ(ps1::release::addr("vs.control_mode", 0x800F196C), 0u); // not ported
  EXPECT_TRUE(ps1::release::hookAllowed("rel_test_ported"));
  EXPECT_FALSE(ps1::release::hookAllowed("vs_chest_menu"));
}

TEST_F(ReleaseTest, ScriptMarkersFollowTheRelease) {
  EXPECT_EQ(ps1::release::scriptAddr(0x800F51C0), 0x800F51C0u); // base: unchanged
  std::string err;
  ps1::release::select("SLES-02754", "does-not-exist", err);
  ASSERT_TRUE(ps1::release::loadTable("SLES-02754", kTable, err)) << err;
  const char *unported = nullptr;
  EXPECT_EQ(ps1::release::scriptAddr(0x800F51C0, &unported), 0x800F51B8u);
  EXPECT_EQ(unported, nullptr);
  EXPECT_EQ(ps1::release::scriptAddr(0x80000000, &unported), 0x80000000u); // no marker
  EXPECT_EQ(unported, nullptr);
  // vs.control_mode isn't in kTable: left as is, and named
  EXPECT_EQ(ps1::release::scriptAddr(0x800F196C, &unported), 0x800F196Cu);
  EXPECT_STREQ(unported, "vs.control_mode");
}

TEST_F(ReleaseTest, GroupAddressesByModule) {
  EXPECT_EQ(ps1::release::at("MENU7", 0x80106E70), 0x80106E70u); // base
  EXPECT_TRUE(ps1::release::allPorted("MENU7", {0x80106E70, 0x80107E98}));
  std::string err;
  ps1::release::select("SLES-02754", "does-not-exist", err);
  ASSERT_TRUE(ps1::release::loadTable("SLES-02754", kTable, err)) << err;
  EXPECT_EQ(ps1::release::at("MENU7", 0x80106E70), 0x80106E80u);
  EXPECT_EQ(ps1::release::at("TITLE", 0x80106E70), 0u); // another module
  EXPECT_EQ(ps1::release::at("MENU7", 0x80107E98), 0u); // not ported
  EXPECT_TRUE(ps1::release::allPorted("MENU7", {0x80106E70}));
  EXPECT_FALSE(ps1::release::allPorted("MENU7", {0x80106E70, 0x80107E98}));
  EXPECT_EQ(ps1::release::port(0x80106E70), 0x80106E80u); // any module
  EXPECT_EQ(ps1::release::port(0x80107E98), 0u);
}

TEST_F(ReleaseTest, TableForAnotherSerialIsRefused) {
  std::string err;
  ps1::release::select("SLES-02755", "does-not-exist", err);
  EXPECT_FALSE(ps1::release::loadTable("SLES-02755", kTable, err));
  EXPECT_EQ(ps1::release::addr("vs.menu_state", 0x800F51C0), 0u);
}

TEST_F(ReleaseTest, JapaneseEditionsShareOneTable) {
  std::string err;
  ps1::release::select("SCPS-45486", "does-not-exist", err);
  EXPECT_EQ(ps1::release::current().id, "jp");
  EXPECT_NE(err.find("SLPS-02377"), std::string::npos) << err;
  EXPECT_STREQ(ps1::release::languageOf("SLES-02756"), "de");
}

TEST_F(ReleaseTest, EntryHookGatedOffBaseRelease) {
  ps1::Memory mem;
  recomp_context ctx;
  ctx.reset();
  ctx.mem = &mem;
  psyq_register_entry_hook("rel_test_ported", &countingHook);
  psyq_register_entry_hook("rel_test_usa_only", &countingHook);
  g_calls = 0;
  psyq_entry_hook("rel_test_usa_only", &ctx); // base release: runs
  EXPECT_EQ(g_calls, 1);
  std::string err;
  ps1::release::select("SLES-02754", "does-not-exist", err);
  ASSERT_TRUE(ps1::release::loadTable("SLES-02754", kTable, err));
  psyq_entry_hook("rel_test_usa_only", &ctx); // not ported: refused
  EXPECT_EQ(g_calls, 1);
  psyq_entry_hook("rel_test_ported", &ctx);
  EXPECT_EQ(g_calls, 2);
}

} // namespace
