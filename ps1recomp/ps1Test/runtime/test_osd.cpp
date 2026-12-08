// On-screen indicators drawn by the host (runtime/gpu/osd.h).
#include <gtest/gtest.h>
#include <runtime/gpu/osd.h>

#include <array>

using ps1::gpu::drawOsd;

namespace {

std::vector<uint8_t> grey(uint32_t w, uint32_t h) { return std::vector<uint8_t>(w * h * 3, 0x80); }

int changed(const std::vector<uint8_t> &img) {
  int n = 0;
  for (size_t i = 0; i < img.size(); i += 3)
    n += img[i] != 0x80;
  return n;
}

// Bounding box of the changed pixels: {x0, y0, x1, y1}, inclusive.
std::array<int, 4> box(const std::vector<uint8_t> &img, uint32_t w) {
  std::array<int, 4> b{1 << 30, 1 << 30, -1, -1};
  for (size_t i = 0; i < img.size(); i += 3)
    if (img[i] != 0x80) {
      const int x = static_cast<int>((i / 3) % w), y = static_cast<int>((i / 3) / w);
      b = {std::min(b[0], x), std::min(b[1], y), std::max(b[2], x), std::max(b[3], y)};
    }
  return b;
}

} // namespace

TEST(Osd, NothingIsDrawnWhenNoIndicatorIsOn) {
  auto img = grey(320, 240);
  drawOsd(img, 320, 240, false);
  EXPECT_EQ(changed(img), 0);
}

TEST(Osd, FastForwardSitsInTheTopRightCorner) {
  auto img = grey(320, 240);
  drawOsd(img, 320, 240, true);
  const auto b = box(img, 320);
  EXPECT_EQ(b[0], 320 - 23);
  EXPECT_EQ(b[1], 8);
  EXPECT_EQ(b[2] - b[0] + 1, 15);
  EXPECT_EQ(b[3] - b[1] + 1, 13);
}

TEST(Osd, WideAndInterlacedModesScaleTheGlyph) {
  auto img = grey(640, 480);
  drawOsd(img, 640, 480, true);
  const auto b = box(img, 640);
  EXPECT_EQ(b[2] - b[0] + 1, 30);
  EXPECT_EQ(b[3] - b[1] + 1, 26);
  EXPECT_EQ(b[2], 640 - 16 - 1);

  auto tall = grey(640, 240); // 640 across, 240 down: 2 x 1
  drawOsd(tall, 640, 240, true);
  const auto t = box(tall, 640);
  EXPECT_EQ(t[2] - t[0] + 1, 30);
  EXPECT_EQ(t[3] - t[1] + 1, 13);
}

TEST(Osd, TheBugReportBannerSitsInTheTopLeftCorner) {
  using ps1::gpu::OsdBanner;
  auto img = grey(320, 240);
  drawOsd(img, 320, 240, false, OsdBanner::ReportSaved);
  const auto b = box(img, 320);
  EXPECT_EQ(b[0], 8);
  EXPECT_EQ(b[1], 8);
  // "BUG REPORT SAVED": 16 cells of 6, less the last gap, plus 3 each side.
  EXPECT_EQ(b[2] - b[0] + 1, 16 * 6 - 1 + 6);
  EXPECT_EQ(b[3] - b[1] + 1, 7 + 6);
  EXPECT_LT(b[2], 160); // well clear of the fast-forward glyph
}

TEST(Osd, BannerAndFastForwardShowTogether) {
  using ps1::gpu::OsdBanner;
  auto both = grey(320, 240), ffOnly = grey(320, 240);
  drawOsd(both, 320, 240, true, OsdBanner::ReportSaving);
  drawOsd(ffOnly, 320, 240, true);
  EXPECT_GT(changed(both), changed(ffOnly));
}

TEST(Osd, ABannerExpires) {
  using ps1::gpu::OsdBanner;
  ps1::gpu::Osd o;
  EXPECT_EQ(o.banner(), OsdBanner::None);
  o.showBanner(OsdBanner::ReportSaving, 60000);
  EXPECT_EQ(o.banner(), OsdBanner::ReportSaving);
  o.showBanner(OsdBanner::ReportSaved, 0);
  EXPECT_EQ(o.banner(), OsdBanner::None);
}

TEST(Osd, ATooSmallImageIsLeftAlone) {
  auto img = grey(8, 8);
  drawOsd(img, 8, 8, true);
  EXPECT_EQ(changed(img), 0);
  std::vector<uint8_t> shortBuf(10, 0x80); // smaller than w*h*3
  drawOsd(shortBuf, 320, 240, true);
  EXPECT_EQ(changed(shortBuf), 0);
}

TEST(Osd, ValueBannersShowTheNumber) {
  using ps1::gpu::OsdBanner;
  ps1::gpu::osd().showValue(OsdBanner::Brightness, -3, 1000);
  EXPECT_STREQ(ps1::gpu::osdBannerText(OsdBanner::Brightness), "BRIGHTNESS -0.3");
  ps1::gpu::osd().showValue(OsdBanner::Gamma, 12, 1000);
  EXPECT_STREQ(ps1::gpu::osdBannerText(OsdBanner::Gamma), "GAMMA 1.2");
  auto img = grey(320, 240);
  drawOsd(img, 320, 240, false, OsdBanner::Gamma);
  EXPECT_NE(img, grey(320, 240));
}

TEST(Osd, TheSaveStateBannerSitsAtTheBottomCentreClearOfTheHud) {
  using ps1::gpu::OsdBanner;
  ps1::gpu::osd().showState(OsdBanner::StateSaved, 3, 2000);
  auto img = grey(320, 240);
  drawOsd(img, 320, 240, false, OsdBanner::StateSaved);
  const auto b = box(img, 320);
  EXPECT_GT(b[1], 160); // nothing in the top two thirds (HP bar, map)
  EXPECT_EQ(b[3], 240 - 8 - 1);
  EXPECT_LE(std::abs((b[0] + b[2]) / 2 - 160), 1); // centred
}
