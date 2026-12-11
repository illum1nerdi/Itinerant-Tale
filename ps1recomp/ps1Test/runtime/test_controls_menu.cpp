// Tests for ps1Runtime -- in-game rebinding: the Bindings changes and the
// controls.toml they write (runtime/input/bindings.h), and the Controls screen
// (runtime/ui/controls_menu.h).

#include <SDL2/SDL_keyboard.h>
#include <gtest/gtest.h>
#include <runtime/input/bindings.h>
#include <runtime/input/ff_gate.h>
#include <runtime/input/input.h>
#include <runtime/input/input_script.h>
#include <runtime/ui/controls_menu.h>
#include <runtime/ui/menu.h>
#include <runtime/ui/settings_menu.h>
#include <runtime/ui/strings.h>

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
  // Guide and the map (touchpad) button are the port's.
  for (const int reserved : {static_cast<int>(SDL_CONTROLLER_BUTTON_GUIDE),
                             static_cast<int>(SDL_CONTROLLER_BUTTON_TOUCHPAD)}) {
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
      {SDLK_F12, Bindings::Reserved::FunctionKey},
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

// --- Fast forward as a row ------------------------------------------------------

namespace {
// Vagrant Story's layout: R3 on the L3 click, the R3 click is fast forward alone.
Bindings vsLayout() {
  return load("[controller]\nleftstick = \"r3\"\nrightstick = \"none\"\n");
}
} // namespace

TEST(RebindFastForward, PadButtonTradesPlacesWithAPs1Button) {
  Bindings b = vsLayout();
  ASSERT_EQ(b.fastForwardButton, SDL_CONTROLLER_BUTTON_RIGHTSTICK);
  const auto o = b.rebindFastForwardPad(SDL_CONTROLLER_BUTTON_X); // Square's
  EXPECT_EQ(o.result, Bindings::Rebind::Swapped);
  EXPECT_EQ(o.other, BTN_SQUARE);
  EXPECT_EQ(b.fastForwardButton, SDL_CONTROLLER_BUTTON_X);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_X), 0) << "fast forward alone on it";
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_RIGHTSTICK), BTN_SQUARE) << "Square took fast forward's old button";
  EXPECT_TRUE(b.isFastForwardButton(SDL_CONTROLLER_BUTTON_X));
  EXPECT_FALSE(b.isFastForwardButton(SDL_CONTROLLER_BUTTON_RIGHTSTICK));
}

TEST(RebindFastForward, PadButtonToAFreeOneMovesIt) {
  Bindings b = vsLayout();
  const auto o = b.rebindFastForwardPad(SDL_CONTROLLER_BUTTON_PADDLE1);
  EXPECT_EQ(o.result, Bindings::Rebind::Ok);
  EXPECT_EQ(b.fastForwardButton, SDL_CONTROLLER_BUTTON_PADDLE1);
  EXPECT_EQ(b.rebindFastForwardPad(SDL_CONTROLLER_BUTTON_PADDLE1).result, Bindings::Rebind::Unchanged);
}

TEST(RebindFastForward, TheOnesTheHostKeepsAreStillRefused) {
  Bindings b = vsLayout();
  EXPECT_EQ(b.rebindFastForwardPad(SDL_CONTROLLER_BUTTON_GUIDE).result, Bindings::Rebind::Reserved);
  EXPECT_EQ(b.rebindFastForwardPad(SDL_CONTROLLER_BUTTON_TOUCHPAD).result, Bindings::Rebind::Reserved);
  for (const SDL_Keycode k : {SDLK_ESCAPE, SDLK_F5, SDLK_LALT, SDLK_m, SDLK_F12, SDLK_BACKQUOTE})
    EXPECT_EQ(b.rebindFastForwardKey(k).result, Bindings::Rebind::Reserved) << SDL_GetKeyName(k);
  EXPECT_TRUE(b.sameLayout(vsLayout()));
}

TEST(RebindFastForward, KeyTradesPlacesWithAPs1Button) {
  Bindings b = vsLayout();
  ASSERT_EQ(b.fastForwardKey, SDLK_TAB);
  const auto o = b.rebindFastForwardKey(SDLK_x); // Circle's
  EXPECT_EQ(o.result, Bindings::Rebind::Swapped);
  EXPECT_EQ(o.other, BTN_CIRCLE);
  EXPECT_EQ(b.fastForwardKey, SDLK_x);
  EXPECT_EQ(b.key(SDLK_x), 0);
  EXPECT_EQ(b.key(SDLK_TAB), BTN_CIRCLE) << "Circle took Tab";
  EXPECT_EQ(b.rebindFastForwardKey(SDLK_g).result, Bindings::Rebind::Ok);
  EXPECT_EQ(b.fastForwardKey, SDLK_g);
  EXPECT_EQ(b.rebindFastForwardKey(SDLK_g).result, Bindings::Rebind::Unchanged);
}

TEST(RebindFastForward, APs1ButtonTakingTheFastForwardKeyOrButtonSwapsWithIt) {
  Bindings b = vsLayout();
  // R3 (on the L3 click) goes onto the right-stick click: fast forward takes the L3 click.
  const auto o = b.rebindPad(BTN_R3, SDL_CONTROLLER_BUTTON_RIGHTSTICK);
  EXPECT_EQ(o.result, Bindings::Rebind::Swapped);
  EXPECT_TRUE(o.otherFastForward);
  EXPECT_EQ(o.other, 0);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_RIGHTSTICK), BTN_R3);
  EXPECT_EQ(b.padButtonFor(BTN_R3), SDL_CONTROLLER_BUTTON_RIGHTSTICK);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_LEFTSTICK), 0);
  EXPECT_EQ(b.fastForwardButton, SDL_CONTROLLER_BUTTON_LEFTSTICK);
  EXPECT_FALSE(b.isFastForwardButton(SDL_CONTROLLER_BUTTON_RIGHTSTICK));
  // A key: Select (Right Shift) onto Tab; fast forward takes Right Shift.
  const auto k = b.rebindKey(BTN_SELECT, SDLK_TAB);
  EXPECT_EQ(k.result, Bindings::Rebind::Swapped);
  EXPECT_TRUE(k.otherFastForward);
  EXPECT_EQ(b.key(SDLK_TAB), BTN_SELECT);
  EXPECT_EQ(b.fastForwardKey, SDLK_RSHIFT);
  EXPECT_EQ(b.key(SDLK_RSHIFT), 0);
  EXPECT_EQ(b.key(SDLK_BACKSPACE), BTN_SELECT) << "its other key stays";
  // One with no input leaves fast forward with none.
  Bindings n = load("[controller]\nleftstick = \"none\"\nrightstick = \"none\"\n");
  const auto t = n.rebindPad(BTN_R3, SDL_CONTROLLER_BUTTON_RIGHTSTICK);
  EXPECT_EQ(t.result, Bindings::Rebind::TookOver);
  EXPECT_EQ(n.fastForwardButton, -1);
}

TEST(RebindFastForward, FastForwardTakesTheButtonAGameRowHad) {
  Bindings b = vsLayout();
  const auto o = b.rebindFastForwardPad(SDL_CONTROLLER_BUTTON_LEFTSTICK); // R3's
  EXPECT_EQ(o.result, Bindings::Rebind::Swapped);
  EXPECT_EQ(o.other, BTN_R3);
  EXPECT_EQ(b.pad(SDL_CONTROLLER_BUTTON_RIGHTSTICK), BTN_R3) << "R3 is on the right-stick click";
  EXPECT_EQ(b.fastForwardButton, SDL_CONTROLLER_BUTTON_LEFTSTICK);
}

TEST(RebindFastForward, NintendoPadsReportFastForwardByTheirButton) {
  Bindings b = vsLayout();
  b.nintendoSwap = true;
  b.rebindFastForwardPad(SDL_CONTROLLER_BUTTON_A, PadFamily::Nintendo);
  EXPECT_TRUE(b.isFastForwardButton(SDL_CONTROLLER_BUTTON_A, PadFamily::Nintendo));
  EXPECT_FALSE(b.isFastForwardButton(SDL_CONTROLLER_BUTTON_B, PadFamily::Nintendo));
  EXPECT_EQ(b.fastForwardPadFor(PadFamily::Nintendo), SDL_CONTROLLER_BUTTON_A);
  EXPECT_TRUE(b.isFastForwardButton(SDL_CONTROLLER_BUTTON_B, PadFamily::Xbox)) << "another pad's reports are not swapped";
}

TEST(RebindFastForward, ResetBringsFastForwardBackAndTheFileHoldsOnlyTheDifference) {
  const Bindings base = vsLayout();
  Bindings b = base;
  b.rebindFastForwardKey(SDLK_g);
  b.rebindPad(BTN_R3, SDL_CONTROLLER_BUTTON_RIGHTSTICK);
  const std::string text = b.controlsToml("", base);
  EXPECT_TRUE(contains(text, "fast_forward = \"G\"")) << text;
  EXPECT_TRUE(contains(text, "fast_forward = \"leftstick\"")) << text;
  EXPECT_TRUE(contains(text, "rightstick = \"r3\"")) << text;
  EXPECT_TRUE(contains(text, "leftstick = \"none\"")) << text;
  Bindings back = vsLayout();
  std::vector<std::string> errors;
  back.applyToml(text, errors);
  EXPECT_TRUE(errors.empty());
  EXPECT_TRUE(back.sameLayout(b)) << text;
  EXPECT_EQ(back.fastForwardKey, SDLK_g);
  EXPECT_EQ(back.fastForwardButton, SDL_CONTROLLER_BUTTON_LEFTSTICK);
  b.resetLayout(base);
  EXPECT_TRUE(b.sameLayout(base));
  EXPECT_EQ(b.fastForwardKey, SDLK_TAB);
  EXPECT_EQ(b.fastForwardButton, SDL_CONTROLLER_BUTTON_RIGHTSTICK);
  EXPECT_FALSE(contains(b.controlsToml(text, base), "=")) << "nothing differs now: the file's lines go";
}

TEST(RebindFastForward, UnboundWritesNone) {
  const Bindings base = vsLayout();
  Bindings b = base;
  b.fastForwardKey = SDLK_UNKNOWN;
  EXPECT_TRUE(contains(b.controlsToml("", base), "fast_forward = \"none\""));
}

TEST(FastForwardGate, OffWhileAnyHostMenuIsOpenAndBackAfter) {
  FastForwardGate g;
  EXPECT_TRUE(g.active(true));
  EXPECT_FALSE(g.active(false));
  EXPECT_TRUE(g.menuOpened()) << "the outermost menu";
  EXPECT_FALSE(g.active(true)) << "a held input is ignored while Settings is open";
  EXPECT_FALSE(g.menuOpened()) << "Controls, the filter preview, First Boot: nested";
  g.menuClosed();
  EXPECT_FALSE(g.active(true)) << "still inside Settings";
  g.menuClosed();
  EXPECT_TRUE(g.active(true)) << "resumes once the last menu closes, if still held";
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
  EXPECT_FALSE(contains(text, "fast_forward")) << "Reset puts fast forward back too: " << text;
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
  EXPECT_EQ(cross.label, "Action");
  ASSERT_EQ(cross.icons.size(), 2u);
  EXPECT_EQ(cross.icons[0].family, "xbox");
  EXPECT_EQ(cross.icons[0].icon, "face_bottom");
  EXPECT_EQ(cross.icons[1].family, "keyboard");
  EXPECT_EQ(cross.icons[1].icon, "key_z");
  EXPECT_TRUE(cross.labelIcon.family.empty()) << "the left column is a description, no icon";
  EXPECT_EQ(v.rows[rowOf(BTN_L2)].icons[0].icon, "l2") << "the trigger";
  EXPECT_EQ(v.rows[rowOf(BTN_SELECT)].icons[1].icon, "key_shift");
  EXPECT_EQ(v.columnHeads.size(), 2u);
}

TEST(ControlsScreen, LeftColumnNamesWhatTheButtonDoesInTheGame) {
  // Verified against the game's Quick Manual (HELP01) and its pad code
  // (BATTLE vs_battle_exec); the port moves first person from Start/R3 to the
  // L3 click, so the PS1 R3 row is "First Person".
  const struct { uint16_t b; const char *label; } want[] = {
      {BTN_UP, "Move Up"},       {BTN_DOWN, "Move Down"},   {BTN_LEFT, "Move Left"},
      {BTN_RIGHT, "Move Right"}, {BTN_CROSS, "Action"},     {BTN_CIRCLE, "Attack"},
      {BTN_SQUARE, "Jump"},      {BTN_TRIANGLE, "Menu"},    {BTN_L1, "Rotate Left"},
      {BTN_R1, "Rotate Right"},  {BTN_L2, "Shortcuts"},     {BTN_R2, "Walk"},
      {BTN_L3, "Unused"},        {BTN_R3, "First Person"},  {BTN_START, "Free-Look"},
      {BTN_SELECT, "Zoom"},
  };
  const auto v = menu().view({});
  for (const auto &w : want) {
    const auto &r = v.rows[rowOf(w.b)];
    EXPECT_EQ(r.label, w.label);
    EXPECT_TRUE(r.labelIcon.family.empty()) << w.label;
    EXPECT_EQ(r.icons.size(), 2u) << "the pad and key cells stay";
  }
  // The same under either confirm layout: only menu confirm/cancel swap, and
  // those are not named here.
  Bindings orig = Bindings::defaults();
  orig.confirmSwap = false;
  const auto v2 = ControlsMenu(orig, orig, PadFamily::Xbox, false).view({});
  for (size_t i = 0; i < v.rows.size(); ++i)
    EXPECT_EQ(v.rows[i].label, v2.rows[i].label);
  EXPECT_TRUE(ps1::ui::layoutProblems(v).empty());
}

TEST(ControlsScreen, FastForwardIsARowAfterTheButtons) {
  EXPECT_EQ(ControlsMenu::kRowFastForward, ControlsMenu::kButtons);
  const auto v = menu().view({});
  const auto &ff = v.rows[ControlsMenu::kRowFastForward];
  EXPECT_EQ(ff.label, "Fast Forward");
  ASSERT_EQ(ff.icons.size(), 2u);
  EXPECT_EQ(ff.icons[0].icon, "r3") << "the right-stick click";
  EXPECT_EQ(ff.icons[1].icon, "key_tab");
  EXPECT_EQ(v.rows[ControlsMenu::kRowFastForward + 1].label, "Reset to defaults");
}

TEST(ControlsScreen, RebindsFastForwardOnTheControllerAndSwaps) {
  auto m = ControlsMenu(load("[controller]\nleftstick = \"r3\"\nrightstick = \"none\"\n"),
                        Bindings::defaults(), PadFamily::Xbox, false);
  goTo(m, ControlsMenu::kRowFastForward);
  m.handle(Action::Confirm);
  EXPECT_EQ(m.mode(), ControlsMenu::Mode::WaitPad);
  m.onPadButton(SDL_CONTROLLER_BUTTON_X, PadFamily::Xbox);
  EXPECT_FALSE(m.capturing());
  EXPECT_TRUE(m.takeChanged());
  EXPECT_EQ(m.bindings().fastForwardButton, SDL_CONTROLLER_BUTTON_X);
  EXPECT_NE(m.status().find("Fast Forward and Jump swapped"), std::string::npos) << m.status();
  const auto v = m.view({});
  EXPECT_EQ(v.rows[ControlsMenu::kRowFastForward].icons[0].icon, "face_left");
  EXPECT_EQ(v.rows[rowOf(BTN_SQUARE)].icons[0].icon, "r3");
  // The port's own buttons are still refused.
  m.handle(Action::Confirm);
  m.onPadButton(SDL_CONTROLLER_BUTTON_GUIDE, PadFamily::Xbox);
  EXPECT_TRUE(m.capturing());
  EXPECT_FALSE(m.takeChanged());
}

TEST(ControlsScreen, RebindsFastForwardOnTheKeyboard) {
  auto m = menu(true);
  goTo(m, ControlsMenu::kRowFastForward);
  m.handle(Action::Confirm);
  EXPECT_EQ(m.mode(), ControlsMenu::Mode::WaitKey);
  m.onKey(SDLK_F5); // the port's hotkeys: refused, still waiting
  EXPECT_TRUE(m.capturing());
  m.onKey(SDLK_g);
  EXPECT_FALSE(m.capturing());
  EXPECT_TRUE(m.takeChanged());
  EXPECT_EQ(m.bindings().fastForwardKey, SDLK_g);
  EXPECT_EQ(m.view({}).rows[ControlsMenu::kRowFastForward].icons[1].icon, "key_g");
  // The key it has now, pressed again: unchanged. Z is Cross's: they swap.
  m.handle(Action::Confirm);
  m.onKey(SDLK_g);
  EXPECT_NE(m.status().find("already"), std::string::npos) << m.status();
  m.handle(Action::Confirm);
  m.onKey(SDLK_z);
  EXPECT_EQ(m.bindings().fastForwardKey, SDLK_z);
  EXPECT_EQ(m.bindings().key(SDLK_g), BTN_CROSS);
}

TEST(ControlsScreen, R3TakesTheRightStickClickFromFastForward) {
  auto m = ControlsMenu(load("[controller]\nleftstick = \"r3\"\nrightstick = \"none\"\n"),
                        Bindings::defaults(), PadFamily::Xbox, false);
  goTo(m, rowOf(BTN_R3));
  m.handle(Action::Confirm);
  m.onPadButton(SDL_CONTROLLER_BUTTON_RIGHTSTICK, PadFamily::Xbox);
  EXPECT_FALSE(m.capturing());
  EXPECT_EQ(m.bindings().pad(SDL_CONTROLLER_BUTTON_RIGHTSTICK), BTN_R3);
  EXPECT_EQ(m.bindings().fastForwardButton, SDL_CONTROLLER_BUTTON_LEFTSTICK);
  EXPECT_NE(m.status().find("First Person and Fast Forward swapped"), std::string::npos) << m.status();
  const auto v = m.view({});
  EXPECT_EQ(v.rows[rowOf(BTN_R3)].icons[0].icon, "r3");
  EXPECT_EQ(v.rows[ControlsMenu::kRowFastForward].icons[0].icon, "l3");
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
  m.onKey(SDLK_m);
  EXPECT_TRUE(m.capturing());
  EXPECT_NE(m.status().find("the map"), std::string::npos) << m.status();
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

// In every language: the translations' labels, prompts and status lines too.
TEST(ControlsScreen, EveryStateFitsTheWindow) {
  for (const std::string &code : ps1::ui::strings::languages()) {
  ASSERT_TRUE(ps1::ui::strings::setLanguage(code));
  auto fits = [&code](const ControlsMenu &m, const char *what) {
    const auto v = m.view({});
    for (const auto &p : ps1::ui::layoutProblems(v))
      ADD_FAILURE() << code << " " << what << ": " << p;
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
  ps1::ui::strings::setLanguage("en");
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

// --- Unbinding (the clear action) ------------------------------------------------

TEST(Unbind, ClearsEveryInputOfAButtonAndTheFileRoundTrips) {
  const Bindings base = Bindings::defaults();
  Bindings b = base;
  ASSERT_NE(b.keyFor(BTN_SELECT), SDLK_UNKNOWN);
  EXPECT_TRUE(b.clearKey(BTN_SELECT)) << "Select had two keys";
  EXPECT_EQ(b.keyFor(BTN_SELECT), SDLK_UNKNOWN);
  EXPECT_EQ(b.key(SDLK_BACKSPACE), 0);
  EXPECT_FALSE(b.clearKey(BTN_SELECT)) << "already none";
  EXPECT_TRUE(b.clearPad(BTN_SQUARE));
  EXPECT_EQ(b.padButtonFor(BTN_SQUARE), -1);
  EXPECT_EQ(promptIconName(b, BTN_SQUARE, false), "") << "no icon: the game's own stays";
  EXPECT_EQ(promptIconName(b, BTN_SELECT, true), "");
  EXPECT_TRUE(b.clearFastForwardKey());
  EXPECT_TRUE(b.clearFastForwardPad());
  EXPECT_FALSE(b.clearFastForwardPad());

  const std::string text = b.controlsToml("", base);
  EXPECT_TRUE(contains(text, "= \"none\"")) << text;
  Bindings back = base;
  std::vector<std::string> errors;
  back.applyToml(text, errors);
  EXPECT_TRUE(errors.empty()) << (errors.empty() ? "" : errors.front());
  EXPECT_TRUE(back.sameLayout(b)) << text;
  EXPECT_EQ(back.keyFor(BTN_SELECT), SDLK_UNKNOWN);
  EXPECT_EQ(back.padButtonFor(BTN_SQUARE), -1);
  EXPECT_EQ(back.fastForwardKey, SDLK_UNKNOWN);
  EXPECT_EQ(back.fastForwardButton, -1);
}

TEST(Unbind, DeleteIsReservedForClearing) {
  Bindings b = Bindings::defaults();
  EXPECT_EQ(b.rebindKey(BTN_CROSS, SDLK_DELETE).why, Bindings::Reserved::Clear);
  EXPECT_EQ(b.rebindFastForwardKey(SDLK_DELETE).result, Bindings::Rebind::Reserved);
}

TEST(Unbind, TheMenuEssentials) {
  for (const uint16_t e : {BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_CROSS, BTN_CIRCLE, BTN_START})
    EXPECT_TRUE(Bindings::isMenuEssential(e)) << e;
  EXPECT_FALSE(Bindings::isMenuEssential(BTN_SQUARE));
}

TEST(ControlsScreen, ClearUnbindsTheHighlightedCellAndShowsNone) {
  auto m = menu(false);
  goTo(m, rowOf(BTN_SQUARE));
  m.handle(Action::Clear);
  EXPECT_TRUE(m.takeChanged());
  EXPECT_EQ(m.bindings().padButtonFor(BTN_SQUARE), -1);
  EXPECT_NE(m.bindings().keyFor(BTN_SQUARE), SDLK_UNKNOWN) << "the keyboard cell is untouched";
  EXPECT_NE(m.status().find("cleared"), std::string::npos) << m.status();
  const auto v = m.view({});
  EXPECT_EQ(v.rows[rowOf(BTN_SQUARE)].icons[0].icon, "");
  EXPECT_EQ(v.rows[rowOf(BTN_SQUARE)].icons[0].text, "None");
  EXPECT_TRUE(v.rows[rowOf(BTN_SQUARE)].icons[0].dim);
  m.handle(Action::Clear); // again: nothing to do, no change
  EXPECT_FALSE(m.takeChanged());
  EXPECT_NE(m.status().find("no input"), std::string::npos) << m.status();
  // The keyboard cell, and fast forward.
  m.handle(Action::Right);
  m.handle(Action::Clear);
  EXPECT_TRUE(m.takeChanged());
  EXPECT_EQ(m.bindings().keyFor(BTN_SQUARE), SDLK_UNKNOWN);
  EXPECT_EQ(m.view({}).rows[rowOf(BTN_SQUARE)].icons[1].text, "None");
  goTo(m, ControlsMenu::kRowFastForward);
  m.handle(Action::Clear);
  EXPECT_EQ(m.bindings().fastForwardKey, SDLK_UNKNOWN);
  m.handle(Action::Left);
  m.handle(Action::Clear);
  EXPECT_EQ(m.bindings().fastForwardButton, -1);
  EXPECT_TRUE(m.takeChanged());
  // A cleared cell can be bound again.
  goTo(m, rowOf(BTN_SQUARE));
  m.handle(Action::Right);
  m.handle(Action::Confirm);
  m.onKey(SDLK_g);
  EXPECT_EQ(m.bindings().keyFor(BTN_SQUARE), SDLK_g);
}

TEST(ControlsScreen, ClearRefusesToStrandThePadInTheMenus) {
  auto m = menu(false);
  for (const uint16_t e : {BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_CROSS, BTN_CIRCLE, BTN_START}) {
    goTo(m, rowOf(e));
    m.handle(Action::Clear);
    EXPECT_FALSE(m.takeChanged()) << e;
    EXPECT_NE(m.bindings().padButtonFor(e), -1) << e;
    EXPECT_NE(m.status().find("must keep"), std::string::npos) << m.status();
  }
  // The triggers are fixed, and Reset / Back have nothing to clear.
  goTo(m, rowOf(BTN_L2));
  m.handle(Action::Clear);
  EXPECT_FALSE(m.takeChanged());
  goTo(m, ControlsMenu::kRowReset);
  m.handle(Action::Clear);
  EXPECT_FALSE(m.takeChanged());
  EXPECT_FALSE(m.finished());
  // The keyboard cells may go: the menus' arrows, Enter and Esc are fixed.
  goTo(m, rowOf(BTN_CROSS));
  m.handle(Action::Right);
  m.handle(Action::Clear);
  EXPECT_EQ(m.bindings().keyFor(BTN_CROSS), SDLK_UNKNOWN);
}

TEST(ControlsScreen, ClearIsIgnoredWhileAPressIsAwaited) {
  auto m = menu(false);
  goTo(m, rowOf(BTN_SQUARE));
  m.handle(Action::Confirm);
  m.handle(Action::Clear);
  EXPECT_TRUE(m.capturing());
  EXPECT_FALSE(m.takeChanged());
}
