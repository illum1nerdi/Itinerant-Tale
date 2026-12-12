// InputScript: PS1_INPUT_SCRIPT parsing and playback (runtime/input/input_script.h).
#include <gtest/gtest.h>
#include <runtime/input/input.h>
#include <runtime/input/input_script.h>

#include <map>

using namespace ps1::input;

namespace {

// Runs the script from VBlank `from` to `to` and records each event as
// "<vblank>+<button>" (down) or "<vblank>-<button>" (up).
std::vector<std::string> run(InputScript &s, std::map<uint32_t, uint8_t> &ram, uint32_t from,
                             uint32_t to,
                             const std::function<void(uint32_t)> &before = {}) {
  std::vector<std::string> out;
  for (uint32_t v = from; v <= to; ++v) {
    if (before)
      before(v);
    for (const auto &e : s.step(v, [&](uint32_t a) { return ram[a]; }))
      out.push_back(std::to_string(v) + (e.down ? "+" : "-") + std::to_string(e.button));
  }
  return out;
}

} // namespace

TEST(InputScript, AbsolutePressesKeepTheirOldMeaning) {
  InputScript s = InputScript::parse("10:cross,20:start/3");
  std::map<uint32_t, uint8_t> ram;
  const auto ev = run(s, ram, 0, 40);
  const std::vector<std::string> want = {
      "10+" + std::to_string(BTN_CROSS), "18-" + std::to_string(BTN_CROSS),
      "20+" + std::to_string(BTN_START), "23-" + std::to_string(BTN_START)};
  EXPECT_EQ(ev, want);
}

TEST(InputScript, RelativePressesCountFromTheWaitThatOpened) {
  InputScript s = InputScript::parse("10:triangle,wait:0x800F51C0=0,+30:down/2");
  std::map<uint32_t, uint8_t> ram{{0x800F51C0u, 0x3F}};
  const auto ev = run(s, ram, 0, 200, [&](uint32_t v) {
    if (v == 57)
      ram[0x800F51C0u] = 0; // the menu opens late
  });
  ASSERT_EQ(ev.size(), 4u);
  EXPECT_EQ(ev[2], "87+" + std::to_string(BTN_DOWN));
  EXPECT_EQ(ev[3], "89-" + std::to_string(BTN_DOWN));
  EXPECT_EQ(s.steps()[1].time, 57u);
}

TEST(InputScript, AWaitWithALimitGivesUpAndTheScriptGoesOn) {
  InputScript s = InputScript::parse("100:cross,wait:0x10!=5/50,+1:circle");
  std::map<uint32_t, uint8_t> ram{{0x10u, 5}};
  std::vector<std::string> logs;
  for (uint32_t v = 0; v <= 200; ++v)
    s.step(v, [&](uint32_t a) { return ram[a]; },
           [&](const std::string &l) { logs.push_back(l); });
  EXPECT_TRUE(s.steps()[1].timedOut);
  EXPECT_EQ(s.steps()[1].time, 150u);
  EXPECT_EQ(s.steps()[2].time, 151u);
  ASSERT_EQ(logs.size(), 1u);
  EXPECT_NE(logs[0].find("TIMED OUT"), std::string::npos);
}

TEST(InputScript, AWaitDoesNotLookBeforeThePreviousStep) {
  // The condition already holds, but the wait starts only at VBlank 100.
  InputScript s = InputScript::parse("100:cross,wait:0x20=1,+0:circle");
  std::map<uint32_t, uint8_t> ram{{0x20u, 1}};
  run(s, ram, 0, 120);
  EXPECT_EQ(s.steps()[1].time, 100u);
}

TEST(InputScript, MalformedStepsAreReportedAndSkipped) {
  std::vector<std::string> errors;
  InputScript s = InputScript::parse(
      "10:cross,x:cross,20:jump,wait:0x10,wait:0x10=300,+5:start/0,30:circle", &errors);
  EXPECT_EQ(errors.size(), 5u);
  ASSERT_EQ(s.steps().size(), 2u);
  EXPECT_EQ(s.steps()[1].button, BTN_CIRCLE);
}

TEST(InputScript, AWaitCanRetryAPressUntilItTakes) {
  InputScript s = InputScript::parse("100:start,wait:0x30=0/1000:triangle@20,+5:down");
  std::map<uint32_t, uint8_t> ram{{0x30u, 0x3F}};
  const auto ev = run(s, ram, 0, 200, [&](uint32_t v) {
    if (v == 145)
      ram[0x30u] = 0; // the third Triangle (at 140) opens the menu
  });
  const std::string t = std::to_string(BTN_TRIANGLE);
  const std::vector<std::string> want = {
      // Within a VBlank, a wait's retry press comes before scheduled ones.
      "100+" + t, "100+" + std::to_string(BTN_START), "108-" + t,
      "108-" + std::to_string(BTN_START), "120+" + t, "128-" + t, "140+" + t, "145-" + t,
      "150+" + std::to_string(BTN_DOWN), "158-" + std::to_string(BTN_DOWN)};
  EXPECT_EQ(ev, want);
}

TEST(InputScript, FfHoldsTheHostsFastForward) {
  std::vector<std::string> errors;
  InputScript s = InputScript::parse("10:ff/100", &errors);
  EXPECT_TRUE(errors.empty());
  std::map<uint32_t, uint8_t> ram;
  const auto ev = run(s, ram, 0, 200);
  const std::string ff = std::to_string(InputScript::kFastForward);
  const std::vector<std::string> want = {"10+" + ff, "110-" + ff};
  EXPECT_EQ(ev, want);
}

TEST(InputScript, ReportAsksForABugReport) {
  std::vector<std::string> errors;
  InputScript s = InputScript::parse("10:report,+5:cross", &errors);
  EXPECT_TRUE(errors.empty());
  std::map<uint32_t, uint8_t> ram;
  const auto ev = run(s, ram, 0, 40);
  const std::string rep = std::to_string(InputScript::kBugReport);
  const std::vector<std::string> want = {"10+" + rep, "15+" + std::to_string(BTN_CROSS),
                                         "18-" + rep, "23-" + std::to_string(BTN_CROSS)};
  EXPECT_EQ(ev, want);
}

TEST(InputScript, UntilDropsTheEarlierPressesOnceTheByteMatches) {
  std::vector<std::string> errors;
  InputScript s = InputScript::parse(
      "10:circle,30:down/20,50:circle,70:circle,until:0x40=9,+5:triangle", &errors);
  EXPECT_TRUE(errors.empty());
  std::map<uint32_t, uint8_t> ram{{0x40u, 1}};
  const auto ev = run(s, ram, 0, 100, [&](uint32_t v) {
    if (v == 40)
      ram[0x40u] = 9; // mid-hold of the Down press
  });
  const std::string c = std::to_string(BTN_CIRCLE), d = std::to_string(BTN_DOWN);
  const std::vector<std::string> want = {"10+" + c, "18-" + c, "30+" + d, "40-" + d,
                                         "45+" + std::to_string(BTN_TRIANGLE),
                                         "53-" + std::to_string(BTN_TRIANGLE)};
  EXPECT_EQ(ev, want);
}

TEST(InputScript, UntilTakesNoRetryOrMax) {
  std::vector<std::string> errors;
  InputScript::parse("until:0x40=9/100,until:0x40=9:circle", &errors);
  EXPECT_EQ(errors.size(), 2u);
}

// `base?` steps: kept, without the prefix, on the base release; dropped elsewhere.
TEST(InputScript, BaseOnlyStepsFollowTheRelease) {
  const std::string spec = "wait:0x800F4E70=9/600,+30:down,base?+30:down,+30:circle";
  EXPECT_EQ(InputScript::forRelease(spec, true),
            "wait:0x800F4E70=9/600,+30:down,+30:down,+30:circle");
  EXPECT_EQ(InputScript::forRelease(spec, false), "wait:0x800F4E70=9/600,+30:down,+30:circle");
  EXPECT_EQ(InputScript::forRelease("base?+1:up", false), "");
  std::vector<std::string> errors;
  InputScript::parse(InputScript::forRelease(spec, false), &errors);
  EXPECT_TRUE(errors.empty());
}
