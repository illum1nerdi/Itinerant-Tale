// Cached interpreter (runtime/interp/interpreter.h): decoding, delay slots,
// the block cache and its invalidation, and the hooks it shares with the
// recompiled path. Each test assembles a few MIPS words into RAM and calls
// them like the runtime does.

#include <gtest/gtest.h>

#include <runtime/dma/dma.h>
#include <runtime/gte.h>
#include <runtime/interp/interpreter.h>
#include <runtime/memory.h>
#include <runtime/psyq/psyq_registry.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

using ps1::interp::Interpreter;

namespace {

// ---- a tiny assembler -----------------------------------------------------
enum : uint32_t {
  zero = 0, at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7,
  t0 = 8, t1 = 9, t2 = 10, t3 = 11, s0 = 16, s1 = 17, sp = 29, ra = 31
};
uint32_t R(uint32_t fn, uint32_t rs, uint32_t rt, uint32_t rd, uint32_t sa = 0) {
  return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn;
}
uint32_t I(uint32_t op, uint32_t rs, uint32_t rt, int32_t imm) {
  return (op << 26) | (rs << 21) | (rt << 16) | (static_cast<uint32_t>(imm) & 0xFFFF);
}
uint32_t addiu(uint32_t rt, uint32_t rs, int32_t imm) { return I(0x09, rs, rt, imm); }
uint32_t addi(uint32_t rt, uint32_t rs, int32_t imm) { return I(0x08, rs, rt, imm); }
uint32_t ori(uint32_t rt, uint32_t rs, int32_t imm) { return I(0x0D, rs, rt, imm); }
uint32_t andi_(uint32_t rt, uint32_t rs, int32_t imm) { return I(0x0C, rs, rt, imm); }
uint32_t lui(uint32_t rt, int32_t imm) { return I(0x0F, 0, rt, imm); }
uint32_t slti(uint32_t rt, uint32_t rs, int32_t imm) { return I(0x0A, rs, rt, imm); }
uint32_t sltiu(uint32_t rt, uint32_t rs, int32_t imm) { return I(0x0B, rs, rt, imm); }
uint32_t addu(uint32_t rd, uint32_t rs, uint32_t rt) { return R(0x21, rs, rt, rd); }
uint32_t add(uint32_t rd, uint32_t rs, uint32_t rt) { return R(0x20, rs, rt, rd); }
uint32_t subu(uint32_t rd, uint32_t rs, uint32_t rt) { return R(0x23, rs, rt, rd); }
uint32_t slt(uint32_t rd, uint32_t rs, uint32_t rt) { return R(0x2A, rs, rt, rd); }
uint32_t sltu(uint32_t rd, uint32_t rs, uint32_t rt) { return R(0x2B, rs, rt, rd); }
uint32_t nor(uint32_t rd, uint32_t rs, uint32_t rt) { return R(0x27, rs, rt, rd); }
uint32_t sll(uint32_t rd, uint32_t rt, uint32_t sa) { return R(0x00, 0, rt, rd, sa); }
uint32_t sra(uint32_t rd, uint32_t rt, uint32_t sa) { return R(0x03, 0, rt, rd, sa); }
uint32_t srlv(uint32_t rd, uint32_t rt, uint32_t rs) { return R(0x06, rs, rt, rd); }
uint32_t mult(uint32_t rs, uint32_t rt) { return R(0x18, rs, rt, 0); }
uint32_t divu(uint32_t rs, uint32_t rt) { return R(0x1B, rs, rt, 0); }
uint32_t div_(uint32_t rs, uint32_t rt) { return R(0x1A, rs, rt, 0); }
uint32_t mfhi(uint32_t rd) { return R(0x10, 0, 0, rd); }
uint32_t mflo(uint32_t rd) { return R(0x12, 0, 0, rd); }
uint32_t jr(uint32_t rs) { return R(0x08, rs, 0, 0); }
uint32_t jalr(uint32_t rd, uint32_t rs) { return R(0x09, rs, 0, rd); }
uint32_t jal(uint32_t target) { return (0x03u << 26) | ((target >> 2) & 0x03FFFFFF); }
uint32_t j(uint32_t target) { return (0x02u << 26) | ((target >> 2) & 0x03FFFFFF); }
// Branch offsets are in instructions, relative to the delay slot.
uint32_t beq(uint32_t rs, uint32_t rt, int32_t off) { return I(0x04, rs, rt, off); }
uint32_t bne(uint32_t rs, uint32_t rt, int32_t off) { return I(0x05, rs, rt, off); }
uint32_t bgez(uint32_t rs, int32_t off) { return I(0x01, rs, 1, off); }
uint32_t bltzal(uint32_t rs, int32_t off) { return I(0x01, rs, 0x10, off); }
uint32_t lw(uint32_t rt, int32_t off, uint32_t base) { return I(0x23, base, rt, off); }
uint32_t lb(uint32_t rt, int32_t off, uint32_t base) { return I(0x20, base, rt, off); }
uint32_t lhu(uint32_t rt, int32_t off, uint32_t base) { return I(0x25, base, rt, off); }
uint32_t lwl(uint32_t rt, int32_t off, uint32_t base) { return I(0x22, base, rt, off); }
uint32_t lwr(uint32_t rt, int32_t off, uint32_t base) { return I(0x26, base, rt, off); }
uint32_t sw(uint32_t rt, int32_t off, uint32_t base) { return I(0x2B, base, rt, off); }
uint32_t sb(uint32_t rt, int32_t off, uint32_t base) { return I(0x28, base, rt, off); }
uint32_t sh(uint32_t rt, int32_t off, uint32_t base) { return I(0x29, base, rt, off); }
uint32_t mfc0(uint32_t rt, uint32_t rd) { return I(0x10, 0, rt, static_cast<int32_t>(rd << 11)); }
uint32_t mtc0(uint32_t rt, uint32_t rd) { return I(0x10, 4, rt, static_cast<int32_t>(rd << 11)); }
uint32_t mfc2(uint32_t rt, uint32_t rd) { return I(0x12, 0, rt, static_cast<int32_t>(rd << 11)); }
uint32_t cfc2(uint32_t rt, uint32_t rd) { return I(0x12, 2, rt, static_cast<int32_t>(rd << 11)); }
uint32_t swl(uint32_t rt, int32_t off, uint32_t base) { return I(0x2A, base, rt, off); }
uint32_t swr(uint32_t rt, int32_t off, uint32_t base) { return I(0x2E, base, rt, off); }
constexpr uint32_t nop = 0;

constexpr uint32_t kCode = 0x80010000u;
constexpr uint32_t kData = 0x80100000u;

struct InterpTest : ::testing::Test {
  std::unique_ptr<ps1::Memory> mem = std::make_unique<ps1::Memory>();
  recomp_context ctx{};
  Interpreter interp;

  void SetUp() override {
    ctx.reset();
    ctx.mem = mem.get();
    ctx.bios = nullptr;
    ctx.r[sp] = 0x801FFF00u;
  }
  void put(uint32_t addr, const std::vector<uint32_t> &words) {
    for (size_t i = 0; i < words.size(); ++i)
      mem->write32(addr + static_cast<uint32_t>(i) * 4, words[i]);
  }
  void run(uint32_t addr = kCode) { interp.call(&ctx, addr); }
};

} // namespace

TEST_F(InterpTest, AluAndImmediates) {
  put(kCode, {
                 lui(t0, 0x1234), ori(t0, t0, 0x5678),       // t0 = 0x12345678
                 addiu(t1, zero, -1),                         // t1 = -1
                 addu(v0, t0, t1),                            // 0x12345677
                 subu(v1, zero, t1),                          // 1
                 sll(a0, t1, 4), sra(a1, a0, 2),              // 0xFFFFFFF0, 0xFFFFFFFC
                 slt(a2, t1, zero), sltu(a3, t1, zero),       // 1, 0
                 slti(t2, t1, 0), sltiu(t3, zero, -1),        // 1, 1 (imm sign-extended)
                 nor(s0, zero, zero),                         // 0xFFFFFFFF
                 addiu(zero, zero, 5),                        // $zero stays 0
                 lui(at, 0x7FFF), ori(at, at, 0xFFFF), addi(s1, at, 1), // wraps: no Ov trap
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[t0], 0x12345678u);
  EXPECT_EQ(ctx.r[v0], 0x12345677u);
  EXPECT_EQ(ctx.r[v1], 1u);
  EXPECT_EQ(ctx.r[a0], 0xFFFFFFF0u);
  EXPECT_EQ(ctx.r[a1], 0xFFFFFFFCu);
  EXPECT_EQ(ctx.r[a2], 1u);
  EXPECT_EQ(ctx.r[a3], 0u);
  EXPECT_EQ(ctx.r[t2], 1u);
  EXPECT_EQ(ctx.r[t3], 1u);
  EXPECT_EQ(ctx.r[s0], 0xFFFFFFFFu);
  EXPECT_EQ(ctx.r[zero], 0u);
  EXPECT_EQ(ctx.r[s1], 0x80000000u);
}

TEST_F(InterpTest, MultiplyDivide) {
  ctx.r[a0] = static_cast<uint32_t>(-6);
  ctx.r[a1] = 7;
  ctx.r[a2] = 0;
  put(kCode, {
                 mult(a0, a1), mflo(v0), mfhi(v1),     // -42
                 divu(a1, a2), mflo(t0), mfhi(t1),     // /0: lo = ~0, hi = rs
                 div_(a0, a2), mflo(t2),               // -6/0: lo = 1
                 addiu(t3, zero, 3), srlv(s0, a1, t3), // 7 >> 3 = 0
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[v0], static_cast<uint32_t>(-42));
  EXPECT_EQ(ctx.r[v1], 0xFFFFFFFFu);
  EXPECT_EQ(ctx.r[t0], 0xFFFFFFFFu);
  EXPECT_EQ(ctx.r[t1], 7u);
  EXPECT_EQ(ctx.r[t2], 1u);
  EXPECT_EQ(ctx.r[s0], 0u);
}

TEST_F(InterpTest, BranchDelaySlotLoop) {
  // v0 = sum 1..10; the delay slot of the back edge does the decrement.
  put(kCode, {
                 addiu(t0, zero, 10), addiu(v0, zero, 0),
                 addu(v0, v0, t0),     // loop:
                 bne(t0, at, -2),      //   (at = 1) back to loop
                 addiu(t0, t0, -1),    //   delay slot: always runs
                 jr(ra), addiu(v1, zero, 42), // delay slot of the return
             });
  ctx.r[at] = 1;
  run();
  EXPECT_EQ(ctx.r[v0], 55u);
  EXPECT_EQ(ctx.r[t0], 0u);
  EXPECT_EQ(ctx.r[v1], 42u);
}

TEST_F(InterpTest, BranchConditionReadBeforeDelaySlot) {
  // The delay slot changes the register the branch tests: the branch still
  // sees the old value.
  put(kCode, {
                 addiu(t0, zero, 0),
                 beq(t0, zero, 2), addiu(t0, zero, 5), // taken although t0 becomes 5
                 addiu(v0, zero, 1),                    // skipped
                 jr(ra), nop,
                 // target:
             });
  // beq at +4: target = +4 + 4 + 2*4 = +16 (the jr)
  run();
  EXPECT_EQ(ctx.r[v0], 0u);
  EXPECT_EQ(ctx.r[t0], 5u);
}

TEST_F(InterpTest, LoadDelaySlot) {
  mem->write32(kData, 0xCAFEBABEu);
  ctx.r[a0] = kData;
  ctx.r[t0] = 7;
  put(kCode, {
                 lw(t0, 0, a0), addu(v0, t0, zero), // reads the old t0
                 addu(v1, t0, zero),                // the new one
                 lw(t1, 0, a0), lw(t1, 0, a0),      // back to back: fine
                 lb(t2, 3, a0), lhu(t3, 0, a0),     // sign / zero extension
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[v0], 7u);
  EXPECT_EQ(ctx.r[v1], 0xCAFEBABEu);
  EXPECT_EQ(ctx.r[t0], 0xCAFEBABEu);
  EXPECT_EQ(ctx.r[t1], 0xCAFEBABEu);
  EXPECT_EQ(ctx.r[t2], 0xFFFFFFCAu);
  EXPECT_EQ(ctx.r[t3], 0xBABEu);
}

// psx-spx "Caution - Load Delay": LWL/LWR and coprocessor reads have the same
// delay as LW, and one load may follow another.
TEST_F(InterpTest, LoadDelayOfLwrAndCoprocessorReads) {
  mem->write32(kData, 0x11223344u);
  ctx.r[a0] = kData;
  ctx.r[t0] = ctx.r[t1] = ctx.r[t2] = ctx.r[t3] = 7;
  ctx.cop0[7] = 0x55;
  ps1::GTE::writeData(&ctx, 24, 0x66);    // MAC0
  ps1::GTE::writeControl(&ctx, 24, 0x77); // OFX
  put(kCode, {
                 lwr(t0, 0, a0), addu(v0, t0, zero),
                 mfc0(t1, 7), addu(v1, t1, zero),
                 mfc2(t2, 24), addu(a1, t2, zero),
                 cfc2(t3, 24), addu(a2, t3, zero),
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[v0], 7u);
  EXPECT_EQ(ctx.r[v1], 7u);
  EXPECT_EQ(ctx.r[a1], 7u);
  EXPECT_EQ(ctx.r[a2], 7u);
  EXPECT_EQ(ctx.r[t0], 0x11223344u);
  EXPECT_EQ(ctx.r[t1], 0x55u);
  EXPECT_EQ(ctx.r[t2], 0x66u);
  EXPECT_EQ(ctx.r[t3], 0x77u);
}

// The second of a pair still has the old base, and merges into the first's value.
TEST_F(InterpTest, UnalignedLoadIntoItsOwnBase) {
  mem->write32(kData, 0x44332211u);
  mem->write32(kData + 4, 0x88776655u);
  ctx.r[t0] = ctx.r[t1] = kData;
  put(kCode, {
                 lwl(t0, 4, t0), lwr(t0, 1, t0), nop,
                 lwr(t1, 1, t1), lwl(t1, 4, t1), nop,
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[t0], 0x55443322u);
  EXPECT_EQ(ctx.r[t1], 0x55443322u);
}

TEST_F(InterpTest, LoadDelayOfALoadInADelaySlot) {
  mem->write32(kData, kData + 8);
  mem->write32(kData + 4, 0xAAAAu);
  ctx.r[a0] = kData;
  ctx.r[t0] = kData + 4;
  ctx.r[t1] = 7;
  put(kCode, {
                 lw(t0, 0, a0),      // t0 = kData + 8, one instruction later
                 lw(t1, 0, t0),      // still from kData + 4
                 addu(v0, t1, t0),   // the old t1, the new t0
                 addu(v1, t1, zero), // the new t1
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[v0], kData + 8 + 7);
  EXPECT_EQ(ctx.r[v1], 0xAAAAu);
}

// psx-spx "COP0 Register Summary" and "cop0r15 - PRID".
TEST_F(InterpTest, ReadOnlyCop0Registers) {
  ctx.cop0[13] = 0x400;
  ctx.cop0[14] = 0x80012345u;
  ctx.r[a0] = 0xFFFFFFFFu;
  put(kCode, {
                 mfc0(v0, 15), mtc0(a0, 13), mtc0(a0, 14), mtc0(a0, 15),
                 mfc0(v1, 15), jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[v0], 2u);
  EXPECT_EQ(ctx.r[v1], 2u);
  EXPECT_EQ(ctx.cop0[13], 0x700u) << "only the software interrupt bits";
  EXPECT_EQ(ctx.cop0[14], 0x80012345u);
}

// ps1-tests cpu/io-access-bitwidth: SB and SH put the whole register on the bus.
TEST_F(InterpTest, NarrowStoresGiveIoTheWholeRegister) {
  ps1::DMA dma;
  mem->setDMA(&dma);
  ctx.r[a0] = 0x1F801080u; // DMA0 MADR
  ctx.r[a1] = 0x12345678u;
  put(kCode, {
                 sb(a1, 0, a0), lw(v0, 0, a0), sw(zero, 0, a0),
                 sh(a1, 0, a0), lw(v1, 0, a0),
                 lui(t0, 0x8010), sb(a1, 0, t0), lw(t1, 0, t0), // RAM: the byte
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[v0], 0x345678u);
  EXPECT_EQ(ctx.r[v1], 0x345678u);
  EXPECT_EQ(ctx.r[t1], 0x78u);
}

TEST_F(InterpTest, UnalignedLoadsAndStores) {
  mem->write32(kData, 0x44332211u);
  mem->write32(kData + 4, 0x88776655u);
  ctx.r[a0] = kData;
  ctx.r[a1] = 0xAABBCCDDu;
  put(kCode, {
                 lwr(t0, 1, a0), lwl(t0, 4, a0), // unaligned word at +1
                 swr(a1, 9, a0), swl(a1, 12, a0), // unaligned store at +9
                 sb(a1, 16, a0),
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[t0], 0x55443322u);
  EXPECT_EQ(mem->read32(kData + 8) >> 8, 0xBBCCDDu);
  EXPECT_EQ(mem->read32(kData + 12) & 0xFFu, 0xAAu);
  EXPECT_EQ(mem->read8(kData + 16), 0xDDu);
}

TEST_F(InterpTest, CallsAndReturnAddress) {
  const uint32_t sub = kCode + 0x100;
  put(sub, {jr(ra), addiu(v0, a0, 1)});
  put(kCode, {
                 addiu(sp, sp, -8), sw(ra, 4, sp),
                 jal(sub), addiu(a0, zero, 41), // v0 = 42
                 addu(s0, v0, zero),
                 lui(t0, static_cast<int32_t>(sub >> 16)), ori(t0, t0, static_cast<int32_t>(sub & 0xFFFF)),
                 jalr(ra, t0), addiu(a0, zero, 9), // v0 = 10
                 lw(ra, 4, sp), addiu(sp, sp, 8),
                 jr(ra), nop,
             });
  ctx.r[ra] = 0x12345678u;
  run();
  EXPECT_EQ(ctx.r[s0], 42u);
  EXPECT_EQ(ctx.r[v0], 10u);
  EXPECT_EQ(ctx.r[ra], 0x12345678u) << "call() puts $ra back";
  EXPECT_EQ(ctx.r[sp], 0x801FFF00u);
}

TEST_F(InterpTest, BranchAndLinkAlwaysLinks) {
  ctx.r[a0] = 1; // not negative: not taken, but $ra is still written
  put(kCode, {
                 addu(s0, ra, zero),
                 bltzal(a0, 4), nop,
                 addu(v0, ra, zero),
                 jr(s0), nop,
             });
  run();
  EXPECT_EQ(ctx.r[v0], kCode + 12);
}

TEST_F(InterpTest, CacheReusesBlocks) {
  put(kCode, {jr(ra), addiu(v0, v0, 1)});
  ctx.r[v0] = 0;
  for (int i = 0; i < 10; ++i)
    run();
  EXPECT_EQ(ctx.r[v0], 10u);
  EXPECT_EQ(interp.stats().compiled, 1u);
  EXPECT_EQ(interp.stats().blocks, 10u);
}

TEST_F(InterpTest, StoreIntoCodeInvalidates) {
  // f() returns 1; main() calls f, rewrites f's delay slot to return 2,
  // calls f again.
  const uint32_t f = kCode + 0x200;
  put(f, {jr(ra), addiu(v0, zero, 1)});
  const uint32_t newWord = addiu(v0, zero, 2);
  put(kCode, {
                 addiu(sp, sp, -8), sw(ra, 4, sp),
                 jal(f), nop, addu(s0, v0, zero),
                 lui(t0, static_cast<int32_t>((f + 4) >> 16)), ori(t0, t0, static_cast<int32_t>((f + 4) & 0xFFFF)),
                 lui(t1, static_cast<int32_t>(newWord >> 16)), ori(t1, t1, static_cast<int32_t>(newWord & 0xFFFF)),
                 sw(t1, 0, t0),
                 jal(f), nop, addu(s1, v0, zero),
                 lw(ra, 4, sp), addiu(sp, sp, 8),
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[s0], 1u);
  EXPECT_EQ(ctx.r[s1], 2u);
  EXPECT_GE(interp.stats().invalidated, 1u);
}

TEST_F(InterpTest, DataStoreNextToCodeKeepsOtherBlocks) {
  // A store to data in the same page as code, outside every block, drops nothing.
  put(kCode, {sw(zero, 0x40, a0), jr(ra), nop});
  ctx.r[a0] = kCode;
  run();
  run();
  EXPECT_EQ(interp.stats().invalidated, 0u);
  EXPECT_EQ(interp.stats().compiled, 1u);
}

TEST_F(InterpTest, ExternalWriteInvalidates) {
  put(kCode, {jr(ra), addiu(v0, zero, 1)});
  run();
  EXPECT_EQ(ctx.r[v0], 1u);
  // An overlay load (DMA) replaces the code without a CPU store.
  mem->write32(kCode + 4, addiu(v0, zero, 3));
  interp.noteExternalWrite(kCode & 0x1FFFFF, 8);
  run();
  EXPECT_EQ(ctx.r[v0], 3u);
}

namespace {
int g_hleCalls = 0;
int g_entryCalls = 0;
void testHle(recomp_context *ctx) {
  ++g_hleCalls;
  ctx->r[2] = ctx->r[4] * 2;
}
void testEntry(recomp_context *ctx) {
  ++g_entryCalls;
  ctx->r[4] = 0xDEAD; // an entry hook only observes: put back afterwards
}
} // namespace

TEST_F(InterpTest, HleFunctionReplacesGuestCode) {
  psyq_register("interp_test_hle", testHle);
  const uint32_t hle = kCode + 0x300;
  put(hle, {0xFFFFFFFFu, 0xFFFFFFFFu}); // never run
  interp.addHle(hle, "interp_test_hle");
  put(kCode, {
                 addiu(sp, sp, -8), sw(ra, 4, sp),
                 jal(hle), addiu(a0, zero, 21),
                 lw(ra, 4, sp), addiu(sp, sp, 8),
                 jr(ra), nop,
             });
  g_hleCalls = 0;
  run();
  EXPECT_EQ(g_hleCalls, 1);
  EXPECT_EQ(ctx.r[v0], 42u);
  EXPECT_EQ(interp.stats().hleCalls, 1u);
}

TEST_F(InterpTest, EntryHookFiresOnCallNotOnLoopBackEdge) {
  psyq_register_entry_hook("interp_test_entry", testEntry);
  const uint32_t f = kCode + 0x400;
  // f: a loop whose back edge targets f's first instruction (3 iterations).
  put(f, {
             addiu(a1, a1, -1),
             bne(a1, zero, -2), nop,
             jr(ra), nop,
         });
  interp.addEntryHook(f, "interp_test_entry");
  put(kCode, {
                 addiu(sp, sp, -8), sw(ra, 4, sp),
                 addiu(a1, zero, 3), jal(f), addiu(a0, zero, 5),
                 lw(ra, 4, sp), addiu(sp, sp, 8),
                 jr(ra), nop,
             });
  g_entryCalls = 0;
  run();
  EXPECT_EQ(g_entryCalls, 1);
  EXPECT_EQ(ctx.r[a0], 5u);
  EXPECT_EQ(ctx.r[a1], 0u);
}

TEST_F(InterpTest, HookAddressSplitsBlocks) {
  // Falling through into a hooked address still fires it.
  psyq_register_entry_hook("interp_test_entry", testEntry);
  put(kCode, {addiu(v0, zero, 1), addiu(v0, v0, 1), jr(ra), nop});
  interp.addEntryHook(kCode + 4, "interp_test_entry");
  g_entryCalls = 0;
  run();
  EXPECT_EQ(g_entryCalls, 1);
  EXPECT_EQ(ctx.r[v0], 2u);
}

TEST_F(InterpTest, FlaggedPatchSwitchesAtRunTime) {
  const uint32_t orig = addiu(v0, zero, 1), repl = addiu(v0, zero, 2);
  put(kCode, {orig, jr(ra), nop});
  interp.addPatch(kCode, orig, repl, "interp_test_flag");
  recomp_set_flag("interp_test_flag", false);
  run();
  EXPECT_EQ(ctx.r[v0], 1u);
  recomp_set_flag("interp_test_flag", true);
  run();
  EXPECT_EQ(ctx.r[v0], 2u);
  recomp_set_flag("interp_test_flag", false);
}

TEST_F(InterpTest, PlainPatchReplacesWord) {
  const uint32_t orig = addiu(v0, zero, 1), repl = addiu(v0, zero, 7);
  put(kCode, {orig, jr(ra), nop});
  interp.addPatch(kCode, orig, repl, "");
  run();
  EXPECT_EQ(ctx.r[v0], 7u);
  EXPECT_EQ(mem->read32(kCode), orig) << "RAM keeps the original word";
}

TEST_F(InterpTest, NullAndBiosTargetsReturnToCaller) {
  // jalr to 0 is a no-op call (the null guard in Interpreter::call); a jump to the
  // B0 vector without a BIOS attached returns too.
  put(kCode, {
                 addiu(sp, sp, -8), sw(ra, 4, sp),
                 jalr(ra, zero), nop,
                 addiu(t0, zero, 0xB0), jalr(ra, t0), addiu(t1, zero, 0x17),
                 addiu(v0, zero, 9),
                 lw(ra, 4, sp), addiu(sp, sp, 8),
                 jr(ra), nop,
             });
  run();
  EXPECT_EQ(ctx.r[v0], 9u);
}

TEST_F(InterpTest, NestedCallsFromAJump) {
  // j (tail call) into another function that returns to the original caller.
  const uint32_t g = kCode + 0x500;
  put(g, {jr(ra), addiu(v0, zero, 77)});
  put(kCode, {j(g), nop});
  run();
  EXPECT_EQ(ctx.r[v0], 77u);
}

// Throughput on a typical mix (ALU, loads, stores, a short loop). Off by
// default: --gtest_also_run_disabled_tests --gtest_filter=*Throughput*
TEST_F(InterpTest, DISABLED_Throughput) {
  ctx.r[a0] = kData;
  put(kCode, {
                 lui(t0, 0x0100),                                 // 16M iterations
                 lw(t1, 0, a0), addiu(t2, t1, 3), sll(t3, t2, 2), // loop:
                 addu(v0, v0, t3), sw(v0, 4, a0), lw(t1, 4, a0),
                 andi_(t2, t1, 0xFF), slt(v1, t2, t3),
                 addiu(t0, t0, -1),
                 bne(t0, zero, -10), addiu(a1, a1, 1),
                 jr(ra), nop,
             });
  const auto t0w = std::chrono::steady_clock::now();
  run();
  const double secs =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0w).count();
  const double mips = static_cast<double>(interp.stats().instructions) / secs / 1e6;
  std::printf("[bench] %.0f M instructions in %.2f s: %.0f MIPS\n",
              static_cast<double>(interp.stats().instructions) / 1e6, secs, mips);
  EXPECT_EQ(ctx.r[a1], 0x01000000u);
}

// Calls and the scratchpad: a loop calling a leaf that reads and writes
// 0x1F800000 (VS keeps hot data there), returning by jr ra. Off by default.
TEST_F(InterpTest, DISABLED_ThroughputCalls) {
  const uint32_t leaf = kCode + 0x100;
  put(leaf, {lui(t1, 0x1F80), lw(t2, 0, t1), addu(t2, t2, a0), sw(t2, 0, t1),
             lhu(t3, 4, t1), sll(t3, t3, 1), jr(ra), sw(t3, 8, t1)});
  put(kCode, {
                 addiu(sp, sp, -8), sw(ra, 4, sp),
                 lui(t0, 0x0080),                     // 8M calls
                 jal(leaf), addiu(a0, a0, 1),         // loop:
                 addiu(t0, t0, -1),
                 bne(t0, zero, -4), nop,
                 lw(ra, 4, sp), addiu(sp, sp, 8),
                 jr(ra), nop,
             });
  const auto t0w = std::chrono::steady_clock::now();
  run();
  const double secs =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0w).count();
  const double mips = static_cast<double>(interp.stats().instructions) / secs / 1e6;
  std::printf("[bench-calls] %.0f M instructions in %.2f s: %.0f MIPS\n",
              static_cast<double>(interp.stats().instructions) / 1e6, secs, mips);
  EXPECT_EQ(ctx.r[a0], 0x00800000u);
}

TEST_F(InterpTest, BreakThrows) {
  put(kCode, {R(0x0D, 0, 0, 0), jr(ra), nop});
  EXPECT_THROW(run(), ps1::CpuException);
  EXPECT_EQ(ctx.pc, kCode);
  // The interpreter is usable afterwards.
  put(kCode + 0x40, {jr(ra), addiu(v0, zero, 5)});
  run(kCode + 0x40);
  EXPECT_EQ(ctx.r[v0], 5u);
}

TEST_F(InterpTest, StoreToWatchedWordGoesThroughMemory) {
  // The RAM fast path must not skip the BIOS's write watchpoint.
  uint32_t seen = 0;
  mem->setWriteWatchpoint(kData + 8, [&](uint32_t v) { seen = v; });
  ctx.r[a0] = kData;
  put(kCode, {addiu(t0, zero, 0x55), sw(t0, 8, a0), sw(t0, 12, a0), jr(ra), nop});
  run();
  EXPECT_EQ(seen, 0x55u);
  EXPECT_EQ(mem->read32(kData + 12), 0x55u);
}

