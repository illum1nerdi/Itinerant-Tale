// Tests for ps1Runtime -- the player's control bindings
// (runtime/input/bindings.h): defaults and controls.toml overlays.

#include <gtest/gtest.h>
#include <runtime/input/bindings.h>
#include <runtime/input/input.h>

#include <string>
#include <vector>

using namespace ps1::input;

namespace {
Bindings load(const std::string &toml, std::vector<std::string> *errorsOut = nullptr) {
  Bindings b = Bindings::defaults();
  std::vector<std::string> errors;
  b.applyToml(toml, errors);
  if (errorsOut)
    *errorsOut = errors;
  else
    EXPECT_TRUE(errors.empty()) << errors.front();
  return b;
}
} // namespace

TEST(Bindings, DefaultsMatchTheBuiltInLayout) {
  const Bindings b = Bindings::defaults();
  EXPECT_EQ(b.key(SDLK_z), BTN_CROSS);
  EXPECT_EQ(b.key(SDLK_RETURN), BTN_START);
  EXPECT_EQ(b.key(SDLK_F9), 0);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_A), BTN_CROSS);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_RIGHTSTICK), BTN_R3);
  EXPECT_EQ(b.fastForwardKey, SDLK_TAB);
  EXPECT_EQ(b.fastForwardButton, SDL_CONTROLLER_BUTTON_RIGHTSTICK);
  EXPECT_FALSE(b.nintendoSwap);
}

TEST(Bindings, AKeyCanBeRebound) {
  const Bindings b = load(R"([keyboard]
J = "cross"
Z = "circle"
)");
  EXPECT_EQ(b.key(SDLK_j), BTN_CROSS);
  EXPECT_EQ(b.key(SDLK_z), BTN_CIRCLE) << "the old binding is replaced, not doubled";
  EXPECT_EQ(b.key(SDLK_x), BTN_CIRCLE) << "untouched keys keep their default";
}

TEST(Bindings, NoneUnbindsAKey) {
  const Bindings b = load("[keyboard]\nBackspace = \"none\"\n");
  EXPECT_EQ(b.key(SDLK_BACKSPACE), 0);
}

TEST(Bindings, MultiWordKeyNamesWork) {
  const Bindings b = load("[keyboard]\n\"Left Shift\" = \"select\"\n");
  EXPECT_EQ(b.key(SDLK_LSHIFT), BTN_SELECT);
}

TEST(Bindings, AControllerButtonCanBeRebound) {
  const Bindings b = load(R"([controller]
a = "circle"
b = "cross"
)");
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_A), BTN_CIRCLE);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_B), BTN_CROSS);
}

TEST(Bindings, FastForwardMovesOrGoesAway) {
  const Bindings b = load(R"([keyboard]
fast_forward = "F"
[controller]
fast_forward = "leftstick"
)");
  EXPECT_EQ(b.fastForwardKey, SDLK_f);
  EXPECT_EQ(b.fastForwardButton, SDL_CONTROLLER_BUTTON_LEFTSTICK);
  const Bindings off = load(R"([keyboard]
fast_forward = "none"
[controller]
fast_forward = "none"
)");
  EXPECT_EQ(off.fastForwardKey, SDLK_UNKNOWN);
  EXPECT_EQ(off.fastForwardButton, -1);
}

TEST(Bindings, NintendoSwapTradesFacePairsOnNintendoPadsOnly) {
  const Bindings b = load("[controller]\nnintendo_swap = true\n");
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_B, PadFamily::Nintendo), BTN_CROSS);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_A, PadFamily::Nintendo), BTN_CIRCLE);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_Y, PadFamily::Nintendo), BTN_SQUARE);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_A, PadFamily::Xbox), BTN_CROSS);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_START, PadFamily::Nintendo), BTN_START);
}

TEST(Bindings, BadEntriesAreReportedAndSkippedTheRestApplies) {
  std::vector<std::string> errors;
  const Bindings b = load(R"([keyboard]
NotAKey = "cross"
J = "jump"
K = "triangle"
[controller]
paddle9 = "cross"
nintendo_swap = "yes"
)",
                          &errors);
  EXPECT_EQ(errors.size(), 4u);
  EXPECT_EQ(b.key(SDLK_k), BTN_TRIANGLE);
  EXPECT_EQ(b.key(SDLK_j), 0);
  EXPECT_FALSE(b.nintendoSwap);
}

TEST(Bindings, ASyntaxErrorChangesNothing) {
  std::vector<std::string> errors;
  const Bindings b = load("[keyboard\nJ = \"cross\"\n", &errors);
  EXPECT_EQ(errors.size(), 1u);
  EXPECT_EQ(b.key(SDLK_j), 0);
  EXPECT_EQ(b.key(SDLK_z), BTN_CROSS);
}

TEST(Bindings, ButtonNamesRoundTrip) {
  for (uint16_t bit = 1; bit; bit = static_cast<uint16_t>(bit << 1))
    EXPECT_EQ(padButtonFromName(padButtonName(bit)), bit) << bit;
  EXPECT_EQ(padButtonFromName("Cross"), BTN_CROSS) << "case-insensitive";
}

TEST(PromptIcons, DefaultPadIconsFollowPosition) {
  const Bindings b = Bindings::defaults();
  EXPECT_EQ(promptIconName(b, BTN_CROSS, false), "face_bottom");
  EXPECT_EQ(promptIconName(b, BTN_TRIANGLE, false), "face_top");
  EXPECT_EQ(promptIconName(b, BTN_L1, false), "l1");
  EXPECT_EQ(promptIconName(b, BTN_R2, false), "r2") << "trigger";
  EXPECT_EQ(promptIconName(b, BTN_START, false), "start");
  EXPECT_EQ(promptIconName(b, BTN_UP, false), "dpad_up");
}

TEST(PromptIcons, RebindingMovesThePadIcon) {
  const Bindings b = load("[controller]\na = \"circle\"\nb = \"cross\"\n");
  EXPECT_EQ(promptIconName(b, BTN_CROSS, false), "face_right");
  EXPECT_EQ(promptIconName(b, BTN_CIRCLE, false), "face_bottom");
}

TEST(PromptIcons, NintendoSwapShowsTheSwappedButton) {
  const Bindings b = load("[controller]\nnintendo_swap = true\n");
  EXPECT_EQ(promptIconName(b, BTN_CROSS, false, PadFamily::Nintendo), "face_right");
  EXPECT_EQ(promptIconName(b, BTN_CROSS, false, PadFamily::Xbox), "face_bottom");
}

TEST(PromptIcons, KeyboardIconsNameTheBoundKey) {
  const Bindings b = Bindings::defaults();
  EXPECT_EQ(promptIconName(b, BTN_CROSS, true), "key_z");
  EXPECT_EQ(promptIconName(b, BTN_START, true), "key_enter");
  EXPECT_EQ(promptIconName(b, BTN_SELECT, true), "key_shift");
  EXPECT_EQ(promptIconName(b, BTN_UP, true), "key_up");
}

TEST(PromptIcons, AKeyWithoutAnIconGivesNothing) {
  const Bindings b = load("[keyboard]\nZ = \"none\"\nF5 = \"cross\"\n");
  EXPECT_EQ(promptIconName(b, BTN_CROSS, true), "");
}
