// Discriminator words for overlays that share a function's bytes
// (findDiscriminatorWord).
//
// Ground truth is Vagrant Story's battle-effect plugins at 0x800F9800: PLG134,
// PLG141 and PLG148 carry the same helper at 0x800FA294 (and PLG049 and
// PLG169 have functions whose first 256 bytes match but whose tails differ),
// so the resident check needs a word elsewhere in the plugin.

#include <gtest/gtest.h>
#include <ps1recomp/overlay_discriminator.h>

using namespace ps1recomp;

namespace {

constexpr uint32_t kBase = 0x800F9800;

OverlayImage image(std::vector<uint32_t> words,
                   std::vector<std::pair<uint32_t, uint32_t>> bodies) {
  OverlayImage m;
  m.base = kBase;
  for (uint32_t w : words)
    for (int b = 0; b < 4; ++b)
      m.bytes.push_back(static_cast<uint8_t>(w >> (8 * b)));
  m.bodies = std::move(bodies);
  return m;
}

} // namespace

TEST(OverlayDiscriminator, FirstDifferingWordInBothBodies) {
  auto m = image({1, 2, 3, 4}, {{kBase, kBase + 16}});
  auto n = image({1, 2, 9, 4}, {{kBase, kBase + 16}});
  EXPECT_EQ(findDiscriminatorWord(m, n), kBase + 8);
  EXPECT_EQ(findDiscriminatorWord(n, m), kBase + 8);
}

TEST(OverlayDiscriminator, PrefersWordsThatAreCodeInBoth) {
  // +0x4 differs but is data in n (outside its bodies); +0xC differs in code.
  auto m = image({1, 2, 3, 4}, {{kBase, kBase + 16}});
  auto n = image({1, 7, 3, 8}, {{kBase, kBase + 4}, {kBase + 8, kBase + 16}});
  EXPECT_EQ(findDiscriminatorWord(m, n), kBase + 12);
}

TEST(OverlayDiscriminator, FallsBackToRivalData) {
  auto m = image({1, 2, 3, 4}, {{kBase, kBase + 16}});
  auto n = image({1, 7, 3, 4}, {{kBase, kBase + 4}});
  EXPECT_EQ(findDiscriminatorWord(m, n), kBase + 4);
}

TEST(OverlayDiscriminator, NeverUsesOwnDataOrSelfModifiedWords) {
  // +0x4 differs but is data in m; +0x8 differs but is self-modified.
  auto m = image({1, 2, 3, 4, 5}, {{kBase, kBase + 4}, {kBase + 8, kBase + 20}});
  auto n = image({1, 6, 7, 4, 9}, {{kBase, kBase + 20}});
  m.smc.insert(kBase + 8);
  EXPECT_EQ(findDiscriminatorWord(m, n), kBase + 16);
}

TEST(OverlayDiscriminator, NoneWhenCodeIsIdentical) {
  // Same code; only a data word (outside both bodies) differs.
  auto m = image({1, 2, 3}, {{kBase, kBase + 8}});
  auto n = image({1, 2, 4}, {{kBase, kBase + 8}});
  EXPECT_EQ(findDiscriminatorWord(m, n), std::nullopt);
}

TEST(OverlayDiscriminator, NotPastTheRivalsEnd) {
  // m's only differing word lies past the end of n's image. RAM there may
  // still hold m's bytes from an earlier load, so it proves nothing.
  auto m = image({1, 2, 3}, {{kBase, kBase + 12}});
  auto n = image({1, 2}, {{kBase, kBase + 8}});
  EXPECT_EQ(findDiscriminatorWord(m, n), std::nullopt);
}
