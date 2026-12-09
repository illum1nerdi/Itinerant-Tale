#include "runtime/cpu_exec.h"
#include <algorithm>
#include "runtime/bios/event_system.h"
#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/spu/spu.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/debug/log_level.h"
#include <chrono>
#include <cstdlib>
#include <fmt/core.h>

// Set PS1_BIOS_DEBUG=1 to enable verbose event system logging.
static const bool s_evtVerbose = (std::getenv("PS1_BIOS_DEBUG") != nullptr);
#define EVT_LOG(...) do { if (s_evtVerbose) fmt::print(__VA_ARGS__); } while(0)

// Forward declare recomp_dispatch (defined in recompiled_out_stub.cpp, global
// namespace)
extern void recomp_dispatch(uint8_t *rdram, recomp_context *ctx,
                            uint32_t target_pc);

namespace ps1::bios {


EventSystem::EventSystem(recomp_context &ctx) : ctx_(ctx) {
  // Usually games assume event IDs start from a specific range or we can just
  // use vector index
  events_.reserve(MAX_EVENTS);
}

uint32_t EventSystem::openEvent(uint32_t classId, uint32_t specId,
                                uint32_t mode, uint32_t handler) {
  std::lock_guard<std::mutex> lk(eventsMtx_);
  // A closed event's slot (classId 0xFFFFFFFF, see closeEvent) is free again,
  // as in the BIOS's event table. Without reuse every OpenEvent used up a
  // slot for good: Vagrant Story opens 8 card events per memory-card screen,
  // so the 4th card session of a run (e.g. load, chest, chest, SAVE) found
  // the table full and the SAVE screen said "MEMORY CARD is not inserted
  // correctly".
  uint32_t eventId = static_cast<uint32_t>(events_.size());
  for (uint32_t i = 0; i < events_.size(); ++i)
    if (events_[i].classId == 0xFFFFFFFF) {
      eventId = i;
      break;
    }
  if (eventId >= MAX_EVENTS) {
    EVT_LOG("[BIOS] OpenEvent failed: Max events reached\n");
    return INVALID_EVENT_ID;
  }

  Event ev;
  ev.classId = classId;
  ev.specId = specId;
  ev.mode = mode;
  ev.handler = handler;
  // Events start disabled per PS1 hardware spec.
  // Triggers that arrive before EnableEvent are stored as pendingTrigger and
  // applied when EnableEvent is called, so late CDROM interrupts aren't lost.
  ev.enabled = false;
  ev.triggered = false;
  ev.pendingTrigger = false;
  ev.heldTicks = 0;

  if (eventId < events_.size())
    events_[eventId] = ev;
  else
    events_.push_back(ev);
  triggeredBits_.fetch_and(~(1u << eventId), std::memory_order_release);

  EVT_LOG("[BIOS] OpenEvent(class: 0x{:X}, spec: 0x{:X}, mode: 0x{:X}, "
             "handler: 0x{:08X}) -> ID {}\n",
             classId, specId, mode, handler, eventId);

  return eventId;
}

uint32_t EventSystem::closeEvent(uint32_t eventId) {
  std::lock_guard<std::mutex> lk(eventsMtx_);
  if (eventId >= events_.size())
    return 0;

  events_[eventId].enabled = false;
  events_[eventId].pendingTrigger = false;
  events_[eventId].heldTicks = 0;
  fmt::print(stderr, "[EVT-CLOSE] id={} classe=0x{:08X}\n", eventId,
             events_[eventId].classId);
  events_[eventId].classId = 0xFFFFFFFF; // Mark inactive
  triggeredBits_.fetch_and(~(1u << eventId), std::memory_order_release);

  EVT_LOG("[BIOS] CloseEvent({})\n", eventId);
  return 1;
}

uint32_t EventSystem::waitEvent(uint32_t eventId) {
  if (eventId >= events_.size())
    return 0;

  // Check if the event has been triggered via the atomic bitmask
  uint32_t bit = 1u << eventId;
  uint32_t bits = triggeredBits_.load(std::memory_order_acquire);
  if (bits & bit) {
    // Clear this bit atomically (acknowledge) -- same pattern as testEvent
    triggeredBits_.fetch_and(~bit, std::memory_order_release);
    return 1;
  }

  // Not triggered yet -- on a real PS1, this would spin-wait.
  // In our HLE, the caller (recompiled code) is in a polling loop
  // that will call drainPendingCallbacks() before re-checking.
  return 0;
}

uint32_t EventSystem::testEvent(uint32_t eventId) {
  if (eventId >= events_.size())
    return 0;

  // Use atomic bitmask for thread-safe check (main thread writes, game thread
  // reads)
  uint32_t bit = 1u << eventId;
  uint32_t bits = triggeredBits_.load(std::memory_order_acquire);
  const bool hit = (bits & bit) != 0;

  // `PS1_EVENT_TRACE=<id>`: count how often this descriptor is polled versus
  // how often the poll actually consumes a trigger.  testEvent clears the bit
  // it reports, so a descriptor polled far more often than it is delivered can
  // have its single trigger consumed by a caller that does not act on it --
  // the signal disappears without either side looking wrong in isolation.
  static const long traceId = []() {
    const char *e = std::getenv("PS1_EVENT_TRACE");
    return (e && *e) ? std::strtol(e, nullptr, 0) : -1;
  }();
  if (traceId >= 0 && eventId == static_cast<uint32_t>(traceId)) {
    static unsigned long polls = 0, hits = 0;
    ++polls;
    if (hit)
      ++hits;
    if (hit || (polls % 500000) == 0)
      fmt::print(stderr,
                 "[EVT{}] consultas={} acertos={} bits=0x{:08X}\n",
                 eventId, polls, hits, bits);
  }

  if (hit) {
    // Clear this bit atomically (acknowledge)
    triggeredBits_.fetch_and(~bit, std::memory_order_release);
    return 1;
  }

  return 0; // Not triggered yet
}

uint32_t EventSystem::enableEvent(uint32_t eventId) {
  std::lock_guard<std::mutex> lk(eventsMtx_);
  if (eventId >= events_.size())
    return 0;
  auto &ev = events_[eventId];
  ev.enabled = true;
  // Apply any trigger that arrived before EnableEvent was called.
  if (ev.pendingTrigger) {
    ev.pendingTrigger = false;
    triggeredBits_.fetch_or(1u << eventId, std::memory_order_release);
    EVT_LOG("[BIOS] EnableEvent({}): applied pending trigger\n", eventId);
  }
  // Root-counter ticks held while the event was disabled run at the next
  // drain (same lock order as triggerEvent: events, then callbacks).
  if (ev.heldTicks) {
    std::lock_guard<std::mutex> lk2(cbMtx_);
    for (uint8_t k = 0; k < ev.heldTicks; ++k)
      pendingCallbacks_.push_back({ev.handler, 0, 0, false, false, static_cast<int>(eventId),
                                   ev.heldDueNs[k]});
    ev.heldTicks = 0;
    pendingCount_.store(pendingCallbacks_.size(), std::memory_order_release);
  }
  EVT_LOG("[BIOS] EnableEvent({})\n", eventId);
  return 1;
}

uint32_t EventSystem::disableEvent(uint32_t eventId) {
  std::lock_guard<std::mutex> lk(eventsMtx_);
  if (eventId >= events_.size())
    return 0;
  events_[eventId].enabled = false;
  PS1_LOG(ps1::log::Debug, "evt-disable", "[EVT-DISABLE] id={} classe=0x{:08X}", eventId,
          events_[eventId].classId);
  EVT_LOG("[BIOS] DisableEvent({})\n", eventId);
  return 1;
}

// Root-counter ticks one event may have waiting: two frames of a 240 Hz
// counter (see triggerEvent).
constexpr std::ptrdiff_t kMaxQueuedRcntTicks = 8;

void EventSystem::triggerEvent(uint32_t classId, uint32_t specId, int64_t dueNs) {
  std::lock_guard<std::mutex> lk(eventsMtx_);
  bool found = false;
  // `PS1_EVENT_TRACE=<id>` also reports every delivery aimed at that
  // descriptor's class/spec: whether the table matched, and with what.  A
  // delivery that matches nothing looks identical from the caller's side to
  // one that works, which is how a live event can go silent unnoticed.
  static const long traceId = []() {
    const char *e = std::getenv("PS1_EVENT_TRACE");
    return (e && *e) ? std::strtol(e, nullptr, 0) : -1;
  }();
  const bool trace =
      traceId >= 0 && static_cast<std::size_t>(traceId) < events_.size() &&
      events_[traceId].classId == classId && events_[traceId].specId == specId;
  if (trace) {
    static unsigned long n = 0;
    if ((++n % 200) == 1)
      fmt::print(stderr,
                 "[EVT-ENTREGA] #{} classe=0x{:08X} spec=0x{:X} alvo_id={} "
                 "habilitado={} tabela={} bits=0x{:08X}\n",
                 n, classId, specId, traceId, events_[traceId].enabled,
                 events_.size(), triggeredBits_.load());
  }
  for (size_t i = 0; i < events_.size(); i++) {
    auto &ev = events_[i];
    if (ev.classId == classId && ev.specId == specId) {
      found = true;
      if (!ev.enabled) {
        // Buffer the trigger; will be applied when EnableEvent is called.
        ev.pendingTrigger = true;
        if (s_evtVerbose || std::getenv("PS1_EVENT_TRACE")) {
          static unsigned long swallowed = 0;
          if ((++swallowed % 200) == 1)
            fmt::print(stderr,
                       "[EVT-ENGOLIDO] #{} id={} classe=0x{:08X} spec=0x{:X} "
                       "(desabilitado)\n",
                       swallowed, i, classId, specId);
        }
        continue;
      }
      // Set bit in atomic bitmask (thread-safe for main->game thread visibility)
      uint32_t oldBits =
          triggeredBits_.fetch_or(1u << i, std::memory_order_release);
      if (ev.mode == 0x1000 && ev.handler != 0) {
        // Queue for game-thread dispatch instead of calling recomp_dispatch
        // directly (which would be thread-unsafe when called from main thread).
        std::lock_guard<std::mutex> lk2(cbMtx_);
        const bool rootCounter = (classId & 0xFFFFFFFCu) == 0xF2000000u;
        // Root-counter ticks queue up, as many as two frames of a 240 Hz
        // counter, and all of them run at the next drain. The game-thread
        // pump (every 1024 yield points, plus the frame-end call) fires every
        // tick that has come due in one loop, about two at a time; keeping
        // one (the hardware IRQ latch) coalesced them and lost 55% of
        // Vagrant Story's sound-driver ticks: the driver ran at ~108 Hz
        // instead of 240 Hz, and music and effects played at 45% tempo.
        // Ticks still arrive in bursts, so pump cadence sets the remaining
        // jitter. Past the cap, a stretch with no dispatch (decompression, a
        // load) drops ticks: a known tempo dip there.
        if (rootCounter &&
            std::count_if(pendingCallbacks_.begin(), pendingCallbacks_.end(),
                          [i](const PendingCallback &p) { return p.rcntEvent == (int)i; }) >=
                kMaxQueuedRcntTicks)
          continue;
        pendingCallbacks_.push_back(
            {ev.handler, 0, 0, false, false, rootCounter ? static_cast<int>(i) : -1,
             rootCounter ? dueNs : 0});
        // Keep the lock-free mirror in step: `Bios::drainPendingCallbacks`
        // skips the whole slow path when `hasPendingCallbacks()` reads false,
        // so a queue push that forgets this counter is a callback that never
        // runs.
        pendingCount_.store(pendingCallbacks_.size(), std::memory_order_release);
      }
    }
  }
  // Debug: log card event triggers
  if (classId == 0xF4000001) {
    static int cardTriggerCount = 0;
    cardTriggerCount++;
    if (cardTriggerCount <= 30) {
      EVT_LOG("[EVTDBG] triggerEvent(0x{:08X}, 0x{:04X}) found={} "
                 "evCount={} bits=0x{:08X}\n",
                 classId, specId, found, events_.size(), triggeredBits_.load());
    }
  }
  // Debug: log VSync callback queueing.  Sample 1-of-30 after first
  // burst so we see post-OpenEvent state (ID 9 registered late in boot).
  if (classId == 0xF2000002 && specId == 0x0002) {
    static int vsyncTriggerCount = 0;
    int n = ++vsyncTriggerCount;
    bool log = (n <= 10) || (n % 30 == 0);
    if (log) {
      std::lock_guard<std::mutex> lk2(cbMtx_);
      EVT_LOG("[VSYNC-DBG] #{} triggerEvent(0x{:08X}, 0x{:04X}) found={} "
                 "pendingCBs={} evCount={}\n",
                 n, classId, specId, found, pendingCallbacks_.size(),
                 events_.size());
    }
  }
}

void EventSystem::tick() {
  // Evaluate if any triggered events need handling
}

void EventSystem::recordDispatch(uint32_t pc, uint64_t nanos) {
  for (std::size_t i = 0; i < kMaxCallbackStats; ++i) {
    uint32_t slot = cbStats_[i].pc.load(std::memory_order_relaxed);
    if (slot == 0) {
      cbStats_[i].pc.store(pc, std::memory_order_relaxed);
      slot = pc;
    }
    if (slot != pc)
      continue;
    cbStats_[i].calls.store(
        cbStats_[i].calls.load(std::memory_order_relaxed) + 1,
        std::memory_order_relaxed);
    cbStats_[i].nanos.store(
        cbStats_[i].nanos.load(std::memory_order_relaxed) + nanos,
        std::memory_order_relaxed);
    return;
  }
}

void EventSystem::drainPendingCallbacks() {
  // Move callbacks to a local copy under the lock, then release the lock
  // before dispatching (dispatched callbacks may re-enter triggerEvent).
  std::vector<PendingCallback> local;
  {
    std::lock_guard<std::mutex> lk(cbMtx_);
    if (pendingCallbacks_.empty())
      return;
    local = std::move(pendingCallbacks_);
    pendingCallbacks_.clear();
    pendingCount_.store(0, std::memory_order_release);
  }

  for (const auto &cb : local) {
    if (cb.handlerPc == 0)
      continue; // Guard: skip null callbacks
    if (cb.rcntEvent >= 0) {
      std::lock_guard<std::mutex> lk(eventsMtx_);
      if (static_cast<size_t>(cb.rcntEvent) >= events_.size())
        continue;
      Event &ev = events_[cb.rcntEvent];
      if (ev.classId == 0xFFFFFFFFu || ev.handler != cb.handlerPc)
        continue; // closed (maybe reopened) since it was latched: the tick is gone
      if (!ev.enabled) {
        // Disabled since it was latched (the driver's critical section, e.g.
        // a sound command): hold the tick for EnableEvent rather than lose
        // it or run the handler inside the window. Held on the event, not
        // re-queued, so yield points keep their fast path meanwhile.
        if (ev.heldTicks < kMaxQueuedRcntTicks)
          ev.heldDueNs[ev.heldTicks++] = cb.dueNs; // keeps its time (spu::setWriteTime)
        continue;
      }
    }

    // Save and restore registers around EACH callback individually.
    auto saved = static_cast<ps1::CPUContext>(ctx_);

    if (cb.hasArg) {
      ctx_.r4 = cb.a0;
    }
    if (cb.hasA1) {
      ctx_.r5 = cb.a1;
    }
    ps1::psyq::enterInterruptStack(ctx_.r29);
    static int dispCbCount = 0;
    if (dispCbCount++ < 5)
      fmt::print(stderr, "[EVT] drainPendingCallbacks: dispatching 0x{:08X} a0=0x{:X}\n",
                 cb.handlerPc, cb.hasArg ? cb.a0 : 0);
    const auto t0 = std::chrono::steady_clock::now();
    {
      // The handler's SPU writes carry the tick's due time; cleared however
      // the call ends.
      struct WriteTime {
        bool set;
        explicit WriteTime(int64_t ns) : set(ns != 0) {
          if (set)
            ps1::spu::setWriteTime(ns);
        }
        ~WriteTime() {
          if (set)
            ps1::spu::setWriteTime(0);
        }
      } writeTime(cb.dueNs);
      ps1_guest_call(ctx_.mem->ramPtr(), &ctx_, cb.handlerPc);
    }
    recordDispatch(cb.handlerPc,
                   static_cast<uint64_t>(
                       std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now() - t0)
                           .count()));

    // Restore all registers that the game was using
    static_cast<ps1::CPUContext &>(ctx_) = saved;
  }
}

void EventSystem::saveState(state::Writer &w) const {
  w.begin("EVNT");
  {
    // Host-clock times (dueNs) don't survive a process and load as 0: saved
    // as 0 too, so the same state always gives the same bytes.
    std::lock_guard<std::mutex> lk(eventsMtx_);
    auto events = events_;
    for (Event &e : events)
      for (int64_t &d : e.heldDueNs)
        d = 0;
    w.io(events);
    w.io(triggeredBits_);
    auto &self = const_cast<EventSystem &>(*this);
    std::lock_guard<std::mutex> lk2(self.cbMtx_);
    auto pending = pendingCallbacks_;
    for (PendingCallback &p : pending)
      p.dueNs = 0;
    w.io(pending);
  }
  w.end();
}

void EventSystem::loadState(state::Reader &r) {
  r.begin("EVNT");
  std::vector<Event> events;
  uint32_t bits = 0;
  std::vector<PendingCallback> pending;
  r.io(events);
  r.io(bits);
  r.io(pending);
  if (r.ok() && events.size() > MAX_EVENTS)
    r.fail("EVNT: too many events");
  if (r.ok()) {
    for (Event &e : events) {
      e.enabled = e.enabled != 0;
      e.triggered = e.triggered != 0;
      e.pendingTrigger = e.pendingTrigger != 0;
      if (e.heldTicks > 8)
        e.heldTicks = 8;
      for (int64_t &d : e.heldDueNs)
        d = 0;
    }
    for (PendingCallback &p : pending) {
      p.hasArg = p.hasArg != 0;
      p.hasA1 = p.hasA1 != 0;
      p.dueNs = 0;
    }
    std::lock_guard<std::mutex> lk(eventsMtx_);
    std::lock_guard<std::mutex> lk2(cbMtx_);
    events_ = std::move(events);
    triggeredBits_.store(bits, std::memory_order_release);
    pendingCallbacks_ = std::move(pending);
    pendingCount_.store(pendingCallbacks_.size(), std::memory_order_release);
  }
  r.end();
}

} // namespace ps1::bios
