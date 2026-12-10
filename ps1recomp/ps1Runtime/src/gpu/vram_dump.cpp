#include <runtime/gpu/vram_dump.h>
#include <runtime/gpu/osd.h>
#include <runtime/gpu/screen_filter.h>

#include <algorithm>
#include <cstdio>
#include <fmt/format.h>
#include <runtime/metrics.h>
#include <vector>

namespace ps1::gpu {

bool writeVramPpm(const GPU &gpu, const char *path) {
  std::FILE *f = std::fopen(path, "wb");
  if (!f) {
    fmt::print(stderr, "[VRAM-DUMP] open failed: {}\n", path);
    return false;
  }
  constexpr uint32_t W = GPU::VRAM_WIDTH;
  constexpr uint32_t H = GPU::VRAM_HEIGHT;
  std::fprintf(f, "P6\n%u %u\n255\n", W, H);
  const Color16 *vram = gpu.getVRAM();
  std::vector<uint8_t> row(W * 3);
  uint64_t nonZero = 0;
  for (uint32_t y = 0; y < H; ++y) {
    for (uint32_t x = 0; x < W; ++x) {
      uint16_t p = vram[y * W + x].raw;
      row[x * 3 + 0] = static_cast<uint8_t>((p & 0x1F) << 3);
      row[x * 3 + 1] = static_cast<uint8_t>(((p >> 5) & 0x1F) << 3);
      row[x * 3 + 2] = static_cast<uint8_t>(((p >> 10) & 0x1F) << 3);
      if (p != 0)
        ++nonZero;
    }
    std::fwrite(row.data(), 1, row.size(), f);
  }
  std::fclose(f);
  metrics::count("vram_dump.written");
  metrics::setState("vram_dump.nonzero_pixels", static_cast<int64_t>(nonZero));
  fmt::print("[VRAM-DUMP] wrote {} ({}x{}), {} non-zero pixels\n", path, W, H,
             nonZero);
  return true;
}

void displaySize(const GPU &gpu, uint32_t &w, uint32_t &h) {
  displaySize(gpu.liveDisplayState(), w, h);
}

bool displayLines480(const DisplayState &ds) {
  // 480 lines need vertical resolution (bit 19) and interlace (bit 22);
  // bit 20 is the video mode (PAL).
  return ds.modeSet && (ds.stat & (1u << 19)) && (ds.stat & (1u << 22));
}

void displaySize(const DisplayState &ds, uint32_t &w, uint32_t &h) {
  // GPUSTAT reflects GP1(0x08) only once the game has sent it; many games
  // draw 320 wide without it (see the presenter).
  w = 320;
  h = 240;
  if (!ds.modeSet)
    return;
  const uint32_t stat = ds.stat;
  const bool lines480 = displayLines480(ds);
  h = lines480 ? 480 : 240;
  static constexpr uint32_t kWidths[4] = {256, 320, 512, 640};
  w = (stat & (1u << 16)) ? 368 : kWidths[(stat >> 17) & 3];
  // The vertical display range (GP1 07) sets how many scanlines show the
  // display area: a 224-line movie in a 240-line mode shows 224, not 16
  // lines of whatever VRAM follows. Doubled in 480-line interlaced mode.
  const uint32_t y1 = ds.y1, y2 = ds.y2;
  if (y2 > y1) {
    const uint32_t lines = (y2 - y1) * (lines480 ? 2u : 1u);
    if (lines >= 16 && lines < h)
      h = lines;
  }
}

void composeDisplay(const GPU &gpu, const Color16 *vram, std::vector<uint8_t> &rgb,
                    uint32_t &w, uint32_t &h) {
  composeDisplay(gpu.liveDisplayState(), vram, rgb, w, h);
}

void composeDisplay(const DisplayState &ds, const Color16 *vram, std::vector<uint8_t> &rgb,
                    uint32_t &w, uint32_t &h) {
  constexpr uint32_t VW = GPU::VRAM_WIDTH, VH = GPU::VRAM_HEIGHT;
  displaySize(ds, w, h);
  const uint32_t x0 = ds.x0, y0 = ds.y0;
  const bool rgb24 = ds.modeSet && (ds.stat & (1u << 21));
  rgb.assign(static_cast<size_t>(w) * h * 3, 0);
  if (ds.blanked)
    return; // display off: black
  for (uint32_t y = 0; y < h; ++y) {
    const Color16 *line = vram + ((y0 + y) % VH) * VW;
    uint8_t *out = rgb.data() + static_cast<size_t>(y) * w * 3;
    if (rgb24) {
      // 24-bit: the line is a byte stream R,G,B,R,G,B... over the halfwords
      // starting at x0 (little-endian), wrapping at the VRAM edge.
      for (uint32_t b = 0; b < w * 3; ++b) {
        const uint32_t hw = x0 + b / 2;
        const uint16_t p = line[hw % VW].raw;
        out[b] = static_cast<uint8_t>((b & 1) ? (p >> 8) : (p & 0xFF));
      }
    } else {
      for (uint32_t x = 0; x < w; ++x) {
        const uint16_t p = line[(x0 + x) % VW].raw;
        // 5 -> 8 bits as c*255/31 (what the OpenGL presenter's RGB5 texture
        // samples), so both presenters and the dumps agree.
        auto x5 = [](uint32_t c) { return static_cast<uint8_t>((c << 3) | (c >> 2)); };
        out[x * 3 + 0] = x5(p & 0x1F);
        out[x * 3 + 1] = x5((p >> 5) & 0x1F);
        out[x * 3 + 2] = x5((p >> 10) & 0x1F);
      }
    }
  }
}

void composeDisplaySnapshot(const GPU &gpu, std::vector<Color16> &vram, DisplayState &ds,
                            std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h) {
  gpu.copyDisplaySnapshot(vram, ds, rgb);
  if (!rgb.empty()) {
    displaySize(ds, w, h); // the true-colour picture is the display area
    return;
  }
  composeDisplay(ds, vram.data(), rgb, w, h);
}

void composePresentSnapshot(const GPU &gpu, std::vector<Color16> &vram, DisplayState &ds,
                            std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h,
                            uint32_t &scale) {
  std::shared_ptr<const HiResFrame> hi;
  gpu.copyDisplaySnapshot(vram, ds, rgb, hi);
  scale = 1;
  if (hi) {
    composeHiResFrame(*hi, rgb); // outside the lock, on the caller's thread
    scale = hi->n;
    w = hi->w * hi->n;
    h = hi->h * hi->n;
    if (scale > 1 && filterSettings().downsample.load(std::memory_order_relaxed)) {
      downsampleRgb(rgb, w, h, scale);
      w = hi->w;
      h = hi->h;
      scale = 1;
    }
    return;
  }
  if (!rgb.empty()) {
    displaySize(ds, w, h);
    return;
  }
  composeDisplay(ds, vram.data(), rgb, w, h);
}

void downsampleRgb(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, uint32_t n) {
  if (n <= 1 || w % n || h % n || rgb.size() < static_cast<size_t>(w) * h * 3)
    return;
  const uint32_t ow = w / n, oh = h / n, half = n * n / 2;
  // Row by row, in place: output row y only reads input rows y*n.., which
  // are at or after it, and is written before any later row is read.
  std::vector<uint32_t> acc(static_cast<size_t>(ow) * 3);
  for (uint32_t oy = 0; oy < oh; ++oy) {
    std::fill(acc.begin(), acc.end(), 0u);
    for (uint32_t dy = 0; dy < n; ++dy) {
      const uint8_t *in = rgb.data() + static_cast<size_t>(oy * n + dy) * w * 3;
      for (uint32_t ox = 0; ox < ow; ++ox) {
        uint32_t *a = &acc[static_cast<size_t>(ox) * 3];
        for (uint32_t dx = 0; dx < n; ++dx, in += 3) {
          a[0] += in[0];
          a[1] += in[1];
          a[2] += in[2];
        }
      }
    }
    uint8_t *out = rgb.data() + static_cast<size_t>(oy) * ow * 3;
    for (size_t i = 0; i < acc.size(); ++i)
      out[i] = static_cast<uint8_t>((acc[i] + half) / (n * n));
  }
  rgb.resize(static_cast<size_t>(ow) * oh * 3);
}

bool writeDisplayPpm(const GPU &gpu, const char *path) {
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  if (gpu.composeTrueColorDisplay(rgb))
    displaySize(gpu, w, h);
  else
    composeDisplay(gpu, gpu.getVRAM(), rgb, w, h);
  std::FILE *f = std::fopen(path, "wb");
  if (!f)
    return false;
  std::fprintf(f, "P6\n%u %u\n255\n", w, h);
  std::fwrite(rgb.data(), 1, rgb.size(), f);
  std::fclose(f);
  return true;
}

bool writeDisplaySnapshotPpm(const GPU &gpu, const char *path) {
  std::vector<Color16> vram;
  DisplayState ds;
  std::vector<uint8_t> rgb;
  uint32_t w = 0, h = 0;
  composeDisplaySnapshot(gpu, vram, ds, rgb, w, h);
  drawOsd(rgb, w, h, osd().fastForward.load(std::memory_order_relaxed),
          osd().banner());
  std::FILE *f = std::fopen(path, "wb");
  if (!f)
    return false;
  std::fprintf(f, "P6\n%u %u\n255\n", w, h);
  std::fwrite(rgb.data(), 1, rgb.size(), f);
  std::fclose(f);
  return true;
}

} // namespace ps1::gpu
