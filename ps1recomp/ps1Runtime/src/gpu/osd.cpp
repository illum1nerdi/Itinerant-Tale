#include "runtime/gpu/osd.h"

#include <algorithm>

namespace ps1::gpu {

Osd &osd() {
  static Osd state;
  return state;
}

namespace {

// The fast-forward glyph at 1x: two right-pointing triangles, 7 wide and 11
// tall each, touching. '#' fill, '.' outline, ' ' transparent.
constexpr int kGlyphW = 15, kGlyphH = 13;
constexpr const char *kGlyph[kGlyphH] = {
    "..     ..      ",
    ".#.    .#.     ",
    ".##.   .##.    ",
    ".###.  .###.   ",
    ".####. .####.  ",
    ".#####..#####. ",
    ".######.######.",
    ".#####..#####. ",
    ".####. .####.  ",
    ".###.  .###.   ",
    ".##.   .##.    ",
    ".#.    .#.     ",
    "..     ..      ",
};

} // namespace

void drawOsd(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, bool fastForward) {
  if (!fastForward || w == 0 || h == 0 || rgb.size() < static_cast<size_t>(w) * h * 3)
    return;
  // One glyph pixel per PS1 pixel at 320x240; 640-wide modes get 2 across,
  // 480-line modes 2 down, so the shape survives the 4:3 stretch.
  const int sx = std::max(1, static_cast<int>((w + 160) / 320));
  const int sy = std::max(1, static_cast<int>((h + 120) / 240));
  const int x0 = static_cast<int>(w) - (kGlyphW + 8) * sx;
  const int y0 = 8 * sy;
  if (x0 < 0)
    return;
  for (int gy = 0; gy < kGlyphH; ++gy)
    for (int gx = 0; gx < kGlyphW; ++gx) {
      const char c = kGlyph[gy][gx];
      if (c == ' ')
        continue;
      const uint8_t r = c == '#' ? 0xF0 : 0x10, g = c == '#' ? 0xE8 : 0x10,
                    b = c == '#' ? 0xD8 : 0x10;
      for (int py = 0; py < sy; ++py)
        for (int px = 0; px < sx; ++px) {
          const int x = x0 + gx * sx + px, y = y0 + gy * sy + py;
          if (x < 0 || y < 0 || x >= static_cast<int>(w) || y >= static_cast<int>(h))
            continue;
          uint8_t *p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
          p[0] = r;
          p[1] = g;
          p[2] = b;
        }
    }
}

} // namespace ps1::gpu
