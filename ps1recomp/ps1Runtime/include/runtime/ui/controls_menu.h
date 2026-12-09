#pragma once
// The Controls screen (ROADMAP "rebindable controls"): Settings > Controller >
// Controls. One row for each PS1 button, then Fast Forward, with the
// controller button and the key that press it, drawn as the prompt icons; the
// player picks a row and presses the new input. Built on the menu toolkit (runtime/ui/menu.h).
//
// This is the screen's logic only. The host feeds it the menu Actions (Up,
// Down, Left/Right to pick the controller or keyboard cell, Confirm, Back,
// and Clear (Delete / Square) to unbind the highlighted cell)
// while it is browsing, and the raw key or controller button while it is
// waiting for one (capturing()); after each change (takeChanged()) it saves
// bindings() to controls.toml (Bindings::controlsToml) and uses them from
// then on. No SDL events here; unit-tested in test_controls_menu.cpp.

#include "runtime/input/bindings.h"
#include "runtime/ui/first_boot.h"
#include "runtime/ui/menu.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ps1::ui {

class ControlsMenu {
public:
  enum class Mode { Browse, WaitKey, WaitPad };
  enum class Column { Pad, Key };

  /// The PS1 buttons the rows show, in order (input.h BTN_*).
  static constexpr int kButtons = 16;
  static const uint16_t kOrder[kButtons];
  /// Rows: the buttons, Fast Forward (a host action, bound like the buttons),
  /// then "Reset to defaults" and "Back".
  static constexpr int kRowFastForward = kButtons, kRowReset = kButtons + 1,
                       kRowBack = kButtons + 2, kRows = kButtons + 3;
  /// True for a row that holds a binding (a button or Fast Forward).
  static constexpr bool isBindingRow(int row) { return row >= 0 && row <= kRowFastForward; }
  /// How long the screen waits for a press, in 60 Hz ticks (5 s).
  static constexpr uint32_t kTimeoutTicks = 300;

  /// `initial`: the bindings now; `baseline`: what "Reset to defaults" goes
  /// back to (the built-in layout and the game's own defaults). `startOnKeys`:
  /// the keyboard was the last device used, so its cell is chosen first.
  ControlsMenu(input::Bindings initial, input::Bindings baseline, input::PadFamily family,
               bool startOnKeys);

  /// One menu action while browsing (ignored while capturing).
  void handle(Action a);
  /// True while a key or controller button is awaited: the host sends the raw
  /// press to onKey / onPadButton instead of translating it to an Action.
  bool capturing() const { return mode_ != Mode::Browse; }
  Mode mode() const { return mode_; }
  /// A key went down (not a repeat). Esc cancels a capture; any other is the
  /// new key while a key is awaited, and ignored while a button is.
  void onKey(SDL_Keycode key);
  /// A controller button (by position) went down on a pad of `family`.
  void onPadButton(int sdlButton, input::PadFamily family);
  /// The host's 60 Hz clock, for the timeout and the blinking cell.
  void setClock(uint32_t ticks60);
  /// The icon family the pad cells are drawn in.
  void setPadFamily(input::PadFamily family) { family_ = family; }

  const input::Bindings &bindings() const { return bindings_; }
  /// True once after the bindings changed (a rebind, a swap, a reset).
  bool takeChanged();
  bool finished() const { return finished_; }

  int cursor() const { return cursor_; }
  Column column() const { return column_; }
  /// The line shown under the rows: what the last press did, or why not.
  const std::string &status() const { return status_; }

  View view(const FirstBootIcons &icons) const;

private:
  Row row(int index) const;
  /// Action::Clear on the highlighted cell: unbinds it (or says why not).
  void clearCell();
  void startCapture();
  void cancelCapture(const std::string &why);
  void finishRebind(const input::Bindings::RebindOutcome &o, const std::string &name);
  std::string buttonName(uint16_t button) const;
  /// The name of row `index` (a button's, or "Fast Forward").
  std::string rowName(int index) const;
  std::string reservedText(input::Bindings::Reserved why) const;

  input::Bindings bindings_, baseline_;
  input::PadFamily family_;
  Mode mode_ = Mode::Browse;
  Column column_ = Column::Pad;
  int cursor_ = 0;
  bool finished_ = false, changed_ = false, resetArmed_ = false;
  uint32_t clock_ = 0, waitStart_ = 0;
  std::string status_;
};

} // namespace ps1::ui
