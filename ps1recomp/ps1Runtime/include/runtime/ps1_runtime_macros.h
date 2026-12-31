#pragma once

// ps1Runtime -- Runtime Macros
// These helpers were written for the old recompiler's emitted code; the interpreter now uses them.
// They bridge the interpreter and HLE code -> runtime Memory/GTE subsystems.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <runtime/cpu_context.h>
#include <runtime/gte.h>
#include <runtime/memory.h>

// Memory Access Macros
// Used for LB/LH/LW/SB/SH/SW

#define MEM_READ8(ctx, addr) (ctx)->mem->read8(addr)
#define MEM_READ16(ctx, addr) (ctx)->mem->read16(addr)
#define MEM_READ32(ctx, addr) (ctx)->mem->read32(addr)

#define MEM_WRITE8(ctx, addr, val) (ctx)->mem->write8(addr, val)
#define MEM_WRITE16(ctx, addr, val) (ctx)->mem->write16(addr, val)
#define MEM_WRITE32(ctx, addr, val) (ctx)->mem->write32(addr, val)

// Unaligned Load/Store
// Used for LWL/LWR/SWL/SWR instructions

inline uint32_t DO_LWL(recomp_context *ctx, uint32_t rt, uint32_t addr) {
  uint32_t aligned = addr & ~3u;
  uint32_t word = ctx->mem->read32(aligned);
  uint32_t shift = (addr & 3u);

  switch (shift) {
  case 0:
    return (rt & 0x00FFFFFF) | (word << 24);
  case 1:
    return (rt & 0x0000FFFF) | (word << 16);
  case 2:
    return (rt & 0x000000FF) | (word << 8);
  case 3:
    return word;
  default:
    return rt;
  }
}

inline uint32_t DO_LWR(recomp_context *ctx, uint32_t rt, uint32_t addr) {
  uint32_t aligned = addr & ~3u;
  uint32_t word = ctx->mem->read32(aligned);
  uint32_t shift = (addr & 3u);

  switch (shift) {
  case 0:
    return word;
  case 1:
    return (rt & 0xFF000000) | (word >> 8);
  case 2:
    return (rt & 0xFFFF0000) | (word >> 16);
  case 3:
    return (rt & 0xFFFFFF00) | (word >> 24);
  default:
    return rt;
  }
}

inline void DO_SWL(recomp_context *ctx, uint32_t rt, uint32_t addr) {
  uint32_t aligned = addr & ~3u;
  uint32_t word = ctx->mem->read32(aligned);
  uint32_t shift = (addr & 3u);

  switch (shift) {
  case 0:
    word = (word & 0xFFFFFF00) | (rt >> 24);
    break;
  case 1:
    word = (word & 0xFFFF0000) | (rt >> 16);
    break;
  case 2:
    word = (word & 0xFF000000) | (rt >> 8);
    break;
  case 3:
    word = rt;
    break;
  }
  ctx->mem->write32(aligned, word);
}

inline void DO_SWR(recomp_context *ctx, uint32_t rt, uint32_t addr) {
  uint32_t aligned = addr & ~3u;
  uint32_t word = ctx->mem->read32(aligned);
  uint32_t shift = (addr & 3u);

  switch (shift) {
  case 0:
    word = rt;
    break;
  case 1:
    word = (word & 0x000000FF) | (rt << 8);
    break;
  case 2:
    word = (word & 0x0000FFFF) | (rt << 16);
    break;
  case 3:
    word = (word & 0x00FFFFFF) | (rt << 24);
    break;
  }
  ctx->mem->write32(aligned, word);
}

// Divide (psx-spx "CPU Specifications"): the hardware defines the results C++
// leaves undefined -- a zero divisor, and 80000000h / -1.
inline void DO_DIV(ps1::CPUContext *ctx, uint32_t rs, uint32_t rt) {
  const int32_t n = static_cast<int32_t>(rs), d = static_cast<int32_t>(rt);
  if (d == 0) {
    ctx->lo = n >= 0 ? 0xFFFFFFFFu : 1u;
    ctx->hi = rs;
  } else if (rs == 0x80000000u && d == -1) {
    ctx->lo = 0x80000000u;
    ctx->hi = 0;
  } else {
    ctx->lo = static_cast<uint32_t>(n / d);
    ctx->hi = static_cast<uint32_t>(n % d);
  }
}

inline void DO_DIVU(ps1::CPUContext *ctx, uint32_t rs, uint32_t rt) {
  ctx->lo = rt ? rs / rt : 0xFFFFFFFFu;
  ctx->hi = rt ? rs % rt : rs;
}

// GTE Register Access
// Used for MFC2/MTC2/CFC2/CTC2

inline uint32_t gte_read_data(ps1::CPUContext *ctx, uint8_t reg) {
  return ps1::GTE::readData(ctx, reg);
}

inline void gte_write_data(ps1::CPUContext *ctx, uint8_t reg, uint32_t val) {
  ps1::GTE::writeData(ctx, reg, val);
}

inline uint32_t gte_read_control(ps1::CPUContext *ctx, uint8_t reg) {
  return ps1::GTE::readControl(ctx, reg);
}

inline void gte_write_control(ps1::CPUContext *ctx, uint8_t reg, uint32_t val) {
  ps1::GTE::writeControl(ctx, reg, val);
}

// Control flow and System macros
#define BREAK(ctx) throw ps1::CpuException(ps1::ExceptionCause::Bp)

// SYSCALL (psx-spx SYS(01h)/SYS(02h)): EnterCriticalSection ($a0=1) returns 1
// if interrupts were on and turns them off, ExitCriticalSection ($a0=2) turns
// them on. The kernel changes SR bits 2 and 10; its return moves 2 to 0.
#define SYSCALL(ctx)                                                           \
  do {                                                                         \
    if ((ctx)->r4 == 1) { /* EnterCritical */                                  \
      (ctx)->r2 = ((ctx)->cop0[ps1::COP0_SR] & 0x401u) == 0x401u;             \
      (ctx)->cop0[ps1::COP0_SR] &= ~0x401u;                                   \
    } else if ((ctx)->r4 == 2) { /* ExitCritical */                            \
      (ctx)->cop0[ps1::COP0_SR] |= 0x401u;                                    \
    }                                                                          \
  } while (0)

#define COP0_RFE(ctx) /* NOP for now */
