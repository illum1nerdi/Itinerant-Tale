#pragma once

// ps1Runtime -- trade Cross and Circle while a game menu owns the pad.
//
// Many PS1 games (Vagrant Story among them) confirm with Circle and cancel
// with Cross. The "modern" layout flips that in menus only: the game layer
// says whether a menu or prompt owns input this frame, and the two bits are
// traded before the game reads the pad. Field actions on those buttons stay
// where they are.
//
// Each button keeps the routing it had when it went down until it is let go,
// so a press that closes a menu doesn't turn into the other button's field
// action on the next frame (or the reverse when one opens).

#include <cstdint>

namespace ps1::input {

class ConfirmSwap {
public:
  /// `state`: the pad word in buttonState() form (active-low, BTN_* bits).
  /// `menu`: a menu owns input now. Returns the word the game should see.
  uint16_t apply(uint16_t state, bool menu);
  /// Forget held routings (the setting changed).
  void reset() { swapped_ = 0; down_ = 0; }

private:
  uint16_t down_ = 0;    // BTN_CROSS/BTN_CIRCLE physically down last call
  uint16_t swapped_ = 0; // of those, the ones routed to the other button
};

} // namespace ps1::input
