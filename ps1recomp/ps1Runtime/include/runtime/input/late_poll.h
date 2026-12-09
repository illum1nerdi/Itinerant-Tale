#pragma once

// ps1Runtime -- late input polling (ROADMAP "Low latency").
//
// The guest reads the pad once per VBlank: the VBlank pump latches the host's
// button state (InputController::latchFrame, Bios::updatePadBuffers). The host
// loop drains SDL events (the only way a key or pad press reaches that state)
// once per loop iteration, which on a display-paced presenter is right after a
// refresh -- up to a whole frame before the latch. With late polling the loop
// sleeps until just before the next predicted latch and drains events then, so
// a press that arrives in that wait still makes this frame's read.
//
// Pure logic, no SDL (test_late_poll.cpp).

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace ps1::input {

/// How long the host loop should wait before draining events so the drain
/// lands `leadNs` before the next guest VBlank (pad latch). `lastVBlankNs` is
/// when the newest guest VBlank ran (0: none known), `periodNs` the guest
/// frame. Returns 0 (drain now) when there is no prediction, the target is
/// already past, or the target is more than `horizonNs` away (the loop would
/// have to sit idle longer than one presenter step; drain normally).
/// `limitNs` (0: none) is the latest time the wait may end (the next refresh
/// minus a margin, so the presenter still makes it): a later target is
/// clamped to it. A slow drain that overruns the lead is not compensated
/// (the press just waits a frame, as it would have).
int64_t latePollWaitNs(int64_t nowNs, int64_t lastVBlankNs, int64_t periodNs, int64_t leadNs,
                       int64_t horizonNs, int64_t limitNs = 0);

/// Whether the host loop may sleep for a late poll at all: only while the
/// guest VBlank is locked to the display (`locked`) and runs at 1x speed
/// (`speed`; load turbo and fast forward move VBlanks off the predicted
/// schedule), and the presenter acquires its image at the refresh
/// (`presenterOk`, Vulkan): elsewhere the frame is rendered after the sleep.
bool latePollAllowed(bool locked, double speed, bool presenterOk);

/// The measurement: for each pad latch, how long a button press waits for it.
/// A press lands at a uniformly random time in the frame before the latch
/// (the period P since the previous latch). It reaches the pad at the next
/// event drain and is read at the next latch after that. With the frame's last
/// drain `a` after the previous latch: a press before it (fraction a/P) is read
/// at this latch, a press after it (fraction (P-a)/P) misses and is read one
/// frame later. Expected delay = [a (P - a/2) + (P - a) (P + (P - a)/2)] / P;
/// worst case = 2P - a (a press just after the last drain).
class PollProbe {
public:
  struct Sample {
    double drainToLatchMs; // the last drain to this latch
    double expectedMs;     // expected press -> pad read delay
    double worstMs;        // worst case
  };
  /// Main thread: an event drain finished at `ns`.
  void noteDrain(int64_t ns) { last_.store(ns, std::memory_order_release); }
  /// Game thread: the pad latched at `ns`.
  void noteLatch(int64_t ns);
  /// Main thread: the samples since the last call.
  std::vector<Sample> take();

private:
  std::atomic<int64_t> last_{0};
  int64_t prevLatch_ = 0; // game thread only
  std::mutex mu_;
  std::vector<Sample> samples_;
};

} // namespace ps1::input
