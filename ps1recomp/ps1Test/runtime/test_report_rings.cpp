// StateRing / EventRing: the always-on rings of a bug report
// (runtime/debug/report_rings.h).
#include <gtest/gtest.h>

#include <runtime/debug/bug_report.h>
#include <runtime/debug/report_rings.h>

#include <string>

using namespace ps1::debug;

TEST(StateRing, WrapsAndKeepsTheNewestAtFixedCapacity) {
  StateRing r(4);
  for (uint32_t i = 1; i <= 10; ++i) {
    StateRecord s;
    s.vblank = i;
    r.push(s);
  }
  EXPECT_EQ(r.capacity(), 4u);
  ASSERT_EQ(r.size(), 4u);
  EXPECT_EQ(r.at(0).vblank, 7u);
  EXPECT_EQ(r.at(3).vblank, 10u);
}

TEST(StateRing, CsvRowsAndMissingStats) {
  StateRing r(3);
  StateRecord a;
  a.vblank = 5;
  a.zone = 9;
  a.room = 2;
  a.control = 1;
  a.menu = 0x3F;
  a.hasStats = true;
  a.hp = 100;
  a.hpMax = 120;
  a.mp = 7;
  a.hasPos = true;
  a.posX = -40;
  a.posY = 12;
  a.posZ = 300;
  a.facing = 2048;
  r.push(a);
  StateRecord b;
  b.vblank = 6;
  r.push(b);
  const std::string csv = stateCsv(r);
  EXPECT_EQ(csv, std::string(stateCsvHeader()) + "5,9,2,1,3F,0,0,100,120,7,-40,12,300,2048\n" +
                     "6,0,0,0,00,0,0,,,,,,,\n");
}

TEST(StateRing, FiveMinutesAreAboutAMegabyteOfRecords) {
  EXPECT_EQ(kRingVblanks, 18000u);
  EXPECT_LE(sizeof(StateRecord), 32u);
}

TEST(EventRing, WrapsKeepingNewest) {
  EventRing r(3);
  for (int i = 0; i < 7; ++i)
    r.push(static_cast<uint32_t>(i), "event " + std::to_string(i));
  EXPECT_EQ(r.capacity(), 3u);
  ASSERT_EQ(r.size(), 3u);
  const auto last = r.last(10);
  ASSERT_EQ(last.size(), 3u);
  EXPECT_NE(last[0].find("event 4"), std::string::npos);
  EXPECT_NE(last[2].find("event 6"), std::string::npos);
}

TEST(EventRing, RepeatsCollapseAndLongLinesAreCut) {
  EventRing r(8);
  for (int i = 0; i < 5; ++i)
    r.push(10, "[DISPATCH] Unknown target\n");
  r.push(11, std::string(1000, 'x'));
  ASSERT_EQ(r.size(), 2u);
  const auto l = r.last(2);
  EXPECT_NE(l[0].find("(x5)"), std::string::npos);
  EXPECT_LE(l[1].size(), EventRing::kTextMax + 16);
}

TEST(EventRing, TextHonoursTheWindow) {
  EventRing r(8);
  r.push(10, "old");
  r.push(1000, "new");
  const std::string t = r.text(1010, 100);
  EXPECT_EQ(t.find("old"), std::string::npos);
  EXPECT_NE(t.find("new"), std::string::npos);
}

TEST(EventRing, DumpRawMatchesText) {
  EventRing r(4);
  r.push(1, "a");
  r.push(2, "b");
  std::string out;
  r.dumpRaw([](void *c, const char *p, std::size_t n) { static_cast<std::string *>(c)->append(p, n); },
            &out);
  EXPECT_EQ(out, r.text(2));
}

TEST(ReportSummary, ListsWhereAndTheLastEventsAndFiles) {
  ReportSummary s;
  s.build = "abc1234";
  s.built = "Dec  7 2026";
  s.time = "2026-12-07 10:00:00";
  s.trigger = "key";
  s.vblank = 1500;
  s.zone = 9;
  s.room = 0;
  s.roomName = "Wine Cellar";
  s.hasPos = true;
  s.posX = -40;
  s.posY = 0;
  s.posZ = 300;
  s.facing = 2048;
  s.lastEvents = {"   100  [CDREAD] lba=1 file=X"};
  const std::string t = summaryText(s, {{"state.csv", 1234}, {"shots/ (2 files)", 0}});
  EXPECT_NE(t.find("zone 9 room 0 - Wine Cellar"), std::string::npos) << t;
  EXPECT_NE(t.find("x -40 y 0 z 300 facing 2048"), std::string::npos) << t;
  EXPECT_NE(t.find("[CDREAD] lba=1"), std::string::npos);
  EXPECT_NE(t.find("state.csv"), std::string::npos);
  EXPECT_NE(t.find("abc1234"), std::string::npos);
}

TEST(IsEventLine, WarningsAndTaggedLines) {
  EXPECT_TRUE(isEventLine("[GPU] WARNING: Unknown GP0 opcode 0x12", 2));
  EXPECT_TRUE(isEventLine("[DISPATCH] Unknown target: 0x80012345", 4));
  EXPECT_TRUE(isEventLine("[Overlay] Activating 'battle'", 2));
  EXPECT_TRUE(isEventLine("[CDREAD] lba=100 file=X", 2));
  EXPECT_TRUE(isEventLine("[stall] depth=3", 1));
  EXPECT_FALSE(isEventLine("[pad] keyboard layout:", 2));
  EXPECT_FALSE(isEventLine("[input] controls: built-in layout", 2));
}
