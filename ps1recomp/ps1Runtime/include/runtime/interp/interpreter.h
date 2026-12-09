#pragma once
/**
 * @file interpreter.h
 * @brief Cached R3000A interpreter: the runtime's only CPU executor.
 *
 * Runs the game's MIPS from guest RAM; a build contains no game code. Basic
 * blocks are decoded once into pre-decoded ops (handler pointer + operands)
 * keyed by PC, and dropped when guest RAM under them changes (CPU stores into
 * a code page, DMA, CD sector copies).
 *
 *  - `call(ctx, addr)` runs the function at `addr` until it returns,
 *    re-entrantly (interrupts and callbacks nest). Everything in the runtime
 *    reaches it through `ps1_guest_call` (runtime/cpu_exec.h).
 *  - addresses it replaces or instruments (PsyQ HLE functions, entry hooks,
 *    idle loops, pump-only loops, flagged code patches) come from the metadata
 *    file (`generated/vagrant_story_recomp.toml`: addresses and names only),
 *    and fire the runtime's functions;
 *  - backward conditional branches are yield points
 *    (`Bios::drainPendingCallbacks`), so VBlank/CD/SPU timing is deterministic.
 *
 * Portable C++ only (no JIT, no host assembly): it is the executor for
 * Android/arm64 too. Game thread only, except `noteExternalWrite`.
 * Design: docs/notes/interpreter.md.
 */

#include <cstdint>
#include <memory>
#include <string>

#include <runtime/cpu_context.h>

namespace ps1::interp {

class Interpreter {
public:
  Interpreter();
  ~Interpreter();
  Interpreter(const Interpreter &) = delete;
  Interpreter &operator=(const Interpreter &) = delete;

  /// The runtime's instance (the game has one CPU).
  static Interpreter &instance();

  /// Reads the recompiler metadata (TOML: [[hle_functions]], [[entry_hooks]],
  /// [[idle_loops]], [[pump_only]], [[patches]], [[overlays]]). Overlay
  /// binaries named there give module-scoped hooks a residency fingerprint.
  /// False with `err` set if the file can't be read.
  bool loadMetadata(const std::string &path, std::string &err);

  // Metadata added by hand (tests, or a game without a TOML).
  void addHle(uint32_t addr, const std::string &psyqName);
  void addEntryHook(uint32_t addr, const std::string &hookName);
  void addIdleLoop(uint32_t branchAddr);
  void addPumpOnly(uint32_t branchAddr);
  void addPatch(uint32_t addr, uint32_t expected, uint32_t replacement,
                const std::string &flag);
  void clearMetadata();

  /// Runs the guest function at `addr` until it returns (`jr` to the return
  /// address this call installs). `ctx->r31` is put back afterwards, as a
  /// recompiled function that restores its $ra leaves it.
  void call(recomp_context *ctx, uint32_t addr);

  /// Save states (runtime/save_state.h, docs/notes/save-states.md).
  /// True while the game thread is inside the yield point of a backward
  /// branch in the outermost guest call (depth 1: no interrupt, callback or
  /// HLE function in progress). The guest's whole call stack is then in guest
  /// RAM and execution continues at `resumePc()` once the yield returns, so a
  /// snapshot of registers, memory and devices can be resumed exactly.
  bool atSafePoint() const;
  uint32_t resumePc() const;
  uint8_t resumeVia() const; // how resumePc is entered (entry hooks fire or not)
  /// Starts the game thread's outermost guest call at `pc` (a loaded state),
  /// as if the yield point a state was taken at had just returned. Returns
  /// when that outermost function returns to the entry's sentinel.
  void resume(recomp_context *ctx, uint32_t pc, uint8_t via);
  /// Guest calls in progress (0: none).
  int depth() const;

  /// Guest RAM [phys, phys+len) changed behind the CPU's back.
  void noteExternalWrite(uint32_t phys, uint32_t len);
  /// Drops every cached block (at the next safe point if one is running).
  void flushAll();

  struct Stats {
    uint64_t instructions = 0; // guest instructions executed
    uint64_t blocks = 0;       // blocks executed
    uint64_t compiled = 0;     // blocks decoded
    uint64_t invalidated = 0;  // blocks dropped by writes
    uint64_t flushes = 0;      // whole-cache flushes
    uint64_t hleCalls = 0;     // HLE functions run in place of guest code
  };
  Stats stats() const;

  /// Cached block count (tests).
  size_t cachedBlocks() const;

  struct Impl;

private:
  std::unique_ptr<Impl> p_;
};

} // namespace ps1::interp
