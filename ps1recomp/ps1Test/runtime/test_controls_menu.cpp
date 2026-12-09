// Tests for ps1Runtime -- in-game rebinding: the Bindings changes and the
// controls.toml they write (runtime/input/bindings.h), and the Controls screen
// (runtime/ui/controls_menu.h).

#include <SDL2/SDL_keyboard.h>
#include <gtest/gtest.h>
#include <runtime/input/bindings.h>
#include <runtime/input/input.h>
#include <runtime/input/input_script.h>
#include <runtime/ui/controls_menu.h>
#include <runtime/ui/menu.h>
#include <runtime/ui/settings_menu.h>

#include <string>
#include <vector>

using namespace ps1::input;
using ps1::ui::Action;
using ps1::ui::ControlsMenu;

namespace {

Bindings load(const std::string &toml) {
  Bindings b = Bindings::defaults();
  std::vector<std::string> errors;
  b.applyToml(toml, errors);
  EXPECT_TRUE(errors.empty()) << (errors.empty() ? "" : errors.front());
  return b;
}

bool contains(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}

} // namespace

// --- Bindings: controller buttons ----------------------------------------------

TEST(Rebind, PadButtonTradesPlacesWithTheOneThatHadIt) {
  Bindings b = Bindings::defaults();
  const auto o = b.rebindPad(BTN_CROSS, SDL_CONTROLLER_BUTTON_B);
  EXPECT_EQ(o.result, Bindings::Rebind::Swapped);
  EXPECT_EQ(o.other, BTN_CIRCLE);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_B), BTN_CROSS);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_A), BTN_CIRCLE) << "Circle took Cross's old button";
  EXPECT_EQ(b.padButtonFor(BTN_CROSS), SDL_CONTROLLER_BUTTON_B);
}

TEST(Rebind, PadButtonToAFreeOneMovesIt) {
  Bindings b = Bindings::defaults();
  const auto o = b.rebindPad(BTN_CROSS, SDL_CONTROLLER_BUTTON_PADDLE1);
  EXPECT_EQ(o.result, Bindings::Rebind::Ok);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_PADDLE1), BTN_CROSS);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_A), 0) << "the old button no longer acts";
}

TEST(Rebind, PadButtonThatHadNoInputTakesOverWithoutASwap) {
  Bindings b = load("[controller]\na = \"none\"\n"); // Cross has no button
  const auto o = b.rebindPad(BTN_CROSS, SDL_CONTROLLER_BUTTON_B);
  EXPECT_EQ(o.result, Bindings::Rebind::TookOver);
  EXPECT_EQ(o.other, BTN_CIRCLE);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_B), BTN_CROSS);
  EXPECT_EQ(b.padButtonFor(BTN_CIRCLE), -1) << "Circle is left with none, shown as such";
}

TEST(Rebind, PadUnchangedAndReserved) {
  Bindings b = Bindings::defaults();
  EXPECT_EQ(b.rebindPad(BTN_CROSS, SDL_CONTROLLER_BUTTON_A).result, Bindings::Rebind::Unchanged);
  // Guide, the map (touchpad) button and the fast-forward button (R3) are the port's.
  for (const int reserved : {static_cast<int>(SDL_CONTROLLER_BUTTON_GUIDE),
                             static_cast<int>(SDL_CONTROLLER_BUTTON_TOUCHPAD),
                             static_cast<int>(SDL_CONTROLLER_BUTTON_RIGHTSTICK)}) {
    const auto o = b.rebindPad(BTN_CROSS, reserved);
    EXPECT_EQ(o.result, Bindings::Rebind::Reserved) << reserved;
  }
  EXPECT_TRUE(b.sameLayout(Bindings::defaults())) << "a refused rebind changes nothing";
  EXPECT_EQ(b.rebindPad(BTN_CROSS, 99).result, Bindings::Rebind::NotRebindable);
  EXPECT_EQ(b.rebindPad(0, SDL_CONTROLLER_BUTTON_B).result, Bindings::Rebind::NotRebindable);
}

TEST(Rebind, NintendoPadsRebindByTheirReportedButton) {
  Bindings b = Bindings::defaults();
  b.nintendoSwap = true;
  // On a Nintendo pad with the swap on, the button SDL reports as "A"
  // (bottom) acts as what the right one is bound to; rebinding it goes the
  // same way, so pad() agrees with what was asked for.
  b.rebindPad(BTN_SQUARE, SDL_CONTROLLER_BUTTON_A, PadFamily::Nintendo);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_A, PadFamily::Nintendo), BTN_SQUARE);
  EXPECT_EQ(b.padButtonFor(BTN_SQUARE, PadFamily::Nintendo), SDL_CONTROLLER_BUTTON_A);
  EXPECT_EQ(b.padButtonFor(BTN_SQUARE, PadFamily::Xbox), SDL_CONTROLLER_BUTTON_B)
      << "another pad's reports are not swapped";
}

// --- Bindings: keys --------------------------------------------------------------

TEST(Rebind, KeyTradesPlacesAndStaysFirst) {
  Bindings b = Bindings::defaults();
  const auto o = b.rebindKey(BTN_CROSS, SDLK_x); // X was Circle's
  EXPECT_EQ(o.result, Bindings::Rebind::Swapped);
  EXPECT_EQ(o.other, BTN_CIRCLE);
  EXPECT_EQ(b.key(SDLK_x), BTN_CROSS);
  EXPECT_EQ(b.key(SDLK_z), BTN_CIRCLE);
  EXPECT_EQ(b.keyFor(BTN_CROSS), SDLK_x);
}

TEST(Rebind, KeyToAFreeOneReplacesTheFirstAndKeepsTheOthers) {
  Bindings b = Bindings::defaults(); // Select: Right Shift and Backspace
  const auto o = b.rebindKey(BTN_SELECT, SDLK_g);
  EXPECT_EQ(o.result, Bindings::Rebind::Ok);
  EXPECT_EQ(b.keyFor(BTN_SELECT), SDLK_g) << "the new key is the one the screen shows";
  EXPECT_EQ(b.key(SDLK_RSHIFT), 0);
  EXPECT_EQ(b.key(SDLK_BACKSPACE), BTN_SELECT) << "its other key stays";
}

TEST(Rebind, KeyThatHadNoInputTakesOver) {
  Bindings b = load("[keyboard]\nZ = \"none\"\n");
  const auto o = b.rebindKey(BTN_CROSS, SDLK_x);
  EXPECT_EQ(o.result, Bindings::Rebind::TookOver);
  EXPECT_EQ(o.other, BTN_CIRCLE);
  EXPECT_EQ(b.keyFor(BTN_CROSS), SDLK_x);
  EXPECT_EQ(b.keyFor(BTN_CIRCLE), SDLK_UNKNOWN);
}

TEST(Rebind, ReservedKeysAreRefused) {
  Bindings b = Bindings::defaults();
  struct Case {
    SDL_Keycode key;
    Bindings::Reserved why;
  };
  const Case cases[] = {
      {SDLK_ESCAPE, Bindings::Reserved::Escape},   {SDLK_F5, Bindings::Reserved::FunctionKey},
      {SDLK_F12, Bindings::Reserved::FunctionKey}, {SDLK_TAB, Bindings::Reserved::FastForward},
      {SDLK_m, Bindings::Reserved::Map},           {SDLK_BACKQUOTE, Bindings::Reserved::DebugMenu},
      {SDLK_LALT, Bindings::Reserved::Modifier},
  };
  for (const auto &c : cases) {
    const auto o = b.rebindKey(BTN_CROSS, c.key);
    EXPECT_EQ(o.result, Bindings::Rebind::Reserved) << SDL_GetKeyName(c.key);
    EXPECT_EQ(o.why, c.why) << SDL_GetKeyName(c.key);
  }
  EXPECT_TRUE(b.sameLayout(Bindings::defaults()));
  EXPECT_EQ(b.rebindKey(BTN_CROSS, SDLK_z).result, Bindings::Rebind::Unchanged);
  EXPECT_EQ(b.rebindKey(BTN_CROSS, SDLK_UNKNOWN).result, Bindings::Rebind::NotRebindable);
}

TEST(Rebind, ResetGoesBackToTheBaselineAndLeavesTheRestAlone) {
  Bindings base = Bindings::defaults();
  Bindings b = base;
  b.fastForwardSpeed = 8;
  b.rebindKey(BTN_START, SDLK_p);
  b.rebindPad(BTN_START, SDL_CONTROLLER_BUTTON_X);
  EXPECT_FALSE(b.sameLayout(base));
  b.resetLayout(base);
  EXPECT_TRUE(b.sameLayout(base));
  EXPECT_EQ(b.fastForwardSpeed, 8) << "only keys and buttons are reset";
}

// --- controls.toml ---------------------------------------------------------------

TEST(RebindFile, ARebindRoundTripsThroughTheLoader) {
  const Bindings base = Bindings::defaults();
  Bindings b = base;
  b.rebindKey(BTN_START, SDLK_p);                    // a free key
  b.rebindKey(BTN_CROSS, SDLK_x);                    // a swap
  b.rebindPad(BTN_START, SDL_CONTROLLER_BUTTON_X);   // a swap
  b.rebindPad(BTN_L1, SDL_CONTROLLER_BUTTON_PADDLE2); // a free one
  const std::string text = b.controlsToml("", base);
  EXPECT_TRUE(contains(text, "[keyboard]")) << text;
  EXPECT_TRUE(contains(text, "P = \"start\"")) << text;
  EXPECT_TRUE(contains(text, "Return = \"none\"")) << text;
  EXPECT_TRUE(contains(text, "paddle2 = \"l1\"")) << text;
  Bindings back = load(text);
  EXPECT_TRUE(back.sameLayout(b)) << text;
  EXPECT_EQ(back.keyFor(BTN_START), SDLK_p);
  EXPECT_EQ(back.padButtonFor(BTN_START), SDL_CONTROLLER_BUTTON_X);
}

TEST(RebindFile, NothingChangedWritesNothing) {
  const Bindings base = Bindings::defaults();
  EXPECT_EQ(base.controlsToml("", base), "");
}

TEST(RebindFile, CommentsAndOtherSettingsAreKept) {
  const Bindings base = Bindings::defaults();
  const std::string existing =
      "# my controls\n"
      "[keyboard]\n"
      "# the face buttons\n"
      "Z = \"cross\"  # jump\n"
      "fast_forward = \"F\"\n"
      "\"Right Shift\" = \"select\"\n"
      "\n"
      "[controller]\n"
      "nintendo_swap = true\n"
      "a = \"cross\"\n"
      "bug_report = \"none\"\n"
      "\n"
      "[display]\n"
      "mode = \"windowed\"\n";
  Bindings b = load(existing);
  b.rebindKey(BTN_CROSS, SDLK_x); // swaps with Circle: Z and X change
  b.rebindPad(BTN_CROSS, SDL_CONTROLLER_BUTTON_B, PadFamily::Xbox);
  const std::string text = b.controlsToml(existing, load("")); // baseline: the built-in layout
  EXPECT_TRUE(contains(text, "# my controls\n"));
  EXPECT_TRUE(contains(text, "# the face buttons\n"));
  EXPECT_TRUE(contains(text, "fast_forward = \"F\"\n")) << text;
  EXPECT_TRUE(contains(text, "nintendo_swap = true\n"));
  EXPECT_TRUE(contains(text, "bug_report = \"none\"\n"));
  EXPECT_TRUE(contains(text, "[display]\nmode = \"windowed\"\n")) << text;
  EXPECT_TRUE(contains(text, "Z = \"circle\"")) << text;
  EXPECT_TRUE(contains(text, "X = \"cross\"")) << text;
  EXPECT_FALSE(contains(text, "Right Shift")) << "a line equal to the baseline is dropped";
  // New lines go inside their own section, before the next one.
  EXPECT_LT(text.find("X = \"cross\""), text.find("[controller]")) << text;
  EXPECT_LT(text.find("b = \"cross\""), text.find("[display]")) << text;
  EXPECT_GT(text.find("b = \"cross\""), text.find("[controller]")) << text;
  Bindings back = load(text);
  EXPECT_TRUE(back.sameLayout(b)) << text;
  EXPECT_TRUE(back.nintendoSwap);
  EXPECT_EQ(back.fastForwardKey, SDLK_f);
}

TEST(RebindFile, ResetDropsTheBindingLinesAndKeepsTheRest) {
  const Bindings base = Bindings::defaults();
  const std::string existing =
      "[keyboard]\nP = \"start\"\nReturn = \"none\"\nfast_forward = \"F\"\n[controller]\nx = \"start\"\n";
  Bindings b = load(existing);
  b.resetLayout(base);
  const std::string text = b.controlsToml(existing, base);
  EXPECT_FALSE(contains(text, "P =")) << text;
  EXPECT_FALSE(contains(text, "x =")) << text;
  EXPECT_TRUE(contains(text, "fast_forward = \"F\"")) << text;
  Bindings back = load(text);
  EXPECT_TRUE(back.sameLayout(base));
}

TEST(RebindFile, KeepsCrLfLineEndings) {
  const Bindings base = Bindings::defaults();
  Bindings b = base;
  b.rebindKey(BTN_START, SDLK_p);
  const std::string text = b.controlsToml("[keyboard]\r\n# hi\r\n", base);
  EXPECT_TRUE(contains(text, "# hi\r\n")) << text;
  EXPECT_TRUE(contains(text, "P = \"start\"\r\n")) << text;
  EXPECT_FALSE(contains(text, "\n\n"));
}

TEST(RebindFile, TheScriptKnowsKeyAndPadPresses) {
  std::vector<std::string> errors;
  const auto s = InputScript::parse("10:key=P,+5:pad=leftshoulder/4,+5:key=Nope", &errors);
  ASSERT_EQ(s.steps().size(), 2u);
  EXPECT_EQ(s.steps()[0].button, InputScript::kSdlKey);
  EXPECT_EQ(s.steps()[0].arg, "P");
  EXPECT_EQ(s.steps()[1].button, InputScript::kSdlPad);
  EXPECT_EQ(s.steps()[1].holdFor, 4u);
  ASSERT_EQ(errors.size(), 1u);
}

// --- The Controls screen -----------------------------------------------------------

namespace {
ControlsMenu menu(bool keys = false) {
  return ControlsMenu(Bindings::defaults(), Bindings::defaults(), PadFamily::Xbox, keys);
}
void goTo(ControlsMenu &m, int row) {
  for (int i = 0; i < ControlsMenu::kRows && m.cursor() != row; ++i)
    m.handle(Action::Down);
  ASSERT_EQ(m.cursor(), row);
}
int rowOf(uint16_t button) {
  for (int i = 0; i < ControlsMenu::kButtons; ++i)
    if (ControlsMenu::kOrder[i] == button)
      return i;
  return -1;
}
} // namespace

TEST(ControlsScreen, ListsEveryButtonWithItsPadAndKeyIcons) {
  const auto v = menu().view({});
  ASSERT_EQ(v.rows.size(), static_cast<size_t>(ControlsMenu::kRows));
  const auto &cross = v.rows[rowOf(BTN_CROSS)];
  EXPECT_EQ(cross.label, "Cross");
  ASSERT_EQ(cross.icons.size(), 2u);
  EXPECT_EQ(cross.icons[0].family, "xbox");
  EXPECT_EQ(cross.icons[0].icon, "face_bottom");
  EXPECT_EQ(cross.icons[1].family, "keyboard");
  EXPECT_EQ(cross.icons[1].icon, "key_z");
  EXPECT_EQ(cross.labelIcon.family, "playstation");
  EXPECT_EQ(cross.labelIcon.icon, "face_bottom");
  EXPECT_EQ(v.rows[rowOf(BTN_L2)].icons[0].icon, "l2") << "the trigger";
  EXPECT_EQ(v.rows[rowOf(BTN_SELECT)].icons[1].icon, "key_shift");
  EXPECT_EQ(v.columnHeads.size(), 2u);
}

TEST(ControlsScreen, AKeyWithoutAKeycapShowsItsName) {
  auto m = menu(true);
  goTo(m, rowOf(BTN_L3));
  m.handle(Action::Confirm);
  m.onKey(SDLK_LCTRL);
  const auto v = m.view({});
  EXPECT_EQ(v.rows[rowOf(BTN_L3)].icons[1].icon, "");
  EXPECT_EQ(v.rows[rowOf(BTN_L3)].icons[1].text, "Left Ctrl");
  EXPECT_EQ(v.rows[rowOf(BTN_L3)].icons[0].icon, "l3") << "its controller button is still shown";
  // An unbound one says None.
  Bindings none = Bindings::defaults();
  std::vector<std::string> errors;
  none.applyToml("[controller]\nleftstick = \"none\"\n", errors);
  ControlsMenu n(none, Bindings::defaults(), PadFamily::Xbox, false);
  EXPECT_EQ(n.view({}).rows[rowOf(BTN_L3)].icons[0].text, "None");
}

TEST(ControlsScreen, StartsOnTheDeviceInUseAndLeftRightMovesBetweenCells) {
  auto m = menu(false);
  EXPECT_EQ(m.column(), ControlsMenu::Column::Pad);
  m.handle(Action::Right);
  EXPECT_EQ(m.column(), ControlsMenu::Column::Key);
  EXPECT_TRUE(m.view({}).rows[0].icons[1].focus);
  m.handle(Action::Left);
  EXPECT_EQ(m.column(), ControlsMenu::Column::Pad);
  EXPECT_EQ(menu(true).column(), ControlsMenu::Column::Key);
}

TEST(ControlsScreen, RebindsAPadButtonWithTheController) {
  auto m = menu(false);
  goTo(m, rowOf(BTN_START));
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.capturing());
  EXPECT_EQ(m.mode(), ControlsMenu::Mode::WaitPad);
  m.onKey(SDLK_p); // a key means nothing while a button is awaited
  EXPECT_TRUE(m.capturing());
  m.onPadButton(SDL_CONTROLLER_BUTTON_X, PadFamily::Xbox);
  EXPECT_FALSE(m.capturing());
  EXPECT_TRUE(m.takeChanged());
  EXPECT_FALSE(m.takeChanged()) << "once";
  EXPECT_EQ(m.bindings().pad(SDL_CONTROLLER_BUTTON_X), BTN_START);
  EXPECT_EQ(m.bindings().pad(SDL_CONTROLLER_BUTTON_START), BTN_SQUARE) << "swapped with Square";
  EXPECT_NE(m.status().find("swapped"), std::string::npos) << m.status();
  const auto v = m.view({});
  EXPECT_EQ(v.rows[rowOf(BTN_START)].icons[0].icon, "face_left");
  EXPECT_EQ(v.rows[rowOf(BTN_SQUARE)].icons[0].icon, "start");
}

TEST(ControlsScreen, RebindsAKeyWithTheKeyboard) {
  auto m = menu(true);
  goTo(m, rowOf(BTN_START));
  m.handle(Action::Confirm);
  EXPECT_EQ(m.mode(), ControlsMenu::Mode::WaitKey);
  m.onPadButton(SDL_CONTROLLER_BUTTON_X, PadFamily::Xbox); // ignored
  EXPECT_TRUE(m.capturing());
  m.onKey(SDLK_p);
  EXPECT_FALSE(m.capturing());
  EXPECT_TRUE(m.takeChanged());
  EXPECT_EQ(m.bindings().key(SDLK_p), BTN_START);
  EXPECT_EQ(m.bindings().key(SDLK_RETURN), 0);
  EXPECT_EQ(m.view({}).rows[rowOf(BTN_START)].icons[1].icon, "key_p");
}

TEST(ControlsScreen, ReservedInputsAreRefusedAndTheWaitContinues) {
  auto m = menu(true);
  m.handle(Action::Confirm); // the first row, Up, on the key
  m.onKey(SDLK_F5);
  EXPECT_TRUE(m.capturing());
  EXPECT_NE(m.status().find("hotkeys"), std::string::npos) << m.status();
  EXPECT_FALSE(m.takeChanged());
  m.onKey(SDLK_TAB);
  EXPECT_TRUE(m.capturing());
  EXPECT_NE(m.status().find("fast forward"), std::string::npos) << m.status();
  m.onKey(SDLK_i);
  EXPECT_FALSE(m.capturing());
  EXPECT_EQ(m.bindings().key(SDLK_i), BTN_UP);
  // A controller button of the port's.
  auto p = menu(false);
  p.handle(Action::Confirm);
  p.onPadButton(SDL_CONTROLLER_BUTTON_GUIDE, PadFamily::Xbox);
  EXPECT_TRUE(p.capturing());
  EXPECT_FALSE(p.takeChanged());
}

TEST(ControlsScreen, EscapeAndTheTimeoutCancel) {
  auto m = menu(true);
  m.handle(Action::Confirm);
  ASSERT_TRUE(m.capturing());
  m.onKey(SDLK_ESCAPE);
  EXPECT_FALSE(m.capturing());
  EXPECT_FALSE(m.takeChanged());
  EXPECT_TRUE(m.bindings().sameLayout(Bindings::defaults()));
  // A controller alone: no Esc, so the wait times out.
  auto p = menu(false);
  p.setClock(1000);
  p.handle(Action::Confirm);
  ASSERT_TRUE(p.capturing());
  p.setClock(1000 + ControlsMenu::kTimeoutTicks - 1);
  EXPECT_TRUE(p.capturing());
  p.setClock(1000 + ControlsMenu::kTimeoutTicks);
  EXPECT_FALSE(p.capturing());
  EXPECT_FALSE(p.takeChanged());
  EXPECT_FALSE(p.finished()) << "back to the list, not out of the screen";
}

TEST(ControlsScreen, TriggersCantBeRebound) {
  auto m = menu(false);
  goTo(m, rowOf(BTN_L2));
  m.handle(Action::Confirm);
  EXPECT_FALSE(m.capturing());
  EXPECT_NE(m.status().find("triggers"), std::string::npos) << m.status();
  m.handle(Action::Right); // but L2's key can
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.capturing());
}

TEST(ControlsScreen, ResetNeedsASecondPressAndGoesBackToTheBaseline) {
  auto m = menu(true);
  goTo(m, rowOf(BTN_START));
  m.handle(Action::Confirm);
  m.onKey(SDLK_p);
  ASSERT_TRUE(m.takeChanged());
  goTo(m, ControlsMenu::kRowReset);
  m.handle(Action::Confirm);
  EXPECT_FALSE(m.takeChanged()) << "the first press only asks";
  EXPECT_NE(m.status().find("again"), std::string::npos) << m.status();
  m.handle(Action::Confirm);
  EXPECT_TRUE(m.takeChanged());
  EXPECT_TRUE(m.bindings().sameLayout(Bindings::defaults()));
  // Moving away disarms it; already default says so.
  m.handle(Action::Confirm);
  EXPECT_FALSE(m.takeChanged());
  EXPECT_NE(m.status().find("Already"), std::string::npos) << m.status();
}

TEST(ControlsScreen, BackLeavesFromTheListButNotFromACapture) {
  auto m = menu(false);
  m.handle(Action::Confirm);
  m.handle(Action::Back); // a capture is not left by the menu's Back (a pad can't tell)
  EXPECT_FALSE(m.finished());
  m.setClock(ControlsMenu::kTimeoutTicks);
  m.handle(Action::Back);
  EXPECT_TRUE(m.finished());
  auto b = menu(false);
  goTo(b, ControlsMenu::kRowBack);
  b.handle(Action::Confirm);
  EXPECT_TRUE(b.finished());
}

TEST(ControlsScreen, EveryStateFitsTheWindow) {
  auto fits = [](const ControlsMenu &m, const char *what) {
    const auto v = m.view({});
    for (const auto &p : ps1::ui::layoutProblems(v))
      ADD_FAILURE() << what << ": " << p;
  };
  auto m = menu(true);
  fits(m, "browse");
  goTo(m, ControlsMenu::kRowBack);
  fits(m, "last row");
  auto c = menu(false);
  c.handle(Action::Confirm);
  fits(c, "waiting for a button");
  c.onPadButton(SDL_CONTROLLER_BUTTON_GUIDE, PadFamily::Xbox);
  fits(c, "refused");
  auto k = menu(true);
  goTo(k, rowOf(BTN_SELECT));
  k.handle(Action::Confirm);
  k.onKey(SDLK_LCTRL);
  fits(k, "bound a key with a long name");
  k.handle(Action::Confirm);
  k.onKey(SDLK_F10);
  fits(k, "waiting after a refused key");
  k.onKey(SDLK_ESCAPE);
  fits(k, "cancelled");
  goTo(k, ControlsMenu::kRowReset);
  k.handle(Action::Confirm);
  fits(k, "reset asks");
}

TEST(ControlsScreen, ReachableFromSettingsControllerPage) {
  ps1::ui::SettingsMenu s({}, {});
  for (int i = 0; i < 4; ++i)
    s.handle(Action::NextPage); // Audio, Gameplay, Motion, Controller
  ASSERT_EQ(s.category(), ps1::ui::SettingsMenu::Category::Controller);
  const auto items = s.items();
  ASSERT_FALSE(items.empty());
  EXPECT_EQ(items.back(), ps1::ui::SettingsMenu::Item::Controls);
  for (size_t i = 0; i + 1 < items.size(); ++i)
    s.handle(Action::Down);
  EXPECT_FALSE(s.takeControlsRequest());
  s.handle(Action::Confirm);
  EXPECT_TRUE(s.takeControlsRequest());
  EXPECT_FALSE(s.takeControlsRequest()) << "once";
  EXPECT_FALSE(s.finished());
}
