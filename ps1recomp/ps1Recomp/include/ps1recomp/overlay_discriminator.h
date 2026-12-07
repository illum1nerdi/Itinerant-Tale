#pragma once

/// Telling apart overlays that share a function's bytes.
///
/// Overlays that load at the same address can contain the same function at
/// the same place (Vagrant Story's battle-effect plugins share whole helper
/// functions). The resident check in recomp_overlay_lookup hashes only the
/// function's own first bytes, so it can't tell which of them is in RAM. The
/// choice still matters: each copy calls its own overlay's functions directly
/// and reads its own overlay's switch tables. A discriminator is one code word
/// elsewhere in the overlay that differs from the rival overlay; checking it
/// picks the right copy.

#include <cstdint>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace ps1recomp {

struct OverlayImage {
  uint32_t base = 0;
  std::vector<uint8_t> bytes; ///< the image as loaded at `base`
  /// [lo, hi) of every translated function body. Only words in these are
  /// used: other words in a code range may be data the game rewrites.
  std::vector<std::pair<uint32_t, uint32_t>> bodies;
  std::set<uint32_t> smc; ///< words whose immediate the game rewrites

  bool word(uint32_t a, uint32_t &w) const;
  bool inBody(uint32_t a) const;
};

/// Address of a word in `m`'s function bodies that differs from the word at
/// the same address in `n`'s image: preferably one in `n`'s bodies too, then
/// any inside `n`'s image. Self-modified words of either are skipped.
/// nullopt if `m`'s code is the same as `n`'s wherever both have it.
std::optional<uint32_t> findDiscriminatorWord(const OverlayImage &m,
                                              const OverlayImage &n);

} // namespace ps1recomp
