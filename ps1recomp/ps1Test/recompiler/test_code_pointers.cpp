// Function entries found through code pointers in a module's data
// (findCodePointerEntries).
//
// Ground truth is Vagrant Story's BATTLE.PRG: 0x800E387C loads a handler from
// the table at 0x800F1760 and calls it with `jalr`. The handlers (0x800E3EAC,
// 0x800E3FF4, 0x800E40F0) are hand-written asm that no `jal` names and that
// share tail blocks with each other, so 0x800E3FF4 reached the dispatcher as
// an unknown address and the call was dropped.
//
// Each test is a small synthetic module: code in [kBase, kDataLo), data after.

#include <gtest/gtest.h>
#include <ps1recomp/code_pointers.h>

#include <algorithm>
#include <map>
#include <string>

using namespace ps1recomp;

namespace {

constexpr uint32_t kBase = 0x80100000;
constexpr uint32_t kDataLo = kBase + 0x400;
constexpr uint32_t kEnd = kBase + 0x500;

constexpr uint8_t ZERO = 0, AT = 1, V0 = 2, V1 = 3, A0 = 4, SP = 29, RA = 31;

constexpr uint32_t iType(uint32_t op, uint8_t rs, uint8_t rt, uint16_t imm) {
  return (op << 26) | (static_cast<uint32_t>(rs) << 21) |
         (static_cast<uint32_t>(rt) << 16) | imm;
}
constexpr uint32_t addiu(uint8_t rt, uint8_t rs, int16_t imm) {
  return iType(0x09, rs, rt, static_cast<uint16_t>(imm));
}
constexpr uint32_t sltiu(uint8_t rt, uint8_t rs, uint16_t imm) { return iType(0x0B, rs, rt, imm); }
constexpr uint32_t lui(uint8_t rt, uint16_t imm) { return iType(0x0F, 0, rt, imm); }
constexpr uint32_t lw(uint8_t rt, uint8_t base, int16_t off) {
  return iType(0x23, base, rt, static_cast<uint16_t>(off));
}
constexpr uint32_t sll(uint8_t rd, uint8_t rt, uint8_t sa) {
  return (static_cast<uint32_t>(rt) << 16) | (static_cast<uint32_t>(rd) << 11) |
         (static_cast<uint32_t>(sa) << 6);
}
constexpr uint32_t addu(uint8_t rd, uint8_t rs, uint8_t rt) {
  return (static_cast<uint32_t>(rs) << 21) | (static_cast<uint32_t>(rt) << 16) |
         (static_cast<uint32_t>(rd) << 11) | 0x21u;
}
constexpr uint32_t jr(uint8_t rs) { return (static_cast<uint32_t>(rs) << 21) | 0x08u; }
constexpr uint32_t kNop = 0;
constexpr uint32_t kJrRa = jr(RA);
constexpr uint32_t kInvalid = 0xFC000000u; // opcode 0x3F: not an R3000A instruction

class Module {
public:
  /// Places `words` at `addr`, returns the address after them.
  uint32_t put(uint32_t addr, std::initializer_list<uint32_t> words) {
    for (uint32_t w : words) {
      mem_[addr] = w;
      addr += 4;
    }
    return addr;
  }
  uint32_t &at(uint32_t addr) { return mem_[addr]; }

  // Branch / jump words need the address they sit at.
  static uint32_t branch(uint32_t op, uint8_t rs, uint8_t rt, uint32_t pc, uint32_t target) {
    const int32_t off = (static_cast<int32_t>(target) - static_cast<int32_t>(pc + 4)) / 4;
    return iType(op, rs, rt, static_cast<uint16_t>(off));
  }
  static uint32_t beq(uint8_t rs, uint8_t rt, uint32_t pc, uint32_t t) { return branch(0x04, rs, rt, pc, t); }
  static uint32_t bne(uint8_t rs, uint8_t rt, uint32_t pc, uint32_t t) { return branch(0x05, rs, rt, pc, t); }
  static uint32_t b(uint32_t pc, uint32_t t) { return branch(0x01, 0, 1, pc, t); } // bgez $zero
  static uint32_t j(uint32_t t) { return (0x02u << 26) | ((t >> 2) & 0x03FFFFFFu); }

  CodePointerScanResult scan(std::vector<uint32_t> funcs,
                             std::vector<std::pair<uint32_t, uint32_t>> noSplit = {}) const {
    CodePointerScanInput in;
    in.imageLo = kBase;
    in.imageHi = kEnd;
    in.codeRanges = {{kBase, kDataLo}};
    in.noSplit = std::move(noSplit);
    in.readWord = [this](uint32_t a, uint32_t &w) {
      if (a < kBase || a + 4 > kEnd)
        return false;
      auto it = mem_.find(a);
      w = it == mem_.end() ? 0u : it->second;
      return true;
    };
    return findCodePointerEntries(in, funcs);
  }

private:
  std::map<uint32_t, uint32_t> mem_;
};

std::string reasonFor(const CodePointerScanResult &r, uint32_t addr) {
  for (const auto &[a, why] : r.rejected)
    if (a == addr)
      return why;
  return {};
}

// A small leaf with a frame: `addiu sp,-8; nop; jr ra; addiu sp,8`.
uint32_t frameLeaf(Module &m, uint32_t at) {
  return m.put(at, {addiu(SP, SP, -8), kNop, kJrRa, addiu(SP, SP, 8)});
}

} // namespace

TEST(CodePointers, FunctionOnlyInAPointerTableBecomesAnEntry) {
  Module m;
  const uint32_t f0 = kBase, f1 = frameLeaf(m, f0);
  const uint32_t f2 = frameLeaf(m, f1);
  frameLeaf(m, f2);
  m.put(kDataLo, {f1, f2}); // the handler table
  auto r = m.scan({f0});
  EXPECT_EQ(r.entries, (std::vector<uint32_t>{f1, f2}));
  EXPECT_TRUE(r.tails.empty());
  EXPECT_TRUE(r.rejected.empty());
  EXPECT_EQ(r.pointerWords, 2u);
}

TEST(CodePointers, LeafWithoutAFrameAfterAnUnconditionalBranchIsAnEntry) {
  // BATTLE 0x800E3C3C: `lui v1; b shared; ori v1` right after another one.
  Module m;
  const uint32_t f0 = kBase;
  uint32_t a = m.put(f0, {kNop, kJrRa, kNop});
  const uint32_t f1 = a;
  a = m.put(a, {addiu(V1, ZERO, 1), kJrRa, kNop});
  m.put(kDataLo, {f1});
  EXPECT_EQ(m.scan({f0}).entries, (std::vector<uint32_t>{f1}));
}

TEST(CodePointers, ZeroPaddingAfterTheReturnIsAllowed) {
  Module m;
  const uint32_t f0 = kBase;
  m.put(f0, {addiu(V0, ZERO, 1), kJrRa}); // delay-slot nop, then padding
  const uint32_t f1 = f0 + 0x10;
  frameLeaf(m, f1);
  m.put(kDataLo, {f1});
  EXPECT_EQ(m.scan({f0}).entries, (std::vector<uint32_t>{f1}));
}

TEST(CodePointers, PointersInsideCodeAreNotScanned) {
  Module m;
  const uint32_t f0 = kBase, f1 = frameLeaf(m, f0);
  frameLeaf(m, f1);
  m.put(f1 + 0x40, {f1}); // a word in the code range
  auto r = m.scan({f0});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_EQ(r.pointerWords, 0u);
}

TEST(CodePointers, KnownEntriesAndPointersOutsideTheCodeAreIgnored) {
  Module m;
  const uint32_t f0 = kBase;
  frameLeaf(m, f0);
  m.put(kDataLo, {f0, kDataLo + 0x10, 0x80010000u, f0 + 2});
  auto r = m.scan({f0});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_TRUE(r.rejected.empty());
}

TEST(CodePointers, AddressInTheMiddleOfStraightLineCodeIsRejected) {
  Module m;
  const uint32_t f0 = kBase;
  m.put(f0, {addiu(SP, SP, -8), addiu(V0, ZERO, 1), addiu(V0, V0, 1), kJrRa,
             addiu(SP, SP, 8)});
  m.put(kDataLo, {f0 + 8});
  auto r = m.scan({f0});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_EQ(reasonFor(r, f0 + 8), "not at a function boundary");
}

TEST(CodePointers, DelaySlotOfAReturnIsNotABoundary) {
  Module m;
  const uint32_t f0 = kBase;
  m.put(f0, {addiu(V0, ZERO, 1), kJrRa, addiu(V0, ZERO, 2), kNop});
  m.put(kDataLo, {f0 + 8});
  EXPECT_EQ(reasonFor(m.scan({f0}), f0 + 8), "not at a function boundary");
}

TEST(CodePointers, ReturnSiteOfACallIsNotABoundary) {
  Module m;
  const uint32_t f0 = kBase;
  m.put(f0, {(0x03u << 26) | (0x80010000u >> 2 & 0x03FFFFFFu), kNop, // jal; nop
             addiu(V0, ZERO, 1), kJrRa, kNop});
  m.put(kDataLo, {f0 + 8});
  EXPECT_EQ(reasonFor(m.scan({f0}), f0 + 8), "not at a function boundary");
}

TEST(CodePointers, DataThatDoesNotDecodeIsRejected) {
  Module m;
  const uint32_t f0 = kBase;
  uint32_t a = m.put(f0, {kNop, kJrRa, kNop});
  m.put(a, {kInvalid, kJrRa, kNop});
  m.put(kDataLo, {a});
  EXPECT_EQ(reasonFor(m.scan({f0}), a), "does not decode as code");
}

TEST(CodePointers, SwitchCaseLabelsInRodataAreNotEntries) {
  // A switch whose every case returns: each case label follows `jr ra` +
  // delay slot, so only the table detector tells it from a handler table.
  Module m;
  const uint32_t f0 = kBase, table = kDataLo + 0x20;
  uint32_t a = m.put(f0, {
      sltiu(AT, A0, 3),
      0, // beq at, zero, default (patched below)
      kNop,
      lui(V1, static_cast<uint16_t>(table >> 16)),
      addiu(V1, V1, static_cast<int16_t>(table & 0xFFFF)),
      sll(V0, A0, 2),
      addu(V0, V0, V1),
      lw(V0, V0, 0),
      kNop,
      jr(V0),
      kNop,
  });
  const uint32_t c0 = a;
  a = m.put(a, {addiu(V0, ZERO, 10), kJrRa, kNop});
  const uint32_t c1 = a;
  a = m.put(a, {addiu(V0, ZERO, 11), kJrRa, kNop});
  const uint32_t c2 = a;
  a = m.put(a, {addiu(V0, ZERO, 12), kJrRa, kNop});
  const uint32_t dflt = a;
  m.put(a, {addiu(V0, ZERO, 0), kJrRa, kNop});
  m.at(f0 + 4) = Module::beq(AT, ZERO, f0 + 4, dflt);
  m.put(table, {c0, c1, c2});
  auto r = m.scan({f0});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_EQ(reasonFor(r, c0), kCodePointerSwitchCase);
  EXPECT_EQ(reasonFor(r, c1), kCodePointerSwitchCase);
  EXPECT_EQ(reasonFor(r, c2), kCodePointerSwitchCase);
}

TEST(CodePointers, BranchIntoASharedTailMakesTheTailAnEntryToo) {
  // The BATTLE 0x800E3EAC / 0x800E3FF4 shape: the second handler finishes in
  // the first one's tail, which the first reaches by falling through.
  Module m;
  const uint32_t h0 = kBase;
  uint32_t a = m.put(h0, {addiu(SP, SP, -8), addiu(V0, ZERO, 1)});
  const uint32_t tail = a;
  a = m.put(a, {addiu(V0, V0, 1), kJrRa, addiu(SP, SP, 8)});
  const uint32_t h1 = a;
  a = m.put(a, {addiu(SP, SP, -8), addiu(V0, ZERO, 2)});
  m.put(a, {Module::beq(V0, ZERO, a, tail), kNop, kJrRa, addiu(SP, SP, 8)});
  m.put(kDataLo, {h0, h1});
  auto r = m.scan({});
  EXPECT_EQ(r.entries, (std::vector<uint32_t>{h0, h1}));
  EXPECT_EQ(r.tails, (std::vector<uint32_t>{tail}));
}

TEST(CodePointers, SharedBlockInAConditionalDelaySlotTakesTheNextWordToo) {
  // BATTLE 0x800E4084 is the delay slot of `beq` at 0x800E4080 and a branch
  // target from another handler. The piece before it keeps the delay slot
  // and runs on at 0x800E4088 when the branch is not taken, so that word has
  // to be an entry as well.
  Module m;
  const uint32_t h0 = kBase;
  uint32_t a = m.put(h0, {addiu(SP, SP, -8)});
  const uint32_t br = a, slot = br + 4, after = slot + 4;
  a = m.put(a, {0, addiu(V0, V0, 1), addiu(V0, V0, 2), kJrRa, addiu(SP, SP, 8)});
  m.at(br) = Module::beq(V0, ZERO, br, h0); // stays in h0's piece
  const uint32_t h1 = a;
  a = m.put(a, {addiu(SP, SP, -8)});
  m.put(a, {Module::b(a, slot), kNop});
  m.put(kDataLo, {h1});
  auto r = m.scan({h0});
  EXPECT_EQ(r.entries, (std::vector<uint32_t>{h1}));
  EXPECT_EQ(r.tails, (std::vector<uint32_t>{slot, after}));
}

TEST(CodePointers, BranchIntoTheDelaySlotBeforeABoundaryRejectsIt) {
  // Reached by a branch, the delay slot of the `jr` before f1 used to run on
  // into f1; split there, it would end at the slot instead.
  Module m;
  const uint32_t f0 = kBase, slot = f0 + 0x10, f1 = f0 + 0x14;
  m.put(f0, {addiu(SP, SP, -8), 0, kNop, kJrRa, addiu(SP, SP, 8)});
  m.at(f0 + 4) = Module::bne(A0, ZERO, f0 + 4, slot);
  m.put(f1, {addiu(V0, ZERO, 1), kJrRa, kNop});
  m.put(kDataLo, {f1});
  auto r = m.scan({f0});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_NE(reasonFor(r, f1).find("delay slot"), std::string::npos) << reasonFor(r, f1);
}

TEST(CodePointers, SplitBetweenASwitchAndItsSetupIsRejected) {
  // The table base and index are set up before a `b` over a block that a
  // pointer names; the `lw`/`jr` after it would lose its setup in its piece.
  Module m;
  const uint32_t f0 = kBase, table = kDataLo + 0x40;
  uint32_t a = m.put(f0, {
      sltiu(AT, A0, 2),
      0, // beq at, zero, default
      kNop,
      lui(V1, static_cast<uint16_t>(table >> 16)),
      addiu(V1, V1, static_cast<int16_t>(table & 0xFFFF)),
      sll(V0, A0, 2),
      addu(V0, V0, V1),
      0, // b sw
      kNop,
  });
  const uint32_t blk = a;
  a = m.put(a, {addiu(V0, ZERO, 7), kJrRa, kNop});
  const uint32_t sw = a;
  a = m.put(a, {lw(V0, V0, 0), kNop, jr(V0), kNop});
  const uint32_t c0 = a;
  a = m.put(a, {addiu(V0, ZERO, 10), kJrRa, kNop});
  const uint32_t c1 = a;
  a = m.put(a, {addiu(V0, ZERO, 11), kJrRa, kNop});
  const uint32_t dflt = a;
  m.put(a, {addiu(V0, ZERO, 0), kJrRa, kNop});
  m.at(f0 + 4) = Module::beq(AT, ZERO, f0 + 4, dflt);
  m.at(blk - 8) = Module::b(blk - 8, sw);
  m.put(table, {c0, c1});
  m.put(kDataLo, {blk});
  auto r = m.scan({f0});
  ASSERT_EQ(reasonFor(r, c0), kCodePointerSwitchCase); // the whole function resolves
  EXPECT_TRUE(r.entries.empty());
  EXPECT_TRUE(r.tails.empty());
  EXPECT_NE(reasonFor(r, blk).find("resolves to"), std::string::npos) << reasonFor(r, blk);
}

TEST(CodePointers, SplittingALoopInTwoIsRejected) {
  // f1 is pointed to, but it closes a loop that starts in f0: as separate
  // functions each iteration would be a nested host call.
  Module m;
  const uint32_t f0 = kBase, loop = f0 + 4, f1 = f0 + 0x10;
  m.put(f0, {addiu(SP, SP, -8), addiu(A0, A0, -1), Module::j(f1), kNop});
  m.put(f1, {Module::bne(A0, ZERO, f1, loop), kNop, kJrRa, addiu(SP, SP, 8)});
  m.put(kDataLo, {f1});
  auto r = m.scan({f0});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_TRUE(r.tails.empty());
  EXPECT_NE(reasonFor(r, f1).find("loop"), std::string::npos) << reasonFor(r, f1);
}

TEST(CodePointers, HijackedReturnAddressStaysWithItsSetup) {
  // f0 points $ra at `resume` and leaves; `resume` must stay in f0's piece,
  // so a pointer to the block between them cannot split f0.
  Module m;
  const uint32_t f0 = kBase, mid = f0 + 0x14, resume = f0 + 0x20;
  m.put(f0, {lui(RA, static_cast<uint16_t>(resume >> 16)),
             addiu(RA, RA, static_cast<int16_t>(resume & 0xFFFF)),
             Module::j(0x80010000u), kNop, kNop});
  m.put(mid, {addiu(V0, ZERO, 1), kJrRa, kNop});
  m.put(resume, {addiu(V0, ZERO, 2), kJrRa, kNop});
  m.put(kDataLo, {mid});
  auto r = m.scan({f0});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_NE(reasonFor(r, mid).find("would cut"), std::string::npos) << reasonFor(r, mid);
}

TEST(CodePointers, ProtectedRangesAreNeverSplit) {
  Module m;
  const uint32_t f0 = kBase, f1 = frameLeaf(m, f0);
  frameLeaf(m, f1);
  m.put(kDataLo, {f1});
  auto r = m.scan({f0}, {{f0, f1 + 0x10}});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_FALSE(reasonFor(r, f1).empty());
}

TEST(CodePointers, UnresolvedIndirectJumpBlocksSplitting) {
  // `jr v0` with v0 from nowhere: it may land anywhere in f0.
  Module m;
  const uint32_t f0 = kBase;
  uint32_t a = m.put(f0, {lw(V0, A0, 0), kNop, jr(V0), kNop});
  const uint32_t f1 = a;
  frameLeaf(m, a);
  m.put(kDataLo, {f1});
  auto r = m.scan({f0});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_EQ(reasonFor(r, f1), "inside a function with an unresolved indirect jump");
}

TEST(CodePointers, BranchIntoAnotherFunctionsMiddleMakesItAnEntry) {
  // BATTLE 0x800E47E4 `bne ... 0x800E4BB4`: a branch out of one function
  // into the shared epilogue of another, which the emitter dispatches to.
  Module m;
  const uint32_t f0 = kBase;
  const uint32_t f1 = f0 + 0x40;
  const uint32_t tail = f1 + 8;
  m.put(f0, {Module::bne(V0, ZERO, f0, tail), kNop, kJrRa, kNop});
  m.put(f1, {addiu(SP, SP, -8), kNop, addiu(V0, ZERO, 1), kJrRa, addiu(SP, SP, 8)});
  auto r = m.scan({f0, f1});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_EQ(r.tails, (std::vector<uint32_t>{tail}));
}

TEST(CodePointers, JumpInDataAfterAReturnMakesNoEntry) {
  // MENUF 0x80109228: a table word that decodes as `j 0x801043C0` after the
  // last function's `jr ra` is not code and must not split another function.
  Module m;
  const uint32_t f0 = kBase;
  const uint32_t f1 = f0 + 0x40;
  m.put(f0, {addiu(SP, SP, -8), kNop, kNop, kJrRa, addiu(SP, SP, 8)});
  m.put(f1, {kNop, kJrRa, kNop, Module::j(f0 + 8), kNop});
  auto r = m.scan({f0, f1});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_TRUE(r.tails.empty());
}

TEST(CodePointers, JrThroughARaCopyDoesNotBlockSplitting) {
  // BATTLE 0x800E678C keeps $ra in $t8 and leaves with `jr $t8`: a return,
  // not a computed jump, so a branch from another function into its middle
  // (0x800E6798) may still make that point an entry.
  constexpr uint8_t T8 = 24;
  Module m;
  const uint32_t f0 = kBase;
  const uint32_t f1 = f0 + 0x40;
  const uint32_t mid = f1 + 8;
  m.put(f0, {Module::bne(V0, ZERO, f0, mid), addu(T8, RA, ZERO), kJrRa, kNop});
  m.put(f1, {addu(T8, RA, ZERO), kNop, addiu(V0, ZERO, 1), jr(T8), kNop});
  auto r = m.scan({f0, f1});
  EXPECT_EQ(r.tails, (std::vector<uint32_t>{mid}));
}

TEST(CodePointers, RaCopyOverwrittenBeforeItsJrStaysOpaque) {
  // addu t8, ra, zero ; lw t8, 0(a0) ; jr t8: a computed jump, not a return.
  constexpr uint8_t T8 = 24;
  Module m;
  const uint32_t f0 = kBase;
  const uint32_t f1 = f0 + 0x40;
  m.put(f0, {Module::bne(V0, ZERO, f0, f1 + 12), kNop, kJrRa, kNop});
  m.put(f1, {addu(T8, RA, ZERO), lw(T8, A0, 0), kNop, addiu(V0, ZERO, 1), jr(T8), kNop});
  auto r = m.scan({f0, f1});
  EXPECT_TRUE(r.tails.empty());
  EXPECT_NE(reasonFor(r, f1 + 12).find("unresolved indirect jump"), std::string::npos)
      << reasonFor(r, f1 + 12);
}

TEST(CodePointers, BranchIntoAFunctionWithAnUnresolvedJumpIsLeftAlone) {
  Module m;
  const uint32_t f0 = kBase;
  const uint32_t f1 = f0 + 0x40;
  m.put(f0, {Module::bne(V0, ZERO, f0, f1 + 8), kNop, kJrRa, kNop});
  m.put(f1, {lw(V0, A0, 0), kNop, kNop, jr(V0), kNop});
  auto r = m.scan({f0, f1});
  EXPECT_TRUE(r.entries.empty());
  EXPECT_TRUE(r.tails.empty());
}
