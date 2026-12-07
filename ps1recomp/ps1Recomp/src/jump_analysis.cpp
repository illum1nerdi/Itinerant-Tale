#include <ps1recomp/jump_analysis.h>

#include <ps1recomp/mips_decoder.h>

#include <algorithm>
#include <array>

namespace ps1recomp {

// The pattern is matched backwards from the `jr`, in the order the compiler
// emits it.  Steps 3 and 4 mirror the memory-table detector in main.cpp: trace
// the base to its LUI, and take the entry count from the SLTIU/SLTI that
// guards the index.
std::vector<uint32_t>
detectComputedCodeJump(const std::vector<uint32_t> &instrs, size_t jr_idx,
                       uint32_t funcAddr) {
  if (jr_idx == 0 || jr_idx >= instrs.size())
    return {};

  const uint32_t funcEnd = funcAddr + static_cast<uint32_t>(instrs.size() * 4);

  Instruction jr_inst = MipsDecoder::decode(instrs[jr_idx]);
  uint8_t target_reg = jr_inst.rs;

  // Step 1: the target register is produced by ADDU/SUBU, not loaded.
  int op_idx = -1;
  bool descending = false;
  uint8_t op_rs = 0, op_rt = 0;
  for (int j = (int)jr_idx - 1; j >= 0 && j >= (int)jr_idx - 8; j--) {
    Instruction inst = MipsDecoder::decode(instrs[j]);
    if ((inst.id == InstrId::ADDU || inst.id == InstrId::SUBU) &&
        inst.rd == target_reg) {
      op_idx = j;
      descending = (inst.id == InstrId::SUBU);
      op_rs = inst.rs;
      op_rt = inst.rt;
      break;
    }
  }
  if (op_idx < 0)
    return {};

  // Step 2: trace a candidate register back to its LUI (+ optional ADDIU).
  uint32_t lui_val = 0;
  int16_t addiu_imm = 0;
  auto traceToLui = [&](uint8_t reg) {
    lui_val = 0;
    addiu_imm = 0;
    for (int j = op_idx - 1; j >= 0 && j >= (int)jr_idx - 20; j--) {
      Instruction inst = MipsDecoder::decode(instrs[j]);
      if (inst.id == InstrId::LUI && inst.rt == reg) {
        lui_val = static_cast<uint32_t>(static_cast<uint16_t>(inst.imm16)) << 16;
        return true;
      }
      if ((inst.id == InstrId::ADDIU || inst.id == InstrId::ADDI) &&
          inst.rt == reg && inst.rs == reg) {
        addiu_imm = inst.imm16;
      }
    }
    return false;
  };

  // SUBU only makes sense as base - scaled, so the base must be the minuend.
  uint8_t scaled_reg = op_rt;
  if (!traceToLui(op_rs)) {
    if (descending)
      return {};
    scaled_reg = op_rs;
    if (!traceToLui(op_rt))
      return {};
  }

  uint32_t base = lui_val + static_cast<uint32_t>(addiu_imm);

  // Step 3: the base has to land inside this function -- that is what makes
  // the targets local labels rather than calls into another function.
  if (base < funcAddr || base >= funcEnd || (base & 3u) != 0)
    return {};

  // Step 4: recover the stride.  It is the index scaled by a constant the
  // compiler built out of shifts and adds, and only the whole chain gives the
  // real figure: `sll $r,$i,2; addu $r,$r,$i; sll $r,$r,1` is x10, while the
  // first shift alone reads as x4 -- half the entries, and the half the game
  // actually jumps to are the missing ones.
  //
  // Every register is tracked as `coef * <whatever some register held>`,
  // seeded with the identity.  Anything the evaluator does not model resets its
  // destination to the identity, which costs nothing: the index arrives in a
  // register that some earlier arithmetic wrote, and only the scaling applied
  // after that matters.
  struct Linear {
    uint8_t base;
    uint32_t coef;
  };
  std::array<Linear, 32> lin{};
  for (uint8_t r = 0; r < 32; ++r)
    lin[r] = {r, 1};

  const int win_start = std::max(0, static_cast<int>(jr_idx) - 28);
  for (int j = win_start; j < op_idx; ++j) {
    Instruction inst = MipsDecoder::decode(instrs[j]);
    int written = MipsDecoder::destGPR(inst);
    if (written <= 0)
      continue; // writes no GPR, or writes $zero
    const auto dst = static_cast<uint8_t>(written);

    Linear val{dst, 1}; // identity unless one of the scaling forms matches
    if (inst.id == InstrId::SLL && inst.shamt < 32) {
      val = {lin[inst.rt].base, lin[inst.rt].coef << inst.shamt};
    } else if (inst.id == InstrId::ADDU || inst.id == InstrId::ADD) {
      const Linear a = lin[inst.rs];
      const Linear b = lin[inst.rt];
      if (inst.rt == 0)
        val = a;
      else if (inst.rs == 0)
        val = b;
      else if (a.base == b.base)
        val = {a.base, a.coef + b.coef};
    }
    lin[dst] = val;
  }

  // Coefficient 1 is the identity: the register carries no scaling at all, so
  // this is not an indexed jump.
  const Linear scale = lin[scaled_reg];
  if (scale.coef < 2 || scale.coef > kJumpTableMaxStride)
    return {};
  const uint32_t stride = scale.coef;
  const uint8_t index_reg = scale.base;

  uint32_t max_entries = kJumpTableFallbackEntries;
  for (int j = op_idx - 1; j >= win_start; j--) {
    Instruction inst = MipsDecoder::decode(instrs[j]);
    if ((inst.id == InstrId::SLTIU || inst.id == InstrId::SLTI) &&
        inst.rs == index_reg) {
      uint32_t bound = static_cast<uint32_t>(static_cast<uint16_t>(inst.imm16));
      if (bound > 0 && bound <= kJumpTableMaxEntries)
        max_entries = bound;
      break;
    }
  }

  // Step 5: enumerate base -/+ i*stride, clipped to the function.  Extra
  // entries are inert -- they only become reachable if the computed value
  // matches.  A stride that is not a multiple of 4 puts some of them off an
  // instruction boundary; those the hardware could never reach, so drop them
  // rather than stopping -- the aligned ones after them are the real entries.
  // Measured 2026-08-30: walking BOTH directions here (an ADDU is modulo 2^32,
  // so a negative index reaches base - n*stride through it) does put
  // 0x80038030 into the third table of Crash's 0x80037D50 -- and the abort
  // there does not change, because the block that actually falls through is
  // the one based at 0x80037D54, whose entries are 4 mod 8 and so can never
  // hold it.  The gap is a base misdetected by +4, not the walk direction.
  // Bidirectional walking also breaks ComputedCodeJump.* (4 tests), which pin
  // the one-directional contract.  Fix the base before touching this.
  std::vector<uint32_t> targets;
  for (uint32_t i = 0; i < max_entries; i++) {
    uint32_t off = i * stride;
    if (descending && off > base - funcAddr)
      break;
    uint32_t target = descending ? base - off : base + off;
    if (target < funcAddr || target >= funcEnd)
      break;
    if ((target & 3u) != 0)
      continue;
    targets.push_back(target);
  }
  return targets;
}

// Only the explicit `lui $ra` + `addiu $ra, $ra` constant counts.  A return
// address that merely happens to land inside the function -- recursion, say --
// is an ordinary call and must keep its ordinary return.
std::vector<uint32_t>
detectInternalReturnTargets(const std::vector<uint32_t> &instrs,
                            uint32_t funcAddr) {
  constexpr uint8_t kRa = 31;
  const uint32_t funcEnd = funcAddr + static_cast<uint32_t>(instrs.size() * 4);

  std::vector<uint32_t> targets;
  auto add = [&](uint32_t addr) {
    if (addr >= funcAddr && addr < funcEnd && (addr & 3u) == 0 &&
        std::find(targets.begin(), targets.end(), addr) == targets.end())
      targets.push_back(addr);
  };
  uint32_t hi = 0;
  bool haveHi = false;
  uint32_t base = 0; // last in-function `$ra` constant, for a scaled add
  bool haveBase = false;
  uint8_t shiftOf[32] = {}; // `sll $rd, $rt, sa` seen last for each $rd
  bool shifted[32] = {};

  for (uint32_t word : instrs) {
    Instruction inst = MipsDecoder::decode(word);

    if (inst.id == InstrId::SLL && inst.rd != 0) {
      shiftOf[inst.rd] = inst.shamt;
      shifted[inst.rd] = true;
      continue;
    }

    if (inst.id == InstrId::LUI && inst.rt == kRa) {
      hi = static_cast<uint32_t>(static_cast<uint16_t>(inst.imm16)) << 16;
      haveHi = true;
      continue;
    }

    // `ori` builds it as well: BATTLE's callback-list walker 0x800E511C sets
    // `lui ra, 0x800E; ori ra, ra, 0x513C` before each `jr t0`. Missing it
    // returned after the first callback, skipping the rest and leaking the
    // walker's 48-byte frame every game frame until the stack reached the
    // heap and the menu's allocation spun on the overwritten free list.
    const bool raLow =
        (inst.id == InstrId::ADDIU || inst.id == InstrId::ADDI || inst.id == InstrId::ORI) &&
        inst.rt == kRa && inst.rs == kRa;
    // Any other write to $ra (jal, lw, move) ends the lui pair.
    if (!raLow && haveHi && writesGpr(inst, kRa))
      haveHi = false;
    if (raLow) {
      if (!haveHi)
        continue;
      haveHi = false;
      base = inst.id == InstrId::ORI ? (hi | static_cast<uint16_t>(inst.imm16))
                                     : hi + static_cast<uint32_t>(inst.imm16);
      haveBase = base >= funcAddr && base < funcEnd;
      add(base);
      continue;
    }

    // `addu $ra, $ra, $rx` with $rx = index << n: a computed jump into a
    // table of 2^n-byte blocks starting at the constant (func_80036340).
    if (inst.id == InstrId::ADDU && inst.rd == kRa && haveBase &&
        (inst.rs == kRa || inst.rt == kRa)) {
      const uint8_t idx = inst.rs == kRa ? inst.rt : inst.rs;
      if (shifted[idx] && shiftOf[idx] >= 2 && shiftOf[idx] < 16)
        for (uint32_t a = base; a < funcEnd; a += 1u << shiftOf[idx])
          add(a);
      haveBase = false;
    }
  }

  return targets;
}

// True if `inst` writes general-purpose register `reg`.
bool writesGpr(const Instruction &inst, uint8_t reg) {
  if (reg == 0)
    return false;
  const uint32_t op = inst.raw >> 26;
  if (op == 0x00) // SPECIAL: rd (0 for JR, MULT/DIV, MTHI/MTLO, SYSCALL...)
    return inst.rd == reg;
  if (op == 0x03) // JAL
    return reg == 31;
  if (op == 0x01) // REGIMM: BLTZAL / BGEZAL link
    return reg == 31 && (inst.rt & 0x10);
  if (op >= 0x08 && op <= 0x0F) // ADDI .. LUI
    return inst.rt == reg;
  if (op >= 0x20 && op <= 0x26) // loads
    return inst.rt == reg;
  if (op == 0x10 || op == 0x12) // MFC0 / MFC2 / CFC2 (rs = 0 or 2)
    return (((inst.raw >> 21) & 0x1F) == 0 || ((inst.raw >> 21) & 0x1F) == 2) &&
           inst.rt == reg;
  return false;
}

std::vector<uint32_t>
detectExternalReturnTargets(const std::vector<uint32_t> &instrs,
                            uint32_t funcAddr) {
  constexpr uint8_t kRa = 31;
  const uint32_t funcEnd = funcAddr + static_cast<uint32_t>(instrs.size() * 4);

  std::vector<uint32_t> targets;
  uint32_t hi = 0;
  bool haveHi = false;
  for (uint32_t word : instrs) {
    Instruction inst = MipsDecoder::decode(word);
    if (inst.id == InstrId::LUI && inst.rt == kRa) {
      hi = static_cast<uint32_t>(static_cast<uint16_t>(inst.imm16)) << 16;
      haveHi = true;
      continue;
    }
    if (!haveHi || inst.rt != kRa || inst.rs != kRa) {
      // Any other write to $ra (jal, lw, move) ends the lui/ori pair.
      if (haveHi && writesGpr(inst, kRa))
        haveHi = false;
      continue;
    }
    uint32_t addr;
    if (inst.id == InstrId::ORI)
      addr = hi | static_cast<uint16_t>(inst.imm16);
    else if (inst.id == InstrId::ADDIU || inst.id == InstrId::ADDI)
      addr = hi + static_cast<uint32_t>(static_cast<int32_t>(inst.imm16));
    else
      continue;
    haveHi = false;
    if ((addr < funcAddr || addr >= funcEnd) && (addr & 3u) == 0 &&
        std::find(targets.begin(), targets.end(), addr) == targets.end())
      targets.push_back(addr);
  }
  return targets;
}

// Jump Table Auto-Detection
//
// Detects the canonical MIPS switch table pattern:
//   SLTIU $rchk, $ridx, N     ; bounds check against the entry count
//   BEQZ  $rchk, default      ; out-of-range -> default case
//   SLL   $rscale, $ridx, 2   ; scale index to a word offset (delay slot)
//   LUI   $rbase, hi          ; rbase = upper address
//   ADDIU $rbase, $rbase, lo  ; rbase = table_base
//   ADDU  $rtbl, $rbase, $rscale ; rtbl = table_base + index*4
//   LW    $rtgt, N($rtbl)     ; rtgt = table[index]
//   JR    $rtgt               ; indirect jump
//
// When found, reads the target addresses from the ELF data section
// and stores them in a JumpTableEntry on the RecompFunction.
//
// The entry count comes from the SLTIU/SLTI bounds check when one is present.
// Without it there is nothing in the code stream that marks where the table
// ends, so we fall back to a conservative fixed window: a table is only
// distinguishable from the data that follows it by that bound.
//
// Returns a vector of target addresses (empty if pattern not found).


std::vector<uint32_t>
detectJumpTable(const std::vector<uint32_t> &instrs, size_t jr_idx,
                const WordReader &readWord, uint32_t funcAddr) {
  if (jr_idx == 0)
    return {};

  Instruction jr_inst = MipsDecoder::decode(instrs[jr_idx]);
  uint8_t target_reg = jr_inst.rs; // register that holds the jump target

  // Step 1: Find LW $target_reg, N($base_reg) within 6 instructions back
  int lw_idx = -1;
  uint8_t lw_base_reg = 0;
  int16_t lw_imm = 0;
  for (int j = (int)jr_idx - 1; j >= 0 && j >= (int)jr_idx - 6; j--) {
    Instruction inst = MipsDecoder::decode(instrs[j]);
    if (inst.id == InstrId::LW && inst.rt == target_reg) {
      lw_idx = j;
      lw_base_reg = inst.rs;
      lw_imm = inst.imm16;
      break;
    }
  }
  if (lw_idx < 0)
    return {};

  // A callee-saved register written once in the whole function (besides the
  // epilogue's `lw sN, off(sp)` restore) holds the same value everywhere after
  // that write: calls preserve it. In a function that makes no calls, the same
  // holds for any register: no callee can clobber a temporary.
  bool makesCalls = false;
  for (uint32_t w : instrs) {
    Instruction inst = MipsDecoder::decode(w);
    if (inst.id == InstrId::JAL || inst.id == InstrId::JALR ||
        inst.id == InstrId::BLTZAL || inst.id == InstrId::BGEZAL ||
        inst.id == InstrId::SYSCALL || inst.id == InstrId::BREAK)
      makesCalls = true;
  }
  // A temporary written once also holds its value at a use if no call can
  // run between the write and the use: none in [def, jr], nor in any loop
  // that branches back from after the `jr` to between the write and the use.
  // A branch from before the write to after it would reach the use without
  // the value, so it disqualifies the register. The effect plugins'
  // sprite helper (PLG005 0x800F9818, shared by 25 plugins) sets
  // `addiu t8, v0, lo` (the 0x800F9800 table) 50 instructions before its
  // `jr`, in a call-free inner loop of a function that does make calls.
  auto callFreeBetween = [&](int def, int use) {
    auto targetIdx = [&](const Instruction &inst, size_t j) -> int64_t {
      const uint32_t pc = funcAddr + static_cast<uint32_t>(j * 4);
      uint32_t t;
      if (inst.isBranch())
        t = inst.branchTarget(pc);
      else if (inst.id == InstrId::J)
        t = inst.jumpTarget(pc + 4);
      else
        return -1;
      return (static_cast<int64_t>(t) - funcAddr) / 4;
    };
    // The region grows to a fixpoint: any branch from after it back into
    // (def, end] can lead to the use again, so its source joins the region
    // (a case body after the loop latch that calls and jumps back, say).
    // Indirect jumps other than this one are not followed.
    (void)use;
    size_t end = jr_idx + 1; // the delay slot
    for (bool grew = true; grew;) {
      grew = false;
      for (size_t j = 0; j < instrs.size(); j++) {
        Instruction inst = MipsDecoder::decode(instrs[j]);
        const int64_t t = targetIdx(inst, j);
        if (t <= def || t > static_cast<int64_t>(end))
          continue;
        if (static_cast<int64_t>(j) < def)
          return false; // enters past the write
        if (j + 1 > end) {
          end = j + 1;
          grew = true;
        }
      }
    }
    for (size_t j = static_cast<size_t>(def); j <= end && j < instrs.size(); j++) {
      Instruction inst = MipsDecoder::decode(instrs[j]);
      if (inst.id == InstrId::JAL || inst.id == InstrId::JALR ||
          inst.id == InstrId::BLTZAL || inst.id == InstrId::BGEZAL ||
          inst.id == InstrId::SYSCALL || inst.id == InstrId::BREAK)
        return false;
    }
    return true;
  };
  // Index of that single write, or -1. `use` is where the value is read.
  auto singleDef = [&](uint8_t reg, int use) {
    const bool saved = (reg >= 16 && reg <= 23) || reg == 30;
    const bool temp = reg >= 1 && reg <= 25;
    const bool leafTemp = !makesCalls && temp;
    const bool loopTemp = makesCalls && temp && !saved;
    if (!saved && !leafTemp && !loopTemp)
      return -1;
    // The prologue's save slot: `sw reg, off(sp)` before any other write.
    int saveOff = -1;
    int def = -1;
    for (size_t j = 0; j < instrs.size(); j++) {
      Instruction inst = MipsDecoder::decode(instrs[j]);
      if (inst.id == InstrId::SW && inst.rt == reg && inst.rs == 29 && def < 0 &&
          saveOff < 0)
        saveOff = inst.imm16;
      if (!writesGpr(inst, reg))
        continue;
      // Only a reload from that save slot is a restore; any other load
      // (a stack argument, a spilled local) is a real write.
      if (inst.id == InstrId::LW && inst.rs == 29 && saveOff >= 0 &&
          inst.imm16 == saveOff)
        continue;
      if (def >= 0)
        return -1; // written twice
      def = static_cast<int>(j);
    }
    if (saved && saveOff < 0)
      return -1;
    if (loopTemp && def >= 0 && (def >= use || !callFreeBetween(def, use)))
      return -1;
    return def;
  };

  // Step 2: Find ADDU $lw_base_reg, $rconst, $rscale within 8 instructions back.
  // One of rs/rt is the constant table pointer, the other the scaled index.
  int addu_idx = -1;
  uint8_t addu_rs = 0, addu_rt = 0;
  for (int j = lw_idx - 1; j >= 0 && j >= (int)jr_idx - 12; j--) {
    Instruction inst = MipsDecoder::decode(instrs[j]);
    if (inst.id == InstrId::ADDU && inst.rd == lw_base_reg) {
      addu_idx = j;
      addu_rs = inst.rs;
      addu_rt = inst.rt;
      break;
    }
  }
  // The entry pointer itself can be hoisted out of a loop that runs the
  // switch once per element. BATTLE's colour-fade helper 0x800AC168 forms
  // `addu s0, v1, v0` (table + mode*4) before the loop and does
  // `lw v0, 0(s0); jr v0` 15 instructions later on every pass; missing it
  // dispatched the case labels as functions, the fade never finished, and the
  // game hung after the prologue's dragon.
  bool hoisted = false;
  if (addu_idx < 0) {
    const int def = singleDef(lw_base_reg, lw_idx);
    if (def < 0 || def >= lw_idx)
      return {};
    Instruction inst = MipsDecoder::decode(instrs[def]);
    if (inst.id != InstrId::ADDU)
      return {};
    addu_idx = def;
    addu_rs = inst.rs;
    addu_rt = inst.rt;
    hoisted = true;
  }

  // Step 3: Track a candidate register back to LUI (+ optional ADDIU).
  // Whichever ADDU operand resolves to a LUI is the table base; the other
  // one is the scaled index.
  uint32_t lui_val = 0;
  int16_t addiu_imm = 0;
  // Set when the base came from one of the wider searches (far back, through
  // a second register, or a saved register's single write): such a table must
  // at least start inside the function, or it is not trusted.
  bool novel = false;
  auto traceToLui = [&](uint8_t reg) {
    novel = false;
    lui_val = 0;
    addiu_imm = 0;
    bool haveAdd = false;
    // The base can be set well before a loop that reuses it (BATTLE's event
    // interpreter sets `addiu s3, v0, lo` once, 24 instructions before its
    // `jr`), so look further back; any other write still ends the trace.
    const int floor = hoisted ? addu_idx - 16 : (int)jr_idx - 40;
    for (int j = addu_idx - 1; j >= 0 && j >= floor; j--) {
      Instruction inst = MipsDecoder::decode(instrs[j]);
      if (inst.id == InstrId::LUI && inst.rt == reg) {
        lui_val = static_cast<uint32_t>(static_cast<uint16_t>(inst.imm16)) << 16;
        if (j < (int)jr_idx - 20)
          novel = true;
        return true;
      }
      if ((inst.id == InstrId::ADDIU || inst.id == InstrId::ADDI) &&
          inst.rt == reg && !haveAdd && inst.rs != 0) {
        // `addiu reg, reg, lo`, or `addiu reg, rx, lo` with the LUI in rx.
        addiu_imm = inst.imm16;
        haveAdd = true;
        if (inst.rs != reg)
          novel = true;
        reg = inst.rs;
        continue;
      }
      // Any other write ends the trace: an earlier LUI to the same register
      // belongs to an unrelated value (e.g. `sll v1,v1,2` after `lui v1,...`).
      if (writesGpr(inst, reg))
        return false;
    }
    return false;
  };

  // The table base can come from such a single write too. BATTLE's text-box
  // drawer 0x800CB83C sets `addiu s6, v0, lo` in its prologue and indexes the
  // table 137 instructions later. The sound driver's opcode reader 0x80019FC4
  // (no calls) sets `addiu t0, v0, lo` in its prologue and indexes its second
  // table 58 instructions later, past the trace window; missing it sent
  // opcode 31 (the menu's sound) to the dispatcher and stopped the game.
  auto constantSavedReg = [&](uint8_t reg) {
    const int def = singleDef(reg, addu_idx);
    if (def < 0 || def >= addu_idx)
      return false;
    Instruction d = MipsDecoder::decode(instrs[def]);
    novel = true;
    if (d.id == InstrId::LUI) {
      lui_val = static_cast<uint32_t>(static_cast<uint16_t>(d.imm16)) << 16;
      addiu_imm = 0;
      return true;
    }
    if (!((d.id == InstrId::ADDIU || d.id == InstrId::ADDI) && d.rs != 0 &&
          d.rs != reg))
      return false;
    for (int j = def - 1; j >= 0 && j >= def - 4; j--) {
      Instruction inst = MipsDecoder::decode(instrs[j]);
      if (inst.id == InstrId::LUI && inst.rt == d.rs) {
        lui_val = static_cast<uint32_t>(static_cast<uint16_t>(inst.imm16)) << 16;
        addiu_imm = d.imm16;
        return true;
      }
      if (writesGpr(inst, d.rs))
        return false;
    }
    return false;
  };

  uint8_t scaled_reg = addu_rt;
  if (!traceToLui(addu_rs) && !constantSavedReg(addu_rs)) {
    scaled_reg = addu_rs;
    if (!traceToLui(addu_rt) && !constantSavedReg(addu_rt))
      return {};
  }

  uint32_t table_addr = lui_val + static_cast<uint32_t>(addiu_imm) +
                        static_cast<uint32_t>(lw_imm);

  // Step 4: Recover the entry count from the bounds check that guards the
  // table. SLL $scaled_reg, $ridx, 2 gives the raw index register, and the
  // SLTIU/SLTI against that register carries the number of entries.
  uint32_t max_entries = kJumpTableFallbackEntries;
  int sll_idx = -1;
  uint8_t index_reg = 0;
  const int sllFloor = hoisted ? addu_idx - 8 : (int)jr_idx - 24;
  for (int j = addu_idx - 1; j >= 0 && j >= sllFloor; j--) {
    Instruction inst = MipsDecoder::decode(instrs[j]);
    if (inst.id == InstrId::SLL && inst.rd == scaled_reg && inst.shamt == 2) {
      sll_idx = j;
      index_reg = inst.rt;
      break;
    }
  }
  if (sll_idx >= 0) {
    auto boundOf = [&](const Instruction &inst) {
      uint32_t bound = static_cast<uint32_t>(static_cast<uint16_t>(inst.imm16));
      if (bound > 0 && bound <= kJumpTableMaxEntries)
        max_entries = bound;
    };
    bool found = false;
    const int checkFloor = hoisted ? sll_idx - 4 : (int)jr_idx - 28;
    for (int j = sll_idx - 1; j >= 0 && j >= checkFloor; j--) {
      Instruction inst = MipsDecoder::decode(instrs[j]);
      if ((inst.id == InstrId::SLTIU || inst.id == InstrId::SLTI) &&
          inst.rs == index_reg) {
        boundOf(inst);
        found = true;
        break;
      }
    }
    // With the entry pointer hoisted, the check can sit inside the loop,
    // after the scaling but before the load (0x800AC168: `sltiu v0, a3, 7`).
    // It bounds the index the entry pointer was built from only if nothing
    // after the scaling ever rewrites that register: a later pass would
    // otherwise check a new value against the old pointer.
    bool indexKept = hoisted && !found;
    for (size_t j = sll_idx + 1; indexKept && j < instrs.size(); j++)
      if (writesGpr(MipsDecoder::decode(instrs[j]), index_reg))
        indexKept = false;
    for (int j = sll_idx + 1; indexKept && j < lw_idx; j++) {
      Instruction inst = MipsDecoder::decode(instrs[j]);
      if ((inst.id == InstrId::SLTIU || inst.id == InstrId::SLTI) &&
          inst.rs == index_reg) {
        boundOf(inst);
        break;
      }
    }
  }

  // Step 5: Read the table entries
  std::vector<uint32_t> targets;
  for (uint32_t i = 0; i < max_entries; i++) {
    uint32_t entry = 0;
    if (!readWord(table_addr + i * 4, entry))
      break;
    // Valid PS1 KSEG0 address range: stop at anything outside it
    if (entry < 0x80000000u || entry > 0x80400000u)
      break;
    targets.push_back(entry);
  }
  const uint32_t funcEnd = funcAddr + static_cast<uint32_t>(instrs.size() * 4);
  if ((novel || hoisted) &&
      (targets.empty() || targets[0] < funcAddr || targets[0] >= funcEnd))
    return {};
  return targets;
}

} // namespace ps1recomp
