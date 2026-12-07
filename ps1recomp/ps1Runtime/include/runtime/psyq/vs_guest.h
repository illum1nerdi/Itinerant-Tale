#pragma once
// Guest RAM access and guest calls for the Vagrant Story host hooks
// (vs_chest.cpp, vs_savelist.cpp).

#include "runtime/cpu_exec.h"
#include "runtime/cpu_context.h"
#include "runtime/memory.h"

#include <cstdint>
#include <cstring>

extern void recomp_dispatch(uint8_t *rdram, recomp_context *ctx, uint32_t addr);

namespace ps1::psyq::guest {

inline uint8_t *ram(recomp_context *ctx) { return ctx->mem->ramPtr(); }
inline uint32_t rd32(recomp_context *ctx, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ram(ctx) + (a & 0x1FFFFF), 4);
  return v;
}
inline uint16_t rd16(recomp_context *ctx, uint32_t a) {
  uint16_t v;
  std::memcpy(&v, ram(ctx) + (a & 0x1FFFFF), 2);
  return v;
}
inline uint8_t rd8(recomp_context *ctx, uint32_t a) { return ram(ctx)[a & 0x1FFFFF]; }
inline void wr8(recomp_context *ctx, uint32_t a, uint8_t v) { ram(ctx)[a & 0x1FFFFF] = v; }
inline void wr16(recomp_context *ctx, uint32_t a, uint16_t v) {
  std::memcpy(ram(ctx) + (a & 0x1FFFFF), &v, 2);
}
inline void wr32(recomp_context *ctx, uint32_t a, uint32_t v) {
  std::memcpy(ram(ctx) + (a & 0x1FFFFF), &v, 4);
}

// Calls a guest function; up to six arguments (the last two on the stack).
// At the hooked function's entry its frame isn't built yet, so the stack
// below $sp is free. Every register is put back; returns v0.
inline uint32_t callGuest(recomp_context *ctx, uint32_t fn, uint32_t a0 = 0, uint32_t a1 = 0,
                   uint32_t a2 = 0, uint32_t a3 = 0, uint32_t s4 = 0, uint32_t s5 = 0) {
  const ps1::CPUContext saved = static_cast<const ps1::CPUContext &>(*ctx);
  ctx->r[29] -= 0x40;
  wr32(ctx, ctx->r[29] + 16, s4);
  wr32(ctx, ctx->r[29] + 20, s5);
  ctx->r[4] = a0;
  ctx->r[5] = a1;
  ctx->r[6] = a2;
  ctx->r[7] = a3;
  ps1_guest_call(ram(ctx), ctx, fn);
  const uint32_t v0 = ctx->r[2];
  static_cast<ps1::CPUContext &>(*ctx) = saved;
  return v0;
}

} // namespace ps1::psyq::guest
