#pragma once
// The in-game live preview for the screen filter and video signal (ROADMAP
// Phase 3, "In-game live preview"). Confirm on Settings > Video > Screen
// filter or Video signal switches to the paused game's own picture and shows
// a small panel at the bottom with the rows Filter and Signal (and Curvature
// above them while Filter is CRT TV). Up/Down picks the row, Left/Right flips
// its options, and the host applies each change at once, so the player sees
// it on the game. Confirm keeps the choices; Cancel restores the old ones.
//
// This is the panel's logic and drawing only (no SDL); the host
// (main_host.cpp runFilterPreview) supplies the background picture, applies
// values() every frame and returns to the Settings menu. Unit-tested in
// test_menu.cpp.

#include "runtime/ui/menu.h"
#include "runtime/ui/settings_menu.h"

#include <vector>

namespace ps1::ui {

class FilterPreview {
public:
  /// The rows, top to bottom; Curvature only exists while the filter is CRT.
  enum class Field { Curvature, Filter, Signal };
  enum class Outcome { Open, Kept, Cancelled };

  /// `initial`: the settings as they are now (only filter, signal and
  /// curvature are touched); `start`: the row the cursor begins on.
  explicit FilterPreview(const PortSettings &initial, Field start = Field::Filter);

  void handle(Action a);

  /// The settings with the live choices (after Cancel: the old ones).
  const PortSettings &values() const { return values_; }
  const PortSettings &original() const { return original_; }
  Outcome outcome() const { return outcome_; }
  bool finished() const { return outcome_ != Outcome::Open; }

  /// The rows on show, top to bottom.
  std::vector<Field> fields() const;
  Field cursorField() const { return cursor_; }
  /// The cursor's index in fields().
  int cursorIndex() const;
  std::vector<Row> rows() const;
  std::vector<Prompt> prompts(const FirstBootIcons &icons) const;

  /// Draws the panel and the prompt bar over what is already on `c` (the
  /// game's picture).
  void draw(Canvas &c, const FirstBootIcons &icons, const IconAtlas &atlas,
            const std::string &family) const;

private:
  void change(Field f, int dir);

  PortSettings values_, original_;
  Field cursor_;
  Outcome outcome_ = Outcome::Open;
};

} // namespace ps1::ui
