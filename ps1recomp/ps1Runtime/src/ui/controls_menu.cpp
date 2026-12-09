// ps1Runtime -- the Controls screen; see runtime/ui/controls_menu.h.

#include "runtime/ui/controls_menu.h"

#include "runtime/input/input.h"
#include "runtime/ui/strings.h"

#include <SDL2/SDL_keyboard.h>

#include <algorithm>

namespace ps1::ui {

using input::Bindings;
using namespace input;

const uint16_t ControlsMenu::kOrder[ControlsMenu::kButtons] = {
    BTN_UP,     BTN_DOWN,   BTN_LEFT, BTN_RIGHT, BTN_CROSS, BTN_CIRCLE, BTN_SQUARE, BTN_TRIANGLE,
    BTN_L1,     BTN_R1,     BTN_L2,   BTN_R2,    BTN_L3,    BTN_R3,     BTN_START,  BTN_SELECT,
};

namespace {

const char *buttonId(uint16_t b) {
  switch (b) {
  case BTN_UP: return "controls.button.up";
  case BTN_DOWN: return "controls.button.down";
  case BTN_LEFT: return "controls.button.left";
  case BTN_RIGHT: return "controls.button.right";
  case BTN_CROSS: return "controls.button.cross";
  case BTN_CIRCLE: return "controls.button.circle";
  case BTN_SQUARE: return "controls.button.square";
  case BTN_TRIANGLE: return "controls.button.triangle";
  case BTN_L1: return "controls.button.l1";
  case BTN_R1: return "controls.button.r1";
  case BTN_L2: return "controls.button.l2";
  case BTN_R2: return "controls.button.r2";
  case BTN_L3: return "controls.button.l3";
  case BTN_R3: return "controls.button.r3";
  case BTN_START: return "controls.button.start";
  case BTN_SELECT: return "controls.button.select";
  }
  return "controls.button.cross";
}

// The icon (assets/icons/icons.toml) for a PS1 button, in the PlayStation set:
// the button as the game calls it.
const char *ps1Icon(uint16_t b) {
  switch (b) {
  case BTN_UP: return "dpad_up";
  case BTN_DOWN: return "dpad_down";
  case BTN_LEFT: return "dpad_left";
  case BTN_RIGHT: return "dpad_right";
  case BTN_CROSS: return "face_bottom";
  case BTN_CIRCLE: return "face_right";
  case BTN_SQUARE: return "face_left";
  case BTN_TRIANGLE: return "face_top";
  case BTN_L1: return "l1";
  case BTN_R1: return "r1";
  case BTN_L2: return "l2";
  case BTN_R2: return "r2";
  case BTN_L3: return "l3";
  case BTN_R3: return "r3";
  case BTN_START: return "start";
  case BTN_SELECT: return "select";
  }
  return "";
}

} // namespace

ControlsMenu::ControlsMenu(Bindings initial, Bindings baseline, PadFamily family, bool startOnKeys)
    : bindings_(std::move(initial)), baseline_(std::move(baseline)), family_(family),
      column_(startOnKeys ? Column::Key : Column::Pad) {}

bool ControlsMenu::takeChanged() {
  const bool c = changed_;
  changed_ = false;
  return c;
}

std::string ControlsMenu::buttonName(uint16_t button) const { return tr(buttonId(button)); }

std::string ControlsMenu::reservedText(Bindings::Reserved why) const {
  switch (why) {
  case Bindings::Reserved::Escape: return tr("controls.reserved.escape");
  case Bindings::Reserved::FunctionKey: return tr("controls.reserved.function");
  case Bindings::Reserved::Modifier: return tr("controls.reserved.system");
  case Bindings::Reserved::FastForward: return tr("controls.reserved.fast_forward");
  case Bindings::Reserved::Map: return tr("controls.reserved.map");
  case Bindings::Reserved::BugReport: return tr("controls.reserved.bug_report");
  case Bindings::Reserved::DebugMenu: return tr("controls.reserved.debug_menu");
  case Bindings::Reserved::Guide: return tr("controls.reserved.system");
  default: return "";
  }
}

void ControlsMenu::setClock(uint32_t ticks60) {
  clock_ = ticks60;
  if (capturing() && clock_ - waitStart_ >= kTimeoutTicks)
    cancelCapture(tr("controls.status.timeout"));
}

void ControlsMenu::startCapture() {
  mode_ = column_ == Column::Pad ? Mode::WaitPad : Mode::WaitKey;
  waitStart_ = clock_;
  status_.clear();
  resetArmed_ = false;
}

void ControlsMenu::cancelCapture(const std::string &why) {
  mode_ = Mode::Browse;
  status_ = why;
}

void ControlsMenu::handle(Action a) {
  if (finished_ || capturing())
    return;
  std::vector<Row> rows;
  for (int i = 0; i < kRows; ++i)
    rows.push_back(row(i));
  const bool wasArmed = resetArmed_;
  resetArmed_ = false;
  switch (a) {
  case Action::Up:
  case Action::Down:
    cursor_ = moveCursor(rows, cursor_, a == Action::Up ? -1 : +1);
    status_.clear();
    return;
  case Action::Left:
  case Action::Right:
    if (cursor_ < kButtons) {
      column_ = a == Action::Left ? Column::Pad : Column::Key;
      status_.clear();
    }
    return;
  case Action::Confirm:
    if (cursor_ == kRowBack) {
      finished_ = true;
    } else if (cursor_ == kRowReset) {
      if (bindings_.sameLayout(baseline_)) {
        status_ = tr("controls.status.already_default");
      } else if (!wasArmed) {
        resetArmed_ = true;
        status_ = tr("controls.status.reset_confirm");
      } else {
        bindings_.resetLayout(baseline_);
        changed_ = true;
        status_ = tr("controls.status.reset_done");
      }
    } else if (cursor_ >= 0 && cursor_ < kButtons) {
      const uint16_t b = kOrder[cursor_];
      if (column_ == Column::Pad && (b == BTN_L2 || b == BTN_R2))
        status_ = tr("controls.status.triggers");
      else
        startCapture();
    }
    return;
  case Action::Back: finished_ = true; return;
  default: return;
  }
}

void ControlsMenu::finishRebind(const Bindings::RebindOutcome &o, uint16_t button) {
  mode_ = Mode::Browse;
  switch (o.result) {
  case Bindings::Rebind::Ok:
    changed_ = true;
    status_ = tr("controls.status.rebound", {{"button", buttonName(button)}});
    break;
  case Bindings::Rebind::Swapped:
    changed_ = true;
    status_ = tr("controls.status.swapped",
                 {{"button", buttonName(button)}, {"other", buttonName(o.other)}});
    break;
  case Bindings::Rebind::TookOver:
    changed_ = true;
    status_ = tr("controls.status.took_over",
                 {{"button", buttonName(button)}, {"other", buttonName(o.other)}});
    break;
  case Bindings::Rebind::Unchanged:
    status_ = tr("controls.status.unchanged", {{"button", buttonName(button)}});
    break;
  default: break;
  }
}

void ControlsMenu::onKey(SDL_Keycode key) {
  if (!capturing())
    return;
  if (key == SDLK_ESCAPE || key == SDLK_AC_BACK) {
    cancelCapture(tr("controls.status.cancelled"));
    return;
  }
  if (mode_ != Mode::WaitKey || cursor_ < 0 || cursor_ >= kButtons)
    return;
  const uint16_t button = kOrder[cursor_];
  const auto o = bindings_.rebindKey(button, key);
  if (o.result == Bindings::Rebind::Reserved) { // keep waiting: try another key
    status_ = tr("controls.status.reserved_key",
                 {{"key", SDL_GetKeyName(key)}, {"use", reservedText(o.why)}});
    waitStart_ = clock_;
    return;
  }
  if (o.result == Bindings::Rebind::NotRebindable) {
    status_ = tr("controls.status.cant_bind");
    return;
  }
  finishRebind(o, button);
}

void ControlsMenu::onPadButton(int sdlButton, PadFamily family) {
  if (mode_ != Mode::WaitPad || cursor_ < 0 || cursor_ >= kButtons)
    return;
  const uint16_t button = kOrder[cursor_];
  const auto o = bindings_.rebindPad(button, sdlButton, family);
  if (o.result == Bindings::Rebind::Reserved) {
    status_ = tr("controls.status.reserved_pad", {{"use", reservedText(o.why)}});
    waitStart_ = clock_;
    return;
  }
  if (o.result == Bindings::Rebind::NotRebindable) {
    status_ = tr("controls.status.cant_bind");
    return;
  }
  finishRebind(o, button);
}

Row ControlsMenu::row(int index) const {
  Row r;
  r.kind = Row::Kind::Action;
  if (index == kRowReset) {
    r.label = tr(resetArmed_ ? "controls.row.reset_sure" : "controls.row.reset");
    return r;
  }
  if (index == kRowBack) {
    r.label = tr("controls.row.back");
    return r;
  }
  const uint16_t b = kOrder[index];
  r.label = buttonName(b);
  r.labelIcon = {"playstation", ps1Icon(b), "", false, false};
  const bool here = index == cursor_;
  const bool blink = (clock_ / 20) % 2 == 0; // the waiting cell

  RowIcon pad;
  pad.family = iconFamily(family_);
  pad.icon = promptIconName(bindings_, b, false, family_);
  if (pad.icon.empty()) {
    const int sdl = bindings_.padButtonFor(b, family_);
    pad.text = sdl >= 0 ? SDL_GameControllerGetStringForButton(
                              static_cast<SDL_GameControllerButton>(sdl))
                        : tr("controls.none");
    if (sdl < 0)
      pad.dim = true;
  }
  if (b == BTN_L2 || b == BTN_R2)
    pad.dim = true; // the triggers: fixed
  RowIcon key;
  key.family = "keyboard";
  key.icon = promptIconName(bindings_, b, true, family_);
  if (key.icon.empty()) {
    const SDL_Keycode k = bindings_.keyFor(b);
    key.text = k == SDLK_UNKNOWN ? tr("controls.none") : std::string(SDL_GetKeyName(k));
    if (k == SDLK_UNKNOWN)
      key.dim = true;
  }
  RowIcon *cell[2] = {&pad, &key};
  if (here) {
    RowIcon &c = *cell[column_ == Column::Pad ? 0 : 1];
    c.focus = true;
    if (capturing()) { // "..." while the press is awaited
      c.family.clear();
      c.icon.clear();
      c.text = blink ? "..." : "";
      c.dim = false;
    }
  }
  r.icons = {pad, key};
  return r;
}

View ControlsMenu::view(const FirstBootIcons &icons) const {
  View v;
  v.title = tr("controls.title");
  v.rowH = 14;
  v.columnHeads = {tr("controls.col.pad"), tr("controls.col.key")};
  for (int i = 0; i < kRows; ++i)
    v.rows.push_back(row(i));
  v.cursor = cursor_;
  // The text under the rows: what is awaited, what just happened, or the
  // row's hint. Two lines at most, so the window of rows doesn't move.
  if (mode_ != Mode::Browse && cursor_ >= 0 && cursor_ < kButtons) {
    const uint32_t left = kTimeoutTicks > clock_ - waitStart_ ? kTimeoutTicks - (clock_ - waitStart_) : 0;
    const std::string &lead = status_.empty() ? std::string() : status_ + " ";
    v.footnote = lead + tr(mode_ == Mode::WaitPad ? "controls.wait_pad" : "controls.wait_key",
                           {{"button", buttonName(kOrder[cursor_])}, {"seconds", (left + 59) / 60}});
  } else if (!status_.empty()) {
    v.footnote = status_;
  } else {
    v.footnote = tr(cursor_ == kRowReset ? "controls.help.reset"
                    : cursor_ == kRowBack ? "controls.help.back"
                                          : "controls.help.row");
  }
  // 14 px rows; the first starts under the column titles.
  constexpr int kRowsTop = 58, kLimit = 206 - 2 * kLineH - 2;
  const int visible = std::max(4, (kLimit - kRowsTop) / v.rowH);
  const int n = static_cast<int>(v.rows.size());
  if (n > visible) {
    const int c = std::clamp(cursor_, 0, n - 1);
    v.maxRows = visible;
    v.firstRow = std::clamp(c - visible / 2, 0, n - visible);
  }
  if (capturing()) {
    v.prompts.push_back({{}, tr("controls.prompt.cancel")});
  } else {
    if (cursor_ < kButtons)
      v.prompts.push_back({{icons.left, icons.right}, tr("prompt.column")});
    v.prompts.push_back({{icons.confirm}, tr(cursor_ < kButtons ? "prompt.rebind" : "prompt.select")});
    v.prompts.push_back({{icons.back}, tr("prompt.back")});
  }
  return v;
}

} // namespace ps1::ui
