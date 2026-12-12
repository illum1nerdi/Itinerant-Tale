// The Bestiary (runtime/ui/bestiary.h): MON.BIN and zone-file parsing, the
// reveal set, stat ranges and the screen's cursor. Made-up records only (no
// game data). PS1_SECOND_SCREEN_SHOT=<dir> also writes the screen as PNGs.

#include "runtime/debug/bug_report.h"
#include "runtime/debug/vs_rooms.h"
#include "runtime/psyq/vs_text_codec.h"
#include "runtime/ui/bestiary.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <string>

using namespace ps1::ui;

namespace {

void put16(std::vector<uint8_t> &d, size_t at, int v) {
  d[at] = static_cast<uint8_t>(v & 0xFF);
  d[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}
void put32(std::vector<uint8_t> &d, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    d[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
std::vector<uint8_t> text(const std::string &s) {
  std::vector<uint8_t> v;
  EXPECT_TRUE(vs_text::encode(s, 0, v));
  v.push_back(0xE7);
  return v;
}

const GameTextDecoder kDecode = [](const uint8_t *p, size_t n) {
  return ps1::debug::vs::decodeText(p, n);
};

struct MonRec {
  std::string name, desc;
  int cls, first, count;
};

// 150 records of 0x2C, then the description table and its strings.
std::vector<uint8_t> makeMon(const std::vector<MonRec> &recs) {
  const size_t table = 150 * 0x2C;
  std::vector<uint8_t> d(table + 300, 0);
  std::vector<uint8_t> strings;
  for (size_t i = 0; i < 150; ++i) {
    const size_t r = i * 0x2C;
    if (i < recs.size()) {
      put16(d, r + 2, recs[i].cls);
      put16(d, r + 4, recs[i].first);
      put16(d, r + 6, recs[i].count);
      // The game's names start with a 2-byte layout code (0xFA nn).
      std::vector<uint8_t> nm = {0xFA, 0x0E};
      const auto t = text(recs[i].name);
      nm.insert(nm.end(), t.begin(), t.end());
      std::copy(nm.begin(), nm.end(), d.begin() + static_cast<long>(r + 0x10));
    }
    const size_t at = 300 + strings.size(); // in bytes from the table
    put16(d, table + 2 * i, static_cast<int>(at / 2));
    const auto t = text(i < recs.size() ? recs[i].desc : std::string("x"));
    strings.insert(strings.end(), t.begin(), t.end());
    if (strings.size() % 2)
      strings.push_back(0);
  }
  d.insert(d.end(), strings.begin(), strings.end());
  return d;
}

struct Tpl {
  int subtype, cls, hp, mp, str, intel, agl;
  std::string name;
};

std::vector<uint8_t> makeZnd(const std::vector<Tpl> &tpls) {
  const size_t eo = 0x40, n = tpls.size();
  std::vector<uint8_t> d(eo + 4 + 8 * n + 0x464 * n, 0);
  put32(d, 8, eo);
  put32(d, eo, static_cast<uint32_t>(n));
  for (size_t i = 0; i < n; ++i) {
    const size_t r = eo + 4 + 8 * n + 0x464 * i;
    put16(d, r, tpls[i].subtype);
    d[r + 3] = static_cast<uint8_t>(tpls[i].cls << 5 | 3);
    const auto t = text(tpls[i].name);
    std::copy(t.begin(), t.end(), d.begin() + static_cast<long>(r + 4));
    put16(d, r + 0x1C, tpls[i].hp);
    put16(d, r + 0x1E, tpls[i].mp);
    d[r + 0x20] = static_cast<uint8_t>(tpls[i].str);
    d[r + 0x21] = static_cast<uint8_t>(tpls[i].intel);
    d[r + 0x22] = static_cast<uint8_t>(tpls[i].agl);
  }
  return d;
}

BestiaryCatalog sampleCatalog() {
  BestiaryCatalog cat;
  std::vector<MonRec> recs;
  for (int i = 0; i < 30; ++i)
    recs.push_back({"Testling " + std::to_string(i), "A made-up creature number " +
                                                         std::to_string(i) + " for this test.",
                    i % 6, 2 + 3 * i, 2});
  recs[1].name = "Test Goblin";
  EXPECT_TRUE(parseMonBin(makeMon(recs), kDecode, cat));
  // Entry 1 covers subtypes 5 and 6, which differ (two areas).
  addZndBases(makeZnd({{5, 1, 96, 0, 51, 30, 44, "Test Goblin"},
                       {6, 1, 140, 10, 60, 30, 48, "Test Goblin"},
                       {2, 0, 50, 5, 20, 20, 20, "Testling 0"}}),
              kDecode, cat);
  return cat;
}

void maybeShoot(const Canvas &c, const std::string &name) {
  const char *dir = std::getenv("PS1_SECOND_SCREEN_SHOT");
  if (!dir || !*dir)
    return;
  const auto png = ps1::debug::encodePng(c.rgb.data(), c.w, c.h);
  std::ofstream(std::string(dir) + "/" + name + ".png", std::ios::binary)
      .write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
}

} // namespace

TEST(Bestiary, ParsesMonBin) {
  const auto cat = sampleCatalog();
  ASSERT_EQ(cat.entries.size(), 30u);
  EXPECT_EQ(cat.entries[1].name, "Test Goblin");
  EXPECT_EQ(cat.entries[1].firstSubtype, 5);
  EXPECT_EQ(cat.entries[1].subtypeCount, 2);
  EXPECT_EQ(cat.entries[1].classId, 1);
  EXPECT_EQ(cat.entries[3].description, "A made-up creature number 3 for this test.");
  EXPECT_EQ(cat.entryOf(6), 1);
  EXPECT_EQ(cat.entryOf(7), -1); // between ranges
  EXPECT_EQ(cat.entryOf(200), -1);
}

TEST(Bestiary, RejectsBadMonBin) {
  BestiaryCatalog cat;
  EXPECT_FALSE(parseMonBin({}, kDecode, cat));
  EXPECT_FALSE(parseMonBin(std::vector<uint8_t>(100, 0), kDecode, cat));
  auto mon = makeMon({{"A", "a", 0, 280, 20}}); // runs past the reveal set
  EXPECT_FALSE(parseMonBin(mon, kDecode, cat));
  EXPECT_TRUE(cat.entries.empty());
}

TEST(Bestiary, ReadsZoneTemplates) {
  const auto cat = sampleCatalog();
  ASSERT_EQ(cat.bases.count(5), 1u);
  const auto &b = cat.bases.at(5);
  EXPECT_EQ(b.hp, 96);
  EXPECT_EQ(b.str, 51);
  EXPECT_EQ(b.enemyClass, 1);
  EXPECT_EQ(b.name, "Test Goblin");
  EXPECT_EQ(addZndBases(std::vector<uint8_t>(16, 0), kDecode, const_cast<BestiaryCatalog &>(cat)),
            0);
}

TEST(Bestiary, RevealAndStatRanges) {
  const auto cat = sampleCatalog();
  BestiaryBits bits;
  EXPECT_FALSE(entryRevealed(cat.entries[1], bits));
  EXPECT_EQ(revealedCount(cat, bits), 0);
  bits.set(6);
  EXPECT_TRUE(entryRevealed(cat.entries[1], bits));
  EXPECT_EQ(revealedCount(cat, bits), 1);
  // Only the Analyzed variant's stats show.
  auto st = entryStats(cat, cat.entries[1], bits);
  ASSERT_TRUE(st.any);
  EXPECT_EQ(statRangeText(st.hp), "140");
  bits.set(5);
  st = entryStats(cat, cat.entries[1], bits);
  EXPECT_EQ(statRangeText(st.hp), "96-140");
  EXPECT_EQ(statRangeText(st.intel), "30");
  EXPECT_EQ(st.enemyClass, 1);
  // Revealed but with no template: the class from MON.BIN, no stats.
  bits.set(8);
  st = entryStats(cat, cat.entries[2], bits);
  EXPECT_FALSE(st.any);
  EXPECT_EQ(st.enemyClass, 2);
}

TEST(Bestiary, MenuCursorPagesAndWraps) {
  const auto cat = sampleCatalog();
  BestiaryMenu m(cat, {});
  m.handle(Action::Up); // wraps to the last
  EXPECT_EQ(m.cursor(), 29);
  EXPECT_EQ(m.top(), 30 - BestiaryMenu::kRows);
  m.handle(Action::Down);
  EXPECT_EQ(m.cursor(), 0);
  EXPECT_EQ(m.top(), 0);
  m.handle(Action::NextPage);
  EXPECT_EQ(m.cursor(), BestiaryMenu::kRows);
  m.handle(Action::Right);
  EXPECT_EQ(m.cursor(), 29); // clamped
  m.handle(Action::Left);
  EXPECT_EQ(m.cursor(), 29 - BestiaryMenu::kRows);
  EXPECT_FALSE(m.finished());
  m.handle(Action::Confirm); // nothing to confirm
  EXPECT_FALSE(m.finished());
  m.handle(Action::Back);
  EXPECT_TRUE(m.finished());
}

TEST(Bestiary, DrawsHiddenAndRevealedEntries) {
  const auto cat = sampleCatalog();
  BestiaryBits bits;
  bits.set(5);
  bits.set(6);
  bits.set(2);
  BestiaryMenu m(cat, bits);
  m.handle(Action::Down); // Test Goblin
  Canvas c;
  c.clear({40, 60, 40});
  m.draw(c);
  maybeShoot(c, "bestiary_revealed");
  m.handle(Action::Down); // still ????
  Canvas h;
  h.clear({40, 60, 40});
  m.draw(h);
  maybeShoot(h, "bestiary_hidden");
  EXPECT_NE(c.rgb, h.rgb);
  // No catalogue (no disc): a message, no crash.
  BestiaryCatalog none;
  BestiaryMenu e(none, {});
  Canvas n;
  e.draw(n);
  e.handle(Action::Down);
  e.handle(Action::Confirm);
  EXPECT_TRUE(e.finished());
}

TEST(Bestiary, EntryNumberIsPlaceOutOfTotal) {
  EXPECT_EQ(entryNumberText(0, 78), "01/78");
  EXPECT_EQ(entryNumberText(33, 78), "34/78");
  EXPECT_EQ(entryNumberText(77, 78), "78/78");
  EXPECT_EQ(entryNumberText(6, 120), "007/120");
}
