#pragma once

// ps1Runtime -- the player's control bindings: keyboard keys and SDL
// GameController buttons to PS1 pad buttons, plus the host's own fast-forward
// binding. Defaults come from host_bindings.h; a `controls.toml` overlays them
// (format: configs/controls.example.toml). Pure data, so it is unit-tested
// without SDL being initialised.

#include <SDL2/SDL_gamecontroller.h>
#include <SDL2/SDL_keycode.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/input/active_device.h>

namespace ps1::input {

class Bindings {
public:
  struct Key {
    SDL_Keycode key;
    uint16_t button; // one PS1 pad button
  };

  /// The built-in layout (host_bindings.h): Z/X/A/S face buttons, Tab = fast
  /// forward; controller by position, R3 hold = fast forward.
  static Bindings defaults();

  /// Overlays a controls.toml document. Each entry rebinds one key or button;
  /// "none" unbinds it. Bad entries are skipped and described in `errors`;
  /// the rest still apply. Returns the number of entries applied.
  int applyToml(std::string_view text, std::vector<std::string> &errors);

  /// The pad button for a key, or 0.
  uint16_t key(SDL_Keycode key) const;
  const std::vector<Key> &keys() const { return keys_; }

  /// The pad button for an SDL controller button (by position), or 0. With
  /// `nintendoSwap`, a Nintendo pad's bottom/right and left/top pairs trade
  /// places first, so its A (right) is the bottom button's binding.
  uint16_t pad(uint8_t sdlButton, PadFamily family = PadFamily::Generic) const;

  SDL_Keycode fastForwardKey = SDLK_TAB; // SDLK_UNKNOWN: none
  /// Held = fast forward; a tap still reaches the game as `pad()` of it.
  int fastForwardButton = SDL_CONTROLLER_BUTTON_RIGHTSTICK; // -1: none
  bool nintendoSwap = false;

  /// [fast_forward] speed: how fast the game runs while it is held (2..64).
  double fastForwardSpeed = 4.0;
  /// [fast_forward] audio = "play" (default) or "mute" while it is held.
  bool fastForwardMute = false;

  /// [prompts]: which device the button icons follow, and the thresholds
  /// for switching (`follow`, `mouse_distance`, `mouse_window_ms`,
  /// `mouse_events`, `stick_deadzone`, `hold_off_ms`).
  ActiveDeviceConfig prompts;
  /// [prompts] style: the icons shown for a pad. "auto" (the pad's own
  /// kind), "xbox", "playstation", "nintendo", "generic", or "game" for the
  /// game's own icons everywhere. Keyboard use still shows keycaps.
  std::string promptStyle = "auto";

private:
  std::vector<Key> keys_;
  uint16_t pad_[SDL_CONTROLLER_BUTTON_MAX] = {};
};

/// The prompt icon (assets/icons/icons.toml name) for what the player
/// presses to get PS1 `button`: on the keyboard, the first key bound to it
/// ("key_z", "key_enter"); on a pad, the first controller button bound to it,
/// by position ("face_bottom", "l1", "dpad_up"), or the trigger for L2/R2.
/// Empty when nothing is bound or no icon exists.
std::string promptIconName(const Bindings &bindings, uint16_t button, bool keyboard,
                           PadFamily family = PadFamily::Generic);

/// The icon family for a pad family: "xbox", "playstation", "nintendo",
/// "generic".
const char *iconFamily(PadFamily family);

/// A PS1 pad button by name ("cross", "l1", "start", ...), or 0.
uint16_t padButtonFromName(std::string_view name);
const char *padButtonName(uint16_t button);

} // namespace ps1::input
