#pragma once
// "Press again to load": a player's save-state load (F7, the pad chord) only
// takes effect when asked twice for the same slot within kWindowMs, so a
// stray press can't throw away progress. Injected millisecond clock.

#include <cstdint>

namespace ps1::input {

class LoadConfirm {
public:
  static constexpr uint32_t kWindowMs = 2000;

  /// True when this request is the confirming one; otherwise it arms (the
  /// caller shows the prompt).
  bool press(int slot, uint32_t nowMs) {
    if (armedSlot_ == slot && nowMs - armedAt_ <= kWindowMs) {
      armedSlot_ = -1;
      return true;
    }
    armedSlot_ = slot;
    armedAt_ = nowMs;
    return false;
  }

private:
  int armedSlot_ = -1;
  uint32_t armedAt_ = 0;
};

} // namespace ps1::input
