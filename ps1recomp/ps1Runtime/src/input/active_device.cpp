// ps1Runtime -- which input device the on-screen button prompts follow.
// See runtime/input/active_device.h for the policy.

#include <runtime/input/active_device.h>

#include <SDL2/SDL_gamecontroller.h>

#include <cmath>
#include <cstdlib>

namespace ps1::input {

PadFamily padFamilyFromSdlType(int t) {
  switch (t) {
  case SDL_CONTROLLER_TYPE_XBOX360:
  case SDL_CONTROLLER_TYPE_XBOXONE:
    return PadFamily::Xbox;
  case SDL_CONTROLLER_TYPE_PS3:
  case SDL_CONTROLLER_TYPE_PS4:
  case SDL_CONTROLLER_TYPE_PS5:
    return PadFamily::PlayStation;
  case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
  case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
  case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
  case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
    return PadFamily::Nintendo;
  default:
    return PadFamily::Xbox; // never Generic on its own (user, 2026-12-08)
  }
}

const char *padFamilyName(PadFamily f) {
  switch (f) {
  case PadFamily::Xbox:
    return "Xbox";
  case PadFamily::PlayStation:
    return "PlayStation";
  case PadFamily::Nintendo:
    return "Nintendo";
  default:
    return "generic";
  }
}

ActiveDeviceTracker::ActiveDeviceTracker(ActiveDeviceConfig config, PromptDevice initial)
    : config_(config), last_(initial) {}

PromptDevice ActiveDeviceTracker::device() const {
  switch (config_.mode) {
  case PromptMode::AlwaysGamepad:
    return PromptDevice::Gamepad;
  case PromptMode::AlwaysKeyboard:
    return PromptDevice::Keyboard;
  default:
    return last_;
  }
}

void ActiveDeviceTracker::setMode(PromptMode mode) { config_.mode = mode; }

bool ActiveDeviceTracker::use(PromptDevice dev, PadFamily family, bool soft, uint64_t nowMs) {
  const bool newFamily = dev == PromptDevice::Gamepad && family != family_;
  if (dev == last_ && !newFamily) {
    if (!soft) { // a press on the current device restarts the hold-off
      active_ = true;
      lastActiveMs_ = nowMs;
    }
    return false;
  }
  if (soft && active_ && nowMs - lastActiveMs_ < config_.holdOffMs)
    return false;
  const PromptDevice shownBefore = device();
  const PadFamily familyBefore = family_;
  last_ = dev;
  if (dev == PromptDevice::Gamepad)
    family_ = family;
  active_ = true;
  lastActiveMs_ = nowMs;
  motion_.clear();
  return device() != shownBefore ||
         (device() == PromptDevice::Gamepad && family_ != familyBefore);
}

bool ActiveDeviceTracker::onKeyPress(uint64_t nowMs) {
  return use(PromptDevice::Keyboard, family_, false, nowMs);
}

bool ActiveDeviceTracker::onAllPadsRemoved(uint64_t nowMs) {
  return use(PromptDevice::Keyboard, family_, false, nowMs);
}

bool ActiveDeviceTracker::onMouseButton(uint64_t nowMs) {
  return use(PromptDevice::Keyboard, family_, false, nowMs);
}

bool ActiveDeviceTracker::onMouseMotion(int dx, int dy, uint64_t nowMs) {
  if (last_ == PromptDevice::Keyboard) {
    motion_.clear();
    return false;
  }
  motion_.push_back({nowMs, std::hypot(double(dx), double(dy))});
  while (!motion_.empty() && nowMs - motion_.front().t > config_.mouseWindowMs)
    motion_.pop_front();
  double total = 0;
  for (const auto &m : motion_)
    total += m.dist;
  if (static_cast<int>(motion_.size()) < config_.mouseMinEvents ||
      total < config_.mouseDistancePx)
    return false;
  return use(PromptDevice::Keyboard, family_, true, nowMs);
}

bool ActiveDeviceTracker::onPadButton(PadFamily family, uint64_t nowMs) {
  return use(PromptDevice::Gamepad, family, false, nowMs);
}

bool ActiveDeviceTracker::onPadAxis(PadFamily family, int16_t value, uint64_t nowMs) {
  const double deflection = std::abs(static_cast<int>(value)) / 32767.0;
  if (deflection <= config_.stickDeadzone)
    return false;
  return use(PromptDevice::Gamepad, family, true, nowMs);
}

} // namespace ps1::input
