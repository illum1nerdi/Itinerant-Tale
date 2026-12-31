#pragma once

// ps1Runtime -- Interrupt Controller
// PS1 I_STAT / I_MASK interrupt handling

#include <cstdint>
#include <functional>
#include "runtime/state_io.h"

namespace ps1 {

// IRQ Source Bits
enum IRQSource : uint32_t {
  IRQ_VBLANK = (1 << 0),
  IRQ_GPU = (1 << 1),
  IRQ_CDROM = (1 << 2),
  IRQ_DMA = (1 << 3),
  IRQ_TMR0 = (1 << 4),
  IRQ_TMR1 = (1 << 5),
  IRQ_TMR2 = (1 << 6),
  IRQ_PAD_MC = (1 << 7), // Controller / Memory Card
  IRQ_SIO = (1 << 8),
  IRQ_SPU = (1 << 9),
  IRQ_LIGHTPEN = (1 << 10),
};

class InterruptController {
public:
  InterruptController();
  void reset();

  // Register I/O
  uint32_t readIStat() const { return iStat_; }
  uint32_t readIMask() const { return iMask_; }
  void writeIStat(uint32_t val); // AND-acknowledge (write 0 to clear)
  void writeIMask(uint32_t val); // Set interrupt enable mask

  // Raise an interrupt from a hardware source
  void raiseInterrupt(uint32_t irqBit);

  // Check if any unmasked interrupt is pending
  bool hasPendingInterrupt() const { return (iStat_ & iMask_) != 0; }

  // For COP0: returns whether IP2 should be set in COP0_CAUSE
  bool shouldSignalCPU() const { return hasPendingInterrupt(); }

  /// Save states ("IRQC"): I_STAT and I_MASK, restored raw (no side effects).
  void saveState(state::Writer &w) const {
    w.begin("IRQC");
    w.io(iStat_);
    w.io(iMask_);
    w.end();
  }
  void loadState(state::Reader &r) {
    r.begin("IRQC");
    r.io(iStat_);
    r.io(iMask_);
    r.end();
  }

private:
  uint32_t iStat_ = 0; // 0x1F801070 -- Interrupt Status (R/W: write 0 to ack)
  uint32_t iMask_ = 0; // 0x1F801074 -- Interrupt Mask
};

// Timer (Root Counter)

class Timer {
public:
  Timer();
  void reset();

  // Register I/O (per-timer)
  uint16_t readCounter() const { return counter_; }
  uint16_t readMode(); // clears the reached bits 11-12
  uint16_t readTarget() const { return target_; }
  void writeCounter(uint16_t val);
  void writeMode(uint16_t val);
  void writeTarget(uint16_t val);

  // Tick by N pulses of the timer's clock; systemClock says that a pulse is one
  // CPU cycle (not a dotclock, an hblank or 8 cycles). Returns true if IRQ fired.
  bool tick(uint32_t cycles, bool systemClock = true);

  // Configuration
  void setTimerIndex(uint8_t idx) { timerIndex_ = idx; }
  uint8_t clockSource() const { return (mode_ >> 8) & 3; } // mode bits 8-9
  // Timer 2 only: with sync on, modes 0 and 3 stop the counter for good.
  bool stoppedBySync() const {
    return syncEnable() && (syncMode() == 0 || syncMode() == 3);
  }

  /// Visits the counter state (used by Timers::saveState/loadState).
  template <class Ar> void stateIo(Ar &a) {
    a.io(counter_);
    a.io(target_);
    a.io(mode_);
    a.io(reachedTarget_);
    a.io(reachedOverflow_);
    a.io(irqFired_);
  }
  /// After a load. States saved before 2026-12-31 kept mode bits 10-15 as the
  /// game wrote them; INTF_REQUESTED is only ever set after a toggle-mode IRQ.
  void stateLoaded() {
    mode_ &= 0x3FF | (irqFired_ && irqToggle() ? INTF_REQUESTED : 0);
    written_ = false;
    holdZero_ = false;
  }

private:
  // Mode bit 10 as kept in mode_: 1 = interrupt requested (reads inverted).
  static constexpr uint16_t INTF_REQUESTED = 1 << 10;

  bool requestIrq();   // returns true if the CPU gets an interrupt
  bool checkReached(); // target / FFFFh flags and their IRQ

  uint8_t timerIndex_ = 0; // 0, 1, or 2
  uint16_t counter_ = 0;
  uint16_t target_ = 0;
  uint16_t mode_ = 0;

  bool reachedTarget_ = false;
  bool reachedOverflow_ = false;
  bool irqFired_ = false;
  // Not in save states: at most one clock pulse of difference.
  bool written_ = false;  // counter written, not yet compared
  bool holdZero_ = false; // second cycle at 0 after a target reset

  // Mode register bits
  bool syncEnable() const { return mode_ & (1 << 0); }
  uint8_t syncMode() const { return (mode_ >> 1) & 3; }
  bool resetOnTarget() const { return mode_ & (1 << 3); }
  bool irqOnTarget() const { return mode_ & (1 << 4); }
  bool irqOnOverflow() const { return mode_ & (1 << 5); }
  bool irqRepeat() const { return mode_ & (1 << 6); }
  bool irqToggle() const { return mode_ & (1 << 7); }
};

// Timers Manager

/// CPU cycles in one scanline, for a frame of `frameCycles` CPU cycles. (The
/// 3413/3406 "cycles per scanline" of psx-spx are GPU video clocks, which run
/// about 11/7 as fast as the CPU's.)
constexpr uint32_t cpuCyclesPerLine(uint32_t frameCycles, uint32_t lines) {
  return frameCycles / lines;
}

class Timers {
public:
  Timers();
  void reset();

  // Per-timer register access (0x1F801100 + N*0x10)
  // Both first advance the counters to the current scanline (catchUp).
  void writeRegister(uint32_t addr, uint16_t val);
  uint16_t readRegister(uint32_t addr);

  // Scanline clock: returns the current line of the frame (0-based). With
  // one set, register access ticks the timers line by line up to it, so a
  // counter moves through the frame instead of jumping at VBlank (libetc
  // VSync(1) returns timer 1's hblank count since the last VBlank, and
  // games wait on it). Without one (lockstep), timers advance only in
  // endFrame.
  void setLineClock(std::function<uint32_t()> clock, uint32_t cyclesPerLine) {
    lineClock_ = std::move(clock);
    cyclesPerLine_ = cyclesPerLine;
  }
  // Tick the rest of the frame (up to `lines`) and return the IRQ bits that
  // fired since the previous endFrame.
  uint32_t endFrame(uint32_t lines, uint32_t cyclesPerLine);

  // Tick all timers (called from main loop)
  // Returns OR of IRQ bits (IRQ_TMR0, IRQ_TMR1, IRQ_TMR2) that fired
  uint32_t tick(uint32_t sysCycles, bool isHblank = false,
                bool isDotclock = false);

  /// Save states ("TMRS"): the three counters (mid-count), the lines already
  /// ticked this frame and the IRQ bits waiting for endFrame. The line clock
  /// is wiring, not state.
  void saveState(state::Writer &w) const {
    w.begin("TMRS");
    const_cast<Timers *>(this)->stateIo(w);
    w.end();
  }
  void loadState(state::Reader &r) {
    r.begin("TMRS");
    stateIo(r);
    prescaler_ = 0;
    for (Timer &t : timers_)
      t.stateLoaded();
    r.end();
  }

private:
  template <class Ar> void stateIo(Ar &a) {
    for (Timer &t : timers_)
      t.stateIo(a);
    a.io(linesDone_);
    a.io(pendingIrq_);
  }

  void catchUp();
  void tickLineTo(uint32_t line, uint32_t cyclesPerLine);

  Timer timers_[3];
  std::function<uint32_t()> lineClock_;
  uint32_t cyclesPerLine_ = 0;
  uint32_t linesDone_ = 0;  // lines of the current frame already ticked
  uint32_t prescaler_ = 0;  // timer 2's divide-by-8 remainder (not saved)
  uint32_t pendingIrq_ = 0; // IRQ bits from catch-up ticks, raised at endFrame
};

} // namespace ps1
