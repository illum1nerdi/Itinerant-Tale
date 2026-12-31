#include "runtime/timers/timers.h"
#include <algorithm>
#include <fmt/format.h>

namespace ps1 {

// Interrupt Controller

InterruptController::InterruptController() { reset(); }

void InterruptController::reset() {
  iStat_ = 0;
  iMask_ = 0;
}

void InterruptController::writeIStat(uint32_t val) {
  // I_STAT is acknowledged by writing 0 to bits you want to clear
  // PS1 behavior: iStat = iStat AND val (write 0 to clear, write 1 to keep)
  iStat_ &= val;
}

void InterruptController::writeIMask(uint32_t val) {
  iMask_ = val & 0x7FF; // Only 11 IRQ sources
}

void InterruptController::raiseInterrupt(uint32_t irqBit) { iStat_ |= irqBit; }

// Timer

Timer::Timer() { reset(); }

void Timer::reset() {
  counter_ = 0;
  target_ = 0;
  mode_ = 0;
  reachedTarget_ = false;
  reachedOverflow_ = false;
  irqFired_ = false;
  written_ = false;
  holdZero_ = false;
}

uint16_t Timer::readMode() {
  // Bit 10 (INTF) reads 1 while no interrupt is requested; mode_ keeps it
  // inverted.
  uint16_t val = mode_ ^ INTF_REQUESTED;
  // Bits 11-12 reflect reached status; reading the mode clears them (psx-spx)
  if (reachedTarget_)
    val |= (1 << 11);
  if (reachedOverflow_)
    val |= (1 << 12);
  reachedTarget_ = false;
  reachedOverflow_ = false;
  return val;
}

void Timer::writeCounter(uint16_t val) {
  counter_ = val;
  written_ = true;
  holdZero_ = false;
}

void Timer::writeMode(uint16_t val) {
  mode_ = val & 0x3FF; // 10 = INTF, set again by the write; 11-15 read-only
  counter_ = 0;        // Writing mode resets counter
  reachedTarget_ = false;
  reachedOverflow_ = false;
  irqFired_ = false;
  written_ = false;
  holdZero_ = false;
}

void Timer::writeTarget(uint16_t val) { target_ = val; }

bool Timer::requestIrq() {
  if (irqFired_ && !irqRepeat())
    return false;
  irqFired_ = true;
  if (!irqToggle())
    return true; // a pulse: INTF is low for a few clocks only
  // Toggle mode inverts INTF; the interrupt comes when it falls, so in repeat
  // mode every second time (ps1-tests timer-dump, psx-spx).
  mode_ ^= INTF_REQUESTED;
  return (mode_ & INTF_REQUESTED) != 0;
}

bool Timer::checkReached() {
  const bool atTarget = target_ != 0 && counter_ == target_;
  const bool atMax = counter_ == 0xFFFF;
  reachedTarget_ |= atTarget;
  reachedOverflow_ |= atMax;
  if ((atTarget && irqOnTarget()) || (atMax && irqOnOverflow()))
    return requestIrq();
  return false;
}

bool Timer::tick(uint32_t cycles, bool systemClock) {
  bool fired = false;
  if (cycles == 0)
    return false;

  // A value written by the CPU is checked too, before it counts on.
  if (written_) {
    written_ = false;
    fired |= checkReached();
  }

  // Advance straight to the next cycle where something can happen -- the
  // counter landing on the target or on FFFFh, or going back to 0 -- instead
  // of one cycle at a time (~1.7M cycles per frame across the three timers).
  while (cycles > 0) {
    // On the system clock the target value lasts one cycle, then 0 lasts two
    // (period target + 2: ps1-tests timers, psx-spx "Reset and Wrap"). With a
    // slower clock the reset doesn't wait for its next pulse (below).
    if (holdZero_) {
      holdZero_ = false;
      --cycles;
      continue;
    }
    if (counter_ == 0xFFFF ||
        (resetOnTarget() && target_ != 0 && counter_ == target_)) {
      holdZero_ = systemClock && resetOnTarget() && counter_ == target_;
      counter_ = 0;
      --cycles;
      continue;
    }

    uint32_t step = std::min<uint32_t>(cycles, 0xFFFFu - counter_);
    if (target_ > counter_)
      step = std::min<uint32_t>(step, target_ - counter_);
    cycles -= step;
    counter_ = static_cast<uint16_t>(counter_ + step);
    fired |= checkReached();

    if (!systemClock && resetOnTarget() && target_ != 0 && counter_ == target_)
      counter_ = 0;
  }

  return fired;
}

// Timers Manager

Timers::Timers() { reset(); }

void Timers::reset() {
  for (int i = 0; i < 3; i++) {
    timers_[i].reset();
    timers_[i].setTimerIndex(i);
  }
  prescaler_ = 0;
}

void Timers::tickLineTo(uint32_t line, uint32_t cyclesPerLine) {
  while (linesDone_ < line) {
    pendingIrq_ |= tick(cyclesPerLine, true, false);
    ++linesDone_;
  }
}

void Timers::catchUp() {
  if (lineClock_)
    tickLineTo(lineClock_(), cyclesPerLine_);
}

uint32_t Timers::endFrame(uint32_t lines, uint32_t cyclesPerLine) {
  tickLineTo(lines, cyclesPerLine);
  cyclesPerLine_ = cyclesPerLine; // a PAL disc can change rate between frames
  linesDone_ = 0;
  const uint32_t irq = pendingIrq_;
  pendingIrq_ = 0;
  return irq;
}

void Timers::writeRegister(uint32_t addr, uint16_t val) {
  catchUp();
  uint32_t offset = addr - 0x1F801100;
  uint32_t timerIdx = offset / 0x10;
  uint32_t reg = offset % 0x10;

  if (timerIdx >= 3)
    return;

  switch (reg) {
  case 0x00:
    timers_[timerIdx].writeCounter(val);
    break;
  case 0x04:
    timers_[timerIdx].writeMode(val);
    break;
  case 0x08:
    timers_[timerIdx].writeTarget(val);
    break;
  }
}

uint16_t Timers::readRegister(uint32_t addr) {
  catchUp();
  uint32_t offset = addr - 0x1F801100;
  uint32_t timerIdx = offset / 0x10;
  uint32_t reg = offset % 0x10;

  if (timerIdx >= 3)
    return 0;

  switch (reg) {
  case 0x00:
    return timers_[timerIdx].readCounter();
  case 0x04:
    return timers_[timerIdx].readMode();
  case 0x08:
    return timers_[timerIdx].readTarget();
  }
  return 0;
}

uint32_t Timers::tick(uint32_t sysCycles, bool isHblank, bool isDotclock) {
  uint32_t irqBits = 0;

  // Timer 0: dotclock or sysclock
  {
    // Source 0/2 = sysclock, 1/3 = dotclock (psx-spx)
    const uint8_t src = timers_[0].clockSource();
    uint32_t cycles = (src & 1) ? (isDotclock ? 1 : 0) : sysCycles;
    if (cycles && timers_[0].tick(cycles, !(src & 1))) {
      irqBits |= IRQ_TMR0;
    }
  }

  // Timer 1: hblank or sysclock
  {
    // Source 0/2 = sysclock, 1/3 = hblank (psx-spx)
    const uint8_t src = timers_[1].clockSource();
    uint32_t cycles = (src & 1) ? (isHblank ? 1 : 0) : sysCycles;
    if (cycles && timers_[1].tick(cycles, !(src & 1))) {
      irqBits |= IRQ_TMR1;
    }
  }

  // Timer 2: sysclock or sysclock/8
  {
    const uint8_t src = timers_[2].clockSource();
    const bool divide = src & 2;
    uint32_t cycles = sysCycles;
    if (divide) {
      prescaler_ += sysCycles;
      cycles = prescaler_ / 8;
      prescaler_ %= 8;
    }
    if (!timers_[2].stoppedBySync() && timers_[2].tick(cycles, !divide)) {
      irqBits |= IRQ_TMR2;
    }
  }

  return irqBits;
}

} // namespace ps1
