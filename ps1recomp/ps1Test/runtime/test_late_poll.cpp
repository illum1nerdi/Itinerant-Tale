// Late input polling timing logic (runtime/input/late_poll.h).
#include <gtest/gtest.h>
#include <runtime/input/late_poll.h>

using namespace ps1::input;

namespace {
constexpr int64_t kMs = 1'000'000;
constexpr int64_t kP = 16'666'667;
} // namespace

TEST(LatePoll, WaitsUntilLeadBeforeNextVBlank) {
  // VBlank at t=1, now = 2 ms: next latch at 16.67 ms, poll 1.5 ms earlier.
  EXPECT_EQ(latePollWaitNs(2 * kMs, 1, kP, 1500000, 20 * kMs), 1 + kP - 1500000 - 2 * kMs);
}

TEST(LatePoll, PastTargetDrainsNow) {
  // 1 ms before the latch with a 1.5 ms lead: drain at once.
  EXPECT_EQ(latePollWaitNs(kP - kMs, 1, kP, 1500000, 20 * kMs), 0);
  // Exactly on target.
  EXPECT_EQ(latePollWaitNs(1 + kP - 1500000, 1, kP, 1500000, 20 * kMs), 0);
}

TEST(LatePoll, NoPredictionDrainsNow) {
  EXPECT_EQ(latePollWaitNs(5 * kMs, 0, kP, 1500000, 20 * kMs), 0);
  EXPECT_EQ(latePollWaitNs(5 * kMs, 1, 0, 1500000, 20 * kMs), 0);
  EXPECT_EQ(latePollWaitNs(5 * kMs, 10 * kMs, kP, 1500000, 20 * kMs), 0); // VBlank "in the future"
}

TEST(LatePoll, BeyondHorizonDrainsNow) {
  // 120 Hz refresh (8.3 ms horizon): the latch target is 13 ms away.
  EXPECT_EQ(latePollWaitNs(2 * kMs, 1, kP, 1500000, 8333333), 0);
  // Within it.
  EXPECT_GT(latePollWaitNs(9 * kMs, 1, kP, 1500000, 8333333), 0);
}

TEST(LatePoll, StaleVBlankAdvancesByPeriods) {
  // Last VBlank was 5.4 periods ago: the next is the 6th.
  const int64_t last = 100, now = last + static_cast<int64_t>(5.4 * kP);
  const int64_t w = latePollWaitNs(now, last, kP, 1500000, 20 * kMs);
  EXPECT_EQ(now + w, last + 6 * kP - 1500000);
}

TEST(LatePoll, JustAfterVBlankTargetsTheNextOne) {
  const int64_t w = latePollWaitNs(1000 + 1, 1000, kP, 1500000, 20 * kMs);
  EXPECT_EQ(1000 + 1 + w, 1000 + kP - 1500000);
}

TEST(LatePoll, ClampedToTheNextRefresh) {
  // Target at ~15.17 ms, but the next refresh minus margin is at 10 ms.
  EXPECT_EQ(latePollWaitNs(2 * kMs, 1, kP, 1500000, 20 * kMs, 10 * kMs), 8 * kMs);
  // A limit past the target changes nothing.
  EXPECT_EQ(latePollWaitNs(2 * kMs, 1, kP, 1500000, 20 * kMs, 30 * kMs),
            1 + kP - 1500000 - 2 * kMs);
  // A limit already passed: drain now.
  EXPECT_EQ(latePollWaitNs(12 * kMs, 1, kP, 1500000, 20 * kMs, 10 * kMs), 0);
}

TEST(LatePoll, AllowedOnlyLockedAtUnitSpeedOnVulkan) {
  EXPECT_TRUE(latePollAllowed(true, 1.0, true));
  EXPECT_FALSE(latePollAllowed(false, 1.0, true)); // lock not settled / off
  EXPECT_FALSE(latePollAllowed(true, 4.0, true));  // fast forward
  EXPECT_FALSE(latePollAllowed(true, 8.0, true));  // load turbo
  EXPECT_FALSE(latePollAllowed(true, 0.5, true));  // slow motion
  EXPECT_FALSE(latePollAllowed(true, 1.0, false)); // GL / GLES
}

TEST(PollProbe, NoNegativeDrainToLatch) {
  PollProbe p;
  p.noteLatch(100 * kMs);
  p.noteDrain(116 * kMs + 100000); // noted just after the latch's timestamp
  p.noteLatch(116 * kMs);
  auto s = p.take();
  ASSERT_EQ(s.size(), 1u);
  EXPECT_GE(s[0].drainToLatchMs, 0.0);
}

TEST(PollProbe, DelayFromLastDrain) {
  PollProbe p;
  p.noteLatch(100 * kMs); // the first latch: no period yet
  EXPECT_TRUE(p.take().empty());
  p.noteDrain(115 * kMs); // 15 ms into a 16 ms frame
  p.noteLatch(116 * kMs);
  auto s = p.take();
  ASSERT_EQ(s.size(), 1u);
  EXPECT_NEAR(s[0].drainToLatchMs, 1.0, 1e-9);
  // P 16, a 15: [15 * 8.5 + 1 * 16.5] / 16 = 9.0
  EXPECT_NEAR(s[0].expectedMs, 9.0, 1e-9);
  EXPECT_NEAR(s[0].worstMs, 17.0, 1e-9);
}

TEST(PollProbe, EarlyDrainCostsAFrameForLatePresses) {
  PollProbe p;
  p.noteLatch(100 * kMs);
  p.noteDrain(105 * kMs); // a drain 5 ms into the frame, latch at 116
  p.noteLatch(116 * kMs);
  auto s = p.take();
  ASSERT_EQ(s.size(), 1u);
  // P 16, a 5: [5 * 13.5 + 11 * 21.5] / 16 = 19.0; a late drain (a 15) is better.
  EXPECT_NEAR(s[0].expectedMs, 19.0, 1e-9);
  EXPECT_NEAR(s[0].worstMs, 27.0, 1e-9);
  EXPECT_GT(s[0].expectedMs, 9.0);
}

TEST(PollProbe, NoDrainInTheFrameMeansEveryPressMisses) {
  PollProbe p;
  p.noteDrain(90 * kMs); // before the previous latch
  p.noteLatch(100 * kMs);
  p.noteLatch(116 * kMs);
  auto s = p.take();
  ASSERT_EQ(s.size(), 1u);
  EXPECT_NEAR(s[0].expectedMs, 16 + 8, 1e-9); // a = 0: P + P/2
  EXPECT_NEAR(s[0].worstMs, 32.0, 1e-9);
}

TEST(PollProbe, IgnoresPausedFrames) {
  PollProbe p;
  p.noteLatch(kMs);
  p.noteDrain(499 * kMs);
  p.noteLatch(500 * kMs); // a menu held the game
  EXPECT_TRUE(p.take().empty());
}
