// Tests for ps1Runtime -- display-paced presentation (runtime/gpu/frame_pacing.h):
// refresh detection, BFI availability, the lit/black cadence at 60/120/180/
// 240 Hz with and without Classic Framerate, the 30 fps pairing aligned to
// the game's rhythm, the refresh clock and the guest phase lock.

#include <gtest/gtest.h>
#include <runtime/gpu/frame_pacing.h>
#include <runtime/gpu/screen_filter.h>

#include <cstdlib>
#include <string>
#include <vector>

using namespace ps1::gpu;

TEST(FramePacing, RefreshMultiple) {
  EXPECT_EQ(refreshMultiple(60.0), 1);
  EXPECT_EQ(refreshMultiple(59.94), 1);
  EXPECT_EQ(refreshMultiple(120.0), 2);
  EXPECT_EQ(refreshMultiple(119.88), 2);
  EXPECT_EQ(refreshMultiple(180.0), 3);
  EXPECT_EQ(refreshMultiple(240.0), 4);
  EXPECT_EQ(refreshMultiple(144.0), 0);
  EXPECT_EQ(refreshMultiple(75.0), 0);
  EXPECT_EQ(refreshMultiple(165.0), 0);
  EXPECT_EQ(refreshMultiple(59.0), 0); // 1.7% off
  EXPECT_EQ(refreshMultiple(0.0), 0);
  EXPECT_NEAR(refreshFromSdl(59), 59.94, 0.01);
  EXPECT_NEAR(refreshFromSdl(119), 119.88, 0.01);
  EXPECT_EQ(refreshFromSdl(144), 144.0);
  EXPECT_EQ(refreshMultiple(refreshFromSdl(59)), 1);
  EXPECT_EQ(refreshMultiple(refreshFromSdl(239)), 4);
}

TEST(FramePacing, NamesAndUsable) {
  for (int i = 0; i < static_cast<int>(BfiMode::Count); ++i) {
    BfiMode m{};
    ASSERT_TRUE(parseBfiMode(bfiModeName(static_cast<BfiMode>(i)), m));
    EXPECT_EQ(static_cast<int>(m), i);
  }
  BfiMode m{};
  EXPECT_FALSE(parseBfiMode("strobe", m));
  // Full frame: 120 Hz+, or 60 Hz with Classic Framerate (1 lit + 1 black).
  EXPECT_FALSE(bfiUsable(BfiMode::Full, 1, false, false));
  EXPECT_TRUE(bfiUsable(BfiMode::Full, 1, true, false));
  EXPECT_TRUE(bfiUsable(BfiMode::Full, 2, false, false));
  EXPECT_FALSE(bfiUsable(BfiMode::Full, 0, true, false)); // 144 Hz
  EXPECT_FALSE(bfiUsable(BfiMode::Full, 2, false, true)); // VRR
  EXPECT_FALSE(bfiUsable(BfiMode::Beam, 1, true, false));
  EXPECT_TRUE(bfiUsable(BfiMode::Beam, 2, false, false));
  EXPECT_TRUE(bfiUsable(BfiMode::Off, 0, false, true));
  EXPECT_FALSE(wantsPacing(PacingOptions{}));
}

namespace {

// Runs `n` refreshes with the guest VBlank locked to the slots (one new
// VBlank per slot); the game shows a new picture every `gameEvery` VBlanks
// starting at VBlank `gameOffset`. Returns 'L' / 'B' per refresh, with '*'
// after a refresh that took a new picture.
std::string run(Cadence &c, int k, int slots, int gameEvery, int gameOffset = 0,
                std::vector<RefreshPlan> *plans = nullptr) {
  std::string s;
  uint32_t v = 100;
  for (int i = 0; i < slots * k; ++i) {
    bool flipped = false;
    if (i % k == 0 && i > 0) {
      ++v;
      flipped = gameEvery > 0 && (static_cast<int>(v) - gameOffset) % gameEvery == 0;
    }
    const RefreshPlan p = c.next(1, v, flipped);
    s += p.lit ? 'L' : 'B';
    if (p.newPicture)
      s += '*';
    if (plans)
      plans->push_back(p);
  }
  return s;
}

std::string lits(const std::string &s) {
  std::string o;
  for (char ch : s)
    if (ch != '*')
      o += ch;
  return o;
}

} // namespace

TEST(FramePacing, FullFrameRatios) {
  PacingOptions o;
  o.bfi = BfiMode::Full;
  Cadence c;
  c.configure(o, 2, true);
  EXPECT_EQ(lits(run(c, 2, 4, 1)), "LBLBLBLB"); // 120 Hz: 1 + 1
  c.configure(o, 3, true);
  EXPECT_EQ(lits(run(c, 3, 3, 1)), "LBBLBBLBB"); // 180 Hz: 1 + 2
  c.configure(o, 4, true);
  EXPECT_EQ(lits(run(c, 4, 2, 1)), "LBBBLBBB"); // 240 Hz: 1 + 3 (default)
  o.litAt240 = 2;
  c.configure(o, 4, true);
  EXPECT_EQ(lits(run(c, 4, 2, 1)), "LLBBLLBB"); // 240 Hz: 2 + 2
}

TEST(FramePacing, ClassicBfiEvenSplit) {
  // Classic Framerate + Full frame: each 30 fps picture lit for half its
  // refreshes, black for the other half; never 1 + 3; the ratio is ignored.
  PacingOptions o;
  o.bfi = BfiMode::Full;
  o.classic = true;
  o.litAt240 = 1;
  const char *want[] = {"", "LB", "LLBB", "LLLBBB", "LLLLBBBB"};
  for (int k = 1; k <= 4; ++k) {
    Cadence c;
    c.configure(o, k, true);
    const std::string s = lits(run(c, k, 40, 2));
    std::string expect;
    for (int i = 0; i < 20; ++i)
      expect += want[k];
    EXPECT_EQ(s, expect) << "k=" << k;
  }
}

TEST(FramePacing, ClassicHoldsTwoPeriods) {
  // Classic only (no BFI): a new picture every other 60 Hz slot, lit always;
  // a game updating at 60 (menus) is held to 30 as well.
  PacingOptions o;
  o.classic = true;
  for (int gameEvery : {1, 2}) {
    Cadence c;
    c.configure(o, 2, false);
    const std::string s = run(c, 2, 20, gameEvery);
    std::vector<size_t> at;
    for (size_t i = 0, r = 0; i < s.size(); ++i) {
      if (s[i] == '*')
        at.push_back(r - 1);
      else
        ++r;
    }
    ASSERT_GE(at.size(), 5u);
    for (size_t i = 1; i < at.size(); ++i)
      EXPECT_EQ(at[i] - at[i - 1], 4u) << "game every " << gameEvery; // 2 slots x 2 refreshes
    EXPECT_EQ(lits(s), std::string(40, 'L'));
  }
}

TEST(FramePacing, ClassicAlignsToGameRhythm) {
  // The game flips on odd slots while the pairing starts on even ones: the
  // cadence moves its pairing once (one picture held three periods), then
  // every picture is taken on the slot it first appears and held two.
  PacingOptions o;
  o.classic = true;
  Cadence c;
  c.configure(o, 1, false);
  std::vector<RefreshPlan> plans;
  run(c, 1, 60, 2, 1, &plans);
  EXPECT_EQ(c.realigns(), 1u);
  std::vector<uint64_t> takes;
  for (const auto &p : plans)
    if (p.newPicture)
      takes.push_back(p.slot);
  int threes = 0;
  for (size_t i = 1; i < takes.size(); ++i) {
    const uint64_t gap = takes[i] - takes[i - 1];
    EXPECT_TRUE(gap == 2 || gap == 3);
    threes += gap == 3;
  }
  EXPECT_EQ(threes, 1);
  // After re-aligning, pictures are taken on the game's flip VBlanks
  // (VBlank 100 + slot; the game flips on odd VBlanks).
  for (const auto &p : plans)
    if (p.newPicture && p.slot > 12)
      EXPECT_EQ(p.vblank % 2, 1u) << p.slot;
}

TEST(FramePacing, ReconfiguringEachRefreshKeepsTheCadence) {
  // The main loop configures before every refresh: Classic Framerate with
  // BFI Off (bfiOn passed true, as bfiUsable(Off) is) must still hold 30.
  PacingOptions o;
  o.classic = true;
  Cadence c;
  int taken = 0;
  for (int i = 0; i < 40; ++i) {
    c.configure(o, 2, true);
    taken += c.next(1, 100 + i / 2, i % 4 == 0).newPicture ? 1 : 0;
  }
  EXPECT_EQ(taken, 10); // every other 60 Hz period of 2 refreshes
}

TEST(FramePacing, ClassicRealignWithBfiHasNoLongBlackGap) {
  PacingOptions o;
  o.classic = true;
  o.bfi = BfiMode::Full;
  Cadence c;
  c.configure(o, 1, true);
  const std::string s = lits(run(c, 1, 40, 2, 1));
  EXPECT_EQ(s.find("BB"), std::string::npos) << s;
  EXPECT_EQ(c.realigns(), 1u);
}

TEST(FramePacing, ClassicSteadyGameNeverRealigns) {
  PacingOptions o;
  o.classic = true;
  o.bfi = BfiMode::Full;
  Cadence c;
  c.configure(o, 2, true);
  run(c, 2, 600, 2, 0); // game in phase with the pairing from the start
  EXPECT_EQ(c.realigns(), 0u);
}

TEST(FramePacing, BeamSubFrames) {
  PacingOptions o;
  o.bfi = BfiMode::Beam;
  Cadence c;
  c.configure(o, 4, true);
  std::vector<RefreshPlan> plans;
  run(c, 4, 3, 1, 0, &plans);
  ASSERT_EQ(plans.size(), 12u);
  for (size_t i = 0; i < plans.size(); ++i) {
    EXPECT_TRUE(plans[i].beam);
    EXPECT_TRUE(plans[i].lit);
    EXPECT_EQ(plans[i].beamFrames, 4);
    EXPECT_EQ(plans[i].beamPhase, static_cast<int>(i % 4));
  }
  // A new picture every slot: the previous slot's differs.
  EXPECT_FALSE(plans[4].beamPrevSame);
  // With Classic Framerate the held slot's previous picture is the same.
  o.classic = true;
  c.configure(o, 2, true);
  plans.clear();
  run(c, 2, 8, 2, 0, &plans);
  int same = 0, diff = 0;
  for (size_t i = 2; i < plans.size(); i += 2)
    (plans[i].beamPrevSame ? same : diff)++;
  EXPECT_GT(same, 0);
  EXPECT_GT(diff, 0);
}

TEST(FramePacing, MissedRefreshKeepsCadenceOnTheDisplayTimeline) {
  PacingOptions o;
  o.bfi = BfiMode::Full;
  Cadence c;
  c.configure(o, 2, true);
  EXPECT_TRUE(c.next(1, 1, false).lit);   // refresh 0
  EXPECT_FALSE(c.next(1, 1, false).lit);  // refresh 1
  const RefreshPlan p = c.next(2, 2, false); // refresh 2 missed: this is 3
  EXPECT_EQ(p.refresh, 3u);
  EXPECT_FALSE(p.lit);
  EXPECT_TRUE(c.next(1, 3, false).lit); // refresh 4
}

TEST(FramePacing, UnusableBfiIsOff) {
  PacingOptions o;
  o.bfi = BfiMode::Full;
  Cadence c;
  c.configure(o, 0, false); // 144 Hz: one call per guest VBlank, all lit
  EXPECT_EQ(lits(run(c, 1, 6, 1)), "LLLLLL");
}

TEST(FramePacing, RefreshClock) {
  RefreshClock rc;
  const int64_t P = 8333333; // 120 Hz
  rc.reset(P);
  int64_t t = 1000000000;
  EXPECT_EQ(rc.tick(t), 1u);
  for (int i = 0; i < 100; ++i)
    EXPECT_EQ(rc.tick(t += P + (i % 3 - 1) * 200000), 1u); // +-0.2 ms jitter
  EXPECT_EQ(rc.tick(t += 2 * P), 2u);                      // one missed
  EXPECT_EQ(rc.misses(), 1u);
  EXPECT_NEAR(static_cast<double>(rc.periodNs()), P, P * 0.01);
}

TEST(FramePacing, PhaseLockConverges) {
  // Guest VBlanks start 7 ms off the display's slots and its clock runs
  // 0.1% fast (59.94 Hz display); the lock pulls them to `lead` before each
  // slot and holds them there.
  const int64_t slotP = 16683350, lead = 2000000;
  int64_t slot0 = 0, next = 7000000;
  const int64_t period = 16666667;
  for (int i = 0; i < 2000; ++i)
    next += slotP + phaseLockAdjustNs(next, period, slot0, slotP, lead); // nominal: the display's
  int64_t e = (next - (slot0 - lead)) % slotP;
  if (e > slotP / 2)
    e -= slotP;
  EXPECT_LT(std::llabs(e), 50000); // within 50 us
  // Bounded per VBlank.
  EXPECT_LE(std::llabs(phaseLockAdjustNs(8000000, period, 0, slotP, 0)), period / 400);
}

TEST(FramePacing, VBlankTimes) {
  noteVBlankTime(5, 123);
  EXPECT_EQ(vblankTime(5), 123);
  noteVBlankTime(5 + 64, 456);
  EXPECT_EQ(vblankTime(5), 0); // overwritten
  EXPECT_EQ(vblankTime(69), 456);
}

// --- Frame-rate cap ---------------------------------------------------------

TEST(FrameCap, SnapAndEffective) {
  for (int c : kFrameCaps)
    EXPECT_EQ(snapFrameCap(c), c);
  EXPECT_EQ(snapFrameCap(75), 0);
  EXPECT_EQ(snapFrameCap(-1), 0);
  EXPECT_EQ(effectiveFrameCap(0, 144.0), 0.0); // Display: no limit of its own
  EXPECT_EQ(effectiveFrameCap(240, 144.0), 144.0); // clamped to the display
  EXPECT_EQ(effectiveFrameCap(90, 144.0), 90.0);
  EXPECT_EQ(effectiveFrameCap(120, 0.0), 120.0); // unknown display: not clamped
  EXPECT_EQ(effectiveFrameCap(100, 240.0), 0.0); // not a valid cap
}

// Offered `offered` Hz of guest frames for `seconds`: the rate the limiter
// admits them at.
static double limiterRate(int cap, double offered, double seconds, double jitterNs = 0) {
  FrameLimiter lim;
  lim.configure(cap);
  const int64_t step = static_cast<int64_t>(1e9 / offered);
  uint64_t admitted = 0;
  uint32_t rng = 12345;
  for (int64_t t = 0; t < static_cast<int64_t>(seconds * 1e9); t += step) {
    rng = rng * 1664525u + 1013904223u;
    const int64_t j =
        static_cast<int64_t>((static_cast<double>(rng >> 8) / 16777216.0 - 0.5) * 2 * jitterNs);
    if (lim.admit(t + j))
      ++admitted;
  }
  return static_cast<double>(admitted) / seconds;
}

TEST(FrameCap, LimiterHoldsEachCap) {
  for (int cap : {60, 90, 120, 144, 240}) {
    // Fast forward: the guest offers far more than the cap.
    EXPECT_NEAR(limiterRate(cap, 480.0, 10), cap, cap * 0.05) << cap;
  }
}

TEST(FrameCap, NoFrameDroppedAtOrBelowCap) {
  // The guest's own 60 Hz with +-1 ms of VBlank jitter: a cap of 60 or more
  // changes nothing.
  for (int cap : {60, 90, 120, 144, 240})
    EXPECT_NEAR(limiterRate(cap, 60.0, 10, 1e6), 60.0, 0.3) << cap;
  EXPECT_NEAR(limiterRate(60, 30.0, 10, 1e6), 30.0, 0.2); // 30 fps offered: all pass
}

TEST(FrameCap, OffAdmitsEverything) {
  EXPECT_NEAR(limiterRate(0, 480.0, 2), 480.0, 1.0);
}

TEST(FrameCap, ResyncsAfterStall) {
  FrameLimiter lim;
  lim.configure(120.0);
  const int64_t p = 8333333;
  EXPECT_TRUE(lim.admit(0));
  EXPECT_FALSE(lim.admit(p / 2));
  EXPECT_TRUE(lim.admit(p));
  // A stall of a full second: one present, not a catch-up burst.
  EXPECT_TRUE(lim.admit(1'000'000'000));
  EXPECT_FALSE(lim.admit(1'000'000'000 + p / 2));
  EXPECT_TRUE(lim.admit(1'000'000'000 + p));
  EXPECT_GT(lim.dueNs(), 1'000'000'000);
}

TEST(FrameCap, ParsedFromDisplayToml) {
  FilterSettings fs;
  std::vector<std::string> errors;
  EXPECT_EQ(applyDisplayToml("[display]\nframe_cap = 144\n", fs, errors), 1);
  EXPECT_EQ(fs.frameCap.load(), 144);
  EXPECT_EQ(applyDisplayToml("[display]\nframe_cap = \"display\"\n", fs, errors), 1);
  EXPECT_EQ(fs.frameCap.load(), 0);
  errors.clear();
  EXPECT_EQ(applyDisplayToml("[display]\nframe_cap = 100\n", fs, errors), 0);
  EXPECT_EQ(fs.frameCap.load(), 0);
  EXPECT_EQ(errors.size(), 1u);
}
