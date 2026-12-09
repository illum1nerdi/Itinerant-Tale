// Tests for ps1Runtime -- the player's control bindings
// (runtime/input/bindings.h): defaults and controls.toml overlays.

#include <gtest/gtest.h>
#include <runtime/input/bindings.h>
#include <runtime/input/confirm_swap.h>
#include <runtime/input/input.h>

#include <fstream>
#include <iterator>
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

TEST(Bindings, BugReportDefaultsToF12AndL3PlusR3) {
  const Bindings b = Bindings::defaults();
  EXPECT_EQ(b.bugReportKey, SDLK_F12);
  const uint32_t l3 = 1u << SDL_CONTROLLER_BUTTON_LEFTSTICK;
  const uint32_t r3 = 1u << SDL_CONTROLLER_BUTTON_RIGHTSTICK;
  EXPECT_FALSE(b.bugReportChordHeld(l3));
  EXPECT_FALSE(b.bugReportChordHeld(r3));
  EXPECT_TRUE(b.bugReportChordHeld(l3 | r3));
  EXPECT_TRUE(b.bugReportChordHeld(l3 | r3 | (1u << SDL_CONTROLLER_BUTTON_A)));
}

TEST(Bindings, BugReportBindingsMoveOrGoAway) {
  const Bindings b = load(R"([keyboard]
bug_report = "F8"
[controller]
bug_report = "back+start+leftshoulder"
)");
  EXPECT_EQ(b.bugReportKey, SDLK_F8);
  const std::vector<int> want = {SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_START,
                                 SDL_CONTROLLER_BUTTON_LEFTSHOULDER};
  EXPECT_EQ(b.bugReportChord, want);
  const Bindings off = load(R"([keyboard]
bug_report = "none"
[controller]
bug_report = "none"
)");
  EXPECT_EQ(off.bugReportKey, SDLK_UNKNOWN);
  EXPECT_TRUE(off.bugReportChord.empty());
  EXPECT_FALSE(off.bugReportChordHeld(0xFFFFFFFFu));
}

TEST(Bindings, BadBugReportBindingsAreReported) {
  std::vector<std::string> errors;
  const Bindings b = load(R"([keyboard]
bug_report = "NoSuchKey"
[controller]
bug_report = "leftstick+nosuchbutton"
)",
                          &errors);
  EXPECT_EQ(errors.size(), 2u);
  EXPECT_EQ(b.bugReportKey, SDLK_F12);
  EXPECT_EQ(b.bugReportChord.size(), 2u);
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

TEST(Bindings, PromptSettingsParse) {
  const Bindings b = load(R"([prompts]
follow = "controller"
style = "PlayStation"
mouse_distance = 300
stick_deadzone = 0.4
hold_off_ms = 2000
)");
  EXPECT_EQ(b.prompts.mode, PromptMode::AlwaysGamepad);
  EXPECT_EQ(b.promptStyle, "playstation");
  EXPECT_DOUBLE_EQ(b.prompts.mouseDistancePx, 300.0);
  EXPECT_DOUBLE_EQ(b.prompts.stickDeadzone, 0.4);
  EXPECT_EQ(b.prompts.holdOffMs, 2000u);
}

TEST(Bindings, IconsOverrideParsesAndGenericIsOnlyReachedThroughIt) {
  EXPECT_EQ(load("[prompts]\nicons = \"auto\"\n").promptStyle, "auto");
  EXPECT_EQ(load("[prompts]\nicons = \"Generic\"\n").promptStyle, "generic");
  EXPECT_EQ(load("[prompts]\nicons = \"playstation\"\n").promptStyle, "playstation");
  EXPECT_EQ(Bindings::defaults().promptStyle, "auto");
  std::vector<std::string> errors;
  const Bindings b = load("[prompts]\nicons = \"game\"\n", &errors);
  EXPECT_EQ(errors.size(), 1u);
  EXPECT_EQ(b.promptStyle, "auto");
}

TEST(Bindings, BadPromptSettingsAreReported) {
  std::vector<std::string> errors;
  const Bindings b = load(R"([prompts]
follow = "mouse"
style = "sega"
stick_deadzone = 2
colour = "red"
)",
                          &errors);
  EXPECT_EQ(errors.size(), 4u);
  EXPECT_EQ(b.prompts.mode, PromptMode::FollowLast);
  EXPECT_EQ(b.promptStyle, "auto");
}

TEST(Bindings, TheExampleFileLoadsCleanly) {
  // This file is ps1recomp/ps1Test/runtime/; the example is in configs/.
  std::string path = __FILE__;
  for (int i = 0; i < 4; ++i)
    path = path.substr(0, path.find_last_of("/\\"));
  std::ifstream f(path + "/configs/controls.example.toml");
  if (!f)
    GTEST_SKIP() << "configs/controls.example.toml not found";
  std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  load(text); // asserts no errors
}

TEST(Bindings, FastForwardSettingsParse) {
  const Bindings b = load(R"([fast_forward]
speed = 8
audio = "Mute"
)");
  EXPECT_DOUBLE_EQ(b.fastForwardSpeed, 8.0);
  EXPECT_TRUE(b.fastForwardMute);
}

TEST(Bindings, BadFastForwardSettingsAreReported) {
  std::vector<std::string> errors;
  const Bindings b = load(R"([fast_forward]
speed = "fast"
audio = "loud"
turbo = true
)",
                          &errors);
  EXPECT_EQ(errors.size(), 3u);
  EXPECT_DOUBLE_EQ(b.fastForwardSpeed, 4.0);
  EXPECT_FALSE(b.fastForwardMute);
}

TEST(Bindings, FastForwardSpeedSnapsToTheChoices) {
  // An older file allowed 2..64: the speed snaps to 2, 3, 4 or 8.
  auto speed = [](int v) {
    return load("[fast_forward]\nspeed = " + std::to_string(v) + "\n").fastForwardSpeed;
  };
  EXPECT_DOUBLE_EQ(speed(64), 8.0);
  EXPECT_DOUBLE_EQ(speed(16), 8.0);
  EXPECT_DOUBLE_EQ(speed(6), 4.0);
  EXPECT_DOUBLE_EQ(speed(1), 2.0);
  EXPECT_DOUBLE_EQ(speed(3), 3.0);
  EXPECT_EQ(snapFastForwardSpeed(7.0), 8);
}

TEST(PromptSchedule, OneNameHoldsFromTheStart) {
  PromptSchedule s;
  std::string err;
  ASSERT_TRUE(s.parse("xbox", err)) << err;
  EXPECT_EQ(s.at(0), 1 + static_cast<int>(PadFamily::Xbox));
  EXPECT_EQ(s.at(99999), 1 + static_cast<int>(PadFamily::Xbox));
}

TEST(PromptSchedule, SwitchesAtTheGivenVBlanks) {
  PromptSchedule s;
  std::string err;
  ASSERT_TRUE(s.parse("keyboard,22600:playstation,23000:off", err)) << err;
  EXPECT_EQ(s.at(0), 0);
  EXPECT_EQ(s.at(22599), 0);
  EXPECT_EQ(s.at(22600), 1 + static_cast<int>(PadFamily::PlayStation));
  EXPECT_EQ(s.at(23000), -1);
}

TEST(PromptSchedule, NothingBeforeTheFirstStep) {
  PromptSchedule s;
  std::string err;
  ASSERT_TRUE(s.parse("500:nintendo", err)) << err;
  EXPECT_FALSE(s.at(499).has_value());
  EXPECT_EQ(s.at(500), 1 + static_cast<int>(PadFamily::Nintendo));
}

TEST(PromptSchedule, RejectsUnknownSetsAndStepsBackInTime) {
  PromptSchedule s;
  std::string err;
  EXPECT_FALSE(s.parse("gamecube", err));
  EXPECT_FALSE(s.parse("100:xbox,50:keyboard", err));
  EXPECT_FALSE(s.parse("x1:xbox", err));
  int sel = 99;
  EXPECT_TRUE(promptSelectionFromName("Generic", sel));
  EXPECT_EQ(sel, 1 + static_cast<int>(PadFamily::Generic));
}

// --- [menus] confirm and the confirm/cancel swap (runtime/input/confirm_swap.h)

TEST(Bindings, ConfirmDefaultsToModernAndOriginalIsSelectable) {
  EXPECT_TRUE(Bindings::defaults().confirmSwap);
  EXPECT_FALSE(load("[menus]\nconfirm = \"Original\"\n").confirmSwap);
  EXPECT_TRUE(load("[menus]\nconfirm = \"modern\"\n").confirmSwap);
  std::vector<std::string> errors;
  EXPECT_TRUE(load("[menus]\nconfirm = \"circle\"\n", &errors).confirmSwap);
  EXPECT_EQ(errors.size(), 1u);
}

namespace {
// buttonState() form: active-low.
uint16_t held(unsigned buttons) { return static_cast<uint16_t>(~buttons); }
} // namespace

TEST(ConfirmSwap, TradesCrossAndCircleOnlyInMenus) {
  ConfirmSwap s;
  EXPECT_EQ(s.apply(held(BTN_CROSS), true), held(BTN_CIRCLE));
  EXPECT_EQ(s.apply(held(0), true), held(0));
  EXPECT_EQ(s.apply(held(BTN_CIRCLE | BTN_SQUARE), true), held(BTN_CROSS | BTN_SQUARE));
  EXPECT_EQ(s.apply(held(0), false), held(0));
  EXPECT_EQ(s.apply(held(BTN_CROSS), false), held(BTN_CROSS));
  EXPECT_EQ(s.apply(held(BTN_CROSS | BTN_CIRCLE), false), held(BTN_CROSS | BTN_CIRCLE));
}

TEST(ConfirmSwap, AHeldButtonKeepsItsRoutingUntilReleased) {
  ConfirmSwap s;
  // Cross confirms the menu's last screen and the menu closes while it is
  // held: it must not turn into a field Cross (jump) on the next frame.
  EXPECT_EQ(s.apply(held(BTN_CROSS), true), held(BTN_CIRCLE));
  EXPECT_EQ(s.apply(held(BTN_CROSS), false), held(BTN_CIRCLE));
  EXPECT_EQ(s.apply(held(0), false), held(0));
  EXPECT_EQ(s.apply(held(BTN_CROSS), false), held(BTN_CROSS));
  // Held from the field into a menu: stays itself until let go.
  EXPECT_EQ(s.apply(held(BTN_CROSS), true), held(BTN_CROSS));
  EXPECT_EQ(s.apply(held(0), true), held(0));
  EXPECT_EQ(s.apply(held(BTN_CROSS), true), held(BTN_CIRCLE));
}

TEST(Bindings, DebugMenuDefaultsToBackquoteAndSelectPlusL3) {
  const Bindings b = Bindings::defaults();
  EXPECT_EQ(b.debugMenuKey, SDLK_BACKQUOTE);
  const uint32_t sel = 1u << SDL_CONTROLLER_BUTTON_BACK;
  const uint32_t l3 = 1u << SDL_CONTROLLER_BUTTON_LEFTSTICK;
  EXPECT_FALSE(b.debugMenuChordHeld(l3));
  EXPECT_TRUE(b.debugMenuChordHeld(sel | l3));
  // The bug report's chord is a different one.
  EXPECT_FALSE(b.bugReportChordHeld(sel | l3));
}

TEST(Bindings, DebugMenuBindingsMoveOrGoAway) {
  const Bindings b = load(R"([keyboard]
debug_menu = "F8"
[controller]
debug_menu = "back+start"
)");
  EXPECT_EQ(b.debugMenuKey, SDLK_F8);
  const std::vector<int> want = {SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_START};
  EXPECT_EQ(b.debugMenuChord, want);
  EXPECT_EQ(b.bugReportKey, SDLK_F12); // untouched
  const Bindings off = load(R"([keyboard]
debug_menu = "none"
[controller]
debug_menu = "none"
)");
  EXPECT_EQ(off.debugMenuKey, SDLK_UNKNOWN);
  EXPECT_FALSE(off.debugMenuChordHeld(0xFFFFFFFFu));
}
