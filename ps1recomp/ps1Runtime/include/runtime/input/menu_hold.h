#pragma once

// ps1Runtime -- hold the menu button for the map (ROADMAP "Map shortcut").
//
// In the field a tap of the menu button (Vagrant Story: Triangle) opens the
// menu as before; a hold past `holdMs` opens the map screen instead. The game
// layer says when the menu button would open the field menu; only then is the
// press held back: a release before the threshold sends the game a short
// press (the menu opens on release), and reaching the threshold sends the
// same press with a map request, which the game layer turns into the map
// when the game itself opens its menu (so the game's own checks still
// apply). A dedicated map button (touchpad, M) makes the request at once.
// Anywhere else the button passes straight through.
//
// Applied to every pad read (once per frame), with the pad word in
// buttonState() form (active-low BTN_* bits). Pure logic (test_menu_hold.cpp).

#include <cstdint>

namespace ps1::input {

class MenuHold {
public:
  explicit MenuHold(uint16_t button, uint32_t holdMs = 500, uint32_t pulseReads = 4)
      : button_(button), holdMs_(holdMs), pulseReads_(pulseReads) {}

  /// `field`: a press of the button now would open the field menu.
  /// `holdEnabled`: hold-for-map is on. `mapDown`: the dedicated map button
  /// is down. Returns the word the game should see; `takeMapRequest()` then
  /// says whether this read asked for the map.
  /// `gameFrame` counts the game's own pad reads (one per game frame): a
  /// press is shown until the game has had two frames to see it.
  uint16_t apply(uint16_t state, bool field, bool holdEnabled, bool mapDown, uint64_t nowMs,
                 uint32_t gameFrame);
  bool takeMapRequest() {
    const bool r = request_;
    request_ = false;
    return r;
  }
  void setHoldMs(uint32_t ms) { holdMs_ = ms; }

private:
  uint16_t button_;
  uint32_t holdMs_, pulseReads_;
  bool wasDown_ = false;  // the button, last read
  bool deferring_ = false; // down in the field, not yet a tap or a hold
  bool swallow_ = false;   // fired a hold: hidden until released
  bool mapWasDown_ = false;
  bool request_ = false;
  uint64_t downAt_ = 0;
  uint32_t pulse_ = 0;      // reads so far showing a press (0: none)
  uint32_t pulseFrame_ = 0; // gameFrame when it began
  static constexpr uint32_t kMaxPulseReads = 60;
  void startPulse(uint32_t frame) { pulse_ = 1, pulseFrame_ = frame; }
};

} // namespace ps1::input
