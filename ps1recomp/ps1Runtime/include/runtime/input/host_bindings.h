#pragma once

// ps1Runtime -- Host input bindings
// Keyboard and SDL GameController events to PS1 pad buttons.  The SDL event
// loop in main_host.cpp only forwards events here, so the mapping is testable
// without a window.

#include <SDL2/SDL_gamecontroller.h>
#include <SDL2/SDL_keycode.h>
#include <cstdint>
#include <span>

#include <runtime/input/input.h>

namespace ps1::input {

struct KeyBinding {
  SDL_Keycode key;
  uint16_t button;
  const char *keyName;
  const char *padName;
};

/// Keyboard layout.  One table, so the startup banner and the event handler
/// cannot drift apart.
std::span<const KeyBinding> keyBindings();

/// Press or release the pad button bound to `key`; returns its binding, or
/// nullptr for an unbound key (left untouched).
const KeyBinding *applyKey(SDL_Keycode key, bool pressed,
                           InputController &input, HeldButtons &held);

/// Pad button for an SDL GameController button, by position (A = Cross);
/// 0 for buttons the PS1 pad lacks.
uint16_t controllerButton(uint8_t sdlButton);

/// Controller buttons the host shares with the game. Default: R3 (right stick
/// click) -- a tap goes to the game (Vagrant Story's first-person view), a
/// hold is fast forward, like Tab.
enum class HostAction : uint8_t { None, FastForward };
HostAction controllerHostAction(uint8_t sdlButton);

/// Tap-or-hold on one physical button, with caller-supplied times (ms).
/// Released before `holdMs`: a tap, passed to the game as the button held for
/// `pulseMs` (so a game sampling every other frame still sees it). Held
/// `holdMs` or longer: the host action, until release; the game never sees it.
/// The cost is that a tap reaches the game on release, not on press.
class TapOrHold {
public:
  explicit TapOrHold(uint32_t holdMs = 250, uint32_t pulseMs = 100)
      : holdMs_(holdMs), pulseMs_(pulseMs) {}
  void down(uint64_t nowMs);
  void up(uint64_t nowMs);
  /// Advances time; call once per host loop iteration.
  void update(uint64_t nowMs);
  /// Abandons a press (the device went away): no tap, no hold.
  void cancel();
  bool holding() const { return holding_; }
  bool gameButton() const { return pulseEnd_ != 0; }

private:
  uint32_t holdMs_, pulseMs_;
  bool down_ = false, holding_ = false;
  uint64_t downAt_ = 0, pulseEnd_ = 0;
};

/// The left stick drives the d-pad and the triggers act as L2/R2 (the games
/// read a digital pad). The right stick's X axis holds L1/R1, which rotate the
/// camera in Vagrant Story's field; with `rightStickIsDpad` (the game's
/// first-person view) the right stick drives the d-pad instead. Y on the right
/// stick does nothing otherwise.
void applyControllerAxis(uint8_t sdlAxis, int16_t value, InputController &input,
                         HeldButtons &held, bool rightStickIsDpad = false);

} // namespace ps1::input
