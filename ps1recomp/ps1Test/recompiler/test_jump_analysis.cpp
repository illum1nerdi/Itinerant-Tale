// Computed in-function jump (Duff's device) detection.
//
// Ground truth is func_80033FBC in Crash Bandicoot (SCUS-94900), the PsyQ
// memcpy: an unrolled copy loop entered partway through.  Before this
// detector the `jr` emitted a runtime dispatch on a mid-function address and
// the game aborted with `unmapped call to 0x80034048` the moment the title
// screen accepted START.

#include <gtest/gtest.h>
#include <ps1recomp/instruction_emitter.h>
#include <ps1recomp/jump_analysis.h>

#include <algorithm>
#include <map>

using namespace ps1recomp;

namespace {

// Hand-assembled MIPS words, so the test pins the encoding the detector must
// match rather than trusting a second copy of the pattern matcher.
constexpr uint32_t lui(uint8_t rt, uint16_t imm) {
  return (0x0Fu << 26) | (static_cast<uint32_t>(rt) << 16) | imm;
}
constexpr uint32_t addiu(uint8_t rt, uint8_t rs, uint16_t imm) {
  return (0x09u << 26) | (static_cast<uint32_t>(rs) << 21) |
         (static_cast<uint32_t>(rt) << 16) | imm;
}
constexpr uint32_t ori(uint8_t rt, uint8_t rs, uint16_t imm) {
  return (0x0Du << 26) | (static_cast<uint32_t>(rs) << 21) |
         (static_cast<uint32_t>(rt) << 16) | imm;
}
constexpr uint32_t sltiu(uint8_t rt, uint8_t rs, uint16_t imm) {
  return (0x0Bu << 26) | (static_cast<uint32_t>(rs) << 21) |
         (static_cast<uint32_t>(rt) << 16) | imm;
}
constexpr uint32_t sll(uint8_t rd, uint8_t rt, uint8_t sa) {
  return (static_cast<uint32_t>(rt) << 16) | (static_cast<uint32_t>(rd) << 11) |
         (static_cast<uint32_t>(sa) << 6);
}
constexpr uint32_t subu(uint8_t rd, uint8_t rs, uint8_t rt) {
  return (static_cast<uint32_t>(rs) << 21) | (static_cast<uint32_t>(rt) << 16) |
         (static_cast<uint32_t>(rd) << 11) | 0x23u;
}
constexpr uint32_t addu(uint8_t rd, uint8_t rs, uint8_t rt) {
  return (static_cast<uint32_t>(rs) << 21) | (static_cast<uint32_t>(rt) << 16) |
         (static_cast<uint32_t>(rd) << 11) | 0x21u;
}
constexpr uint32_t jr(uint8_t rs) {
  return (static_cast<uint32_t>(rs) << 21) | 0x08u;
}
constexpr uint32_t kNop = 0u;

constexpr uint32_t kFuncAddr = 0x80033FBC;

// The shape at func_80033FBC+108: base 0x80034058 is the loop tail, $a2 the
// remaining count, guarded by `sltiu $at, $a2, 9`.
std::vector<uint32_t> duffFunction(uint32_t base, bool descending) {
  std::vector<uint32_t> f((0x80034210u - kFuncAddr) / 4, kNop);
  const size_t jrIdx = (0x80034028u - kFuncAddr) / 4;
  const uint16_t lo = static_cast<uint16_t>(base & 0xFFFFu);
  f[jrIdx - 5] = sltiu(1, 6, 9);            // sltiu $at, $a2, 9
  f[jrIdx - 4] = lui(8, base >> 16);        // lui   $t0, 0x8003
  f[jrIdx - 3] = addiu(8, 8, lo);           // addiu $t0, $t0, lo
  f[jrIdx - 2] = sll(1, 6, 2);              // sll   $at, $a2, 2
  f[jrIdx - 1] = descending ? subu(8, 8, 1) // subu  $t0, $t0, $at
                            : addu(8, 8, 1);
  f[jrIdx] = jr(8);
  return f;
}

} // namespace

TEST(ComputedCodeJump, DescendingDuffDeviceResolvesToInFunctionTargets) {
  auto f = duffFunction(0x80034058u, /*descending=*/true);
  auto targets =
      detectComputedCodeJump(f, (0x80034028u - kFuncAddr) / 4, kFuncAddr);

  // sltiu bound 9 -> base - 0..8 words.
  ASSERT_EQ(targets.size(), 9u);
  EXPECT_EQ(targets.front(), 0x80034058u);
  EXPECT_EQ(targets.back(), 0x80034038u);

  // The address the game actually reached with count == 4, and the one that
  // used to abort the run.
  EXPECT_NE(std::find(targets.begin(), targets.end(), 0x80034048u),
            targets.end());
}

TEST(ComputedCodeJump, AscendingFormWalksForwardFromTheBase) {
  auto f = duffFunction(0x80034058u, /*descending=*/false);
  auto targets =
      detectComputedCodeJump(f, (0x80034028u - kFuncAddr) / 4, kFuncAddr);

  ASSERT_EQ(targets.size(), 9u);
  EXPECT_EQ(targets.front(), 0x80034058u);
  EXPECT_EQ(targets.back(), 0x80034078u);
}

// The other in-function form, at func_80037D50 in the same binary: the base
// addresses a table of `bgez $zero, ...` branches, each followed by its delay
// slot, so the index is scaled by 8 rather than 4.
TEST(ComputedCodeJump, EightByteSlotTableUsesTheShiftAsStride) {
  constexpr uint32_t kFn = 0x80037D50;
  constexpr uint32_t kBase = 0x80037ED4;
  constexpr size_t kJrIdx = (0x80037E9Cu - kFn) / 4;

  std::vector<uint32_t> f((0x8003864Cu - kFn) / 4, kNop);
  f[kJrIdx - 4] = lui(1, kBase >> 16);
  f[kJrIdx - 3] = addiu(1, 1, static_cast<uint16_t>(kBase & 0xFFFFu));
  f[kJrIdx - 2] = sll(2, 2, 3); // sll $v0, $v0, 3
  f[kJrIdx - 1] = addu(1, 1, 2);
  f[kJrIdx] = jr(1);

  auto targets = detectComputedCodeJump(f, kJrIdx, kFn);

  ASSERT_FALSE(targets.empty());
  EXPECT_EQ(targets[0], kBase);
  EXPECT_EQ(targets[1], kBase + 8); // stride 8, not 4
  EXPECT_LT(targets.back(), 0x8003864Cu);
}

// func_80033878+0x54C in the same binary. The offset is built as
// `sll $s3,$at,2; addu $s3,$s3,$at; sll $s3,$s3,1` -- x10, not the x4 the
// first shift alone reads as. With x4 the table stopped at 0x80033DD8 and the
// game dispatched 0x80033DD0, an address in the middle of the function.
TEST(ComputedCodeJump, ShiftAndAddChainGivesTheWholeStride) {
  constexpr uint32_t kFn = 0x80033878;
  constexpr uint32_t kBase = 0x80033DF8;
  constexpr size_t kJrIdx = (0x80033D8Cu - kFn) / 4;

  std::vector<uint32_t> f((0x80033EF8u - kFn) / 4, kNop);
  f[kJrIdx - 7] = sltiu(18, 1, 9);
  f[kJrIdx - 6] = lui(20, kBase >> 16);
  f[kJrIdx - 5] = addiu(20, 20, static_cast<uint16_t>(kBase & 0xFFFFu));
  f[kJrIdx - 4] = sll(19, 1, 2);   // sll  $s3, $at, 2   -> x4
  f[kJrIdx - 3] = addu(19, 19, 1); // addu $s3, $s3, $at -> x5
  f[kJrIdx - 2] = sll(19, 19, 1);  // sll  $s3, $s3, 1   -> x10
  f[kJrIdx - 1] = subu(20, 20, 19);
  f[kJrIdx] = jr(20);

  auto targets = detectComputedCodeJump(f, kJrIdx, kFn);

  // The index is masked to a multiple of 4 before scaling, so only every
  // other step lands on an instruction boundary -- the odd ones are dropped.
  EXPECT_NE(std::find(targets.begin(), targets.end(), 0x80033DD0u),
            targets.end());
  for (uint32_t t : targets)
    EXPECT_EQ(t & 3u, 0u) << std::hex << t;
  EXPECT_EQ(targets.front(), kBase);
  EXPECT_EQ(targets[1], kBase - 20);
}

TEST(ComputedCodeJump, BaseOutsideTheFunctionIsRejected) {
  // A computed address pointing at another function is a call, not a local
  // branch -- resolving it to a goto would jump across function bodies.
  auto f = duffFunction(0x80034058u, /*descending=*/true);
  auto targets = detectComputedCodeJump(f, (0x80034028u - kFuncAddr) / 4,
                                        /*funcAddr=*/0x80040000u);
  EXPECT_TRUE(targets.empty());
}

TEST(ComputedCodeJump, MissingScaledIndexIsRejected) {
  // Without `sll $rs, $ridx, 2` the value is not an unrolled-loop entry and
  // the target set cannot be enumerated.
  auto f = duffFunction(0x80034058u, /*descending=*/true);
  f[(0x80034028u - kFuncAddr) / 4 - 2] = kNop; // drop the SLL
  auto targets =
      detectComputedCodeJump(f, (0x80034028u - kFuncAddr) / 4, kFuncAddr);
  EXPECT_TRUE(targets.empty());
}

TEST(ComputedCodeJump, TableShapedJumpIsLeftToTheTableDetector) {
  // `jr` whose target came out of memory has no ADDU/SUBU producing it.
  std::vector<uint32_t> f(64, kNop);
  f[32] = jr(8);
  EXPECT_TRUE(detectComputedCodeJump(f, 32, kFuncAddr).empty());
}

// Hijacked return address
//
// Ground truth is func_80033878 in the same binary, the PsyQ decompressor.
// Its prologue stashes $s0-$ra in the scratchpad and sets $ra = 0x80033C28,
// an address inside itself.  The `jr $s4` at 0x80033EEC enters one of the
// out-of-line copy stubs at 0x80033EF8+n*32; each stub ends in `jr $ra` and
// so lands back at 0x80033C28, which is where the epilogue restores the
// scratchpad.  Emitting the `jr $s4` as dispatch-then-return skips that
// epilogue: $sp keeps the copy loop's source pointer, and $s0/$s1 keep its
// working state.  Measured: func_80029B0C entered with sp=0x801FFD98 and
// returned with sp=0x8018AF4C, after which func_80025A60 spun 91M times on
// a loop counter that came back as garbage.

namespace {
constexpr uint32_t kDecompressor = 0x80033878;
constexpr uint32_t kHijackedRa = 0x80033C28;
constexpr size_t kDecompressorLen = (0x80033EF8u - kDecompressor) / 4;

// lui $ra, hi / addiu $ra, $ra, lo, then a `jr $s4` into the copy stubs.
std::vector<uint32_t> hijackedRaFunction(uint32_t raTarget) {
  std::vector<uint32_t> f(kDecompressorLen, kNop);
  f[0] = lui(31, raTarget >> 16);
  f[1] = addiu(31, 31, static_cast<uint16_t>(raTarget & 0xFFFFu));
  f[(0x80033EECu - kDecompressor) / 4] = jr(20); // jr $s4
  return f;
}
} // namespace

TEST(HijackedReturnAddress, ConstantRaInsideTheFunctionIsReported) {
  auto targets =
      detectInternalReturnTargets(hijackedRaFunction(kHijackedRa), kDecompressor);

  ASSERT_EQ(targets.size(), 1u);
  EXPECT_EQ(targets.front(), kHijackedRa);
}

TEST(HijackedReturnAddress, RaPointingOutsideTheFunctionIsARealCall) {
  // `lui/addiu $ra` to another function is the ordinary "call this, come back
  // there" idiom -- the plain return is correct and must stay.
  auto targets = detectInternalReturnTargets(
      hijackedRaFunction(0x80041000u), kDecompressor);
  EXPECT_TRUE(targets.empty());
}

TEST(HijackedReturnAddress, FunctionWithoutARaConstantReportsNothing) {
  std::vector<uint32_t> f(kDecompressorLen, kNop);
  f[0] = lui(8, 0x8003); // $t0, not $ra
  f[1] = addiu(8, 8, 0x3C28);
  EXPECT_TRUE(detectInternalReturnTargets(f, kDecompressor).empty());
}

TEST(HijackedReturnAddress, OriBuildsTheConstantToo) {
  // BATTLE 0x800E511C: `lui ra, 0x800E; ori ra, ra, 0x513C; jr t0` walks a
  // callback list, each callback returning to the loop head.
  constexpr uint32_t kWalker = 0x800E511C;
  std::vector<uint32_t> f(16, kNop);
  f[9] = lui(31, 0x800E);
  f[11] = ori(31, 31, 0x513C);
  f[12] = jr(8);
  auto targets = detectInternalReturnTargets(f, kWalker);
  ASSERT_EQ(targets.size(), 1u);
  EXPECT_EQ(targets.front(), 0x800E513Cu);
}

TEST(HijackedReturnAddress, ABranchOutOfTheFunctionResumesToo) {
  // BATTLE 0x800E4B70: `lui ra; ori ra` to its own epilogue, then a `j` into
  // another function whose `jr $ra` comes back there.
  ps1recomp::InstructionEmitter em;
  ps1recomp::RecompFunction f;
  f.name = "func_800E4B70";
  f.address = 0x800E4B70;
  f.instructions.assign(16, kNop);
  f.instructions[0] = lui(31, 0x800E);
  f.instructions[1] = ori(31, 31, 0x4B90); // index 8
  f.instructions[2] = (0x02u << 26) | ((0x800E3600u >> 2) & 0x03FFFFFFu); // j 0x800E3600
  f.instructions[9] = jr(31);
  f.isLabelTarget.assign(f.instructions.size(), false);
  f.size = static_cast<uint32_t>(f.instructions.size() * 4);

  const std::string out = em.emitFunction(f);
  const size_t stub = out.find("L_800E3600:");
  ASSERT_NE(stub, std::string::npos) << out;
  EXPECT_NE(out.find("if (ctx->r31 == 0x800E4B90u) goto L_800E4B90;", stub),
            std::string::npos)
      << out;
}

TEST(HijackedReturnAddress, IndirectJumpResumesInsteadOfReturning) {
  ps1recomp::InstructionEmitter em;
  ps1recomp::RecompFunction f;
  f.name = "func_80033878";
  f.address = kDecompressor;
  f.instructions = hijackedRaFunction(kHijackedRa);
  f.isLabelTarget.assign(f.instructions.size(), false);
  f.size = static_cast<uint32_t>(f.instructions.size() * 4);

  const std::string out = em.emitFunction(f);

  // The stub's `jr $ra` comes back as a C++ return, so the dispatch must not
  // return with it -- it has to resume at the hijacked address.
  EXPECT_NE(out.find("if (ctx->r31 == 0x80033C28u) goto L_80033C28;"),
            std::string::npos)
      << out;

  // And that label has to be the real one at 0x80033C28, not a dispatch stub
  // synthesised by the undefined-label post-pass.
  EXPECT_EQ(out.find("recomp_dispatch(rdram, ctx, 0x80033C28)"),
            std::string::npos)
      << out;
}

TEST(HijackedReturnAddress, RaPointingElsewhereResumesThereAfterTheJump) {
  // `$ra = X; jr $s4`, X outside the function: when $s4's code returns, the
  // hardware runs X. So the jump resumes and dispatches X -- unless this
  // function was entered with $ra == X, when the host caller continues there.
  // (Until detectExternalReturnTargets this test expected a plain return.)
  ps1recomp::InstructionEmitter em;
  ps1recomp::RecompFunction f;
  f.name = "plain";
  f.address = kDecompressor;
  f.instructions = hijackedRaFunction(0x80041000u); // $ra points elsewhere
  f.isLabelTarget.assign(f.instructions.size(), false);
  f.size = static_cast<uint32_t>(f.instructions.size() * 4);

  const std::string out = em.emitFunction(f);

  // Every indirect site carries its own guest address so the dispatcher can
  // name it when a target does not resolve (the _AT suffix).
  EXPECT_NE(out.find("JUMP_INDIRECT_RESUME_AT(ctx, ctx->r20, 0x"), std::string::npos)
      << out;
  EXPECT_NE(out.find("if (ctx->r31 == 0x80041000u && _ra_in != 0x80041000u) "
                     "{ recomp_dispatch(rdram, ctx, 0x80041000u); return; }"),
            std::string::npos)
      << out;
}

// An indirect call carries its own guest address too, not just the return
// address it writes to $ra.
TEST(IndirectSite, JalrRecordsTheCallSiteAddress) {
  ps1recomp::InstructionEmitter em;
  ps1recomp::RecompFunction f;
  f.name = "callsite";
  f.address = 0x80010000u;
  // jalr $ra, $t9 ; nop ; jr $ra ; nop
  f.instructions = {0x0320F809u, 0x00000000u, 0x03E00008u, 0x00000000u};
  f.isLabelTarget.assign(f.instructions.size(), false);
  f.size = static_cast<uint32_t>(f.instructions.size() * 4);

  const std::string out = em.emitFunction(f);

  EXPECT_NE(out.find("CALL_INDIRECT_AT(ctx, ctx->r25, 0x80010000u);"),
            std::string::npos)
      << out;
}

// Computed jump through $ra
//
// Ground truth is func_80036340, one of Crash's hand-written polygon
// renderers.  It parks $sp as a data register, then picks one of several
// 128-byte blocks inside itself with
//
//   lui $ra, 0x8003 / addiu $ra, $ra, 0x64D4   ; base 0x800364D4
//   sll $sp, $at, 7 / addu $ra, $ra, $sp       ; + index * 128
//   jr  $ra
//
// Emitting that `jr $ra` as a C++ return left the function mid-body with $sp
// still holding data (0x100): CORE_Loop came back on a stack in low memory,
// and level 0x0A spun forever in an object traversal whose saved registers
// that stack kept overwriting.
namespace {
constexpr uint32_t kRenderer = 0x80036340;
constexpr uint32_t kBlockBase = 0x800364D4;
constexpr size_t kRendererLen = (0x80036BF4u - kRenderer) / 4;

std::vector<uint32_t> raComputedJumpFunction() {
  std::vector<uint32_t> f(kRendererLen, kNop);
  const size_t at = 80;
  f[at + 0] = lui(31, 0x8003);
  f[at + 1] = addiu(31, 31, 0x64D4);
  f[at + 2] = sll(29, 1, 7);
  f[at + 3] = addu(31, 31, 29);
  f[at + 4] = jr(31);
  return f;
}
} // namespace

TEST(RaComputedJump, EveryStridedBlockInsideTheFunctionIsReported) {
  auto targets = detectInternalReturnTargets(raComputedJumpFunction(), kRenderer);
  const uint32_t end = kRenderer + kRendererLen * 4;
  for (uint32_t t = kBlockBase; t < end; t += 128)
    EXPECT_NE(std::find(targets.begin(), targets.end(), t), targets.end())
        << std::hex << t;
}

TEST(RaComputedJump, JrRaJumpsInsideInsteadOfReturning) {
  ps1recomp::InstructionEmitter em;
  ps1recomp::RecompFunction f;
  f.name = "func_80036340";
  f.address = kRenderer;
  f.instructions = raComputedJumpFunction();
  f.isLabelTarget.assign(f.instructions.size(), false);
  f.size = static_cast<uint32_t>(f.instructions.size() * 4);

  const std::string out = em.emitFunction(f);
  EXPECT_NE(out.find("if (ctx->r31 == 0x80036554u) goto L_80036554;"),
            std::string::npos)
      << out;
}

// Computed in-function jump: edges of the pattern
//
// A small synthetic function: 64 words at kFn, base at kFn+0x80, index in $a2
// scaled by 4. Each test changes one thing about that shape.

namespace {
constexpr uint32_t kFn = 0x80050000;
constexpr size_t kLen = 64;
constexpr size_t kJr = 12;
constexpr uint32_t kTblBase = kFn + 0x80;

constexpr uint32_t addOp(uint8_t rd, uint8_t rs, uint8_t rt) { return addu(rd, rs, rt); }

// sltiu $at,$a2,bound ; lui $t0 ; addiu $t0 ; sll $at,$a2,2 ; <combine> ; jr $t0
std::vector<uint32_t> computedJump(uint32_t base, uint16_t bound, uint32_t combine) {
  std::vector<uint32_t> f(kLen, kNop);
  f[kJr - 5] = sltiu(1, 6, bound);
  f[kJr - 4] = lui(8, static_cast<uint16_t>(base >> 16));
  f[kJr - 3] = addiu(8, 8, static_cast<uint16_t>(base & 0xFFFFu));
  f[kJr - 2] = sll(1, 6, 2);
  f[kJr - 1] = combine;
  f[kJr] = jr(8);
  return f;
}
} // namespace

TEST(ComputedCodeJump, JrIndexOutOfRangeYieldsNothing) {
  auto f = computedJump(kTblBase, 4, addOp(8, 8, 1));

  EXPECT_TRUE(detectComputedCodeJump(f, 0, kFn).empty());
  EXPECT_TRUE(detectComputedCodeJump(f, f.size(), kFn).empty());
}

TEST(ComputedCodeJump, BaseMayBeTheSecondAdduOperand) {
  // addu $t0, $at, $t0 -- operand order is the compiler's choice.
  auto f = computedJump(kTblBase, 4, addOp(8, 1, 8));

  auto targets = detectComputedCodeJump(f, kJr, kFn);

  EXPECT_EQ(targets, (std::vector<uint32_t>{kTblBase, kTblBase + 4, kTblBase + 8,
                                            kTblBase + 12}));
}

TEST(ComputedCodeJump, SubuWithTheBaseAsSubtrahendIsRejected) {
  // scaled - base is not an address in the function.
  auto f = computedJump(kTblBase, 4, subu(8, 1, 8));

  EXPECT_TRUE(detectComputedCodeJump(f, kJr, kFn).empty());
}

TEST(ComputedCodeJump, NeitherOperandFromALuiIsRejected) {
  auto f = computedJump(kTblBase, 4, addOp(8, 9, 1)); // $t1 never loaded
  f[kJr - 4] = kNop;
  f[kJr - 3] = kNop;

  EXPECT_TRUE(detectComputedCodeJump(f, kJr, kFn).empty());
}

TEST(ComputedCodeJump, MisalignedBaseIsRejected) {
  auto f = computedJump(kTblBase + 2, 4, addOp(8, 8, 1));

  EXPECT_TRUE(detectComputedCodeJump(f, kJr, kFn).empty());
}

TEST(ComputedCodeJump, BaseAtOrPastTheFunctionEndIsRejected) {
  auto f = computedJump(kFn + kLen * 4, 4, addOp(8, 8, 1));

  EXPECT_TRUE(detectComputedCodeJump(f, kJr, kFn).empty());
}

TEST(ComputedCodeJump, UnscaledIndexIsNotAComputedJump) {
  auto f = computedJump(kTblBase, 4, addOp(8, 8, 6)); // + $a2 directly

  EXPECT_TRUE(detectComputedCodeJump(f, kJr, kFn).empty());
}

TEST(ComputedCodeJump, StrideAboveTheLimitIsRejected) {
  // sll by 9 = x512 > kJumpTableMaxStride.
  auto f = computedJump(kTblBase, 4, addOp(8, 8, 1));
  f[kJr - 2] = sll(1, 6, 9);

  EXPECT_TRUE(detectComputedCodeJump(f, kJr, kFn).empty());
}

TEST(ComputedCodeJump, MoveThroughZeroKeepsTheScale) {
  // `addu $v0, $at, $zero` and `addu $v1, $zero, $v0` are moves.
  auto f = computedJump(kTblBase, 3, addOp(8, 8, 3));
  f[kJr - 7] = sltiu(1, 6, 3);
  f[kJr - 6] = kNop;
  f[kJr - 5] = lui(8, static_cast<uint16_t>(kTblBase >> 16));
  f[kJr - 4] = sll(1, 6, 2);
  f[kJr - 3] = addOp(2, 1, 0);
  f[kJr - 2] = addOp(3, 0, 2);
  f[kJr - 1] = addOp(8, 8, 3);
  // $t0 = lui only: fold the low half into the lui by using a 64KB-aligned
  // base inside a function placed there.
  const uint32_t fn = kTblBase & 0xFFFF0000u;

  auto targets = detectComputedCodeJump(f, kJr, fn);

  EXPECT_EQ(targets, (std::vector<uint32_t>{fn, fn + 4, fn + 8}));
}

TEST(ComputedCodeJump, OutOfRangeBoundFallsBackToTheFixedWindowClippedToTheFunction) {
  // Bound 0 carries no information; the fallback window is then clipped by
  // the function end (16 words remain past the base).
  auto f = computedJump(kFn + (kLen - 16) * 4, 0, addOp(8, 8, 1));

  auto targets = detectComputedCodeJump(f, kJr, kFn);

  ASSERT_EQ(targets.size(), 16u);
  EXPECT_EQ(targets.back(), kFn + (kLen - 1) * 4);
}

TEST(ComputedCodeJump, DescendingWalkStopsAtTheFunctionStart) {
  // base - i*4 for a large bound would run below the function.
  auto f = computedJump(kFn + 8, 100, subu(8, 8, 1));

  auto targets = detectComputedCodeJump(f, kJr, kFn);

  EXPECT_EQ(targets, (std::vector<uint32_t>{kFn + 8, kFn + 4, kFn}));
}

TEST(HijackedReturnAddress, AddiuRaWithoutAPrecedingLuiIsIgnored) {
  std::vector<uint32_t> f(16, kNop);
  f[0] = addiu(31, 31, 0x0010);

  EXPECT_TRUE(detectInternalReturnTargets(f, kFn).empty());
}

TEST(RaComputedJump, AddToRaWithoutAShiftedIndexAddsOnlyTheBase) {
  // $sp was never the result of `sll`, so there is no stride to walk.
  std::vector<uint32_t> f(64, kNop);
  f[0] = lui(31, static_cast<uint16_t>(kFn >> 16));
  f[1] = addiu(31, 31, 0x0040);
  f[2] = addu(31, 31, 29);
  f[3] = jr(31);

  auto targets = detectInternalReturnTargets(f, kFn);

  EXPECT_EQ(targets, (std::vector<uint32_t>{kFn + 0x40}));
}

TEST(RaComputedJump, IndexMayBeTheFirstAdduOperand) {
  // addu $ra, $sp, $ra with $sp = idx << 5: 32-byte blocks from the base.
  std::vector<uint32_t> f(32, kNop);
  f[0] = lui(31, static_cast<uint16_t>(kFn >> 16));
  f[1] = addiu(31, 31, 0x0040);
  f[2] = sll(29, 1, 5);
  f[3] = addu(31, 29, 31);
  f[4] = jr(31);

  auto targets = detectInternalReturnTargets(f, kFn);

  EXPECT_EQ(targets, (std::vector<uint32_t>{kFn + 0x40, kFn + 0x60}));
}

TEST(RaComputedJump, ShiftTooSmallForABlockIsNotWalked) {
  // A shift of 1 is not a multiple of an instruction.
  std::vector<uint32_t> f(32, kNop);
  f[0] = lui(31, static_cast<uint16_t>(kFn >> 16));
  f[1] = addiu(31, 31, 0x0040);
  f[2] = sll(29, 1, 1);
  f[3] = addu(31, 31, 29);

  auto targets = detectInternalReturnTargets(f, kFn);

  EXPECT_EQ(targets, (std::vector<uint32_t>{kFn + 0x40}));
}

TEST(RaComputedJump, AdduIntoRaWithoutRaOperandIsIgnored) {
  std::vector<uint32_t> f(32, kNop);
  f[0] = lui(31, static_cast<uint16_t>(kFn >> 16));
  f[1] = addiu(31, 31, 0x0040);
  f[2] = sll(29, 1, 4);
  f[3] = addu(31, 8, 29); // $ra = $t0 + $sp: the constant is gone

  auto targets = detectInternalReturnTargets(f, kFn);

  EXPECT_EQ(targets, (std::vector<uint32_t>{kFn + 0x40}));
}

TEST(HijackedReturnAddress, FallThroughComesBackToTheSharedEpilogue) {
  // BATTLE 0x800E7454: `lui/ori $ra` = its shared epilogue (elsewhere), then
  // it runs off its end into the split-off `jr $ra` at 0x800E75CC. That jump
  // must land on the epilogue, not return past it.
  constexpr uint32_t kHelper = 0x800E7454, kEpilogue = 0x800DB890,
                     kNext = 0x800E75CC;
  std::vector<uint32_t> body(8, kNop);
  body[0] = lui(31, kEpilogue >> 16);
  body[1] = ori(31, 31, static_cast<uint16_t>(kEpilogue & 0xFFFFu));
  ps1recomp::InstructionEmitter em;
  ps1recomp::RecompFunction f;
  f.name = "helper";
  f.address = kHelper;
  f.instructions = body;
  f.isLabelTarget.assign(f.instructions.size(), false);
  f.size = static_cast<uint32_t>(f.instructions.size() * 4);
  f.fallThrough = kNext;

  const std::string out = em.emitFunction(f);
  const auto call = out.find("(rdram, ctx); // falls through");
  const auto resume = out.find(
      "if (ctx->r31 == 0x800DB890u && _ra_in != 0x800DB890u) { recomp_dispatch(rdram, ctx, 0x800DB890u); return; }");
  ASSERT_NE(call, std::string::npos) << out;
  ASSERT_NE(resume, std::string::npos) << out;
  EXPECT_LT(call, resume) << out;
  EXPECT_EQ(out.find("return; // falls through"), std::string::npos) << out;
  EXPECT_NE(out.find("\n    return;\n", resume), std::string::npos) << out;
}

// Switch tables read from memory (detectJumpTable). Shape of BATTLE.PRG
// 0x800AC168 in Vagrant Story, a per-colour fade: the entry pointer
// `table + mode*4` is formed once before a loop and loaded on every pass,
// 13 instructions later, with the bounds check inside the loop. Missing it
// dispatched the case labels as functions, the fade never finished, and the
// game hung after the prologue's dragon.
namespace {
constexpr uint32_t kFadeFn = 0x800AC168;
constexpr uint32_t kFadeTable = 0x800694D4;
constexpr uint8_t V0 = 2, V1 = 3, AT = 1, A3 = 7, S0 = 16, SP = 29;

constexpr uint32_t sw(uint8_t rt, uint8_t base, uint16_t off) {
  return (0x2Bu << 26) | (static_cast<uint32_t>(base) << 21) |
         (static_cast<uint32_t>(rt) << 16) | off;
}
constexpr uint32_t lw(uint8_t rt, uint8_t base, uint16_t off) {
  return (0x23u << 26) | (static_cast<uint32_t>(base) << 21) |
         (static_cast<uint32_t>(rt) << 16) | off;
}
constexpr uint32_t beqz(uint8_t rs, uint16_t off) {
  return (0x04u << 26) | (static_cast<uint32_t>(rs) << 21) | off;
}

struct Fade {
  std::vector<uint32_t> code;
  std::map<uint32_t, uint32_t> mem; // the table, by address
  size_t jrIdx = 0;
};

// `extra` is inserted between the ADDU and the loop (a second write of the
// entry pointer, a rewrite of the index...).
Fade fadeFunction(std::vector<uint32_t> extra = {}, bool boundCheck = true) {
  Fade f;
  f.code = {
      sw(S0, SP, 0),                      // sw    s0, 0(sp)
      lui(V0, 0x8007),                    // lui   v0, 0x8007
      addiu(V0, V0, 0x94D4),              // addiu v0, v0, -27436
      sll(V1, A3, 2),                     // sll   v1, a3, 2
      addu(S0, V1, V0),                   // addu  s0, v1, v0
  };
  f.code.insert(f.code.end(), extra.begin(), extra.end());
  for (int i = 0; i < 9; i++)
    f.code.push_back(kNop);               // the loop body before the switch
  f.code.push_back(boundCheck ? sltiu(V0, A3, 7) : kNop);
  f.code.push_back(beqz(V0, 20));
  f.code.push_back(kNop);
  f.code.push_back(lw(V0, S0, 0));        // lw    v0, 0(s0)
  f.code.push_back(kNop);
  f.jrIdx = f.code.size();
  f.code.push_back(jr(V0));
  f.code.push_back(kNop);
  for (int i = 0; i < 24; i++)
    f.code.push_back(kNop);               // the cases
  const uint32_t c0 = kFadeFn + static_cast<uint32_t>(f.jrIdx + 2) * 4;
  for (uint32_t i = 0; i < 8; i++)        // 7 cases, then the next table
    f.mem[kFadeTable + i * 4] = i < 7 ? c0 + i * 8 : 0x800AE39C;
  return f;
}

std::vector<uint32_t> detect(const Fade &f) {
  WordReader read = [&](uint32_t a, uint32_t &w) {
    auto it = f.mem.find(a);
    w = it == f.mem.end() ? 0x80000000u : it->second;
    return true;
  };
  return detectJumpTable(f.code, f.jrIdx, read, kFadeFn);
}
} // namespace

TEST(JumpTable, EntryPointerHoistedOutOfALoopIsResolved) {
  const Fade f = fadeFunction();
  auto t = detect(f);
  ASSERT_EQ(t.size(), 7u); // bound from the check inside the loop
  EXPECT_EQ(t[0], kFadeFn + static_cast<uint32_t>(f.jrIdx + 2) * 4);
}

TEST(JumpTable, HoistedEntryPointerWrittenTwiceIsNotATable) {
  EXPECT_TRUE(detect(fadeFunction({addiu(S0, S0, 4)})).empty());
}

TEST(JumpTable, HoistedEntryPointerInAnUnsavedTemporaryOfACallerIsNotATable) {
  // Same shape through $t0, with a call between the write and the use: the
  // callee may clobber $t0, so its single write proves nothing.
  Fade f = fadeFunction();
  f.code[6] = 0x0C000000u;                // jal 0 (in the loop body)
  f.code[4] = addu(8, V1, V0);            // addu t0, v1, v0
  f.code[f.jrIdx - 2] = lw(V0, 8, 0);     // lw   v0, 0(t0)
  EXPECT_TRUE(detect(f).empty());
}

// The effect plugins' sprite helper (PLG005 0x800F9818 in Vagrant Story)
// keeps its table base in $t8, written once, in a call-free loop of a
// function that makes calls elsewhere.
TEST(JumpTable, HoistedTemporaryWithNoCallInBetweenIsResolved) {
  Fade f = fadeFunction();
  f.code[0] = 0x0C000000u;                // jal 0, before the write
  f.code[4] = addu(8, V1, V0);            // addu t0, v1, v0
  f.code[f.jrIdx - 2] = lw(V0, 8, 0);     // lw   v0, 0(t0)
  EXPECT_EQ(detect(f).size(), 7u);
}

TEST(JumpTable, HoistedTemporaryWithACallInTheLoopTailIsNotATable) {
  // The loop goes on after the cases, calls, and branches back above the use.
  Fade f = fadeFunction();
  f.code[4] = addu(8, V1, V0);            // addu t0, v1, v0
  f.code[f.jrIdx - 2] = lw(V0, 8, 0);     // lw   v0, 0(t0)
  const size_t tail = f.code.size() - 3;
  f.code[tail] = 0x0C000000u;             // jal 0
  // beqz v0, back to the loop body (index 6)
  f.code[tail + 1] = beqz(V0, static_cast<uint16_t>(6 - static_cast<int>(tail + 2)));
  EXPECT_TRUE(detect(f).empty());
  f.code[tail] = kNop;                    // without the call it is a table
  EXPECT_EQ(detect(f).size(), 7u);
}

TEST(JumpTable, HoistedTemporaryWithACallAfterTheLatchIsNotATable) {
  // A block after the loop latch calls, then jumps back to the latch.
  Fade f = fadeFunction();
  f.code[4] = addu(8, V1, V0);            // addu t0, v1, v0
  f.code[f.jrIdx - 2] = lw(V0, 8, 0);     // lw   v0, 0(t0)
  const size_t latch = f.code.size() - 6;
  f.code[latch] = beqz(V0, static_cast<uint16_t>(6 - static_cast<int>(latch + 1)));
  f.code[latch + 2] = 0x0C000000u;        // jal 0
  const uint32_t latchAddr = kFadeFn + static_cast<uint32_t>(latch) * 4;
  f.code[latch + 4] = (0x02u << 26) | ((latchAddr >> 2) & 0x03FFFFFFu); // j latch
  EXPECT_TRUE(detect(f).empty());
}

TEST(JumpTable, HoistedTemporaryEnteredPastItsWriteIsNotATable) {
  Fade f = fadeFunction();
  f.code[0] = beqz(V0, 5);                // skips over the write to index 6
  f.code.back() = 0x0C000000u;            // jal 0 (the function makes calls)
  f.code[4] = addu(8, V1, V0);            // addu t0, v1, v0
  f.code[f.jrIdx - 2] = lw(V0, 8, 0);     // lw   v0, 0(t0)
  EXPECT_TRUE(detect(f).empty());
}

TEST(JumpTable, HoistedTableOfOutsideCodeIsNotATable) {
  Fade f = fadeFunction();
  f.mem[kFadeTable] = 0x80010000;         // a function pointer, not a case
  EXPECT_TRUE(detect(f).empty());
}

TEST(JumpTable, HoistedIndexRewrittenLaterGivesNoBound) {
  // The check would bound a new value, not the one the pointer was built
  // from: fall back to the fixed window (which stops at the 0x80000000 fill
  // only after the eighth entry, so 8 > 7 shows the bound was not taken).
  Fade f = fadeFunction();
  f.code.back() = addiu(A3, A3, 1);       // a3 changes in the loop's tail
  EXPECT_GT(detect(f).size(), 7u);
}

TEST(JumpTable, HoistedWithoutABoundUsesTheFixedWindow) {
  EXPECT_GT(detect(fadeFunction({}, /*boundCheck=*/false)).size(), 7u);
}
