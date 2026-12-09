// StateRing / EventRing: the always-on rings of a bug report
// (runtime/debug/report_rings.h).
#include <gtest/gtest.h>

#include <runtime/debug/bug_report.h>
#include <runtime/debug/report_rings.h>

#include <runtime/input/input_script.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace ps1::debug;

TEST(InputRing, WrapsAndKeepsTheNewest) {
  InputRing r(3);
  for (uint32_t i = 1; i <= 5; ++i)
    r.push(i, 0xFFFF);
  ASSERT_EQ(r.size(), 3u);
  EXPECT_EQ(r.at(0).vblank, 3u);
  EXPECT_EQ(r.at(2).vblank, 5u);
}

TEST(InputRing, ScriptHasOneStepPerHeldRun) {
  InputRing r(100);
  // cross (bit 14) down for vblanks 10..12 and again at 14; up (bit 4) at 11.
  for (uint32_t v = 8; v <= 14; ++v) {
    uint16_t pad = 0xFFFF;
    if ((v >= 10 && v <= 12) || v == 14)
      pad &= ~(1u << 14);
    if (v == 11)
      pad &= ~(1u << 4);
    r.push(v, pad);
  }
  EXPECT_EQ(inputScriptText(r), "11:up/1,10:cross/3,14:cross/1");
}

TEST(InputRing, AGapInTheVblanksEndsTheRun) {
  InputRing r(10);
  r.push(5, 0xFFFF & ~(1u << 12));
  r.push(6, 0xFFFF & ~(1u << 12));
  r.push(3, 0xFFFF & ~(1u << 12)); // a state load moved the counter back
  EXPECT_EQ(inputScriptText(r), "5:triangle/2,3:triangle/1");
  EXPECT_EQ(inputScriptText(InputRing(4)), "");
}

TEST(InputRing, ScriptParsesBackAndReplaysTheSamePresses) {
  InputRing r(200);
  for (uint32_t v = 1; v <= 60; ++v) {
    uint16_t pad = 0xFFFF;
    if (v >= 5 && v < 20)
      pad &= ~(1u << 6); // down
    if (v >= 7 && v < 9)
      pad &= ~(1u << 15); // square
    r.push(v, pad);
  }
  std::vector<std::string> errors;
  auto script = ps1::input::InputScript::parse(inputScriptText(r), &errors);
  EXPECT_TRUE(errors.empty());
  uint16_t held = 0;
  auto read = [](uint32_t) { return uint8_t(0); };
  for (uint32_t v = 1; v <= 60; ++v) {
    for (auto &e : script.step(v, read))
      held = e.down ? (held | e.button) : (held & ~e.button);
    EXPECT_EQ(static_cast<uint16_t>(~held), r.at(v - 1).pad) << "vblank " << v;
  }
}

TEST(BugReportWriter, WritesInputsTxtAndTheReplayNote) {
  BugReportCapture c;
  c.wallTime = 1700000000;
  c.inputScript = "10:cross/3";
  c.summary.hasInputs = true;
  c.summary.inputsFrom = 10;
  c.summary.inputsTo = 99;
  BugReportWriter w;
  const auto root = std::filesystem::temp_directory_path() / "ps1_input_replay_test";
  std::filesystem::remove_all(root);
  w.setRoot(root);
  const auto dir = w.write(c);
  ASSERT_FALSE(dir.empty());
  std::string got, st;
  {
    std::ifstream in(dir / "inputs.txt", std::ios::binary);
    got.assign(std::istreambuf_iterator<char>(in), {});
    std::ifstream sum(dir / "summary.txt");
    st.assign(std::istreambuf_iterator<char>(sum), {});
  }
  EXPECT_EQ(got, "10:cross/3");
  EXPECT_NE(st.find("PS1_INPUT_SCRIPT=@inputs.txt"), std::string::npos);
  std::filesystem::remove_all(root);
}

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

TEST(InputRing, AxesRoundTripThroughTheScript) {
  InputRing r(200);
  for (uint32_t v = 1; v <= 40; ++v) {
    uint32_t axes = InputRecord::kAxesCentred;
    if (v >= 10 && v < 25)
      axes = 0x80FF8080u & 0xFFFFFF00u | 0x7F; // lx 7F, ly 80, rx FF, ry 80 (packed ly << 8)
    if (v >= 25 && v < 30)
      axes = 0xC0402010u;
    r.push(v, 0xFFFF, axes);
  }
  const std::string text = inputScriptText(r);
  EXPECT_EQ(text, "10:axes=7F80FF80,25:axes=102040C0,30:axes=80808080");
  std::vector<std::string> errors;
  auto script = ps1::input::InputScript::parse(text, &errors);
  EXPECT_TRUE(errors.empty());
  uint32_t axes = InputRecord::kAxesCentred;
  auto read = [](uint32_t) { return uint8_t(0); };
  for (uint32_t v = 1; v <= 40; ++v) {
    for (auto &e : script.step(v, read))
      if (e.down && e.button == ps1::input::InputScript::kAxes)
        ASSERT_TRUE(ps1::input::InputScript::parseAxes(script.steps()[e.step].arg, axes));
    EXPECT_EQ(axes, r.at(v - 1).axes) << "vblank " << v;
  }
}

TEST(InputRing, CentredSticksWriteNoAxesSteps) {
  InputRing r(10);
  r.push(1, 0xFFFF);
  r.push(2, 0xFFFF & ~(1u << 14));
  EXPECT_EQ(inputScriptText(r), "2:cross/1");
}

TEST(InputScript, AxesStepsParseOrAreRejected) {
  std::vector<std::string> errors;
  auto s = ps1::input::InputScript::parse("5:axes=00FF8080,6:axes=80,7:axes=ZZ808080", &errors);
  EXPECT_EQ(s.steps().size(), 1u);
  EXPECT_EQ(errors.size(), 2u);
  uint32_t a = 0;
  EXPECT_TRUE(ps1::input::InputScript::parseAxes("00FF8080", a));
  EXPECT_EQ(a, 0x8080FF00u);
}

TEST(InputRing, ReplayStartsRightAfterAStateVblank) {
  InputRing r(50);
  for (uint32_t v = 100; v < 110; ++v)
    r.push(v, v >= 103 ? uint16_t(0xFFFF & ~(1u << 14)) : uint16_t(0xFFFF));
  EXPECT_EQ(r.indexAfter(101), 2u);
  EXPECT_EQ(inputScriptText(r, r.indexAfter(101)), "103:cross/7");
  EXPECT_EQ(r.indexAfter(99), 0u);   // the ring starts right after it
  EXPECT_EQ(r.indexAfter(98), r.size()); // a hole between the state and the ring
  EXPECT_EQ(r.indexAfter(109), r.size()); // nothing after it yet
  r.push(5, 0xFFFF); // a state load: a new timeline
  r.push(6, 0xFFFF);
  EXPECT_EQ(r.indexAfter(5), r.size() - 1);
  EXPECT_EQ(r.indexAfter(101), r.size()); // before the load
}
