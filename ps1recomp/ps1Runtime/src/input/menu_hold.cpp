// ps1Runtime -- hold the menu button for the map (runtime/input/menu_hold.h).

#include <runtime/input/menu_hold.h>

namespace ps1::input {

uint16_t MenuHold::apply(uint16_t state, bool field, bool holdEnabled, bool mapDown,
                         uint64_t nowMs, uint32_t gameFrame) {
  const bool down = (state & button_) == 0; // active-low
  const bool pressed = down && !wasDown_;
  wasDown_ = down;

  if (mapDown && !mapWasDown_ && field && pulse_ == 0 && !deferring_) {
    request_ = true;
    startPulse(gameFrame);
    swallow_ = down;
  }
  mapWasDown_ = mapDown;

  if (pressed && field && holdEnabled && pulse_ == 0)
    deferring_ = true, downAt_ = nowMs, swallow_ = false;

  if (deferring_ && !field) {
    // An event, door or cutscene took over mid-press: no menu, no map; the
    // button stays hidden until let go.
    deferring_ = false;
    swallow_ = down;
  }
  if (deferring_) {
    if (!down) { // a tap: the press the game would have had
      deferring_ = false;
      startPulse(gameFrame);
    } else if (nowMs - downAt_ >= holdMs_) { // a hold: the map
      deferring_ = false;
      swallow_ = true;
      request_ = true;
      startPulse(gameFrame);
    }
  }
  if (swallow_ && !down)
    swallow_ = false;

  if (pulse_ > 0) {
    // Shown for at least pulseReads_ reads and two game frames (under load or
    // fast forward a game frame spans several VBlanks), and at most
    // kMaxPulseReads, should the game stop reading the pad.
    const bool done = (pulse_ > pulseReads_ && gameFrame - pulseFrame_ >= 2) ||
                      pulse_ > kMaxPulseReads;
    if (!done) {
      ++pulse_;
      return static_cast<uint16_t>(state & ~button_);
    }
    pulse_ = 0;
  }
  if (deferring_ || swallow_)
    return static_cast<uint16_t>(state | button_);
  return state;
}

} // namespace ps1::input
