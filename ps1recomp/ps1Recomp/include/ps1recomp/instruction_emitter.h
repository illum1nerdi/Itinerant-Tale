#pragma once

// ps1Recomp -- Instruction Emitter
// Translates decoded MIPS I instructions to C++ code

#include "mips_decoder.h"
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace ps1recomp {

// Function context for emission

/// Detected jump table for an indirect JR instruction.
/// When a JR $rx (rx != $ra) is preceded by the canonical
///   LUI + ADDIU + ADDU + LW + JR  pattern, we can replace the
///   JUMP_INDIRECT with a static switch/goto over the table entries.
struct JumpTableEntry {
  uint32_t jrInstrIdx;           ///< Index in instructions[] of the JR instruction
  std::vector<uint32_t> targets; ///< Jump target addresses read from the ELF data
};

/// Represents a function being recompiled
struct RecompFunction {
  std::string name;
  uint32_t address = 0;
  uint32_t size = 0;
  std::vector<uint32_t> instructions; // Raw 32-bit words

  /// Whether a given address within this function is a branch/jump target
  /// (used for label generation)
  std::vector<bool> isLabelTarget;

  /// Detected jump tables for indirect jumps within this function
  std::vector<JumpTableEntry> jumpTables;

  /// Where execution continues if it runs off the end of the body (the next
  /// function's start); 0 = return. Some code falls through into the next
  /// function instead of jumping to it.
  uint32_t fallThrough = 0;
  // [[entry_hooks]]: a runtime callback, by name, run on entry before the
  // translated body (psyq_entry_hook). Empty = none.
  std::string entryHook;
  // [[local_jumps]]: hand-written asm that jumps between its own code and
  // blocks outside it (BATTLE 0x800B17F0 runs 0x20-byte blocks just below
  // its entry and comes back through `jr t9`). The body then starts at the
  // lowest block (`address`), execution starts at `entry`, and `extraLabels`
  // are the computed-jump targets, which `jr $rx` matches before dispatching.
  uint32_t entry = 0; // 0 = address
  std::vector<uint32_t> extraLabels;
  // Instructions whose 16-bit immediate the game rewrites at run time
  // (overlay `smc_immediates`): emitted with the immediate read from RAM.
  std::vector<uint32_t> smcImmediates;
  // Flagged patches ([[patches]] with `flag`): at `address`, run
  // `replacement` instead of the original word while recomp_flag(flag) is
  // set. Only non-branch instructions.
  struct RuntimePatch {
    uint32_t address, replacement;
    std::string flag;
  };
  std::vector<RuntimePatch> runtimePatches;
};

// Function call resolver

/// Callback to resolve JAL target address to function name
using FuncResolver = std::function<std::string(uint32_t address)>;

// Instruction Emitter

class InstructionEmitter {
public:
  /// Set the function call resolver (for JAL targets -> names)
  void setFuncResolver(FuncResolver resolver) {
    m_resolver = std::move(resolver);
  }

  /// Backward branches (by address) that close an idle loop -- a wait on a
  /// counter that only an interrupt advances. They yield through
  /// `Bios::idleWait()`, which lets guest time catch up, instead of the
  /// ordinary `drainPendingCallbacks()` yield.
  void setIdleLoops(std::set<uint32_t> branches) {
    m_idleLoops = std::move(branches);
  }

  /// Backward branches whose yield keeps the host clock running but
  /// dispatches nothing (`Bios::pumpOnly()`): loops inside a window the guest
  /// assumes no interrupt can land in, which only holds on hardware because
  /// the window is microseconds long. Idle loops take precedence.
  void setPumpOnlyBranches(std::set<uint32_t> branches) {
    m_pumpOnly = std::move(branches);
  }

  /// Emit a single instruction as C++ code
  /// @param inst  Decoded instruction
  /// @param pc    Address of this instruction
  /// @return C++ code line(s) as string
  std::string emitInstruction(const Instruction &inst, uint32_t pc) const;

  /// Emit an entire function as C++ code
  /// @param func  Function context with instructions
  /// @return Complete C++ function body
  std::string emitFunction(const RecompFunction &func) const;

  // Individual emitters (public for testing)

  std::string emitALU(const Instruction &inst) const;
  std::string emitShift(const Instruction &inst) const;
  std::string emitMulDiv(const Instruction &inst) const;
  std::string emitLoad(const Instruction &inst) const;
  std::string emitStore(const Instruction &inst) const;
  std::string emitBranch(const Instruction &inst, uint32_t pc) const;
  std::string emitJump(const Instruction &inst, uint32_t pc) const;
  std::string emitCOP0(const Instruction &inst) const;
  std::string emitGTEMove(const Instruction &inst) const;
  std::string emitSystem(const Instruction &inst, uint32_t pc) const;

  // Helpers

  /// Format a GPR reference: ctx->r{N}
  static std::string reg(uint8_t r);

  /// Format a GPR write reference (discards writes to $zero)
  static std::string regWrite(uint8_t r);

  /// Generate an assignment to a register (discards if $zero)
  static std::string assignReg(uint8_t r, const std::string &expr);

  /// Format a label: L_{address:08X}
  static std::string label(uint32_t addr);

private:
  FuncResolver m_resolver;
  std::set<uint32_t> m_idleLoops;
  std::set<uint32_t> m_pumpOnly;

  std::string defaultFuncName(uint32_t addr) const;
};

} // namespace ps1recomp
