#pragma once

// ps1Runtime -- fast forward is off while a host menu is open.
//
// The Settings menu (and the Controls screen, the filter preview, First Boot
// and the debug menu, which it opens or sits beside) pauses the game and runs
// its own loop. Fast forward belongs to the game, so for as long as any of
// those is open it is dropped, its input is ignored, and a hold that is still
// down (a scripted `ff`, a key held as the menu opened) counts again only
// once the last menu has closed and the input is still held.

#include <atomic>

namespace ps1::input {

class FastForwardGate {
public:
  /// A host menu opened. True for the first (outermost) one.
  bool menuOpened() { return depth_.fetch_add(1, std::memory_order_relaxed) == 0; }
  void menuClosed() { depth_.fetch_sub(1, std::memory_order_relaxed); }
  bool menuOpen() const { return depth_.load(std::memory_order_relaxed) > 0; }
  /// Whether fast forward runs, given whether an input holds it.
  bool active(bool held) const { return held && !menuOpen(); }

private:
  std::atomic<int> depth_{0};
};

} // namespace ps1::input
