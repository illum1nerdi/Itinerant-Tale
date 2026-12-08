#pragma once
/**
 * @file memory.h
 * @brief PS1 memory subsystem -- 2 MB RAM, scratchpad, BIOS ROM and I/O routing.
 *
 * `ps1::Memory` maps the full PS1 address space and routes reads/writes to the
 * correct hardware device. All three KSEG mirrors (KUSEG/KSEG0/KSEG1) resolve
 * to the same physical addresses via `toPhysical()`.
 *
 * ## Memory Map
 * | Range | Size | Description |
 * |-------|------|-------------|
 * | 0x00000000 - 0x001FFFFF | 2 MB | Main RAM (KUSEG) |
 * | 0x1F800000 - 0x1F8003FF | 1 KB | Scratchpad (data cache) |
 * | 0x1F801000 - 0x1F802FFF | 8 KB | I/O ports (hardware registers) |
 * | 0x1FC00000 - 0x1FC7FFFF | 512 KB | BIOS ROM |
 * | 0x80000000 - 0x801FFFFF | 2 MB | Main RAM mirror -- KSEG0 (cached) |
 * | 0xA0000000 - 0xA01FFFFF | 2 MB | Main RAM mirror -- KSEG1 (uncached) |
 *
 * **Thread safety:** RAM reads/writes use `atomic_thread_fence` acquire/release
 * so the VBlank counter is visible across the game thread and VBlank thread.
 */

#include "runtime/cdrom/cdrom_controller.h"
#include "runtime/dma/dma.h"
#include "runtime/gpu/gpu.h"
#include "runtime/input/input.h"
#include "runtime/mdec/mdec.h"
#include "runtime/spu/spu.h"
#include "runtime/state_io.h"
#include "runtime/timers/timers.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>

namespace ps1 {

// PS1 Memory Map
//
// 0x00000000 - 0x001FFFFF  Main RAM (2MB) -- KUSEG
// 0x1F800000 - 0x1F8003FF  Scratchpad (1KB data cache)
// 0x1F801000 - 0x1F802FFF  I/O Ports (hardware registers)
// 0x1FC00000 - 0x1FC7FFFF  BIOS ROM (512KB)
// 0x80000000 - 0x801FFFFF  Main RAM mirror -- KSEG0 (cached)
// 0xA0000000 - 0xA01FFFFF  Main RAM mirror -- KSEG1 (uncached)
//

class Memory {
public:
  static constexpr uint32_t RAM_SIZE = 2 * 1024 * 1024; // 2MB
  static constexpr uint32_t SCRATCHPAD_SIZE = 1024;     // 1KB
  static constexpr uint32_t BIOS_SIZE = 512 * 1024;     // 512KB

  // Memory region base addresses (physical)
  static constexpr uint32_t RAM_BASE = 0x00000000;
  static constexpr uint32_t SCRATCHPAD_BASE = 0x1F800000;
  static constexpr uint32_t IO_BASE = 0x1F801000;
  static constexpr uint32_t HOST_TEXT_BASE = 0x1F000000; // Expansion Region 1
  static constexpr uint32_t HOST_TEXT_MAX = 0x00800000;
  static constexpr uint32_t BIOS_BASE = 0x1FC00000;

  Memory() { reset(); }

  void reset() {
    std::memset(ram_, 0, sizeof(ram_));
    std::memset(scratchpad_, 0, sizeof(scratchpad_));
    std::memset(bios_, 0xFF, sizeof(bios_)); // BIOS starts as 0xFF (ROM)
  }

  // Read

  uint8_t read8(uint32_t addr) const {
    uint32_t phys = toPhysical(addr);

    if (phys < RAM_SIZE) {
      // Acquire fence: prevents the compiler from hoisting RAM reads out of
      // busy-wait loops.  The main thread writes the VBlank counter while
      // the game thread spins on it in VSync's busy-wait (func_8003E638).
      std::atomic_thread_fence(std::memory_order_acquire);
      return ram_[phys];
    }
    if (phys >= SCRATCHPAD_BASE && phys < SCRATCHPAD_BASE + SCRATCHPAD_SIZE) {
      return scratchpad_[phys - SCRATCHPAD_BASE];
    }
    if (phys >= BIOS_BASE && phys < BIOS_BASE + BIOS_SIZE) {
      return bios_[phys - BIOS_BASE];
    }
    // Host text (translation packs): read-only, in Expansion Region 1.
    if (phys - HOST_TEXT_BASE < hostTextSize_) {
      return hostText_[phys - HOST_TEXT_BASE];
    }
    // CD-ROM (byte-addressed reads)
    if (phys >= 0x1F801800 && phys < 0x1F801804) {
      if (cdrom_)
        return cdrom_->readRegister(phys);
      return 0;
    }
    // SIO (pad/memory card): JOY_DATA reads as its RX byte; the other
    // registers are 16-bit, read by lane. libpad uses lbu on these.
    if (phys >= 0x1F801040 && phys < 0x1F801050) {
      if (!input_)
        return 0;
      if (phys == 0x1F801040)
        return static_cast<uint8_t>(input_->readRegister(phys));
      return static_cast<uint8_t>(input_->readRegister16(phys & ~1u) >> (8 * (phys & 1)));
    }
    // DMA registers: byte lane of the 32-bit register
    if (phys >= 0x1F801080 && phys < 0x1F801100) {
      if (dma_)
        return static_cast<uint8_t>(dma_->readRegister(phys & ~3u) >> (8 * (phys & 3)));
      return 0;
    }
    // Timer registers are 16-bit: byte lane of the halfword
    if (phys >= 0x1F801100 && phys < 0x1F801130) {
      if (timers_)
        return static_cast<uint8_t>(timers_->readRegister(phys & ~1u) >> (8 * (phys & 1)));
      return 0;
    }
    // I/O ports -- return 0 for byte reads not explicitly handled
    return 0;
  }

  uint16_t read16(uint32_t addr) const {
    uint32_t phys = toPhysical(addr);

    // SPU registers (16-bit)
    if (phys >= 0x1F801C00 && phys < 0x1F802000) {
      if (spu_)
        return spu_->readRegister(phys);
      return 0;
    }

    // Timer registers (16-bit)
    if (phys >= 0x1F801100 && phys < 0x1F801130) {
      if (timers_)
        return timers_->readRegister(phys);
      return 0;
    }

    // Input SIO registers (16-bit)
    if (phys >= 0x1F801040 && phys < 0x1F801050) {
      if (input_)
        return input_->readRegister16(phys);
      return 0;
    }

    // Interrupt registers (16-bit)
    if (phys == 0x1F801070) {
      if (irqCtrl_)
        return irqCtrl_->readIStat() & 0xFFFF;
      return 0;
    }
    if (phys == 0x1F801074) {
      if (irqCtrl_)
        return irqCtrl_->readIMask() & 0xFFFF;
      return 0;
    }

    uint8_t lo = read8(addr);
    uint8_t hi = read8(addr + 1);
    return static_cast<uint16_t>(lo) | (static_cast<uint16_t>(hi) << 8);
  }

  uint32_t read32(uint32_t addr) const {
    uint32_t phys = toPhysical(addr);

    // RAM fast-path (most common, avoids 4x read8 calls)
    if (phys < RAM_SIZE) {
      std::atomic_thread_fence(std::memory_order_acquire);
      uint32_t val;
      std::memcpy(&val, &ram_[phys], sizeof(val));
      return val;  // little-endian, matches PS1
    }

    // GPU (32-bit)
    if (phys == 0x1F801810) {
      return gpu_ ? gpu_->readGPUREAD() : 0;
    }
    if (phys == 0x1F801814) {
      return gpu_ ? gpu_->readGPUSTAT() : 0;
    }

    // DMA registers (32-bit)
    if (phys >= 0x1F801080 && phys <= 0x1F8010F4) {
      if (dma_)
        return dma_->readRegister(phys);
      return 0;
    }

    // Interrupt registers (32-bit)
    if (phys == 0x1F801070) {
      if (irqCtrl_)
        return irqCtrl_->readIStat();
      return 0;
    }
    if (phys == 0x1F801074) {
      if (irqCtrl_)
        return irqCtrl_->readIMask();
      return 0;
    }

    // MDEC (32-bit)
    if (phys == 0x1F801820) {
      if (mdec_)
        return mdec_->readData();
      return 0;
    }
    if (phys == 0x1F801824) {
      if (mdec_)
        return mdec_->readStatus();
      return 0;
    }

    // Input SIO (32-bit reads)
    if (phys >= 0x1F801040 && phys < 0x1F801050) {
      if (input_)
        return input_->readRegister(phys);
      return 0;
    }

    // CD-ROM (8-bit mapped, return byte in low bits)
    if (phys >= 0x1F801800 && phys < 0x1F801804) {
      if (cdrom_)
        return cdrom_->readRegister(phys);
      return 0;
    }

    // SPU (16-bit, compose 32-bit from two 16-bit reads)
    if (phys >= 0x1F801C00 && phys < 0x1F802000) {
      uint16_t lo = spu_ ? spu_->readRegister(phys) : 0;
      uint16_t hi = spu_ ? spu_->readRegister(phys + 2) : 0;
      return lo | (static_cast<uint32_t>(hi) << 16);
    }

    // Timer registers: 16-bit, zero-extended (libetc VSync reads the
    // counters with lw; composing bytes returned 0)
    if (phys >= 0x1F801100 && phys < 0x1F801130) {
      if (timers_)
        return timers_->readRegister(phys & ~3u);
      return 0;
    }

    // Memory Control / Expansion
    if (phys >= 0x1F801000 && phys < 0x1F801040) {
      return 0; // Memory control registers (stub)
    }
    if (phys == 0x1F801060) {
      return 0x00000B88; // RAM size register
    }
    if (phys == 0xFFFE0130) {
      return 0; // Cache control register
    }

    // Default: compose from byte reads
    uint8_t b0 = read8(addr);
    uint8_t b1 = read8(addr + 1);
    uint8_t b2 = read8(addr + 2);
    uint8_t b3 = read8(addr + 3);
    return static_cast<uint32_t>(b0) | (static_cast<uint32_t>(b1) << 8) |
           (static_cast<uint32_t>(b2) << 16) |
           (static_cast<uint32_t>(b3) << 24);
  }

  // Write

  void write8(uint32_t addr, uint8_t val) {
    uint32_t phys = toPhysical(addr);

    if (phys < RAM_SIZE) {
      ram_[phys] = val;
      if (phys - writeLogPhys_ < 4u)
        writeLogCb_(phys, val, 1);
      return;
    }
    if (phys >= SCRATCHPAD_BASE && phys < SCRATCHPAD_BASE + SCRATCHPAD_SIZE) {
      scratchpad_[phys - SCRATCHPAD_BASE] = val;
      return;
    }

    // CD-ROM (byte-addressed)
    if (phys >= 0x1F801800 && phys < 0x1F801804) {
      if (cdrom_)
        cdrom_->writeRegister(phys, val);
      return;
    }

    // SIO: a byte to JOY_DATA sends it; other registers are 16-bit, so a
    // byte write merges into its halfword.
    if (phys >= 0x1F801040 && phys < 0x1F801050) {
      if (!input_)
        return;
      if (phys == 0x1F801040) {
        input_->writeRegister(phys, val);
      } else {
        const uint32_t reg = phys & ~1u;
        const uint32_t sh = 8 * (phys & 1);
        const uint16_t cur = static_cast<uint16_t>(input_->readRegister16(reg));
        input_->writeRegister16(reg, static_cast<uint16_t>((cur & ~(0xFFu << sh)) | (val << sh)));
      }
      return;
    }

    // DMA registers: write one byte lane (libcd's CD_dma_start toggles the
    // DICR channel-3 enable with lbu/sb on 0x1F8010F6)
    if (phys >= 0x1F801080 && phys < 0x1F801100) {
      writeDmaLanes(phys, val, 0xFFu);
      return;
    }

    // BIOS is ROM -- writes are ignored
    // Other I/O ports -- ignored at byte level
  }

  void write16(uint32_t addr, uint16_t val) {
    uint32_t phys = toPhysical(addr);

    // DMA registers: write two byte lanes
    if (phys >= 0x1F801080 && phys < 0x1F801100) {
      writeDmaLanes(phys, val, 0xFFFFu);
      return;
    }

    // SPU registers (16-bit)
    if (phys >= 0x1F801C00 && phys < 0x1F802000) {
      if (spu_)
        spu_->writeRegister(phys, val);
      return;
    }

    // Timer registers (16-bit)
    if (phys >= 0x1F801100 && phys < 0x1F801130) {
      if (timers_)
        timers_->writeRegister(phys, val);
      return;
    }

    // Input SIO (16-bit)
    if (phys >= 0x1F801040 && phys < 0x1F801050) {
      if (input_)
        input_->writeRegister16(phys, val);
      return;
    }

    // Interrupt registers (16-bit)
    if (phys == 0x1F801070) {
      if (irqCtrl_)
        irqCtrl_->writeIStat(val);
      return;
    }
    if (phys == 0x1F801074) {
      if (irqCtrl_)
        irqCtrl_->writeIMask(val);
      return;
    }

    write8(addr, static_cast<uint8_t>(val & 0xFF));
    write8(addr + 1, static_cast<uint8_t>((val >> 8) & 0xFF));
  }

  void write32(uint32_t addr, uint32_t val) {
    uint32_t phys = toPhysical(addr);

    // RAM fast-path
    if (phys < RAM_SIZE) {
      std::memcpy(&ram_[phys], &val, sizeof(val));
      std::atomic_thread_fence(std::memory_order_release);
      if (phys - writeLogPhys_ < 4u || writeLogPhys_ - phys < 4u)
        writeLogCb_(phys, val, 4);
      // Fire write watchpoint if registered for this address
      if (watchpointPhysAddr_ != 0 && phys == watchpointPhysAddr_ &&
          watchpointCb_) {
        watchpointCb_(val);
      }
      return;
    }

    // GPU (32-bit)
    if (phys == 0x1F801810) {
      if (gpu_)
        gpu_->writeGP0(val);
      return;
    }
    if (phys == 0x1F801814) {
      if (gpu_)
        gpu_->writeGP1(val);
      return;
    }

    // DMA registers (32-bit)
    if (phys >= 0x1F801080 && phys <= 0x1F8010F4) {
      if (dma_)
        dma_->writeRegister(phys, val);
      return;
    }

    // Interrupt registers (32-bit)
    if (phys == 0x1F801070) {
      if (irqCtrl_)
        irqCtrl_->writeIStat(val);
      return;
    }
    if (phys == 0x1F801074) {
      if (irqCtrl_)
        irqCtrl_->writeIMask(val);
      return;
    }

    // MDEC (32-bit)
    if (phys == 0x1F801820) {
      if (mdec_)
        mdec_->writeCommand(val);
      return;
    }
    if (phys == 0x1F801824) {
      if (mdec_)
        mdec_->writeControl(val);
      return;
    }

    // Input SIO (32-bit writes)
    if (phys >= 0x1F801040 && phys < 0x1F801050) {
      if (input_)
        input_->writeRegister(phys, val);
      return;
    }

    // CD-ROM (byte writes via 32-bit)
    if (phys >= 0x1F801800 && phys < 0x1F801804) {
      if (cdrom_)
        cdrom_->writeRegister(phys, val & 0xFF);
      return;
    }

    // SPU (32-bit -> two 16-bit writes)
    if (phys >= 0x1F801C00 && phys < 0x1F802000) {
      if (spu_) {
        spu_->writeRegister(phys, val & 0xFFFF);
        spu_->writeRegister(phys + 2, (val >> 16) & 0xFFFF);
      }
      return;
    }

    // Timer registers: 16-bit; a word write sets the low halfword
    if (phys >= 0x1F801100 && phys < 0x1F801130) {
      if (timers_)
        timers_->writeRegister(phys & ~3u, static_cast<uint16_t>(val));
      return;
    }

    // Memory Control (stub)
    if (phys >= 0x1F801000 && phys < 0x1F801040) {
      return; // Ignore memory control writes
    }
    if (phys == 0x1F801060) {
      return; // RAM size register
    }
    if (phys == 0xFFFE0130) {
      return; // Cache control register
    }

    // Default: decompose into byte writes
    write8(addr, static_cast<uint8_t>(val & 0xFF));
    write8(addr + 1, static_cast<uint8_t>((val >> 8) & 0xFF));
    write8(addr + 2, static_cast<uint8_t>((val >> 16) & 0xFF));
    write8(addr + 3, static_cast<uint8_t>((val >> 24) & 0xFF));
  }

  // Direct access for loading binaries

  uint8_t *ramPtr() { return ram_; }
  const uint8_t *ramPtr() const { return ram_; }

  uint8_t *biosPtr() { return bios_; }
  const uint8_t *biosPtr() const { return bios_; }

  /// Host-owned, read-only bytes the game sees at physical HOST_TEXT_BASE
  /// (Expansion Region 1, unmapped on a retail console and never used by
  /// Vagrant Story): translated strings (src/psyq/vs_text.cpp). Process-wide,
  /// set once while the pack loads, before any game thread starts. `data`
  /// must stay valid for the process and its address never changes; the size may only grow, from the game thread (text auto-wrap appends into reserved capacity). `identity` hashes the
  /// pack's name and bytes; save states record it. Returns false (and
  /// installs nothing) if `size` is over HOST_TEXT_MAX.
  static bool setHostText(const uint8_t *data, uint32_t size, uint64_t identity) {
    if (data && size > HOST_TEXT_MAX)
      return false;
    hostText_ = data;
    hostTextSize_ = data ? size : 0;
    hostTextId_ = data ? identity : 0;
    return true;
  }
  static uint64_t hostTextIdentity() { return hostTextId_; }

  uint8_t *scratchpadPtr() { return scratchpad_; }
  const uint8_t *scratchpadPtr() const { return scratchpad_; }

  // Hardware Connections

  void setGPU(ps1::gpu::GPU *gpu) { gpu_ = gpu; }
  ps1::gpu::GPU *getGPU() const { return gpu_; }
  void setSPU(spu::SPU *spu) { spu_ = spu; }
  void setDMA(DMA *dma) { dma_ = dma; }

  // A partial write to a 32-bit DMA register changes only its own byte lanes.
  // The other lanes keep their current value -- except DICR's IRQ flags
  // (bits 24-30, write 1 to acknowledge), which are written as 0 so a write
  // to another lane doesn't acknowledge pending interrupts.
  void writeDmaLanes(uint32_t phys, uint32_t val, uint32_t mask) {
    if (!dma_)
      return;
    const uint32_t reg = phys & ~3u;
    const uint32_t sh = 8 * (phys & 3);
    uint32_t cur = dma_->readRegister(reg);
    if (reg == 0x1F8010F4)
      cur &= ~0x7F000000u;
    dma_->writeRegister(reg, (cur & ~(mask << sh)) | ((val & mask) << sh));
  }
  void setCDROM(cdrom::CdromController *cdrom) { cdrom_ = cdrom; }
  cdrom::CdromController *cdrom() const { return cdrom_; }
  void setInput(input::InputController *input) { input_ = input; }
  input::InputController *input() const { return input_; }
  void setMDEC(mdec::MDEC *mdec) { mdec_ = mdec; }
  void setTimers(Timers *timers) { timers_ = timers; }
  void setInterruptController(InterruptController *irq) { irqCtrl_ = irq; }

  /// Save states ("MEMR"): this class has no hardware/control registers of its
  /// own (memory control, RAM size and cache control reads are constants and
  /// writes are ignored), so the section is just a layout version. Main RAM
  /// and the scratchpad are saved by the caller as raw blocks; the BIOS ROM,
  /// watchpoints and write logs are configuration.
  void saveState(state::Writer &w) const {
    w.begin("MEMR");
    w.io(uint32_t{2});
    w.io(hostTextId_); // the text pack in use (0: none): its strings sit outside RAM
    w.end();
  }
  void loadState(state::Reader &r) {
    r.begin("MEMR");
    uint32_t version = 0;
    r.io(version);
    if (r.ok() && version != 1 && version != 2)
      r.fail("MEMR: unknown version");
    uint64_t pack = 0;
    if (r.ok() && version >= 2)
      r.io(pack);
    r.end();
    if (r.ok() && pack != hostTextId_)
      std::fprintf(stderr, "[text] WARNING: this state was saved with %s but %s is loaded; "
                           "text boxes open in it may show wrong strings\n",
                   pack ? "a different text pack" : "no text pack",
                   hostTextId_ ? "a text pack" : "none");
  }

  // Write Watchpoint
  // Register a single-address watchpoint: fires cb(newValue) whenever
  // the 32-bit word at virtAddr is written.  Used by the BIOS to detect
  // when the game clears cdSyncByte (writes 0) so that a deferred INT2
  // can be delivered immediately on the game thread.
  void setWriteWatchpoint(uint32_t virtAddr,
                          std::function<void(uint32_t)> cb) {
    watchpointPhysAddr_ = toPhysical(virtAddr);
    watchpointCb_ = std::move(cb);
  }
  // Diagnostic write log (PS1_WRITE_LOG): `cb(phys, value, size)` on every
  // CPU write that touches the aligned word at virtAddr. Separate from the
  // BIOS's watchpoint above.
  void setWriteLog(uint32_t virtAddr, std::function<void(uint32_t, uint32_t, int)> cb) {
    writeLogCb_ = std::move(cb);
    writeLogPhys_ = toPhysical(virtAddr) & ~3u;
  }
  /// True when a CPU store to RAM at `phys` (< RAM_SIZE) must go through
  /// write8/16/32 because the write watchpoint or the write log covers its
  /// word. A fast path that writes RAM directly (the interpreter) asks first.
  bool ramStoreObserved(uint32_t phys) const {
    return ((phys ^ watchpointPhysAddr_) & ~3u) == 0 || phys - writeLogPhys_ + 3u < 7u;
  }
  /// A write watchpoint or the write log is set (stores may call back).
  bool writeObserversArmed() const {
    return watchpointPhysAddr_ != 0 || writeLogPhys_ != 0xFFFFFFF0u;
  }
  void clearWriteWatchpoint() {
    watchpointPhysAddr_ = 0;
    watchpointCb_ = nullptr;
  }

private:
  uint8_t ram_[RAM_SIZE];
  uint8_t scratchpad_[SCRATCHPAD_SIZE];
  uint8_t bios_[BIOS_SIZE];
  static inline const uint8_t *hostText_ = nullptr;
  static inline uint32_t hostTextSize_ = 0;
  static inline uint64_t hostTextId_ = 0;

  // Hardware device pointers (non-owning)
  ps1::gpu::GPU *gpu_ = nullptr;
  spu::SPU *spu_ = nullptr;
  DMA *dma_ = nullptr;
  cdrom::CdromController *cdrom_ = nullptr;
  input::InputController *input_ = nullptr;
  mdec::MDEC *mdec_ = nullptr;
  Timers *timers_ = nullptr;
  InterruptController *irqCtrl_ = nullptr;

  // Write watchpoint (single address, optional)
  uint32_t watchpointPhysAddr_ = 0;
  uint32_t writeLogPhys_ = 0xFFFFFFF0u; // far from RAM: never matches
  std::function<void(uint32_t, uint32_t, int)> writeLogCb_;
  std::function<void(uint32_t)> watchpointCb_;

public:
  /// Convert virtual address to physical address
  /// PS1 uses 3 mirrors: KUSEG (0x0), KSEG0 (0x80), KSEG1 (0xA0)
  /// PS1 also mirrors 2MB RAM across the first 8MB of physical address space.
  static uint32_t toPhysical(uint32_t addr) {
    // Strip KSEG0/KSEG1 bits
    // KSEG0: 0x80000000-0x9FFFFFFF -> mask off bit 31
    // KSEG1: 0xA0000000-0xBFFFFFFF -> mask off bits 31,29
    uint32_t phys;
    if (addr >= 0xA0000000) {
      phys = addr & 0x1FFFFFFF;
    } else if (addr >= 0x80000000) {
      phys = addr & 0x1FFFFFFF;
    } else {
      phys = addr; // KUSEG -- already physical
    }

    // PS1 RAM mirroring: 2MB is mirrored across the first 8MB
    // Physical addresses 0x000000-0x7FFFFF all map to the same 2MB.
    // This is critical for games that set SP to 0x807FFF00 (phys 0x7FFF00)
    // which must map to RAM offset 0x1FFF00.
    if (phys < 0x00800000) {
      phys &= (RAM_SIZE - 1);  // phys & 0x1FFFFF
    }

    return phys;
  }
};

} // namespace ps1
