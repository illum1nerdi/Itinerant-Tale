#pragma once

// ps1Runtime -- the player's control bindings: keyboard keys and SDL
// GameController buttons to PS1 pad buttons, plus the host's own fast-forward
// binding. Defaults come from host_bindings.h; a `controls.toml` overlays them
// (format: configs/controls.example.toml). Pure data, so it is unit-tested
// without SDL being initialised.

#include <SDL2/SDL_gamecontroller.h>
#include <SDL2/SDL_keycode.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <runtime/input/active_device.h>

namespace ps1::input {

/// The fast-forward speeds on offer (user decision, 2026-12-07: capped at 8x;
/// on Android at 4x, which a phone's renderer can hold).
#if defined(__ANDROID__)
inline constexpr int kFastForwardSpeeds[] = {2, 3, 4};
#else
inline constexpr int kFastForwardSpeeds[] = {2, 3, 4, 8};
#endif
/// The nearest of kFastForwardSpeeds (ties go to the lower one).
int snapFastForwardSpeed(double speed);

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
  /// Held = fast forward. Normally this button has no game binding of its
  /// own; if a file gives it one too, a tap still reaches the game as `pad()`
  /// of it. Stored by position like pad_ (so a Nintendo swap applies); ask
  /// isFastForwardButton() with the button as the pad reports it.
  int fastForwardButton = SDL_CONTROLLER_BUTTON_RIGHTSTICK; // -1: none
  /// True when `sdlButton`, as `family`'s pad reports it, is fast forward.
  bool isFastForwardButton(int sdlButton, PadFamily family = PadFamily::Generic) const;
  /// The fast-forward button as `family`'s pad reports it, or -1.
  int fastForwardPadFor(PadFamily family = PadFamily::Generic) const;
  bool nintendoSwap = false;

  /// Saves a bug report (runtime/debug/bug_report.h). `[keyboard]
  /// bug_report` (SDLK_UNKNOWN: none) and `[controller] bug_report`, a chord
  /// of SDL controller buttons held together ("leftstick+rightstick"; empty:
  /// none).
  SDL_Keycode bugReportKey = SDLK_F12;
  std::vector<int> bugReportChord = {SDL_CONTROLLER_BUTTON_LEFTSTICK,
                                     SDL_CONTROLLER_BUTTON_RIGHTSTICK};
  /// True when every button of the chord is down in `downMask` (bit n =
  /// SDL controller button n); never for an empty chord.
  bool bugReportChordHeld(uint32_t downMask) const;

  /// Opens the debug menu (runtime/ui/debug_menu.h; debug mode only):
  /// `[keyboard] debug_menu` (SDLK_UNKNOWN: none) and `[controller]
  /// debug_menu`, a chord like bug_report's ("back+leftstick": Select+L3).
  SDL_Keycode debugMenuKey = SDLK_BACKQUOTE;
  std::vector<int> debugMenuChord = {SDL_CONTROLLER_BUTTON_BACK,
                                     SDL_CONTROLLER_BUTTON_LEFTSTICK};
  bool debugMenuChordHeld(uint32_t downMask) const;

  /// Save states (runtime/save_state.h): `[controller] state_save`,
  /// `state_load`, `state_slot` (next slot), chords like bug_report's.
  /// The keyboard's are fixed: F5 save, F7 load, F6 / Shift+F6 slot.
  std::vector<int> stateSaveChord = {SDL_CONTROLLER_BUTTON_BACK,
                                     SDL_CONTROLLER_BUTTON_RIGHTSHOULDER};
  std::vector<int> stateLoadChord = {SDL_CONTROLLER_BUTTON_BACK,
                                     SDL_CONTROLLER_BUTTON_LEFTSHOULDER};
  std::vector<int> stateSlotChord = {SDL_CONTROLLER_BUTTON_BACK,
                                     SDL_CONTROLLER_BUTTON_DPAD_RIGHT};
  static bool chordDown(const std::vector<int> &chord, uint32_t downMask);

  /// Opens the game's map screen (runtime/input/menu_hold.h): `[keyboard]
  /// map` (SDLK_UNKNOWN: none), `[controller] map` (-1: none).
  SDL_Keycode mapKey = SDLK_m;
  int mapButton = SDL_CONTROLLER_BUTTON_TOUCHPAD;

  /// [fast_forward] speed: how fast the game runs while it is held, one of
  /// kFastForwardSpeeds (2x, 3x, 4x, 8x; default 4x). Another number (an
  /// older file allowed 2..64) snaps to the nearest choice, never above 8x.
  double fastForwardSpeed = 4.0;
  /// [fast_forward] audio = "play" (default) or "mute" while it is held.
  bool fastForwardMute = false;

  /// [prompts]: which device the button icons follow, and the thresholds
  /// for switching (`follow`, `mouse_distance`, `mouse_window_ms`,
  /// `mouse_events`, `stick_deadzone`, `hold_off_ms`).
  ActiveDeviceConfig prompts;
  /// [prompts] icons (player override: auto, xbox, playstation, nintendo,
  /// generic; auto = the pad's own kind, Xbox when SDL can't tell) or style.
  /// [prompts] style: the icons shown for a pad. "auto" (the pad's own
  /// kind), "xbox", "playstation", "nintendo", "generic", or "game" for the
  /// game's own icons everywhere. Keyboard use still shows keycaps.
  std::string promptStyle = "auto";

  /// [menus] confirm: "modern" (default; Cross confirms, Circle cancels in
  /// the game's menus) or "original" (the game's own: Circle confirms).
  /// Applied by the game layer (runtime/input/confirm_swap.h).
  bool confirmSwap = true;

  // --- In-game rebinding (runtime/ui/controls_menu.h) ---------------------

  /// What the port itself uses a key or controller button for, so it can't
  /// be bound to a pad button.
  enum class Reserved {
    None, Escape, FunctionKey, Modifier, Map, BugReport, DebugMenu, Guide, Clear,
  };
  /// `key`'s reserved use, if any (Esc, the F-keys, Alt and the OS key, and
  /// this layout's map / bug-report / debug-menu keys). Fast forward is not
  /// reserved: it is a row of the Controls screen like the pad buttons, and
  /// a key or button changes hands with it by the usual swap.
  Reserved reservedKey(SDL_Keycode key) const;
  /// The same for a controller button (by position): Guide and the map button.
  Reserved reservedPad(int sdlButton) const;

  enum class Rebind {
    Ok,           // bound; nothing else was using the input
    Swapped,      // the input was another button's: they traded inputs
    TookOver,     // the input was another button's, which now has none
    Unchanged,    // it was already bound that way
    Reserved,     // the port uses that input
    NotRebindable // no such input, or the button can't take this kind
  };
  struct RebindOutcome {
    Rebind result = Rebind::NotRebindable;
    uint16_t other = 0; // the PS1 button that had the input (Swapped, TookOver)
    /// Fast forward was the one that had it (`other` is then 0): it took the
    /// rebound button's old input, or has none now.
    bool otherFastForward = false;
    Reserved why = Reserved::None;
  };

  /// The controller button (by position, as `family`'s pad reports it) that
  /// presses PS1 `button`, the first in the prompt-icon order; -1 for none.
  /// The triggers (L2/R2) aren't buttons here: -1.
  int padButtonFor(uint16_t button, PadFamily family = PadFamily::Generic) const;
  /// The first key bound to PS1 `button`, or SDLK_UNKNOWN.
  SDL_Keycode keyFor(uint16_t button) const;

  /// Makes controller button `sdlButton` (as `family`'s pad reports it) press
  /// PS1 `button`, and nothing else on the controller. If another PS1 button
  /// had that input, it takes this button's old one (a swap).
  RebindOutcome rebindPad(uint16_t button, int sdlButton, PadFamily family = PadFamily::Generic);
  /// Makes `key` press PS1 `button`: it becomes the button's first key (its
  /// other keys stay). A key another button had trades places; if it was fast
  /// forward's, fast forward takes the button's old first key.
  RebindOutcome rebindKey(uint16_t button, SDL_Keycode key);
  /// Makes controller button `sdlButton` (as `family`'s pad reports it) fast
  /// forward. A PS1 button that had it takes fast forward's old button.
  RebindOutcome rebindFastForwardPad(int sdlButton, PadFamily family = PadFamily::Generic);
  /// Makes `key` fast forward; a PS1 button that had it takes the old key.
  RebindOutcome rebindFastForwardKey(SDL_Keycode key);

  /// Unbinding (the Controls screen's clear action): every controller button /
  /// key that presses PS1 `button` goes. False when it had none. Written to
  /// controls.toml as "none", and read back the same.
  bool clearPad(uint16_t button);
  bool clearKey(uint16_t button);
  /// Fast forward's controller button / key: none. False when it had none.
  bool clearFastForwardPad();
  bool clearFastForwardKey();
  /// True for a button the menus can't do without on a controller: the
  /// d-pad, Cross, Circle (confirm and back in either layout) and Start. The
  /// Controls screen refuses to unbind these on the controller, so a pad
  /// player always keeps a way to move, confirm and go back. (The keyboard
  /// always has the arrows, Enter and Esc in the host's menus.)
  static bool isMenuEssential(uint16_t button);

  /// Puts the keyboard and controller layout back to `baseline`'s (the
  /// built-in layout plus the game's own defaults), the fast-forward key and
  /// button included; everything else (fast-forward speed, prompts, ...) is
  /// left alone.
  void resetLayout(const Bindings &baseline);
  /// True when both layouts bind every key and controller button alike and
  /// have the same fast-forward key and button.
  bool sameLayout(const Bindings &other) const;

  /// `existing` (a controls.toml, "" for none) with its key and controller
  /// button bindings made to match this layout. Only what differs from
  /// `baseline` is written (a changed binding, or "none" for a removed one);
  /// binding lines that match `baseline` are dropped; every comment, other
  /// key and other section is kept as it was. A rewritten binding line loses
  /// its own trailing comment.
  std::string controlsToml(std::string_view existing, const Bindings &baseline) const;

private:
  int storageIndex(int sdlButton, PadFamily family) const;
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

/// The prompt icon for controller button `sdlButton` (by position:
/// "face_bottom", "l3", "dpad_up"), or empty for one with no icon.
std::string padButtonIconName(int sdlButton);
/// The keycap icon for `key` ("key_z", "key_enter", "key_tab"), or empty.
std::string keyIconName(SDL_Keycode key);

/// "modern" (true) or "original" (false), any case; false for another name.
bool confirmLayoutFromName(std::string_view name, bool &modern);

/// The icon family for a pad family: "xbox", "playstation", "nintendo",
/// "generic".
const char *iconFamily(PadFamily family);

/// The icon set on show, as one number (main_host hands it to the game
/// thread): -1 the game's own icons, 0 keyboard keycaps, 1 + PadFamily a
/// pad family's. From a name ("off", "keyboard", "xbox", "playstation",
/// "nintendo", "generic"); false for any other name.
bool promptSelectionFromName(std::string_view name, int &selection);

/// `PS1_PROMPTS` for test runs: one icon set by name ("xbox"), or a schedule
/// that switches sets at given VBlanks ("keyboard,22600:xbox,23000:off"), to
/// check live switching without a real pad.
class PromptSchedule {
public:
  /// False (and `err`) on a bad step; steps must not go back in time.
  bool parse(std::string_view text, std::string &err);
  bool empty() const { return steps_.empty(); }
  /// The selection at `vblank`, or nullopt before the first step.
  std::optional<int> at(uint32_t vblank) const;

private:
  std::vector<std::pair<uint32_t, int>> steps_;
};

/// A PS1 pad button by name ("cross", "l1", "start", ...), or 0.
uint16_t padButtonFromName(std::string_view name);
const char *padButtonName(uint16_t button);

} // namespace ps1::input
