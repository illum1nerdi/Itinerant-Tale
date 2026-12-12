#pragma once

// ps1Runtime -- scripted button presses for test runs (`PS1_INPUT_SCRIPT`).
//
// A comma-separated list of steps, resolved in order:
//   <vblank>:<button>[/<hold>]   press at an absolute VBlank
//   +<n>:<button>[/<hold>]       press n VBlanks after the previous step
//   wait:<addr>=<value>[/<max>]  wait until the RAM byte at addr equals value
//   wait:<addr>!=<value>[/<max>] ... or differs from it
//   wait:<addr>=<value>[/<max>]:<button>[@<every>]
//                                ... pressing <button> every <every> VBlanks
//                                (default 60) until it does, e.g. Triangle
//                                until the menu is open: a press the game
//                                was too busy to take is retried
//   until:<addr>=<value> (or !=) ends the presses scheduled before
//                                it: from the moment the byte matches, the
//                                earlier steps' later presses are dropped
//                                (a held one is let go), and the next step
//                                counts from then. Unlike a wait it doesn't
//                                start after the last earlier press: it is
//                                watched once the waits before it are met,
//                                so a long pattern of presses (a fight) can
//                                run until the game reaches a known state.
// A press is held for <hold> VBlanks (default 8). A wait starts at the
// previous step's VBlank and gives up after <max> VBlanks (default: never),
// which is logged; later steps then count from the give-up point.
// Buttons: up down left right cross circle square triangle start select
// l1 r1 l2 r2 l3 r3, and two host pseudo-buttons the game never sees:
// `ff`, fast forward, held like a button, and `report`, which saves a bug
// report (runtime/debug/bug_report.h) when it goes down, and `map`, the
// dedicated map button (touchpad / M; runtime/input/menu_hold.h), and
// `settings`, the Settings menu on the title screen (its own steps come from
// PS1_SETTINGS_SCRIPT), and `debug`, the debug menu (debug mode only).
// `axes=<lxlyrxry>` (four hex bytes, 80 = centred) sets the analog sticks,
// e.g. `600:axes=80FF8080` (left stick fully down) until the next axes step.
// `key=<name>` and `pad=<name>` press a real SDL key (SDL's key names: `key=P`,
// `key=Return`) or controller button (`pad=a`, `pad=leftshoulder`) through the
// player's bindings, to check that a rebinding reaches the game.
// Addresses and values take 0x hex or decimal.
// `base?<step>` runs the step only on the base release (USA), and is dropped on
// any other: where a port feature adds a menu row only there (the COMMAND menu's
// BESTIARY bar), one script still walks every release (forRelease()).
//
// Waits make menu walks repeatable: game timing drifts between runs, so a
// press at a fixed VBlank can land before the menu it was meant for.
// Pure logic (test_input_script.cpp); main_host.cpp applies the presses.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps1::input {

class InputScript {
public:
  /// The `ff` pseudo-button: fast forward, which the host applies itself.
  static constexpr uint16_t kFastForward = 0xFFFF;
  /// The `report` pseudo-button: a bug report, as the F12 key saves one.
  static constexpr uint16_t kBugReport = 0xFFFE;
  /// The `map` pseudo-button: the dedicated map button (touchpad, M).
  static constexpr uint16_t kMap = 0xFFFD;
  /// The `settings` pseudo-button: open the Settings menu on the title screen.
  static constexpr uint16_t kSettings = 0xFFFC;
  /// The `debug` pseudo-button: open the debug menu (debug mode only; its
  /// steps come from PS1_DEBUG_MENU_SCRIPT).
  static constexpr uint16_t kDebugMenu = 0xFFFB;
  /// `state_save` / `state_load`: save to / load from the current save-state
  /// slot (runtime/save_state.h), as F5 / F7 do. A load moves the VBlank
  /// counter back to the state's: later `+N` steps count from the load.
  static constexpr uint16_t kStateSave = 0xFFFA;
  static constexpr uint16_t kStateLoad = 0xFFF9;
  /// `key=<SDL key name>` and `pad=<SDL controller button>`: a real key or
  /// controller button press injected into the host's event queue, so it goes
  /// through the player's bindings like a press by hand (`key=Z`, `pad=a`).
  /// The name is in Step::arg.
  static constexpr uint16_t kSdlKey = 0xFFF8;
  static constexpr uint16_t kSdlPad = 0xFFF7;
  /// `axes=<8 hex digits>` (lx ly rx ry, 0x80 = centred): sets the first pad's
  /// analog sticks from that VBlank on, until the next `axes` step. The text
  /// is in Step::arg. The bug report writes one wherever the sticks changed.
  static constexpr uint16_t kAxes = 0xFFF6;
  /// Parses the `axes` text into lx | ly << 8 | rx << 16 | ry << 24.
  static bool parseAxes(const std::string &hex, uint32_t &packed);

  struct Step {
    enum Kind : uint8_t { Press, Wait, Until } kind = Press;
    bool relative = false;   // Press: `at` counts from the previous step
    uint32_t at = 0;         // Press: VBlank or offset
    uint16_t button = 0;     // Press: BTN_* mask
    uint32_t holdFor = 8;    // Press
    uint32_t addr = 0;       // Wait
    uint8_t value = 0;       // Wait
    bool equal = true;       // Wait: == or !=
    uint32_t maxWait = 0;    // Wait: 0 = no limit
    uint16_t retryButton = 0; // Wait: pressed while waiting (0 = none)
    uint32_t retryEvery = 60; // Wait
    std::string arg;         // kSdlKey / kSdlPad: the SDL name
    std::string text;        // as written, for the log
    // Filled in as the script runs:
    bool resolved = false;
    uint32_t time = 0;       // Press: the VBlank it goes down; Wait: when it ended
    bool timedOut = false;
    bool dropped = false;    // Press: ended early by an `until`
  };

  /// Parses `spec`; malformed steps are skipped and described in `errors`.
  static InputScript parse(const std::string &spec, std::vector<std::string> *errors = nullptr);

  /// `spec` with each `base?` step kept (prefix removed) on the base release,
  /// dropped on any other.
  static std::string forRelease(const std::string &spec, bool base);

  using ReadByte = std::function<uint8_t(uint32_t addr)>;
  struct Event {
    uint16_t button;
    bool down;
    int step = -1; // index into steps() of the press
  };
  /// Runs one VBlank: resolves the steps that can be resolved now and
  /// returns the presses and releases due at `vblank`. `log` (optional) gets
  /// one line per resolved wait.
  std::vector<Event> step(uint32_t vblank, const ReadByte &read,
                          const std::function<void(const std::string &)> &log = {});

  const std::vector<Step> &steps() const { return steps_; }
  /// Moves every Wait/Until address through `map` (another release's RAM);
  /// each step's text stays as written, so logs match the script.
  template <typename F> void remapAddresses(F &&map) {
    for (auto &st : steps_)
      if (st.kind != Step::Press)
        st.addr = map(st.addr);
  }
  bool empty() const { return steps_.empty(); }

private:
  std::vector<Step> steps_;
  std::size_t cursor_ = 0; // first unresolved step
  uint32_t last_ = 0;      // VBlank of the last resolved step
};

} // namespace ps1::input
