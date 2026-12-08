// Save-state round trips for the system group: DMA, timers, interrupt
// controller, input, BIOS event system, BIOS, PsyQ HLE state, memory.
#include "runtime/bios/bios.h"
#include "runtime/bios/event_system.h"
#include "runtime/cdrom/virtual_fs.h"
#include "runtime/cpu_context.h"
#include "runtime/dma/dma.h"
#include "runtime/input/input.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/state_io.h"
#include "runtime/timers/timers.h"
#include <gtest/gtest.h>
#include <memory>
#include <vector>

using namespace ps1;

namespace {

template <class T> state::Reader readerOf(const T &w) {
  return state::Reader(w.data().data(), w.data().size());
}

} // namespace

TEST(StateSystem, DmaRegistersRoundTrip) {
  DMA a, b;
  for (uint32_t ch = 0; ch < DMA::NUM_CHANNELS; ++ch) {
    a.writeRegister(0x1F801080 + ch * 0x10, 0x00100000 + ch * 0x100); // MADR
    a.writeRegister(0x1F801084 + ch * 0x10, 0x00040010 + ch);         // BCR
  }
  a.writeRegister(0x1F8010F0, 0x0BBBBBBB);
  a.writeRegister(0x1F8010F4, 0x00FF0000 | (1u << 23));

  state::Writer w;
  a.saveState(w);
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.remaining(), 0u);
  for (uint32_t addr = 0x1F801080; addr < 0x1F8010F8; addr += 4)
    EXPECT_EQ(a.readRegister(addr), b.readRegister(addr)) << std::hex << addr;
  EXPECT_EQ(a.hasInterrupt(), b.hasInterrupt());
}

TEST(StateSystem, InterruptControllerRoundTrip) {
  InterruptController a, b;
  a.writeIMask(IRQ_VBLANK | IRQ_CDROM | IRQ_TMR2);
  a.raiseInterrupt(IRQ_CDROM);
  a.raiseInterrupt(IRQ_DMA);

  state::Writer w;
  a.saveState(w);
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(b.readIStat(), a.readIStat());
  EXPECT_EQ(b.readIMask(), a.readIMask());
  EXPECT_TRUE(b.hasPendingInterrupt());
}

TEST(StateSystem, TimersMidCountContinueIdentically) {
  Timers a, b;
  // Timer 0: sysclk, reset on target, IRQ on target.
  a.writeRegister(0x1F801108, 0x0123);
  a.writeRegister(0x1F801104, (1 << 3) | (1 << 4));
  // Timer 2: free-running with an overflow IRQ.
  a.writeRegister(0x1F801124, 1 << 5);
  a.tick(1000);
  a.tick(77);

  state::Writer w;
  a.saveState(w);
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.remaining(), 0u);

  for (int i = 0; i < 40; ++i) {
    const uint32_t ia = a.tick(5000 + i);
    const uint32_t ib = b.tick(5000 + i);
    ASSERT_EQ(ia, ib) << "step " << i;
  }
  for (uint32_t addr : {0x1F801100u, 0x1F801108u, 0x1F801110u, 0x1F801120u})
    EXPECT_EQ(a.readRegister(addr), b.readRegister(addr)) << std::hex << addr;
  EXPECT_EQ(a.readRegister(0x1F801104), b.readRegister(0x1F801104));
}

TEST(StateSystem, PadProtocolMidTransferContinues) {
  input::InputController a, b;
  a.setPadType(0, input::PadType::Analog);
  b.setPadType(0, input::PadType::Analog);
  a.setAnalog(0, 0x10, 0x20, 0x30, 0x40);
  b.setAnalog(0, 0x10, 0x20, 0x30, 0x40);

  a.writeRegister(0x1F801040, 0x01);
  a.writeRegister(0x1F801040, 0x42);
  a.writeRegister(0x1F801040, 0x00); // ID byte exchanged; mid-poll

  state::Writer w;
  a.saveState(w);
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.remaining(), 0u);
  EXPECT_EQ(a.hasInterrupt(), b.hasInterrupt());

  for (int i = 0; i < 6; ++i) {
    a.writeRegister(0x1F801040, 0x00);
    b.writeRegister(0x1F801040, 0x00);
    EXPECT_EQ(a.readRegister(0x1F801040), b.readRegister(0x1F801040)) << "byte " << i;
  }
}

TEST(StateSystem, CardTransferIsDroppedAndImageUntouched) {
  input::InputController a, b;
  // Start a card read on slot 0 (0x81 selects the card), leaving it mid-command.
  a.writeRegister(0x1F801040, 0x81);
  a.writeRegister(0x1F801040, 0x52);
  ASSERT_TRUE(a.getMemoryCard(0).transferActive());

  // The destination keeps its own image; a state load must not touch it.
  b.getMemoryCard(0).image()[200] = 0x5A;
  state::Writer w;
  a.saveState(w);
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_FALSE(b.getMemoryCard(0).transferActive());
  EXPECT_EQ(b.getMemoryCard(0).image()[200], 0x5A);
  // Idle again: a pad poll starts cleanly.
  b.writeRegister(0x1F801040, 0x01);
  b.writeRegister(0x1F801040, 0x42);
  EXPECT_EQ(b.readRegister(0x1F801040) & 0xFF, 0x41u);
}

TEST(StateSystem, InputDoesNotRestoreHeldButtons) {
  input::InputController a, b;
  a.press(input::BTN_CROSS);
  a.latchFrame();
  state::Writer w;
  a.saveState(w);
  b.latchFrame();
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(b.buttonState(), 0xFFFF); // nothing held (active low)
}

TEST(StateSystem, EventSystemOpenEventAndPendingCallback) {
  recomp_context ctx{};
  bios::EventSystem a(ctx), b(ctx);
  const uint32_t e0 = a.openEvent(0x09, 0x20, 0x2000, 0x80047000);
  const uint32_t e1 = a.openEvent(0xF2000002, 2, 0x1000, 0x80047200);
  a.enableEvent(e0);
  a.triggerEvent(0x09, 0x20); // e0 triggered, not yet tested
  a.queueCallbackWithArgs(0x80047100, 3, 9);
  a.queueCallback(0x80047300);
  ASSERT_TRUE(a.hasPendingCallbacks());

  state::Writer w;
  a.saveState(w);
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.remaining(), 0u);

  EXPECT_TRUE(b.hasPendingCallbacks());
  EXPECT_EQ(b.testEvent(e0), 1u);  // the trigger survived
  EXPECT_EQ(b.testEvent(e0), 0u);  // and acknowledges once
  EXPECT_EQ(b.testEvent(e1), 0u);
  // The restored table is live: e1 is open (disabled), so it reuses no slot.
  EXPECT_EQ(b.openEvent(0x10, 0x10, 0, 0), 2u);
  EXPECT_EQ(b.enableEvent(e1), 1u);
}

TEST(StateSystem, EventSystemLoadReplacesPreviousContents) {
  recomp_context ctx{};
  bios::EventSystem a(ctx), b(ctx);
  a.openEvent(1, 1, 0, 0);
  b.openEvent(5, 5, 0, 0);
  b.openEvent(6, 6, 0, 0);
  b.queueCallback(0x80000000);
  state::Writer w;
  a.saveState(w);
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_FALSE(b.hasPendingCallbacks());
  EXPECT_EQ(b.openEvent(7, 7, 0, 0), 1u); // only one event was loaded
}

TEST(StateSystem, BiosRoundTripAndNoTrailingBytes) {
  Memory mem;
  recomp_context ctx{};
  ctx.mem = &mem;
  ctx.r29 = 0x801FFFF0;
  cdrom::VirtualFs fs;
  bios::Bios a(ctx, fs, mem), b(ctx, fs, mem);
  a.triggerRootCounterEvent(2);
  a.queueCdromEvent(1);
  a.queueCdromEvent(2);

  state::Writer w;
  a.saveState(w);
  auto r = readerOf(w);
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.remaining(), 0u);
  EXPECT_FALSE(b.draining_);
  EXPECT_FALSE(b.inNativeIrq());

  // Saving the restored instance gives identical bytes.
  state::Writer w2;
  b.saveState(w2);
  EXPECT_EQ(w.data(), w2.data());
}

TEST(StateSystem, PsyqStateRoundTrip) {
  auto &s = psyq::psyq_state();
  s.reset();
  s.vsyncCounter.store(12345);
  s.cdRemaining = 7;
  s.cdDestPtr = 0x80100000;
  s.cdDataCb = 0x80012345;
  s.gpuSwapCb = 0x80054321;
  s.intrCallback[2] = 0x80011111;
  s.dmaCallback[4] = 0x80022222;
  s.rootCounters[2] = {0x44E8, 0x1000, true};
  s.drawSync.status[1] = 2;
  s.drawSync.index = 1;
  s.cdSyncByte.store(5);

  state::Writer w;
  psyq::psyq_save_state(w);

  s.reset();
  EXPECT_EQ(s.vsyncCounter.load(), 0u);
  auto r = readerOf(w);
  psyq::psyq_load_state(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.remaining(), 0u);
  EXPECT_EQ(s.vsyncCounter.load(), 12345u);
  EXPECT_EQ(s.cdRemaining, 7u);
  EXPECT_EQ(s.cdDestPtr, 0x80100000u);
  EXPECT_EQ(s.cdDataCb, 0x80012345u);
  EXPECT_EQ(s.gpuSwapCb, 0x80054321u);
  EXPECT_EQ(s.intrCallback[2], 0x80011111u);
  EXPECT_EQ(s.dmaCallback[4], 0x80022222u);
  EXPECT_EQ(s.rootCounters[2].target, 0x44E8);
  EXPECT_TRUE(s.rootCounters[2].running);
  EXPECT_EQ(s.drawSync.status[1], 2u);
  EXPECT_EQ(s.drawSync.index, 1u);
  EXPECT_EQ(s.cdSyncByte.load(), 5);
  s.reset();
}

TEST(StateSystem, MemorySectionRoundTrip) {
  Memory mem;
  state::Writer w;
  mem.saveState(w);
  auto r = readerOf(w);
  mem.loadState(r);
  EXPECT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.remaining(), 0u);
}

TEST(StateSystem, CorruptBuffersFailCleanly) {
  // Truncated and wrong-tag buffers must report an error, never crash.
  DMA dma;
  state::Writer w;
  dma.saveState(w);
  {
    state::Reader r(w.data().data(), w.data().size() - 3);
    DMA other;
    other.loadState(r);
    EXPECT_FALSE(r.ok());
  }
  {
    state::Reader r(w.data().data(), w.data().size());
    Timers t; // expects "TMRS", finds "DMA "
    t.loadState(r);
    EXPECT_FALSE(r.ok());
  }
  {
    recomp_context ctx{};
    bios::EventSystem es(ctx);
    state::Writer ew;
    es.openEvent(1, 1, 0, 0);
    es.saveState(ew);
    std::vector<uint8_t> bad = ew.data();
    // Claim a huge event vector inside the section.
    bad[8] = 0xFF;
    bad[9] = 0xFF;
    bad[10] = 0xFF;
    bad[11] = 0x7F;
    state::Reader r(bad.data(), bad.size());
    bios::EventSystem other(ctx);
    other.loadState(r);
    EXPECT_FALSE(r.ok());
  }
  {
    input::InputController in;
    state::Writer iw;
    in.saveState(iw);
    std::vector<uint8_t> bad = iw.data();
    bad[8 + 4 + 4 + 2 + 2 + 2] = 0x7F; // SIO state byte out of range
    state::Reader r(bad.data(), bad.size());
    in.loadState(r);
    EXPECT_FALSE(r.ok());
  }
  {
    state::Reader r(nullptr, 0);
    psyq::psyq_load_state(r);
    EXPECT_FALSE(r.ok());
  }
}
