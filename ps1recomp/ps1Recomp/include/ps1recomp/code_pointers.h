#pragma once

// ps1Recomp -- Function entries reached only through code pointers in data
//
// A function that is only ever called through a pointer table (`lw v0,
// table(idx); jalr v0`) or stored as a callback has no `jal` naming it, so a
// call-graph or symbol based function list misses it. The call then reaches
// the runtime dispatcher with an address that is not a recompiled function,
// and is dropped.
//
// This pass reads a module's data for words that point into its own code and
// turns the targets into function entries -- but only where splitting the
// surrounding function at that address is provably harmless:
//
//   * the address sits at a function boundary: right after an unconditional
//     transfer (`jr`, `j`, `b`) and its delay slot, allowing zero padding, or
//     at the start of a code range;
//   * it is not a case label of a switch table the jump analysis resolves,
//     and its function has no indirect jump the analysis cannot resolve;
//   * the code there decodes up to its first unconditional transfer;
//   * no switch case or hijacked-$ra resume of the old function ends up in
//     another piece than its `jr`;
//   * a branch or `j` that would cross into the middle of another piece makes
//     its target an entry too (a shared block -- hand-written asm shares
//     tails and epilogues between functions; the piece before it falls
//     through into it), checked the same way;
//   * a piece that keeps a conditional transfer's delay slot runs on into the
//     word after it, so that word becomes an entry too; a boundary right after
//     `jr`/`j` + delay slot is refused when a branch lands in that slot;
//   * the pieces of one old function never call each other in a cycle: the
//     emitter makes those crossings host calls, so a loop cut in two would
//     recurse on every iteration;
//   * every piece still resolves its `jr` tables and $ra resume points
//     exactly as the whole function did, or none of its splits are kept.
//
// A data word that merely looks like a code address therefore either lands on
// a split the recompiled code tolerates, or is rejected with a reason.

#include <ps1recomp/jump_analysis.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ps1recomp {

struct CodePointerScanInput {
  /// Reads one word of the module image; false outside it.
  WordReader readWord;
  /// The module image, [imageLo, imageHi).
  uint32_t imageLo = 0, imageHi = 0;
  /// Where functions live, [lo, hi) each. Words outside them are the data
  /// that is scanned. Empty: the whole image is both code and data.
  std::vector<std::pair<uint32_t, uint32_t>> codeRanges;
  /// Ranges no new entry may be placed in (e.g. [[local_jumps]] bodies).
  std::vector<std::pair<uint32_t, uint32_t>> noSplit;
};

/// The rejection reason given to a target that is a switch case label.
inline constexpr const char *kCodePointerSwitchCase = "a switch case label";

struct CodePointerScanResult {
  /// Pointer targets accepted as new function entries, ascending.
  std::vector<uint32_t> entries;
  /// Shared blocks that had to become entries so the new splits stay valid.
  std::vector<uint32_t> tails;
  /// Pointer targets turned down, with the reason.
  std::vector<std::pair<uint32_t, std::string>> rejected;
  /// Data words that pointed at a candidate (accepted or not).
  size_t pointerWords = 0;
};

/// \param funcs  the module's known function entries (any order)
CodePointerScanResult findCodePointerEntries(const CodePointerScanInput &in,
                                             const std::vector<uint32_t> &funcs);

} // namespace ps1recomp
