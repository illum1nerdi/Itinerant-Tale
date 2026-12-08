// Tests for the save-state chord gate (runtime/input/state_chord.h): the
// game must not see Select, L1 or R1 while the chord is used.

#include <gtest/gtest.h>
#include <runtime/input/bindings.h>
#include <runtime/input/state_chord.h>

using namespace ps1::input;

namespace {
constexpr uint32_t SEL = 1u << SDL_CONTROLLER_BUTTON_BACK;
constexpr uint32_t L1 = 1u << SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
constexpr uint32_t R1 = 1u << SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;

StateChordGate make() {
  const Bindings b = Bindings::defaults();
  return StateChordGate(b.stateSaveChord, b.stateLoadChord, b.stateSlotChord);
}
} // namespace

TEST(StateChord, LoadChordFiresOnceAndHidesAllButtons) {
  auto g = make();
  auto o = g.update(SEL, 0);
  EXPECT_FALSE(o.load);
  EXPECT_TRUE(o.hidden & SEL); // a lone Select is held back at first
  o = g.update(SEL | L1, 30);
  EXPECT_TRUE(o.load);
  EXPECT_FALSE(o.save);
  EXPECT_EQ(o.hidden & (SEL | L1), SEL | L1);
  o = g.update(SEL | L1, 60);
  EXPECT_FALSE(o.load); // once per closing
  EXPECT_EQ(o.hidden & (SEL | L1), SEL | L1);
}

TEST(StateChord, HiddenUntilAllUp) {
  auto g = make();
  g.update(SEL, 0);
  g.update(SEL | R1, 20);
  auto o = g.update(SEL, 400); // R1 let go first: Select still hidden
  EXPECT_TRUE(o.hidden & SEL);
  o = g.update(SEL | R1, 420); // closes again
  EXPECT_TRUE(o.save);
  g.update(0, 440);
  o = g.update(R1, 460); // after all up, R1 alone is the game's
  EXPECT_EQ(o.hidden & (SEL | L1 | R1), 0u);
}

TEST(StateChord, LoneSelectRevealedAfterLeadWindow) {
  auto g = make();
  EXPECT_TRUE(g.update(SEL, 0).hidden & SEL);
  EXPECT_TRUE(g.update(SEL, 100).hidden & SEL);
  EXPECT_FALSE(g.update(SEL, 200).hidden & SEL);
}

TEST(StateChord, SelectTapIsPulsedToTheGame) {
  auto g = make();
  g.update(SEL, 0);
  auto o = g.update(0, 50); // tapped, no chord
  EXPECT_TRUE(o.pulse & SEL);
  EXPECT_FALSE(g.update(0, 50 + StateChordGate::kPulseMs + 5).pulse & SEL);
}

TEST(StateChord, ChordLeavesNoPulse) {
  auto g = make();
  g.update(SEL, 0);
  g.update(SEL | L1, 20);
  auto o = g.update(0, 60);
  EXPECT_EQ(o.pulse, 0u);
}

TEST(StateChord, ShoulderAloneIsNotHidden) {
  auto g = make();
  auto o = g.update(L1, 0);
  EXPECT_EQ(o.hidden, 0u);
  EXPECT_FALSE(o.load);
}
