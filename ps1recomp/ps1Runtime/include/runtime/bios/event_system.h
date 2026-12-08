#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>
#include "runtime/state_io.h"

struct recomp_context;

namespace ps1::bios {

struct Event {
  uint32_t classId;
  uint32_t specId;
  uint32_t mode;
  uint32_t handler;
  bool enabled;
  bool triggered;
  bool pendingTrigger; // trigger fired while disabled; applied on EnableEvent
  // Root-counter ticks latched while enabled that reached a drain after a
  // DisableEvent: held here (never dispatched inside the disabled window, the
  // driver's critical section) and queued again by EnableEvent. CloseEvent
  // discards them.
  uint8_t heldTicks = 0;
  // When each held tick was due (PendingCallback::dueNs), oldest first.
  int64_t heldDueNs[8] = {};
};

struct PendingCallback {
  uint32_t handlerPc;
  uint32_t a0;     // value for ctx->r4 before call
  uint32_t a1;     // value for ctx->r5 before call
  bool hasArg;
  bool hasA1;
  // Root-counter events only (class 0xF2000000-0xF2000003): the event's
  // index, so the queue holds a bounded number of ticks per counter (see
  // EventSystem::triggerEvent). A tick whose event was disabled since it was
  // latched waits for EnableEvent (Event::heldTicks); one whose event was
  // closed is dropped. -1 for everything else.
  int rcntEvent = -1;
  // Root-counter ticks: the steady-clock time (ns) the tick was due, 0 if
  // unknown. The handler's SPU writes are stamped with it (spu::setWriteTime).
  int64_t dueNs = 0;
};

class EventSystem {
public:
  EventSystem(recomp_context &ctx);
  ~EventSystem() = default;

  // BIOS Event Functions
  uint32_t openEvent(uint32_t classId, uint32_t specId, uint32_t mode,
                     uint32_t handler);
  uint32_t closeEvent(uint32_t eventId);
  uint32_t waitEvent(uint32_t eventId);
  uint32_t testEvent(uint32_t eventId);
  uint32_t enableEvent(uint32_t eventId);
  uint32_t disableEvent(uint32_t eventId);

  // Internal Emulator Functions (e.g. called by simulated hardware)
  void triggerEvent(uint32_t classId, uint32_t specId, int64_t dueNs = 0);
  void tick(); // Evaluate events

  // Process callbacks queued by triggerEvent / queueCallback.
  // MUST be called from the game thread (uses ctx_ safely).
  void drainPendingCallbacks();

  // Lock-free "is there anything to dispatch?" probe.
  //
  // `drainPendingCallbacks` is called from every backward branch of every
  // recompiled function, and taking `cbMtx_` there costs more than the loop
  // body it guards.  Callers use this to skip the lock when the queue is
  // empty, which is the overwhelmingly common case.
  bool hasPendingCallbacks() const {
    return pendingCount_.load(std::memory_order_relaxed) != 0;
  }

  // Queue a callback with no specific register setup.
  // Thread-safe: may be called from the main loop thread.
  void queueCallback(uint32_t handlerPc) {
    std::lock_guard<std::mutex> lk(cbMtx_);
    pendingCallbacks_.push_back({handlerPc, 0, 0, false, false});
    pendingCount_.store(pendingCallbacks_.size(), std::memory_order_release);
  }

  // Queue a callback with a0 ($r4) set to a specific value.
  // Thread-safe: may be called from the main loop thread.
  void queueCallbackWithArg(uint32_t handlerPc, uint32_t a0Val) {
    std::lock_guard<std::mutex> lk(cbMtx_);
    pendingCallbacks_.push_back({handlerPc, a0Val, 0, true, false});
    pendingCount_.store(pendingCallbacks_.size(), std::memory_order_release);
  }

  // Queue a callback with both a0 ($r4) and a1 ($r5) set.
  // Thread-safe: may be called from the main loop thread.
  void queueCallbackWithArgs(uint32_t handlerPc, uint32_t a0Val, uint32_t a1Val) {
    std::lock_guard<std::mutex> lk(cbMtx_);
    pendingCallbacks_.push_back({handlerPc, a0Val, a1Val, true, true});
    pendingCount_.store(pendingCallbacks_.size(), std::memory_order_release);
  }

  // Per-handler dispatch accounting (diagnostic).  Written on the game
  // thread, read from the reporting thread; relaxed atomics keep the read
  // race-free without costing the writer a lock.
  struct CallbackStat {
    std::atomic<uint32_t> pc{0};
    std::atomic<uint64_t> calls{0};
    std::atomic<uint64_t> nanos{0};
  };
  static constexpr std::size_t kMaxCallbackStats = 12;
  const CallbackStat *callbackStats() const { return cbStats_; }

  /// Save states ("EVNT"): the event table, the triggered bits and the
  /// pending-callback queue. Loading restores raw values and dispatches
  /// nothing; the queued callbacks run at the next drain, as they would have.
  /// Absolute due times (steady clock) do not survive a process, so they load
  /// as 0 ("unknown").
  void saveState(state::Writer &w) const;
  void loadState(state::Reader &r);

private:
  recomp_context &ctx_;
  std::vector<Event> events_;

  // Mutex protecting events_ vector. ALL reads and writes to events_
  // (openEvent, testEvent, enableEvent, triggerEvent, etc.) must hold this.
  // Main thread writes triggered state, game thread reads it.
  mutable std::mutex eventsMtx_;

  // Atomic bitmask for thread-safe event triggering.
  // Main thread sets bits via triggerEvent(), game thread reads/clears via testEvent().
  // Each bit corresponds to an event ID (0-31).
  std::atomic<uint32_t> triggeredBits_{0};

  std::mutex cbMtx_;  // protects pendingCallbacks_
  std::vector<PendingCallback> pendingCallbacks_;

  // Mirror of `pendingCallbacks_.size()`, readable without the mutex.
  // Only ever written while `cbMtx_` is held, so it cannot disagree with
  // the vector; a stale read costs at most one extra drain.
  std::atomic<std::size_t> pendingCount_{0};

  CallbackStat cbStats_[kMaxCallbackStats];
  void recordDispatch(uint32_t pc, uint64_t nanos);

  static constexpr uint32_t MAX_EVENTS = 32;
  static constexpr uint32_t INVALID_EVENT_ID = 0xFFFFFFFF;
};

} // namespace ps1::bios
