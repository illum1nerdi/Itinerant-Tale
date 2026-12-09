#pragma once

// ps1Runtime -- which input device the on-screen button prompts follow.
//
// Prompts must never flicker because of an accidental nudge, so the policy is
// sticky:
//   - a key, mouse click or gamepad button press switches immediately;
//   - mouse movement switches only when deliberate: at least `mouseDistancePx`
//     of accumulated motion over at least `mouseMinEvents` motion events
//     inside a `mouseWindowMs` window;
//   - stick and trigger motion inside the deadzone (drift) is ignored; past it
//     the stick counts as deliberate;
//   - for `holdOffMs` after a switch or a press on the current device, the
//     deliberate-motion signals (mouse drag, stick) can't switch away; only
//     a press can.
// Pure logic with caller-supplied timestamps, so it is unit-tested without
// SDL (test_active_device.cpp).

#include <cstdint>
#include <deque>

namespace ps1::input {

/// Gamepad families whose button glyphs differ.
enum class PadFamily : uint8_t { Generic, Xbox, PlayStation, Nintendo };

/// The family for an `SDL_GameControllerType` value.
PadFamily padFamilyFromSdlType(int sdlControllerType);

const char *padFamilyName(PadFamily family);

/// What the prompts show: keyboard/mouse glyphs or gamepad glyphs.
enum class PromptDevice : uint8_t { Keyboard, Gamepad };

/// The "Prompts follow" setting.
enum class PromptMode : uint8_t { FollowLast, AlwaysGamepad, AlwaysKeyboard };

struct ActiveDeviceConfig {
  double mouseDistancePx = 150.0;
  uint32_t mouseWindowMs = 500;
  int mouseMinEvents = 3;
  /// Fraction of full deflection (0..1) ignored as drift on sticks/triggers.
  double stickDeadzone = 0.25;
  uint32_t holdOffMs = 1000;
  PromptMode mode = PromptMode::FollowLast;
};

class ActiveDeviceTracker {
public:
  explicit ActiveDeviceTracker(ActiveDeviceConfig config = {},
                               PromptDevice initial = PromptDevice::Keyboard);

  // Each returns true when what the prompts show changed (device or family).
  bool onKeyPress(uint64_t nowMs);
  bool onMouseButton(uint64_t nowMs);
  bool onMouseMotion(int dx, int dy, uint64_t nowMs);
  bool onPadButton(PadFamily family, uint64_t nowMs);
  /// `value` is an SDL axis value: -32768..32767 for sticks, 0..32767 for
  /// triggers.
  bool onPadAxis(PadFamily family, int16_t value, uint64_t nowMs);
  /// The last gamepad was unplugged: prompts go back to the keyboard.
  bool onAllPadsRemoved(uint64_t nowMs);

  /// The device the prompts show, after the mode setting.
  PromptDevice device() const;
  /// The family of the gamepad used last (Generic before any).
  PadFamily padFamily() const { return family_; }
  /// The device used last, regardless of the mode setting.
  PromptDevice lastUsed() const { return last_; }

  void setMode(PromptMode mode);
  const ActiveDeviceConfig &config() const { return config_; }

private:
  /// Switch to `dev` (and `family` for a pad); `soft` signals respect the
  /// hold-off, presses restart it. Returns whether the shown prompts changed.
  bool use(PromptDevice dev, PadFamily family, bool soft, uint64_t nowMs);

  struct Motion {
    uint64_t t;
    double dist;
  };

  ActiveDeviceConfig config_;
  PromptDevice last_;
  PadFamily family_ = PadFamily::Xbox; // Generic only by the icons override
  bool active_ = false;       // a press or switch has happened
  uint64_t lastActiveMs_ = 0; // last press on, or switch to, the current device
  std::deque<Motion> motion_;
};

} // namespace ps1::input
