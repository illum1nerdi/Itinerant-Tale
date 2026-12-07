#include <ps1recomp/overlay_discriminator.h>

#include <algorithm>

namespace ps1recomp {

bool OverlayImage::word(uint32_t a, uint32_t &w) const {
  if (a < base || bytes.size() < 4 || a - base > bytes.size() - 4)
    return false;
  const uint8_t *p = bytes.data() + (a - base);
  w = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
  return true;
}

bool OverlayImage::inBody(uint32_t a) const {
  for (const auto &[lo, hi] : bodies)
    if (a >= lo && a + 4 <= hi)
      return true;
  return false;
}

std::optional<uint32_t> findDiscriminatorWord(const OverlayImage &m,
                                              const OverlayImage &n) {
  auto bodies = m.bodies;
  std::sort(bodies.begin(), bodies.end());
  for (int pass = 0; pass < 2; ++pass)
    for (const auto &[lo, hi] : bodies)
      for (uint32_t a = (lo + 3) & ~3u; a + 4 <= hi; a += 4) {
        if (m.smc.count(a) || n.smc.count(a))
          continue;
        if (pass == 0 && !n.inBody(a))
          continue;
        uint32_t wm = 0, wn = 0;
        if (!m.word(a, wm) || !n.word(a, wn))
          continue;
        if (wm != wn)
          return a;
      }
  return std::nullopt;
}

} // namespace ps1recomp
