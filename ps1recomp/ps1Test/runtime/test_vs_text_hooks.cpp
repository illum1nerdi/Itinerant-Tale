// Translation-pack hooks (src/psyq/vs_text.cpp) driven through the entry-hook
// dispatcher with made-up strings (no game text): printf templates, the
// menus' information line and coverage recording.

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/psyq/vs_text_codec.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <sstream>

namespace {

constexpr uint32_t kHostText = 0x9F000000;

std::vector<uint8_t> enc(const char *s) {
  std::vector<uint8_t> out;
  EXPECT_TRUE(vs_text::encode(s, 0, out)) << s;
  return out;
}

class VsTextHooks : public ::testing::Test {
protected:
  void SetUp() override {
    psyq_register_text(); // no PS1_TEXT_PACK in tests: registers the hooks only
    ctx.reset();
    ctx.mem = &mem;
  }
  void TearDown() override { vs_text_install_test_pack({}); }

  void put(uint32_t addr, const std::vector<uint8_t> &bytes) {
    for (size_t i = 0; i < bytes.size(); ++i)
      mem.write8(addr + static_cast<uint32_t>(i), bytes[i]);
    mem.write8(addr + static_cast<uint32_t>(bytes.size()), vs_text::kTerminator);
  }
  std::vector<uint8_t> at(uint32_t addr) {
    std::vector<uint8_t> out;
    for (uint8_t b; (b = mem.read8(addr)) != vs_text::kTerminator && out.size() < 512; ++addr)
      out.push_back(b);
    return out;
  }

  ps1::Memory mem;
  recomp_context ctx;
};

TEST_F(VsTextHooks, PrintfTemplateIsSwapped) {
  const auto orig = enc("Gained {int:0} HP"), tr = enc("+{int:0} PV");
  vs_text_install_test_pack({{orig, tr}});
  put(0x80010000, orig);
  ctx.r[4] = 0x80020000;
  ctx.r[5] = 0x80010000;
  psyq_entry_hook("vs_text_printf", &ctx);
  EXPECT_EQ(ctx.r[4], 0x80020000u); // dest untouched
  ASSERT_EQ(ctx.r[5] & 0xFF000000u, kHostText & 0xFF000000u);
  EXPECT_EQ(at(ctx.r[5]), tr);
}

TEST_F(VsTextHooks, PrintfKeepsALongerTemplateInTheOriginal) {
  const auto orig = enc("Hit {int:0}"), tr = enc("Getroffen fuer {int:0} Punkte");
  vs_text_install_test_pack({{orig, tr}});
  put(0x80010000, orig);
  ctx.r[5] = 0x80010000;
  psyq_entry_hook("vs_text_printf", &ctx);
  EXPECT_EQ(ctx.r[5], 0x80010000u); // a fixed game buffer could overflow
}

TEST_F(VsTextHooks, PrintfLeavesUnknownStrings) {
  vs_text_install_test_pack({{enc("Alpha"), enc("Beta")}});
  put(0x80010000, enc("Gamma"));
  ctx.r[5] = 0x80010000;
  psyq_entry_hook("vs_text_printf", &ctx);
  EXPECT_EQ(ctx.r[5], 0x80010000u);
}

TEST_F(VsTextHooks, InformationLineKeepsTheGamesPrefix) {
  const auto orig = enc("Equip a weapon."), tr = enc("Équipe une arme, longue phrase ici.");
  vs_text_install_test_pack({{orig, tr}});
  put(0x80010000, orig);
  // vs_mainmenu_setInformationMessage(msg) ...
  ctx.r[4] = 0x80010000;
  psyq_entry_hook("vs_text_info", &ctx);
  // ... copies msg behind two bytes in its buffer and calls setTextBox(7, buffer).
  std::vector<uint8_t> buf{0xFA, 0x03};
  buf.insert(buf.end(), orig.begin(), orig.end());
  put(0x80030000, buf);
  ctx.r[4] = 7;
  ctx.r[5] = 0x80030000;
  psyq_entry_hook("vs_text_box", &ctx);
  std::vector<uint8_t> want{0xFA, 0x03};
  want.insert(want.end(), tr.begin(), tr.end());
  EXPECT_EQ(at(ctx.r[5]), want);
  // A second time reuses the same copy.
  const uint32_t first = ctx.r[5];
  ctx.r[4] = 0x80010000;
  psyq_entry_hook("vs_text_info", &ctx);
  ctx.r[4] = 7;
  ctx.r[5] = 0x80030000;
  psyq_entry_hook("vs_text_box", &ctx);
  EXPECT_EQ(ctx.r[5], first);
}

// The scroll lists pass a row record's description field: F8 00, then the text.
TEST_F(VsTextHooks, InformationLineFromAListRowKeepsItsHeader) {
  const auto orig = enc("Select options."), tr = enc("Choisir les options de la carte.");
  vs_text_install_test_pack({{orig, tr}});
  std::vector<uint8_t> row{0xF8, 0x00};
  row.insert(row.end(), orig.begin(), orig.end());
  put(0x80010000, row);
  ctx.r[4] = 0x80010000;
  psyq_entry_hook("vs_text_info", &ctx);
  std::vector<uint8_t> buf{0xFA, 0x03};
  buf.insert(buf.end(), row.begin(), row.end());
  put(0x80030000, buf);
  ctx.r[4] = 7;
  ctx.r[5] = 0x80030000;
  psyq_entry_hook("vs_text_box", &ctx);
  std::vector<uint8_t> want{0xFA, 0x03, 0xF8, 0x00};
  want.insert(want.end(), tr.begin(), tr.end());
  EXPECT_EQ(at(ctx.r[5]), want);
}

TEST_F(VsTextHooks, MemoryCardMessageIsSwapped) {
  const auto orig = enc("Game saved."), tr = enc("Partie sauvegardée, tout va bien.");
  vs_text_install_test_pack({{orig, tr}});
  put(0x80010000, orig);
  ctx.r[4] = 0x80010000; // printString(text, x, y, clut): drawn from the pointer
  ctx.r[5] = 16;
  psyq_entry_hook("vs_text_card_print", &ctx);
  EXPECT_EQ(at(ctx.r[4]), tr);
  EXPECT_EQ(ctx.r[5], 16u);
}

TEST_F(VsTextHooks, MemoryCardLabelMustFitItsField) {
  const auto shortOrig = enc("LOAD"), longOrig = enc("SAVE");
  vs_text_install_test_pack({{shortOrig, enc("CHARGER")},
                             {longOrig, enc("Sauvegarder sur la carte memoire")}});
  put(0x80010000, shortOrig);
  put(0x80010100, longOrig);
  ctx.r[7] = 0x80010000; // initFileMenuElement(id, xy, wh, text): copies 32 bytes
  psyq_entry_hook("vs_text_card_element", &ctx);
  EXPECT_EQ(at(ctx.r[7]), enc("CHARGER"));
  ctx.r[7] = 0x80010100;
  psyq_entry_hook("vs_text_card_element", &ctx);
  EXPECT_EQ(ctx.r[7], 0x80010100u); // 33 bytes would overrun the element
}

TEST_F(VsTextHooks, InformationNoteIsUsedOnce) {
  const auto orig = enc("Equip a weapon."), tr = enc("Arme.");
  vs_text_install_test_pack({{orig, tr}});
  put(0x80010000, orig);
  ctx.r[4] = 0x80010000;
  psyq_entry_hook("vs_text_info", &ctx);
  put(0x80030000, enc("XXOther"));
  ctx.r[4] = 7;
  ctx.r[5] = 0x80030000;
  psyq_entry_hook("vs_text_box", &ctx);
  ASSERT_NE(ctx.r[5], 0x80030000u);
  ctx.r[5] = 0x80030000; // the next box call has no pending note
  psyq_entry_hook("vs_text_box", &ctx);
  EXPECT_EQ(ctx.r[5], 0x80030000u);
}

TEST_F(VsTextHooks, CoverageListsSeenAndUnseen) {
  const auto a = enc("Alpha"), b = enc("Bravo");
  vs_text_install_test_pack({{a, enc("Alfa")}, {b, enc("Bravissimo")}});
  const std::string file = ::testing::TempDir() + "vs_text_coverage.txt";
  vs_text_set_coverage(file.c_str());
  put(0x80010000, a);
  ctx.r[4] = 0;
  ctx.r[5] = 0x80010000;
  psyq_entry_hook("vs_text_box", &ctx);
  vs_text_write_coverage();
  std::ifstream in(file);
  std::stringstream ss;
  ss << in.rdbuf();
  const std::string body = ss.str();
  EXPECT_NE(body.find("1 seen, 1 not seen"), std::string::npos) << body;
  EXPECT_NE(body.find("box key:"), std::string::npos) << body;
  EXPECT_NE(body.find("- key:"), std::string::npos) << body;
  vs_text_set_coverage(nullptr);
  std::remove(file.c_str());
}

std::string slurp(const std::string &file) {
  std::ifstream in(file, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// Test runs end by killing the game, so each first sighting is on disk at once.
TEST_F(VsTextHooks, CoverageAppendsEachFirstSightingAtOnce) {
  const auto a = enc("Alpha");
  vs_text_install_test_pack({{a, enc("Alfa")}, {enc("Bravo"), enc("Bravissimo")}});
  const std::string file = ::testing::TempDir() + "vs_text_coverage_live.txt";
  vs_text_set_coverage(file.c_str());
  put(0x80010000, a);
  ctx.r[4] = 0;
  ctx.r[5] = 0x80010000;
  psyq_entry_hook("vs_text_box", &ctx);
  ctx.r[5] = 0x80010000;
  psyq_entry_hook("vs_text_box", &ctx); // seen again: no second line
  ctx.r[5] = 0x80010000;
  psyq_entry_hook("vs_text_printf", &ctx); // another hook: a line of its own
  const std::string body = slurp(file); // no write_coverage: as after a kill
  EXPECT_EQ(body.rfind("box key:", 0), 0u) << body;
  EXPECT_EQ(body.find("box key:", 1), std::string::npos) << body;
  EXPECT_NE(body.find("\nprintf key:"), std::string::npos) << body;
  vs_text_set_coverage(nullptr);
  std::remove(file.c_str());
}

// A folder gets one file per process, so parallel runs keep their own.
TEST_F(VsTextHooks, CoverageFolderGetsAFilePerProcess) {
  vs_text_install_test_pack({{enc("Alpha"), enc("Alfa")}});
  const std::string dir = ::testing::TempDir() + "vs_text_cov_dir/";
  vs_text_set_coverage(dir.c_str());
  const std::string file = vs_text_coverage_file();
  EXPECT_EQ(file.rfind(::testing::TempDir(), 0), 0u) << file;
  EXPECT_NE(file.find("text-coverage-"), std::string::npos) << file;
  EXPECT_TRUE(std::ifstream(file).good()) << file;
  vs_text_set_coverage(nullptr);
  std::remove(file.c_str());
}

} // namespace
