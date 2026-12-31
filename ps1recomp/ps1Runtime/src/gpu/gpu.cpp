#include <map>
#include "runtime/gpu/gpu.h"
#include "runtime/profile.h"
#include "runtime/gpu/vram_dump.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/gpu/widescreen.h"
#include "runtime/gpu/model_replace.h"
#include <functional>
#include "runtime/emuptr.h"
#include <cmath>
#include <runtime/platform_compat.h>
#include <cstdlib>
#include "runtime/metrics.h"
#include <algorithm>
#include <thread>
#include <condition_variable>
#include <deque>
#include <atomic>
#include <array>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <fmt/format.h>
#include <initializer_list>
#include <type_traits>
#include <unordered_map>
#include <string>
#include <utility>

namespace ps1::gpu {

namespace {

// psx-spx "Dithering": the 4x4 offsets added to the 8-bit colour.
constexpr int8_t kDither[4][4] = {
    {-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};

// One channel of a semi-transparency mode at 8 bits (applyBlend's formulas).
inline int blendChannel(int mode, int f, int b) {
  int out;
  switch (mode) {
  case 0: out = (b + f) / 2; break;
  case 1: out = b + f; break;
  case 2: out = b - f; break;
  default: out = b + f / 4; break;
  }
  return std::clamp(out, 0, 255);
}

// True colour's display scale: an 8-bit colour on the GPU's internal scale
// (a 5-bit channel c is c << 3) to the 0-255 the display shows. Exact at
// those points, where it gives composeDisplay's 5-to-8-bit expansion (so a
// pixel shows the same in either colour depth), and linear between them.
const std::array<uint8_t, 256> &trueColorLut() {
  static const std::array<uint8_t, 256> lut = [] {
    std::array<uint8_t, 256> t{};
    auto x5 = [](int c) { return (c << 3) | (c >> 2); };
    for (int v = 0; v < 256; ++v) {
      const int c = v >> 3, a = x5(c), b = c < 31 ? x5(c + 1) : 255 + 8;
      t[v] = static_cast<uint8_t>(std::min(255, a + ((b - a) * (v & 7) + 4) / 8));
    }
    return t;
  }();
  return lut;
}

Color24 extractColor24(uint32_t word) {
  Color24 c;
  c.r = word & 0xFF;
  c.g = (word >> 8) & 0xFF;
  c.b = (word >> 16) & 0xFF;
  return c;
}

} // namespace

GPU::GPU() {
  if (const char *e = std::getenv("PS1_SHADOW_THREAD"); e && *e && std::strcmp(e, "0") == 0)
    shadowThreadsWanted_ = 0;
  if (const char *e = std::getenv("PS1_SHADOW_THREADS"); e && *e)
    shadowThreadsWanted_ = std::clamp(std::atoi(e), 0, 8);
  vram_.resize(VRAM_WIDTH * VRAM_HEIGHT);
  displayVram_.resize(VRAM_WIDTH * VRAM_HEIGHT);
  grQ_ = std::make_unique<hrgpu::Queue>();
  grDirty_.assign((VRAM_WIDTH / 16) * (VRAM_HEIGHT / 16), 1);
  grStamp_.assign(VRAM_WIDTH * VRAM_HEIGHT, 0);
  // (On by default where the presenter can replay; the CPU pass otherwise.)
  if (const char *e = std::getenv("PS1_GPU_REPLAY"); e && *e)
    grWant_.store(std::strcmp(e, "0") != 0, std::memory_order_relaxed);
  reset();
  if (const char *path = std::getenv("PS1_GPU_RECORD"); path && *path) {
    if (std::FILE *f = std::fopen(path, "wb")) {
      std::setvbuf(f, nullptr, _IOFBF, 1 << 22);
      std::fwrite(kGpuRecordMagic, 1, sizeof(kGpuRecordMagic) - 1, f);
      const char *mb = std::getenv("PS1_GPU_RECORD_MB");
      recordLeft_ = (mb ? std::strtoull(mb, nullptr, 10) : 2048) << 20;
      recordFile_.store(f, std::memory_order_release);
      fmt::print(stderr, "[GPU] recording GPU input to {} (game data: never commit it)\n", path);
    }
  }
}

GPU::~GPU() {
  shadowStop();
  std::lock_guard<std::mutex> lock(recordMutex_);
  if (std::FILE *f = recordFile_.exchange(nullptr))
    std::fclose(f);
}

void GPU::record(char tag, const void *data, size_t bytes, const void *data2, size_t bytes2) {
  std::lock_guard<std::mutex> lock(recordMutex_);
  std::FILE *f = recordFile_.load(std::memory_order_relaxed);
  if (!f)
    return;
  const size_t total = 1 + bytes + bytes2;
  if (total > recordLeft_) {
    recordFile_.store(nullptr, std::memory_order_relaxed);
    std::fclose(f);
    fmt::print(stderr, "[GPU] recording stopped at its size limit\n");
    return;
  }
  recordLeft_ -= total;
  std::fputc(tag, f);
  if (bytes)
    std::fwrite(data, 1, bytes, f);
  if (bytes2)
    std::fwrite(data2, 1, bytes2, f);
}

void GPU::reset() {
  roomZ_.clear();
  roomZDrop();
  // 0x14802000: post-reset hardware default, bit 23 = display disabled.
  // The real BIOS sends GP1(0x03,0) to enable display after booting.
  // main_host.cpp does this explicitly after initialization.
  gpuStat_ = 0x14802000;
  gpuRead_ = 0;
  expectedCommandWords_ = 0;
  isCommandExecuting_ = false;
  polyline_ = false;
  commandQueue_.clear();

  drawOffsetX_ = 0;
  drawOffsetY_ = 0;
  drawAreaX1_ = 0;
  drawAreaY1_ = 0;
  drawAreaX2_ = 1023;
  drawAreaY2_ = 511;
  ditherEnable_ = false;
  maskSet_ = 0;
  maskCheck_ = false;
  currentTexpage_ = 0;
  texDisableAllowed_ = false;
  texWindowMaskX_ = texWindowMaskY_ = 0;
  texWindowOffsetX_ = texWindowOffsetY_ = 0;
  displayModeSet_ = false;
  displayAreaSet_ = false;

  displayVRAMXStart_ = 0;
  displayVRAMYStart_ = 0;
  displayX1_ = 0;
  displayX2_ = 256;
  displayY1_ = 0;
  displayY2_ = 240;

  vramTransfer_.transferWordsRemaining = 0;
  vramTransfer_.isWritingToVRAM = false;
  vramTransfer_.isReadingFromVRAM = false;
  vramTransfer_.isCopyingVRAM = false;

  std::fill(vram_.begin(), vram_.end(), Color16{0});
  std::fill(displayVram_.begin(), displayVram_.end(), Color16{0});
  texSrc_.reset();
  for (WideSlot &w : wide_) {
    w.key.store(0, std::memory_order_relaxed);
    w.n3d.store(0, std::memory_order_relaxed);
    w.ncopy.store(0, std::memory_order_relaxed);
    w.p43.store(false, std::memory_order_relaxed);
    w.shown = false;
    w.cleared = false;
  }
  std::fill(packetTags_.begin(), packetTags_.end(), PacketTag{});
  curSlot_ = -2;
  wholeSlot_ = -1;
  winX1_ = winY1_ = 1;
  winX2_ = winY2_ = 0;
  if (tagOverlay_)
    std::fill(cls_.begin(), cls_.end(), uint8_t{0});
  if (trueColor_)
    applyTrueColor(true); // every pixel back to its (zero) VRAM word's colour
  resetHiResTags();
  std::lock_guard<std::mutex> lock(displayMutex_);
  displayRgb_.clear();
  displayHi_.reset();
}

void GPU::setInternalRes(int scale) {
  scale = std::clamp(scale, 1, 4);
  const int old = hrScale_;
  const bool replaying = grOn_; // then the slots' own pixels are out of date
  shadowJoin(); // the worker is idle while the buffers are swapped
  // A live switch keeps what was drawn: every block whose tag is current is
  // resampled (nearest) to the new scale; the rest shows its VRAM word.
  std::vector<Color16> oldPix;
  std::vector<uint16_t> oldTag;
  if (!grOn_ && old > 1 && scale > 1 && old != scale && hrVram_.size() == static_cast<size_t>(VRAM_WIDTH) * VRAM_HEIGHT * old * old) {
    oldPix = std::move(hrVram_);
    oldTag = std::move(hrTag_);
  }
  if (grOn_ && scale == 1) { // GPU replay needs a scale above 1
    grOn_ = false;
    grOnPub_.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> l(grQ_->mu);
    grQ_->restart(0);
    wideHold();
  }
  hrScale_ = scale;
  hrRetag_ = false;
  roomZ_.clear(); // regions made at the old scale
  roomBind_.drawn = ~0u;
  roomBind_.curSeen.clear();
  roomBind_.seen1.clear();
  roomBind_.groupDrawn.clear();
  roomBind_.cam = {};
  if (scale == 1)
    shadowStop();
  if (scale == 1) {
    hrVram_.clear();
    hrVram_.shrink_to_fit();
    hrTag_.clear();
    hrTag_.shrink_to_fit();
  } else {
    hrVram_.assign(static_cast<size_t>(VRAM_WIDTH) * VRAM_HEIGHT * scale * scale, Color16{0});
    hrTag_.resize(vram_.size());
    resetHiResTags();
    if (shadowThreadsWanted_ > 0 && !sq_ && !grOn_)
      shadowStart();
    if (!oldPix.empty()) {
      const size_t n = scale, o = old, hwN = VRAM_WIDTH * n, hwO = VRAM_WIDTH * o;
      for (size_t y = 0; y < VRAM_HEIGHT; ++y)
        for (size_t x = 0; x < VRAM_WIDTH; ++x) {
          const size_t idx = y * VRAM_WIDTH + x;
          if (oldTag[idx] != vram_[idx].raw)
            continue;
          hrTag_[idx] = vram_[idx].raw;
          for (size_t j = 0; j < n; ++j)
            for (size_t i = 0; i < n; ++i)
              hrVram_[(y * n + j) * hwN + x * n + i] =
                  oldPix[(y * o + j * o / n) * hwO + x * o + i * o / n];
        }
    }
  }
  updateTagging();
  // Widescreen: the wide slots keep their pictures, resampled (nearest) to
  // the new scale, so the buffer on screen stays wide through the switch.
  const size_t wideOld = wsW_ > 320 ? static_cast<size_t>(wsW_) * old * kWideRows * old : 0;
  const size_t wideNew = wsW_ > 320 ? static_cast<size_t>(wsW_) * scale * kWideRows * scale : 0;
  const bool keepWide = wideNew && old != scale && wide_[0].pix.size() == wideOld;
  if (keepWide) {
    const size_t oW = static_cast<size_t>(wsW_) * old, nW = static_cast<size_t>(wsW_) * scale;
    const size_t nH = static_cast<size_t>(kWideRows) * scale;
    for (WideSlot &w : wide_) {
      std::vector<Color16> np(wideNew);
      if (replaying) {
        w.pix = std::move(np);
        continue;
      }
      for (size_t y = 0; y < nH; ++y) {
        const Color16 *src = w.pix.data() + (y * old / scale) * oW;
        Color16 *dst = np.data() + y * nW;
        for (size_t x = 0; x < nW; ++x)
          dst[x] = src[x * old / scale];
      }
      w.pix = std::move(np);
    }
    curSlot_ = -2;
  } else {
    configureWide();
  }
  hrScalePub_.store(scale, std::memory_order_release);
  // (A kept wide picture stays on show until the next snapshot.)
  if (!keepWide) {
    std::lock_guard<std::mutex> lock(displayMutex_);
    displayHi_.reset();
  }
}

void GPU::applyInternalRes() {
  const int want = hrScaleReq_.exchange(0, std::memory_order_acq_rel);
  if (want == 0 || want == hrScale_)
    return;
  shadowJoin(); // (setInternalRes joins too; do it before holding the snapshot out)
  // Keep the VBlank snapshot (which reads the shadow buffers and the wide
  // slots) out while they are swapped: it sets hrSnapBusy_ and then looks at
  // hrSwitching_; we set hrSwitching_ and then look at hrSnapBusy_.
  hrSwitching_.store(true, std::memory_order_seq_cst);
  while (hrSnapBusy_.load(std::memory_order_seq_cst) != 0)
    std::this_thread::yield();
  setInternalRes(want);
  hrSwitching_.store(false, std::memory_order_seq_cst);
}

void GPU::resetHiResTags() {
  if (hrScale_ <= 1)
    return;
  if (sq_) { // the worker's queue is moot: drain it, take VRAM as it is now
    shadowJoin();
    shadowResync();
  }
  // A tag that can't match: every block shows its VRAM word until drawn.
  for (size_t i = 0; i < vram_.size(); ++i)
    hrTag_[i] = static_cast<uint16_t>(~vram_[i].raw);
  if (grOn_) { // GPU replay: the target starts over, every tile is sent again
    std::lock_guard<std::mutex> l(grQ_->mu);
    grQ_->restart(hrScale_, grWideW());
    std::fill(grDirty_.begin(), grDirty_.end(), uint8_t{1});
    wideHold(); // what was recorded for the wide buffers went with it
  }
}

void GPU::materializeHiRes(uint32_t idx) {
  const uint16_t word = vram_[idx].raw;
  if (hrTag_[idx] == word)
    return;
  const int n = hrScale_;
  const size_t hw = static_cast<size_t>(VRAM_WIDTH) * n;
  const size_t x = idx % VRAM_WIDTH, y = idx / VRAM_WIDTH;
  for (int j = 0; j < n; ++j)
    std::fill_n(hrVram_.begin() + (y * n + j) * hw + x * n, n, Color16{word});
  hrTag_[idx] = word;
}

namespace {
// floor(a / b) for b > 0.
inline int64_t floorDiv(int64_t a, int64_t b) {
  const int64_t q = a / b;
  return (a % b != 0 && a < 0) ? q - 1 : q;
}

// One interpolated attribute along a span: (w0*q0 + w1*q1 + w2*q2) / area,
// stepped one sample at a time without a divide. The numerator is >= 0
// inside the triangle (every w >= 0, every q >= 0), so the truncating
// division of the per-sample form is the floor kept here as quotient and
// remainder: the same value at every sample.
struct SpanLerp {
  int64_t q = 0, r = 0, dq = 0, dr = 0;
  // The step per sample, once per triangle.
  void setStep(int64_t dNum, int64_t area) {
    dq = floorDiv(dNum, area);
    dr = dNum - dq * area; // 0 <= dr < area
  }
  // The value at a span's first sample.
  void start(int64_t num, int64_t area) {
    q = num / area;
    r = num - q * area;
  }
  void step(int64_t area) {
    q += dq;
    r += dr;
    if (r >= area) {
      r -= area;
      ++q;
    }
  }
};
// The texel range [lo,hi] of one axis through the E2 texture window (mask
// and offset in texels): what sampleTexel can reach.
void windowRange(int lo, int hi, int mask, int off, int &olo, int &ohi) {
  if (!mask) {
    olo = lo;
    ohi = hi;
    return;
  }
  off &= mask;
  const int pass = 0xFF & ~mask; // the bits that pass through
  if ((pass & (pass + 1)) != 0) {
    // A mask that is not one run of high bits (the passing bits are not the
    // low ones, e.g. 0x40): the reachable texels are not a range, so take
    // the exact bounds of what [lo,hi] maps to.
    olo = 255;
    ohi = 0;
    for (int u = lo; u <= hi; ++u) {
      const int m = (u & pass) | off;
      olo = std::min(olo, m);
      ohi = std::max(ohi, m);
    }
    return;
  }
  if ((lo & mask) == (hi & mask)) { // inside one repeat of the window
    olo = (lo & ~mask) | off;
    ohi = (hi & ~mask) | off;
  } else { // the whole window
    olo = off;
    ohi = off | (0xFF & ~mask);
  }
  if (olo > ohi)
    std::swap(olo, ohi);
}

// Samples a replacement texture (texture_replace.h) at a texel position:
// whole texel (before the texture window) plus a 16-bit fraction. Nearest or
// bilinear (the Bilinear screen filter), clamped to the primitive's texel
// region so neighbouring textures in a sheet never bleed in. Transparency
// and the semi-transparency bit come from the nearest pixel's alpha, so
// cut-out edges stay hard at the replacement's resolution.
struct RepSampler {
  const uint8_t *px = nullptr;
  int w = 0, h = 0, R = 1;
  int x0 = 0, x1 = 0, y0 = 0, y1 = 0; // the region, in replacement pixels
  int u0 = 0, v0 = 0;                 // the source's corner, in page texels
  int wmx = 0, wox = 0, wmy = 0, woy = 0;
  int64_t bias = 0; // half a target sample, in 16.16 replacement pixels
  bool bilinear = false;

  void init(const texrep::Replacement &rep, int repU0, int repV0, int uLo, int uHi, int vLo,
            int vHi, int n, int mx, int ox, int my, int oy) {
    px = rep.img.rgba.data();
    w = rep.img.w;
    h = rep.img.h;
    R = rep.scale;
    u0 = repU0;
    v0 = repV0;
    wmx = mx;
    wox = ox & mx;
    wmy = my;
    woy = oy & my;
    int a, b, c, d;
    windowRange(uLo, uHi, mx, ox, a, b);
    windowRange(vLo, vHi, my, oy, c, d);
    x0 = std::clamp((a - u0) * R, 0, w - 1);
    x1 = std::clamp((b - u0 + 1) * R - 1, 0, w - 1);
    y0 = std::clamp((c - v0) * R, 0, h - 1);
    y1 = std::clamp((d - v0 + 1) * R - 1, 0, h - 1);
    x1 = std::max(x1, x0);
    y1 = std::max(y1, y0);
    bias = static_cast<int64_t>(R) * 32768 / n;
    bilinear = filterSettings().current() == ScreenFilter::Bilinear;
  }
  // False: transparent. Else the colour (8 bits) and the STP bit.
  bool sample(int ui, int fu, int vi, int fv, int &r, int &g, int &b, uint16_t &stp) const {
    ui = (ui & ~wmx) | wox;
    vi = (vi & ~wmy) | woy;
    int64_t X = (static_cast<int64_t>(ui - u0) * 65536 + fu) * R + bias;
    int64_t Y = (static_cast<int64_t>(vi - v0) * 65536 + fv) * R + bias;
    auto at = [&](int x, int y) {
      return px + (static_cast<size_t>(std::clamp(y, y0, y1)) * w + std::clamp(x, x0, x1)) * 4;
    };
    if (!bilinear) {
      const uint8_t *p = at(static_cast<int>(X >> 16), static_cast<int>(Y >> 16));
      if (p[3] < 64)
        return false;
      r = p[0];
      g = p[1];
      b = p[2];
      stp = p[3] < 192 ? 0x8000 : 0;
      return true;
    }
    X -= 32768;
    Y -= 32768;
    const int ix = static_cast<int>(X >> 16), iy = static_cast<int>(Y >> 16);
    const int fx = static_cast<int>(X & 0xFFFF), fy = static_cast<int>(Y & 0xFFFF);
    const uint8_t *t[4] = {at(ix, iy), at(ix + 1, iy), at(ix, iy + 1), at(ix + 1, iy + 1)};
    const int64_t wt[4] = {int64_t(65536 - fx) * (65536 - fy), int64_t(fx) * (65536 - fy),
                           int64_t(65536 - fx) * fy, int64_t(fx) * fy};
    const uint8_t *nearest = t[(fx >= 32768 ? 1 : 0) + (fy >= 32768 ? 2 : 0)];
    if (nearest[3] < 64)
      return false;
    int64_t sr = 0, sg = 0, sb = 0, sw = 0;
    for (int i = 0; i < 4; ++i)
      if (t[i][3] >= 64) {
        sr += wt[i] * t[i][0];
        sg += wt[i] * t[i][1];
        sb += wt[i] * t[i][2];
        sw += wt[i];
      }
    r = static_cast<int>(sr / sw);
    g = static_cast<int>(sg / sw);
    b = static_cast<int>(sb / sw);
    stp = nearest[3] < 192 ? 0x8000 : 0;
    return true;
  }
};
} // namespace

// Polygon and rectangle vertex coordinates are 11-bit signed (psx-spx); bits above bit 10
// are ignored. Applied before the drawing offset, as for lines.
static inline int polyCoord(uint32_t v) {
  return (static_cast<int32_t>(v << 21)) >> 21;
}

void GPU::texSource(int x, int y, int w, int h, const uint16_t *words, size_t stride,
                    const uint64_t *hash) {
  w = std::min(w, 1024);
  h = std::min(h, 512);
  if (x >= 0 && y >= 0 && x + w <= 1024 && y + h <= 512 && hash) {
    texSrc_.addHashed(x, y, w, h, *hash);
  } else if (!words || x < 0 || y < 0 || x + w > 1024 || y + h > 512) {
    // (A rect wrapping VRAM's edge is no source; add() drops what it hit.)
    texSrc_.add(reinterpret_cast<const uint16_t *>(vram_.data()), x, y, w, h);
  } else {
    texSrc_.addHashed(x, y, w, h, texrep::Tracker::hashRect(words, stride, w, h));
  }
  if (!texrep::controller().active())
    return;
  // A pack's files for this texture start decoding now (rooms upload while
  // loading, so they are usually ready by the first draw).
  if (const texrep::Tracker::Source *s = texSrc_.find(x, y, x + w - 1, y + h - 1);
      s && s->x == x && s->y == y && s->w == w && s->h == h)
    texrep::controller().prefetch(s->hash, w, h);
}

void GPU::texDrawCheck(uint32_t opcode) {
  if (texSrc_.size() == 0)
    return;
  // Whether the draw area holds any source, kept until either changes.
  if (texDrawGen_ != texSrc_.generation() || texArea_[0] != drawAreaX1_ ||
      texArea_[1] != drawAreaY1_ || texArea_[2] != drawAreaX2_ || texArea_[3] != drawAreaY2_) {
    texDrawGen_ = texSrc_.generation();
    texArea_[0] = drawAreaX1_;
    texArea_[1] = drawAreaY1_;
    texArea_[2] = drawAreaX2_;
    texArea_[3] = drawAreaY2_;
    texDrawHits_ = drawAreaX2_ >= drawAreaX1_ && drawAreaY2_ >= drawAreaY1_ &&
                   texSrc_.overlaps(drawAreaX1_, drawAreaY1_, drawAreaX2_ - drawAreaX1_ + 1,
                                    drawAreaY2_ - drawAreaY1_ + 1);
  }
  if (!texDrawHits_)
    return;
  // Rendering into a texture (render-to-texture): the primitive's box in
  // the draw area stops being the texture that was uploaded there. Lines
  // count as the whole draw area.
  int x0 = drawAreaX1_, y0 = drawAreaY1_, x1 = drawAreaX2_, y1 = drawAreaY2_;
  auto vtx = [&](uint32_t word, int &x, int &y) {
    x = polyCoord(word & 0xFFFF) + drawOffsetX_;
    y = polyCoord(word >> 16) + drawOffsetY_;
  };
  if (opcode < 0x40) {
    const int stride = 1 + ((opcode & 0x04) ? 1 : 0) + ((opcode & 0x10) ? 1 : 0);
    const int verts = (opcode & 0x08) ? 4 : 3;
    int bx0 = 1 << 20, by0 = 1 << 20, bx1 = -(1 << 20), by1 = -(1 << 20);
    for (int i = 0; i < verts; ++i) {
      int x, y;
      vtx(commandQueue_[1 + i * stride], x, y);
      bx0 = std::min(bx0, x);
      by0 = std::min(by0, y);
      bx1 = std::max(bx1, x);
      by1 = std::max(by1, y);
    }
    x0 = std::max(x0, bx0);
    y0 = std::max(y0, by0);
    x1 = std::min(x1, bx1);
    y1 = std::min(y1, by1);
  } else if (opcode >= 0x60) {
    int x, y, w = 1, h = 1;
    vtx(commandQueue_[1], x, y);
    switch ((opcode >> 3) & 3) {
    case 0: {
      const uint32_t sz = commandQueue_[(opcode & 0x04) ? 3 : 2];
      w = static_cast<int>(sz & 0xFFFF);
      h = static_cast<int>(sz >> 16);
      break;
    }
    case 2: w = h = 8; break;
    case 3: w = h = 16; break;
    default: break;
    }
    x0 = std::max(x0, x);
    y0 = std::max(y0, y);
    x1 = std::min(x1, x + w - 1);
    y1 = std::min(y1, y + h - 1);
  }
  if (x1 >= x0 && y1 >= y0)
    texSrc_.invalidate(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

void GPU::texLookup(uint16_t tpage, uint16_t clut, int uLo, int uHi, int vLo, int vHi) {
  texUse_ = {};
  texrep::Controller &ctl = texrep::controller();
  if (!ctl.active())
    return;
  ++texLookups_;
  int a, b, c, d;
  windowRange(uLo, uHi, texWindowMaskX_, texWindowOffsetX_, a, b);
  windowRange(vLo, vHi, texWindowMaskY_, texWindowOffsetY_, c, d);
  const int depth = std::min((tpage >> 7) & 3, 2);
  const int ppw = depth == 0 ? 4 : depth == 1 ? 2 : 1; // texels per VRAM word
  const int tpX = (tpage & 0xF) * 64, tpY = ((tpage >> 4) & 1) * 256;
  const int x0 = tpX + a / ppw, x1 = tpX + b / ppw, y0 = tpY + c, y1 = tpY + d;
  if (x1 >= static_cast<int>(VRAM_WIDTH) || y1 >= static_cast<int>(VRAM_HEIGHT))
    return;
  const texrep::Tracker::Source *s = texSrc_.find(x0, y0, x1, y1);
  if (!s && (b > a || d > c)) {
    // UVs whose largest value is one past the last texel drawn (a 16-pixel
    // quad mapped 0..16): the texel at the far edge is never sampled.
    const int x1e = tpX + std::max(a, b - 1) / ppw, y1e = tpY + std::max(c, d - 1);
    s = texSrc_.find(x0, y0, x1e, y1e);
  }
  if (!s) {
    // PS1_TEXTURE_MISS=<n> (diagnostic): the first n regions no source
    // answers for, and whether one overlaps them (a newer source covers part).
    static const long missMax = [] {
      const char *e = std::getenv("PS1_TEXTURE_MISS");
      return e ? std::strtol(e, nullptr, 10) : 0L;
    }();
    static long missN = 0;
    if (missN < missMax) {
      ++missN;
      fmt::print(stderr, "[texrep] miss vblank {} words ({},{})-({},{}) depth {}: {}\n", vblanks_,
                 x0, y0, x1, y1, depth,
                 texSrc_.overlaps(x0, y0, x1 - x0 + 1, y1 - y0 + 1) ? "overlapped" : "no source");
    }
    return;
  }
  ++texFound_;
  // The CLUT as it is now: an animated CLUT is a new key per palette.
  uint16_t pal[256];
  const int nPal = depth == 0 ? 16 : depth == 1 ? 256 : 0;
  const size_t clutRow = static_cast<size_t>((clut >> 6) & 0x1FF) * VRAM_WIDTH;
  const int clutX = (clut & 0x3F) * 16;
  for (int i = 0; i < nPal; ++i)
    pal[i] = vram_[clutRow + (clutX + i) % VRAM_WIDTH].raw;
  texrep::Key k;
  k.tex = texrep::texKey(s->hash, depth);
  texUse_.tex = k.tex;
  texUse_.sx = s->x;
  texUse_.sy = s->y;
  texUse_.sw = s->w;
  texUse_.sh = s->h;
  k.clut = nPal ? static_cast<uint32_t>(texrep::hashWords(pal, nPal, 0)) : 0;
  const int texW = s->w * ppw, texH = s->h;
  // A source partly overwritten since its upload is not dumped: the picture
  // would no longer match its key.
  if (!texSrc_.overwritten(s))
    ctl.sampled(k, [&](texrep::RgbaImage &img) {
    img.w = texW;
    img.h = texH;
    img.rgba.resize(static_cast<size_t>(texW) * texH * 4);
    auto x5 = [](uint32_t v) { return static_cast<uint8_t>((v << 3) | (v >> 2)); };
    for (int y = 0; y < texH; ++y)
      for (int x = 0; x < texW; ++x) {
        const uint16_t word =
            vram_[static_cast<size_t>(s->y + y) * VRAM_WIDTH + s->x + x / ppw].raw;
        uint16_t t = word;
        if (depth == 0)
          t = pal[(word >> ((x & 3) * 4)) & 0xF];
        else if (depth == 1)
          t = pal[(word >> ((x & 1) * 8)) & 0xFF];
        uint8_t *o = &img.rgba[(static_cast<size_t>(y) * texW + x) * 4];
        o[0] = x5(t & 0x1F);
        o[1] = x5((t >> 5) & 0x1F);
        o[2] = x5((t >> 10) & 0x1F);
        o[3] = t == 0 ? 0 : (t & 0x8000) ? 128 : 255;
      }
  });
  bool covered = false;
  const texrep::Replacement *r = ctl.find(k, texW, texH, &covered);
  texCovered_ += covered;
  if (r) {
    ++texHit_;
    texUse_.rep = r;
    texUse_.u0 = (s->x - tpX) * ppw;
    texUse_.v0 = s->y - tpY;
  }
}

void GPU::shadowSpriteRep(const Vertex &v, int w, int h, int uBase, int vBase, bool raw,
                          bool blend, int cR, int cG, int cB) {
  shadowJoin();
  const int n = hrScale_;
  const int x0 = std::max(v.x, drawAreaX1_), x1 = std::min(v.x + w - 1, drawAreaX2_);
  const int y0 = std::max(v.y, drawAreaY1_), y1 = std::min(v.y + h - 1, drawAreaY2_);
  if (x0 > x1 || y0 > y1)
    return;
  RepSampler rs;
  const bool wrapU = uBase + w - 1 > 255, wrapV = vBase + h - 1 > 255;
  rs.init(*texUse_.rep, texUse_.u0, texUse_.v0, wrapU ? 0 : uBase, wrapU ? 255 : uBase + w - 1,
          wrapV ? 0 : vBase, wrapV ? 255 : vBase + h - 1, n, texWindowMaskX_, texWindowOffsetX_,
          texWindowMaskY_, texWindowOffsetY_);
  ++texReplaced_;
  texRepDrawn();
  const size_t hw = static_cast<size_t>(VRAM_WIDTH) * n;
  for (int py = y0; py <= y1; ++py) {
    const int vi = (vBase + py - v.y) & 0xFF;
    const size_t row = static_cast<size_t>(py % VRAM_HEIGHT);
    for (int pxl = x0; pxl <= x1; ++pxl) {
      const int ui = (uBase + pxl - v.x) & 0xFF;
      const size_t col = static_cast<size_t>(pxl % VRAM_WIDTH);
      const uint32_t idx = static_cast<uint32_t>(row * VRAM_WIDTH + col);
      if (hrTag_[idx] != vram_[idx].raw)
        materializeHiRes(idx);
      for (int j = 0; j < n; ++j) {
        Color16 *dst = hrVram_.data() + (row * n + j) * hw + col * n;
        for (int k = 0; k < n; ++k) {
          int r, g, b;
          uint16_t stp;
          if (!rs.sample(ui, k * 65536 / n, vi, j * 65536 / n, r, g, b, stp))
            continue;
          if (!raw) { // rectangles are never dithered
            r = std::min(r * cR / 128, 255);
            g = std::min(g * cG / 128, 255);
            b = std::min(b * cB / 128, 255);
          }
          Color16 o{static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | stp)};
          if (maskCheck_ && (dst[k].raw & 0x8000))
            continue;
          if (blend && stp)
            o = applyBlend(o, dst[k]);
          o.raw |= maskSet_;
          dst[k] = o;
        }
      }
    }
  }
}

GPU::RasterEnv GPU::liveEnv() const {
  RasterEnv e;
  e.vram = vram_.data();
  e.tags = const_cast<uint16_t *>(hrTag_.data());
  e.hrBase = const_cast<Color16 *>(hrVram_.data());
  e.n = hrScale_;
  e.maskCheck = maskCheck_;
  e.maskSet = maskSet_;
  e.dither = ditherEnable_ && ditherActive();
  e.hrDither = hrDither_.load(std::memory_order_relaxed);
  e.texFilter = texFilter_.load(std::memory_order_relaxed);
  e.matOnly = hrMaterializeOnly_;
  e.blendMode = blendMode_;
  e.wmx = texWindowMaskX_;
  e.wmy = texWindowMaskY_;
  e.wox = texWindowOffsetX_ & texWindowMaskX_;
  e.woy = texWindowOffsetY_ & texWindowMaskY_;
  e.rawOx = texWindowOffsetX_;
  e.rawOy = texWindowOffsetY_;
  return e;
}

void GPU::hiResTriangle(const HiResTri &tri) {
  const int n = hrScale_;
  rasterShadow(tri, {hrVram_.data(), static_cast<size_t>(VRAM_WIDTH) * n,
                     static_cast<size_t>(VRAM_HEIGHT) * n, drawAreaX1_ * n, drawAreaY1_ * n,
                     drawAreaX2_ * n + n - 1, drawAreaY2_ * n + n - 1, true, 0, 0},
               liveEnv());
}


// ---- The shadow workers -------------------------------------------------
// K threads, each with its own copy of 1x VRAM (it replays every plot record)
// and each drawing only the rows of 1x pixels y % K == its id: a block's
// samples, its tag and its materialising all lie in one row, so the threads
// write disjoint parts of hrVram_ and hrTag_ and never wait on each other.
// Every thread sees every job in submission order, so a pixel's blending order
// and a texture fetch's VRAM are what the single worker (and the inline pass)
// had.
int GPU::defaultShadowThreads() {
  const int hw = static_cast<int>(std::thread::hardware_concurrency());
  return std::clamp(hw - 2, 1, 4);
}

struct GPU::ShadowQ {
  struct Job {
    uint64_t seq = 0;
    int remaining = 0; // workers that have not finished it
    bool tri = false;
    HiResTri t;
    RasterEnv env;
    int clipX0 = 0, clipY0 = 0, clipX1 = 0, clipY1 = 0; // in samples
    int rx0 = 0, ry0 = 0, rx1 = 1023, ry1 = 511;        // VRAM pixels the job can touch
    std::vector<PlotRec> plots;
    size_t bytes = 0;
  };
  std::mutex mu; // the queue and the counters
  std::condition_variable cvWork, cvDone, cvSpace;
  std::deque<Job> q; // oldest first; a job stays until every worker has finished it
  uint64_t submitted = 0;
  uint64_t done = 0;            // jobs every worker has finished
  std::vector<uint64_t> doneBy; // per worker
  size_t bytes = 0;
  bool stop = false;
  std::vector<std::thread> th;
  static constexpr size_t kMaxBytes = 16u << 20;
  void submit(Job &&j) {
    std::unique_lock<std::mutex> l(mu);
    if (bytes >= kMaxBytes) {
      ps1::prof::Scope wait_(ps1::prof::ShadowWait);
      cvSpace.wait(l, [&] { return bytes < kMaxBytes; });
    }
    j.seq = ++submitted;
    j.remaining = static_cast<int>(th.size());
    bytes += j.bytes;
    q.push_back(std::move(j));
    l.unlock();
    cvWork.notify_all();
  }
};

void GPU::shadowStart() {
  if (sq_)
    return;
  const int k = std::max(1, shadowThreadsWanted_);
  sq_ = std::make_unique<ShadowQ>();
  shadowThreadsRunning_ = k;
  plotLog_.clear();
  wvs_.assign(static_cast<size_t>(k), {});
  shadowResync();
  ShadowQ *q = sq_.get();
  q->doneBy.assign(static_cast<size_t>(k), 0);
  for (int id = 0; id < k; ++id)
    q->th.emplace_back([this, q, id, k] {
      std::vector<Color16> &wv = wvs_[static_cast<size_t>(id)];
      for (;;) {
        ShadowQ::Job *j;
        {
          std::unique_lock<std::mutex> l(q->mu);
          const uint64_t mine = q->doneBy[static_cast<size_t>(id)];
          q->cvWork.wait(l, [&] { return q->stop || q->submitted > mine; });
          if (q->submitted <= mine)
            return; // stopping, and nothing left
          // (A job stays queued until every worker is through it, so the one
          // after my last is at this offset; a deque keeps references.)
          j = &q->q[static_cast<size_t>(mine + 1 - q->q.front().seq)];
        }
        if (j->tri) {
          RasterEnv env = j->env;
          env.vram = wv.data();
          env.tags = hrTag_.data();
          env.hrBase = hrVram_.data();
          env.bandK = k;
          env.bandId = id;
          const size_t n = static_cast<size_t>(env.n);
          rasterShadow(j->t,
                       {hrVram_.data(), static_cast<size_t>(VRAM_WIDTH) * n,
                        static_cast<size_t>(VRAM_HEIGHT) * n, j->clipX0, j->clipY0, j->clipX1,
                        j->clipY1, true, 0, 0},
                       env);
        } else {
          Color16 *w = wv.data();
          uint16_t *tag = hrTag_.data();
          for (const PlotRec &r : j->plots) {
            const uint32_t idx = r.idxMode & 0x3FFFFFFFu;
            w[idx].raw = r.newv;
            if ((idx / VRAM_WIDTH) % static_cast<uint32_t>(k) != static_cast<uint32_t>(id))
              continue; // another band's tag
            const bool retag = r.idxMode >> 31, check = (r.idxMode >> 30) & 1;
            tag[idx] = retag && (!check || tag[idx] == r.oldv) ? r.newv
                                                               : static_cast<uint16_t>(~r.newv);
          }
        }
        {
          std::lock_guard<std::mutex> l(q->mu);
          ++q->doneBy[static_cast<size_t>(id)];
          if (--j->remaining == 0)
            while (!q->q.empty() && q->q.front().remaining == 0) {
              q->bytes -= q->q.front().bytes;
              q->q.pop_front();
              ++q->done;
            }
        }
        q->cvDone.notify_all();
        q->cvSpace.notify_all();
      }
    });
}

void GPU::shadowStop() {
  if (!sq_)
    return;
  shadowJoin();
  {
    std::lock_guard<std::mutex> l(sq_->mu);
    sq_->stop = true;
  }
  sq_->cvWork.notify_all();
  for (std::thread &t : sq_->th)
    t.join();
  sq_.reset();
  shadowThreadsRunning_ = 0;
  wvs_.clear();
  wvs_.shrink_to_fit();
  plotLog_.clear();
}

void GPU::shadowResync() {
  for (std::vector<Color16> &w : wvs_)
    w.assign(vram_.begin(), vram_.end());
}

void GPU::shadowFlush() {
  if (!sq_ || plotLog_.empty())
    return;
  ShadowQ::Job j;
  const size_t had = plotLog_.size();
  j.plots = std::move(plotLog_);
  plotLog_.clear();
  plotLog_.reserve(std::min<size_t>(had + had / 4, 1u << 16)); // about what the next one needs
  j.rx0 = plotMinX_;
  j.rx1 = plotMaxX_;
  j.ry0 = plotMinY_;
  j.ry1 = plotMaxY_;
  j.bytes = sizeof(ShadowQ::Job) + j.plots.size() * sizeof(PlotRec);
  sq_->submit(std::move(j));
}

void GPU::shadowJoin() {
  if (!sq_)
    return;
  shadowFlush();
  std::unique_lock<std::mutex> l(sq_->mu);
  const uint64_t target = sq_->submitted;
  if (sq_->done >= target)
    return;
  ps1::prof::Scope wait_(ps1::prof::ShadowWait);
  sq_->cvDone.wait(l, [&] { return sq_->done >= target; });
}

void GPU::shadowWaitRect(int x0, int y0, int x1, int y1) {
  if (!sq_)
    return;
  if (sqIsOwner())
    shadowFlush();
  std::unique_lock<std::mutex> l(sq_->mu);
  uint64_t target = 0;
  for (auto it = sq_->q.rbegin(); it != sq_->q.rend(); ++it)
    if (it->rx0 <= x1 && it->rx1 >= x0 && it->ry0 <= y1 && it->ry1 >= y0) {
      target = it->seq;
      break;
    }
  if (sq_->done >= target)
    return;
  ps1::prof::Scope wait_(ps1::prof::ShadowWait);
  sq_->cvDone.wait(l, [&] { return sq_->done >= target; });
}

void GPU::shadowWaitDisplay(const DisplayState &ds) {
  if (!sq_)
    return;
  uint32_t dw = 0, dh = 0;
  displaySize(ds, dw, dh);
  const uint32_t x0 = ds.x0 % VRAM_WIDTH, y0 = ds.y0 % VRAM_HEIGHT;
  if (dw == 0 || dh == 0 || x0 + dw > VRAM_WIDTH || y0 + dh > VRAM_HEIGHT)
    shadowWaitRect(0, 0, VRAM_WIDTH - 1, VRAM_HEIGHT - 1); // wraps: the whole of VRAM
  else
    shadowWaitRect(static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x0 + dw - 1),
                   static_cast<int>(y0 + dh - 1));
}

void GPU::shadowQueueTri(const HiResTri &tri) {
  // The rectangle of VRAM pixels its samples can fall in: the vertices
  // (sub-pixel ones lie within a pixel of their whole pixel) and the drawing
  // area. One that could wrap a row is the whole of VRAM.
  int minX = std::min({tri.v[0].x, tri.v[1].x, tri.v[2].x}) - 2;
  int maxX = std::max({tri.v[0].x, tri.v[1].x, tri.v[2].x}) + 2;
  int minY = std::min({tri.v[0].y, tri.v[1].y, tri.v[2].y}) - 2;
  int maxY = std::max({tri.v[0].y, tri.v[1].y, tri.v[2].y}) + 2;
  minX = std::max(minX, drawAreaX1_);
  minY = std::max(minY, drawAreaY1_);
  maxX = std::min(maxX, drawAreaX2_);
  maxY = std::min(maxY, drawAreaY2_);
  if (minX > maxX || minY > maxY)
    return; // nothing of it is inside the drawing area
  sqOwner_.store(std::hash<std::thread::id>{}(std::this_thread::get_id()), std::memory_order_relaxed);
  shadowFlush(); // the plots of earlier primitives come first
  ShadowQ::Job j;
  j.tri = true;
  j.t = tri;
  j.env = liveEnv();
  j.env.live = false;
  const int n = hrScale_;
  j.clipX0 = drawAreaX1_ * n;
  j.clipY0 = drawAreaY1_ * n;
  j.clipX1 = drawAreaX2_ * n + n - 1;
  j.clipY1 = drawAreaY2_ * n + n - 1;
  if (minX < 0 || minY < 0 || maxX > 1023 || maxY > 511) {
    j.rx0 = 0;
    j.ry0 = 0;
    j.rx1 = 1023;
    j.ry1 = 511;
  } else {
    j.rx0 = minX;
    j.ry0 = minY;
    j.rx1 = maxX;
    j.ry1 = maxY;
  }
  j.bytes = sizeof(ShadowQ::Job);
  sq_->submit(std::move(j));
}

void GPU::shadowTriangle(const HiResTri &in) {
  // Clean geometry: each vertex's sub-pixel data, found by its position (a
  // quad's triangles and the winding reorder the vertices). All three or
  // none: a polygon is never drawn half precise.
  // A vertex without data sits on its whole pixel (fraction one half, which
  // the raster's half-pixel shift puts exactly there), and the triangle then
  // maps its texture affinely (persp off).
  // The replacement paths (a model pack, a texture replacement) work on the
  // shadow buffers directly: the worker finishes first, then they run inline.
  const bool modelsOn = modelrep::gtecap::g_on; // read once: the join and the queue agree
  if (sq_ && ((in.textured && texUse_.rep) || modelsOn))
    shadowJoin();
  if (in.textured && modelsOn &&
      (roomPoly(in) || (texUse_.tex && modelPoly(in)) || charPoly(in)))
    return; // a replaced model's polygon: the replacement draws instead
  HiResTri tri = in;
  if (modelrep::gtecap::g_on && !roomZ_.empty() && roomZAny())
    primDepth(tri); // (PS1_ROOM_LEGACY: the room's buffer is never made)
  if (tri.textured && texUse_.rep) {
    tri.rep = texUse_.rep;
    tri.repU0 = texUse_.u0;
    tri.repV0 = texUse_.v0;
    ++texReplaced_;
    texRepDrawn();
  }
  if (primPrecise_) {
    tri.precise = tri.persp = true;
    int found = 0;
    for (int i = 0; i < 3; ++i) {
      const PreciseVert *m = nullptr;
      for (int j = 0; j < precMapN_ && !m; ++j)
        if (precMap_[j].x == in.v[i].x && precMap_[j].y == in.v[i].y)
          m = &precMap_[j];
      if (!m || m->p.z == 0) {
        tri.persp = false;
        tri.px[i] = in.v[i].x * 65536 + 0x8000;
        tri.py[i] = in.v[i].y * 65536 + 0x8000;
        tri.fox[i] = 0x8000;
        tri.z[i] = 0;
        continue;
      }
      ++found;
      tri.px[i] = in.v[i].x * 65536 + m->p.fx;
      tri.py[i] = in.v[i].y * 65536 + m->p.fy;
      tri.fox[i] = m->p.fox;
      tri.z[i] = m->p.z;
    }
    if (!found)
      tri.precise = tri.persp = false;
  }
  hrRetagCheck_ = tri.precise;
  // PS1_PGXP_PROBE (executeFillRect): a large opaque untextured 2D polygon
  // (a frame clear, like the field's black fan) is magenta in the shadow.
  static const bool probe = [] {
    const char *e = std::getenv("PS1_PGXP_PROBE");
    return e && *e && *e != '0';
  }();
  if (probe && !tri.textured && !tri.blend && !prim3D_ && primX1_ - primX0_ >= 100 &&
      primY1_ - primY0_ >= 80) {
    tri.flat.raw = 0x7C1F;
    for (Color24 &c : tri.c)
      c = {255, 0, 255};
  }
  grSync(); // GPU replay: on or off, between primitives
  // A widescreen 3D polygon is seen in its wide buffer only, and so is all
  // that follows it there: a buffer that got one is shown wide (wideShown),
  // so the VRAM-shaped picture of it would be drawn and never looked at. The
  // 1x pass then leaves those blocks stale (they show their 1x words, should
  // anything show them). What comes before the first 3D polygon (the sky) is
  // judged by the buffer's last frame: wrong once when a scene goes 4:3, and
  // then that frame's background is at 1x.
  hrWideOnly_ = false;
  if (hiResActive() && wideActive() && !modelsOn && !tagOverlay_)
    if (const int s = currentSlot(); s >= 0)
      hrWideOnly_ = (prim3D_ && primSqueezed_) || slotWide(s) ||
                    // (A page drawn in place, without flips, has no last frame.)
                    (wide_[s].wasWide && sinceFlip_.load(std::memory_order_relaxed) < kWideHold);
  if (hiResActive() && !hrWideOnly_) {
    if (grOn_)
      grTriangle(tri);
    else if (sq_ && !tri.rep && !modelsOn)
      shadowQueueTri(tri);
    else
      hiResTriangle(tri);
  }
  if (wideActive())
    wideTriangle(tri);
}

bool GPU::modelPoly(const HiResTri &in) {
  // PS1_MODEL_LOG=1: the WEP search, each new instance and polygons left
  // without a transform (diagnostics).
  static const bool log = [] {
    const char *e = std::getenv("PS1_MODEL_LOG");
    return e && *e && *e != '0';
  }();
  const uint64_t key = texUse_.tex;
  const modelrep::Model *model = texrep::controller().findModel(key);
  if (!model)
    return false; // not in the pack, or still loading
  WepCache &wc = wepCache_[key];
  for (int i = 0; i < 3; ++i) {
    // The vertex's GP0 word (before the draw offset) and the projection
    // that made it: its input vector says which bone it is on.
    const uint32_t word =
        (static_cast<uint32_t>(static_cast<uint16_t>(in.v[i].y - drawOffsetY_)) << 16) |
        static_cast<uint16_t>(in.v[i].x - drawOffsetX_);
    modelrep::gtecap::Hit h;
    if (!modelrep::gtecap::lookup(word, h))
      continue;
    if (!wc.wep) {
      // The weapon's WEP block in RAM, found by this vertex (once per key;
      // again a second later if it is not found).
      if (h.v[0] == 0 && h.v[1] == 0 && h.v[2] == 0)
        continue; // (matches all over free RAM: try another vertex)
      if (vblanks_ < wc.retry)
        break;
      wc.retry = vblanks_ + 60;
      auto w = std::make_shared<modelrep::Wep>();
      if (!modelrep::findWep(ps1::detail::g_emuptr_ram, 0x200000, h.v, *w)) {
        if (log)
          fmt::print(stderr, "[modelrep] {:016x}: no WEP block in RAM holds vertex ({},{},{})\n", key,
                     h.v[0], h.v[1], h.v[2]);
        continue;
      }
      fmt::print(stderr, "[modelrep] {:016x}: WEP at RAM {:#x} ({} vertices, {} bones)\n", key,
                 w->addr, w->verts.size(), w->origin.size());
      wc.wep = std::move(w);
    }
    const modelrep::Wep &wep = *wc.wep;
    const int nb = static_cast<int>(wep.origin.size());
    int bone = -1;
    bool ambiguous = false;
    for (const auto &v : wep.verts)
      if (v[0] == h.v[0] && v[1] == h.v[1] && v[2] == h.v[2]) {
        ambiguous = ambiguous || (bone >= 0 && bone != v[3]);
        bone = v[3];
      }
    if (bone < 0 || ambiguous || bone >= nb)
      continue;
    // The same instance (another polygon of it) is drawn once per ordering
    // table: its bone was projected with the same GTE state.
    // A bone an instance could not resolve (it follows the anchor) takes
    // the first state seen for it, so its polygons don't draw the model again.
    bool known = false;
    for (const ModelInst &d : modelDrawn_)
      known = known || (d.blk == 0 && d.key == key && d.bones[bone].snap == h.snap.id);
    for (ModelInst &d : modelDrawn_)
      if (!known && d.blk == 0 && d.key == key && !d.bones[bone].ok && !d.bones[bone].claimed) {
        d.bones[bone].snap = h.snap.id;
        d.bones[bone].claimed = known = true;
      }
    if (!known) {
      // Each bone's transform, model space -> camera: R * (m - origin) /
      // 4096 + TR with the GTE state its vertices were projected with this
      // frame (this vertex's for its bone; the others' by their vertices'
      // input vectors, the state most of them had).
      ModelInst inst;
      inst.key = key;
      inst.bones.resize(nb);
      auto setBone = [&](int b, const modelrep::gtecap::Snap &sn) {
        ModelInst::Bone &mb = inst.bones[b];
        const auto &o = wep.origin[b];
        for (int k = 0; k < 9; ++k)
          mb.r[k] = sn.r[k] / 4096.0;
        for (int r = 0; r < 3; ++r)
          mb.t[r] = sn.tr[r] - (mb.r[r * 3] * o[0] + mb.r[r * 3 + 1] * o[1] + mb.r[r * 3 + 2] * o[2]);
        mb.snap = sn.id;
        mb.ok = true;
      };
      setBone(bone, h.snap);
      for (int b = 0; b < nb; ++b) {
        if (b == bone)
          continue;
        struct Vote {
          int n = 0;
          modelrep::gtecap::Snap snap;
        };
        std::vector<std::pair<uint64_t, Vote>> votes;
        int nv = 0;
        for (const auto &v : wep.verts) {
          if (v[3] != b)
            continue;
          ++nv;
          modelrep::gtecap::Hit hv;
          if (!modelrep::gtecap::lookupVector(v.data(), hv))
            continue;
          auto it = std::find_if(votes.begin(), votes.end(),
                                 [&](const auto &p) { return p.first == hv.snap.id; });
          if (it == votes.end())
            votes.push_back({hv.snap.id, {1, hv.snap}});
          else
            ++it->second.n;
        }
        const auto best = std::max_element(votes.begin(), votes.end(), [](const auto &x, const auto &y) {
          return x.second.n < y.second.n;
        });
        if (best == votes.end() || best->second.n * 2 < nv)
          continue;
        // (Same screen state, and the bone near the one we know: a bone of
        // this weapon, not another model's vertices at the same place.)
        const modelrep::gtecap::Snap &sb = best->second.snap;
        if (sb.h != h.snap.h || sb.ofx != h.snap.ofx || sb.ofy != h.snap.ofy)
          continue;
        setBone(b, sb);
        double e = 0;
        for (int r = 0; r < 3; ++r)
          e = std::max(e, std::abs(inst.bones[b].t[r] - inst.bones[bone].t[r]));
        if (e > 64.0)
          inst.bones[b].ok = false;
      }
      // Rigid meshes (and joints without a transform) follow the first bone
      // with geometry that has one: the grip, which the hand holds.
      inst.anchor = bone;
      for (int b = 0; b < nb; ++b)
        if (inst.bones[b].ok && std::any_of(wep.verts.begin(), wep.verts.end(),
                                            [&](const auto &v) { return v[3] == b; })) {
          inst.anchor = b;
          break;
        }
      for (ModelInst::Bone &mb : inst.bones)
        if (!mb.ok) {
          const uint64_t snap = mb.snap;
          mb = inst.bones[inst.anchor];
          mb.ok = false;
          mb.snap = snap;
        }
      Color24 light{128, 128, 128};
      if (!in.raw)
        light = {static_cast<uint8_t>((in.c[0].r + in.c[1].r + in.c[2].r) / 3),
                 static_cast<uint8_t>((in.c[0].g + in.c[1].g + in.c[2].g) / 3),
                 static_cast<uint8_t>((in.c[0].b + in.c[1].b + in.c[2].b) / 3)};
      drawModel(*model, inst, h.snap, light);
      ++modelInst_;
      if (log && modelInst_ <= 40) {
        std::string bs;
        for (int b = 0; b < nb; ++b)
          bs += fmt::format(" b{}{}[{:.3f} {:.3f} {:.3f}/{:.3f} {:.3f} {:.3f}/{:.3f} {:.3f} {:.3f} "
                            "t {:.1f} {:.1f} {:.1f}]",
                            b, inst.bones[b].ok ? "" : "(anchor's)", inst.bones[b].r[0],
                            inst.bones[b].r[1], inst.bones[b].r[2], inst.bones[b].r[3],
                            inst.bones[b].r[4], inst.bones[b].r[5], inst.bones[b].r[6],
                            inst.bones[b].r[7], inst.bones[b].r[8], inst.bones[b].t[0],
                            inst.bones[b].t[1], inst.bones[b].t[2]);
        fmt::print(stderr, "[modelrep] vblank {} instance {:016x} from bone {} anchor {}:{}\n",
                   vblanks_, key, bone, inst.anchor, bs);
      }
      modelDrawn_.push_back(std::move(inst));
    }
    return suppressModelPoly(in);
  }
  // No vertex found its transform (e.g. a squeezed word that collides with
  // another vertex's): if the model is already drawn this ordering table,
  // leave the original out anyway rather than draw it over the replacement.
  ++modelMiss_;
  if (std::any_of(modelDrawn_.begin(), modelDrawn_.end(),
                  [&](const ModelInst &d) { return d.key == key; }))
    return suppressModelPoly(in);
  return false;
}

bool GPU::roomPoly(const HiResTri &in) {
  static const bool log = [] {
    const char *e = std::getenv("PS1_MODEL_LOG");
    return e && *e && *e != '0';
  }();
  if (!texrep::controller().hasRooms())
    return false;
  const uint8_t *ram = ps1::detail::g_emuptr_ram;
  if (!ram)
    return false;
  RoomBind &rb = roomBind_;
  // The room's geometry section in RAM: checked again each second (the game
  // loads another room in its place), searched for while none is bound.
  if (rb.room && vblanks_ - rb.checked >= 60) {
    rb.checked = vblanks_;
    modelrep::Room now;
    // (Gone if the bytes changed, or no polygon of it was seen for two
    // seconds: the game may have loaded another room elsewhere.)
    if (!modelrep::parseRoom(ram + rb.room->addr, 0x200000 - rb.room->addr, now) ||
        now.key != rb.room->key || vblanks_ - std::max(rb.lastHit, rb.bound) > 120) {
      if (log)
        fmt::print(stderr, "[modelrep] room {:016x} at RAM {:#x} is gone\n", rb.room->key,
                   rb.room->addr);
      rb.room.reset();
      roomZDrop();
      rb.next = 0;
    }
  }
  if (!rb.room) {
    if (vblanks_ < rb.next || rb.scan.lastTick == vblanks_)
      return false;
    rb.scan.lastTick = vblanks_;
    if (rb.scan.cursor == 0) { // a new pass
      rb.keys.clear();         // (the pack may have changed)
      for (uint64_t k : texrep::controller().roomKeys())
        rb.keys.insert(k);
      if (rb.keys.empty()) {
        rb.next = vblanks_ + 60;
        return false;
      }
    }
    // (A slice of RAM a VBlank, an eighth of it; a pass ends a second after
    // the last one began.)
    auto r = std::make_shared<modelrep::Room>();
    const auto st = modelrep::findRoomSlice(ram, 0x200000, rb.keys, *r, rb.scan, 0x40000);
    if (st != modelrep::ScanResult::Found) {
      if (st == modelrep::ScanResult::NotFound)
        rb.next = vblanks_ + 60;
      return false;
    }
    fmt::print(stderr, "[modelrep] room {:016x} at RAM {:#x} ({} polygons, {} corners)\n", r->key,
               r->addr, r->polys, r->verts.size());
    rb.room = std::move(r);
    rb.checked = rb.bound = vblanks_;
  }
  const modelrep::Model *model = texrep::controller().findRoom(rb.room->key);
  if (!model)
    return false; // still loading: the original draws
  if (model->hasGroups && rb.warnedKey != rb.room->key) {
    rb.warnedKey = rb.room->key;
    int bad = 0;
    for (const modelrep::Mesh &me : model->meshes)
      bad += me.group >= static_cast<int>(rb.room->groups);
    if (bad)
      fmt::print(stderr, "[modelrep] room {:016x}: {} mesh(es) name a group the room does not have ({} groups)\n",
                 rb.room->key, bad, rb.room->groups);
  }
  // Polygons the game animates in RAM (it rewrites their UVs every picture:
  // water, flowing light) are left to the original, and the pack's triangles
  // at their corners are not drawn: the pack has the disc's still UVs. Sampled
  // every other VBlank; a room just bound is re-based for half a second (the
  // game's own fixups after loading are not animation).
  {
    // (PS1_ROOM_NOANIM=1: no tracking, the pack's still UVs for everything, for A/B pictures.)
    static const bool noAnim = [] {
      const char *e = std::getenv("PS1_ROOM_NOANIM");
      return e && *e && *e != '0';
    }();
    if (noAnim) {
    } else if (rb.anim.key != rb.room->key || rb.anim.addr != rb.room->addr) {
      rb.anim.init(ram + rb.room->addr, 0x200000 - rb.room->addr, *rb.room);
      rb.animAt = rb.animBound = vblanks_;
      rb.mask.reset();
      rb.maskVersion = ~0u;
      rb.maskModel = nullptr;
    } else if (vblanks_ - rb.animAt >= 2) {
      rb.animAt = vblanks_;
      const uint32_t before = rb.anim.animated;
      rb.anim.sample(ram + rb.room->addr, vblanks_ - rb.animBound >= 30);
      if (log && rb.anim.animated != before)
        fmt::print(stderr, "[modelrep] vblank {} room {:016x}: {} polygon(s) animate (UV scroll), left to the original\n",
                   vblanks_, rb.room->key, rb.anim.animated);
    }
    if (rb.anim.version != rb.maskVersion || rb.maskModel != model) {
      rb.maskVersion = rb.anim.version;
      rb.maskModel = model;
      rb.mask = rb.anim.corners.empty()
                    ? nullptr
                    : std::make_shared<const modelrep::TriMask>(modelrep::roomAnimMask(*model, rb.anim));
    }
  }
  // A polygon of the room: at least two corners were projected lately, all
  // with one GTE state, and every one is a vertex of the room (not (0,0,0),
  // which any model has). Once the room is drawn this frame, the polygon's
  // state must be the camera's: a character's or prop's is another matrix.
  modelrep::gtecap::Hit first, hits[3];
  int found = 0;
  uint64_t foreignIds[3];
  int nForeign = 0;
  // The corners are looked up among the last 3 VBlanks' projections; a polygon
  // that finds fewer than two there looks again further back (a slow picture:
  // the game builds its lists first and draws them up to 5 VBlanks later, so
  // the first polygons' corners are older; left to the original they drew over
  // the replacement as pale wedges, Snowfly Forest 40:0). Only for polygons
  // not found at once: a stale third corner must not refuse a polygon the short window accepts.
  auto collect = [&](uint32_t maxAge) {
    found = 0;
    nForeign = 0;
    for (int i = 0; i < 3; ++i) {
      const uint32_t word =
          (static_cast<uint32_t>(static_cast<uint16_t>(in.v[i].y - drawOffsetY_)) << 16) |
          static_cast<uint16_t>(in.v[i].x - drawOffsetX_);
      modelrep::gtecap::Hit h;
      if (!modelrep::gtecap::lookup(word, h, maxAge))
        continue;
      // (A word that something else projected to the same pixel after the
      // room's corner -- a character, a prop -- is not this corner: skip it
      // and go on with the others. Refusing the polygon left the game's own
      // to draw over the replacement, in front of foliage it is behind. Only
      // a foreign hit made with a later state than the room's counts as
      // taken over; an older or equal one may be the polygon's own, so the
      // polygon is refused below.)
      if (!(h.v[0] || h.v[1] || h.v[2]) || !rb.room->verts.count(modelrep::packVec(h.v))) {
        foreignIds[nForeign++] = h.snap.id;
        continue;
      }
      if (!found)
        first = h;
      else if (h.snap.id != first.snap.id)
        return false;
      hits[found++] = h;
    }
    return true;
  };
  if (!collect(3))
    return false;
  if (found < 2 && !collect(modelrep::gtecap::kRoomAge))
    return false;
  if (found < 2)
    return false;
  for (int i = 0; i < nForeign; ++i)
    if (foreignIds[i] <= first.snap.id)
      return false;
  if (!rb.anim.corners.empty()) { // an animated polygon: the original draws it
    const bool animated =
        found == 3 ? rb.anim.corners.count(modelrep::Room::cornerKey(
                         modelrep::packVec(hits[0].v), modelrep::packVec(hits[1].v), modelrep::packVec(hits[2].v)))
                   : rb.anim.edges.count(modelrep::Room::edgeKey(modelrep::packVec(hits[0].v),
                                                                  modelrep::packVec(hits[1].v)));
    if (animated)
      return false;
  }
  // A new picture: the game's draw environment or display area changed since
  // the last polygon placed (a picture whose lists run past a VBlank is the
  // same picture).
  // The game's own flip (GP1 05) marks pictures; a draw-area change does
  // not (the minimap and off-screen renders set one inside a picture). If
  // the display start has not changed for a while (a game with one buffer),
  // each VBlank is a picture.
  const bool noFlips = vblanks_ - pictureSeqVblank_ > 4;
  const bool newFrame = rb.drawn == ~0u || rb.pic != pictureSeq_ || (noFlips && rb.drawn != vblanks_);
  // Another state than the camera's is a prop's or a character's, unless it
  // is a moving group's own (checked below, once the group is known).
  const bool camSame = newFrame || (std::equal(first.snap.r, first.snap.r + 9, rb.cam.r) &&
                                    std::equal(first.snap.tr, first.snap.tr + 3, rb.cam.tr) &&
                                    first.snap.h == rb.cam.h && first.snap.ofx == rb.cam.ofx &&
                                    first.snap.ofy == rb.cam.ofy);
  if (!camSame && !model->hasGroups)
    return false;
  if (camSame)
    rb.lastHit = vblanks_;
  // The groups to carry into a new picture: seen in each of the last two
  // pictures (a wall the game just hid does not flash for one more picture),
  // if the last polygon placed was lately (the game draws a picture every
  // 2 to 4 VBlanks; 10 lets a slowdown carry on).
  const bool recent = rb.drawn != ~0u && vblanks_ - rb.lastPlaced <= 10;
  std::vector<uint8_t> prev;
  if (newFrame && recent) {
    prev.assign(std::min(rb.curSeen.size(), rb.seen1.size()), 0);
    for (size_t g = 0; g < prev.size(); ++g)
      prev[g] = rb.curSeen[g] && rb.seen1[g];
  }
  // The groups this polygon belongs to (grouped packs): by its corner
  // triple, else by its edges; an ambiguous match (an edge shared by groups
  // the game may have culled) counts only for a group already known this
  // frame, and otherwise the original polygon draws.
  std::vector<uint16_t> &mine = rb.scratch;
  mine.clear();
  if (model->hasGroups) {
    const size_t ng = rb.room->groups;
    auto known = [&](uint16_t g) {
      if (g >= ng)
        return false;
      if (newFrame)
        return g < prev.size() && prev[g];
      return rb.groupDrawn[g] || rb.curSeen[g];
    };
    uint64_t cs[3];
    int nc = 0;
    for (int i = 0; i < found; ++i)
      cs[nc++] = modelrep::packVec(hits[i].v);
    std::vector<uint16_t> tmp;
    if (nc == 3) {
      rb.room->groupsFor(cs, 3, mine);
      if (mine.empty()) { // the triple missed: try the edges
        for (int a = 0; a < 3; ++a) {
          const uint64_t e[2] = {cs[a], cs[(a + 1) % 3]};
          rb.room->groupsFor(e, 2, tmp);
          if (tmp.size() == 1)
            mine.push_back(tmp[0]);
          else
            for (uint16_t g : tmp)
              if (known(g))
                mine.push_back(g);
        }
      }
    } else {
      rb.room->groupsFor(cs, 2, tmp);
      if (tmp.size() == 1)
        mine = tmp;
      else
        for (uint16_t g : tmp)
          if (known(g))
            mine.push_back(g);
    }
    std::sort(mine.begin(), mine.end());
    mine.erase(std::unique(mine.begin(), mine.end()), mine.end());
    mine.erase(std::remove_if(mine.begin(), mine.end(), [&](uint16_t g) { return g >= ng; }),
               mine.end());
    if (mine.empty())
      return false; // not a polygon we can place: the original draws
  }
  // Moving groups: the game writes the transform it draws a group with into
  // the group's header in RAM (a libgte MATRIX), the camera's for a group
  // that does not move. A polygon whose GTE state is not the camera's but is
  // its group's header (a door, a lift) is drawn with that transform, so the
  // replacement follows it. Only once a polygon's state has matched a header
  // (the game writes them in this room), and a semi-transparent-only group
  // (a glow) only if the pack's meshes for it blend (an old pack's would be
  // drawn opaque).
  bool own = false;
  if (model->hasGroups) {
    const bool single = mine.size() == 1;
    bool glow = single && mine[0] < rb.room->glow.size() && rb.room->glow[mine[0]];
    if (glow) { // replaced only if every mesh of the group blends
      bool any = false, allBlend = true;
      for (const auto &me : model->meshes)
        if (me.group == mine[0]) {
          any = true;
          allBlend = allBlend && me.blend >= 0;
        }
      glow = !(any && allBlend);
    }
    int16_t hr[9];
    int32_t ht[3];
    if (single && modelrep::roomGroupState(ram + rb.room->addr, rb.room->groups, mine[0], hr, ht) &&
        std::equal(hr, hr + 9, first.snap.r) && std::equal(ht, ht + 3, first.snap.tr)) {
      own = !camSame;
      // The header of this group mirrors the GTE (the game writes it): from now on it is trusted.
      if (rb.hdrOk.size() != rb.room->groups)
        rb.hdrOk.assign(rb.room->groups, 0);
      rb.hdrOk[mine[0]] = 1;
      rb.anyHdrOk = true;
    }
    if (!camSame) {
      if (!own || glow || first.snap.h != rb.cam.h || first.snap.ofx != rb.cam.ofx ||
          first.snap.ofy != rb.cam.ofy)
        return false;
    } else if (newFrame) {
      // The first polygon of a picture sets the camera, so it must be a
      // camera polygon: its state is the one most groups' headers carry. A
      // moving group's (a lift starting to move, or the first polygon after a
      // gap) is not: the original draws it and the next polygon starts the
      // picture. (Headers are current at the first polygon: measured in a
      // room with a lift.) If the headers keep disagreeing (a room where they
      // are not the GTE state), the rule is dropped.
      if (rb.anyHdrOk && rb.cameraMiss < 200) {
        std::map<std::array<int32_t, 12>, int> cnt;
        for (uint32_t g = 0; g < rb.room->groups; ++g) {
          int16_t r2[9];
          int32_t t2[3];
          if (!modelrep::roomGroupState(ram + rb.room->addr, rb.room->groups, g, r2, t2))
            continue;
          std::array<int32_t, 12> k;
          std::copy(r2, r2 + 9, k.begin());
          std::copy(t2, t2 + 3, k.begin() + 9);
          ++cnt[k];
        }
        int best = 0, ties = 0;
        std::array<int32_t, 12> bk{};
        for (const auto &kv : cnt)
          if (kv.second > best) {
            best = kv.second;
            bk = kv.first;
            ties = 1;
          } else if (kv.second == best) {
            ++ties;
          }
        std::array<int32_t, 12> sk;
        std::copy(first.snap.r, first.snap.r + 9, sk.begin());
        std::copy(first.snap.tr, first.snap.tr + 3, sk.begin() + 9);
        if (best >= 2 && ties == 1 && sk != bk) {
          if (rb.missPic != pictureSeq_) { // (one refusal counts once a picture)
            rb.missPic = pictureSeq_;
            ++rb.cameraMiss;
          }
          return false;
        }
        rb.cameraMiss = 0;
      }
    }
    rb.lastHit = vblanks_;
  }
  auto makeInst = [&](const modelrep::gtecap::Snap &st) {
    // One instance, the camera: game space -> camera is R v + TR.
    ModelInst inst;
    inst.key = rb.room->key;
    inst.vcol = true;
    inst.skip = rb.mask;
    inst.bones.resize(1);
    ModelInst::Bone &mb = inst.bones[0];
    for (int k = 0; k < 9; ++k)
      mb.r[k] = st.r[k] / 4096.0;
    for (int k = 0; k < 3; ++k)
      mb.t[k] = st.tr[k];
    mb.ok = true;
    mb.snap = st.id;
    return inst;
  };
  // phase: 0 all the group's meshes (opaque first), 1 its opaque ones, 2 its blended ones.
  auto drawGroup = [&](int g, const modelrep::gtecap::Snap *st = nullptr, int phase = 0) { // -1: the meshes that have no group
    ModelInst inst = makeInst(st ? *st : rb.cam);
    inst.group = g;
    inst.phase = phase;
    drawModel(*model, inst, rb.cam, {128, 128, 128}, -1);
    ++modelInst_;
    if (log && modelInst_ <= 40)
      fmt::print(stderr, "[modelrep] vblank {} room {:016x} drawn group {}\n", vblanks_,
                 rb.room->key, g);
  };
  if (newFrame) {
    // The groups submitted last frame are drawn now, at the first polygon:
    // a group first seen late in the frame would paint over what the game
    // drew before it. (A group new this frame draws when it shows up: one
    // frame of latency.)
    rb.seen1 = recent ? rb.curSeen : std::vector<uint8_t>();
    rb.drawn = vblanks_;
    rb.pic = pictureSeq_;
    rb.cam = first.snap;
    rb.groupDrawn.assign(rb.room->groups, 0);
    rb.curSeen.assign(rb.room->groups, 0);
    rb.ownIds.clear();
    rb.ungroupedDrawn = false;
    for (auto &b : roomZ_) // (a new picture: a fresh depth buffer)
      b.vblank = ~0u;
    if (log && model->hasGroups) {
      static int n = 0;
      if (n++ < 2000)
        fmt::print(stderr, "[modelrep] vblank {} picture {}: carrying {} groups\n", vblanks_,
                   pictureSeq_, std::count(prev.begin(), prev.end(), uint8_t{1}));
    }
    if (model->hasGroups) {
      // Two passes over the carried groups' meshes: every opaque mesh first, then
      // every blended one (glows, light shafts), which blend over the rest.
      const size_t ncarry = std::min(prev.size(), rb.groupDrawn.size());
      bool anyCarried = false;
      for (size_t g = 0; g < ncarry; ++g)
        anyCarried = anyCarried || prev[g];
      for (int phase = 1; phase <= 2 && anyCarried; ++phase) {
        if (!rb.ungroupedDrawn || phase == 2)
          drawGroup(-1, nullptr, phase);
        rb.ungroupedDrawn = true;
        for (size_t g = 0; g < ncarry; ++g) {
          if (!prev[g])
            continue;
          rb.groupDrawn[g] = 1;
          // A carried group moves with its header (the game has written this
          // picture's, as it has for the first polygon): its own transform if
          // that is not the camera's. Only for a group whose header was seen
          // to mirror the GTE (an unwritten header is the disc's identity).
          modelrep::gtecap::Snap own = first.snap;
          int16_t hr[9];
          int32_t ht[3];
          const bool moved = g < rb.hdrOk.size() && rb.hdrOk[g] &&
                             modelrep::roomGroupState(ram + rb.room->addr, rb.room->groups,
                                                      static_cast<uint32_t>(g), hr, ht) &&
                             !(std::equal(hr, hr + 9, own.r) && std::equal(ht, ht + 3, own.tr));
          if (moved) {
            std::copy(hr, hr + 9, own.r);
            std::copy(ht, ht + 3, own.tr);
          }
          drawGroup(static_cast<int>(g), moved ? &own : nullptr, phase);
        }
      }
    }
  }
  if (!newFrame && rb.drawn != vblanks_) {
    // The same picture, past a VBlank: its depth buffers go on.
    for (auto &b : roomZ_)
      if (b.key == rb.room->key && b.vblank == rb.drawn)
        b.vblank = vblanks_;
    rb.drawn = vblanks_;
  }
  rb.lastPlaced = vblanks_;
  if (!model->hasGroups) {
    // No group info in the pack: the whole room at its first polygon.
    if (!rb.ungroupedDrawn) {
      rb.ungroupedDrawn = true;
      ModelInst inst = makeInst(rb.cam);
      drawModel(*model, inst, rb.cam, {128, 128, 128}, -1);
      ++modelInst_;
      if (log && modelInst_ <= 40)
        fmt::print(stderr, "[modelrep] vblank {} room {:016x} drawn (whole)\n", vblanks_,
                   rb.room->key);
    }
  } else {
    // Only the groups the game submitted a polygon of (it hides the rest per
    // tile and view); meshes without a group go with the first group drawn.
    for (uint16_t gi : mine) {
      rb.curSeen[gi] = 1;
      if (own) {
        if (std::find(rb.ownIds.begin(), rb.ownIds.end(), first.snap.id) == rb.ownIds.end())
          rb.ownIds.push_back(first.snap.id);
      }
      if (rb.groupDrawn[gi])
        continue;
      if (!rb.ungroupedDrawn) {
        rb.ungroupedDrawn = true;
        drawGroup(-1);
      }
      rb.groupDrawn[gi] = 1;
      drawGroup(gi, own ? &first.snap : nullptr);
      if (own && log) {
        static int n = 0;
        if (n++ < 200)
          fmt::print(stderr, "[modelrep] vblank {} room {:016x} group {} moves (its header is its GTE state)\n",
                     vblanks_, rb.room->key, gi);
      }
    }
  }
  return suppressModelPoly(in);
}

bool GPU::charPoly(const HiResTri &in) {
  static const bool log = [] {
    const char *e = std::getenv("PS1_MODEL_LOG");
    return e && *e && *e != '0';
  }();
  const uint8_t *ram = ps1::detail::g_emuptr_ram;
  if (!ram)
    return false;
  auto pack = [](const int16_t *v) {
    return static_cast<uint64_t>(static_cast<uint16_t>(v[0])) |
           static_cast<uint64_t>(static_cast<uint16_t>(v[1])) << 16 |
           static_cast<uint64_t>(static_cast<uint16_t>(v[2])) << 32;
  };
  // Each vertex's projection: its input vector and GTE state.
  modelrep::gtecap::Hit vh[3];
  bool ok[3] = {};
  uint32_t words[3];
  int nh = 0;
  for (int i = 0; i < 3; ++i) {
    words[i] = (static_cast<uint32_t>(static_cast<uint16_t>(in.v[i].y - drawOffsetY_)) << 16) |
               static_cast<uint16_t>(in.v[i].x - drawOffsetX_);
    ok[i] = modelrep::gtecap::lookup(words[i], vh[i]);
    nh += ok[i];
  }
  if (!nh) {
    // Nothing projected it lately: a paused game (the target sphere, a
    // menu) draws the same primitives again without the GTE. A polygon
    // whose screen words are all a character's last live frame's redraws
    // that frame's instances (once per ordering table).
    for (ShpEntry &e : shps_) {
      if (e.lastInsts.empty() || !e.words.count(words[0]) || !e.words.count(words[1]) ||
          !e.words.count(words[2]))
        continue;
      const modelrep::Model *model = texrep::controller().findModel(e.shp->key);
      if (!model)
        return false;
      if (std::none_of(modelDrawn_.begin(), modelDrawn_.end(),
                       [&](const ModelInst &d) { return d.blk == e.shp->geo.addr; }))
        for (const ShpEntry::Last &l : e.lastInsts) {
          drawModel(*model, l.inst, l.snap, l.light, l.blend);
          modelDrawn_.push_back(l.inst);
        }
      return suppressModelPoly(in);
    }
    return false;
  }
  // The SHP block whose vertex list holds them all (blocks are checked
  // again once a second: the game loads others in their place).
  ShpEntry *se = nullptr;
  int anchorV = -1, anchorBone = -1;
  for (size_t ei = 0; ei < shps_.size();) {
    ShpEntry &e = shps_[ei];
    if (vblanks_ - e.checked >= 60) {
      e.checked = vblanks_;
      modelrep::Shp now;
      if (!modelrep::parseShpBlock(ram + e.shp->geo.addr, 0x200000 - e.shp->geo.addr, now,
                                   e.shp->geo.addr) ||
          now.key != e.shp->key) {
        if (log)
          fmt::print(stderr, "[modelrep] SHP {:016x} at RAM {:#x} is gone\n", e.shp->key,
                     e.shp->geo.addr);
        shps_.erase(shps_.begin() + static_cast<std::ptrdiff_t>(ei));
        continue;
      }
    }
    int found = 0, bad = 0, ab = -1, av = -1;
    for (int i = 0; i < 3; ++i) {
      if (!ok[i])
        continue;
      const auto it = e.vmap.find(pack(vh[i].v));
      if (it == e.vmap.end()) {
        ++bad;
        continue;
      }
      ++found;
      if (it->second >= 0 && ab < 0) {
        ab = it->second;
        av = i;
      }
    }
    if (found && !bad) {
      se = &e;
      anchorBone = ab;
      anchorV = av;
      break;
    }
    ++ei;
  }
  if (!se) {
    // Not a known block's: search RAM for one (at most once per VBlank;
    // per texture key backing off up to half a minute: room polygons
    // never find one).
    if (shpSearchVblank_ == vblanks_)
      return false;
    ShpSearch &sr = shpSearch_[texUse_.tex];
    if (vblanks_ < sr.next)
      return false;
    int vi = -1;
    for (int i = 0; i < 3 && vi < 0; ++i)
      if (ok[i] && (vh[i].v[0] || vh[i].v[1] || vh[i].v[2]))
        vi = i;
    if (vi < 0)
      return false;
    shpSearchVblank_ = vblanks_;
    sr.backoff = std::min<uint32_t>(std::max<uint32_t>(sr.backoff * 2, 60), 1800);
    sr.next = vblanks_ + sr.backoff;
    auto shp = std::make_shared<modelrep::Shp>();
    if (!modelrep::findShp(ram, 0x200000, vh[vi].v, *shp))
      return false;
    sr.backoff = 0;
    sr.next = 0;
    for (size_t ei = 0; ei < shps_.size(); ++ei)
      if (shps_[ei].shp->geo.addr == shp->geo.addr) {
        shps_.erase(shps_.begin() + static_cast<std::ptrdiff_t>(ei));
        break;
      }
    ShpEntry e;
    e.shp = shp;
    e.checked = vblanks_;
    const auto &g = shp->geo;
    for (const auto &v : g.verts) {
      const auto [it, fresh] = e.vmap.emplace(pack(v.data()), v[3]);
      if (!fresh && it->second != v[3])
        it->second = -1;
    }
    // Each bone's place in the vertex list's group order (the order the
    // game poses them in, measured: a walk along the GTE states uses it to
    // tell one instance from the next).
    e.groupPos.assign(g.origin.size(), -1);
    int pos = 0, last = -1;
    for (const auto &v : g.verts)
      if (v[3] != last) {
        last = v[3];
        if (e.groupPos[v[3]] < 0)
          e.groupPos[v[3]] = pos++;
      }
    fmt::print(stderr, "[modelrep] SHP {:016x} at RAM {:#x} ({} vertices, {} bones){}\n", shp->key,
               g.addr, g.verts.size(), g.origin.size(),
               texrep::controller().hasModels() ? "" : " (the packs have no models)");
    shps_.push_back(std::move(e));
    return false; // (drawn from its next polygon)
  }
  const modelrep::Shp &shp = *se->shp;
  const modelrep::Model *model = texrep::controller().findModel(shp.key);
  if (!model)
    return false;
  // Its colour this frame (the next instance's light).
  if (in.raw) {
    se->acc[0] += 128, se->acc[1] += 128, se->acc[2] += 128;
  } else {
    se->acc[0] += (in.c[0].r + in.c[1].r + in.c[2].r) / 3.0;
    se->acc[1] += (in.c[0].g + in.c[1].g + in.c[2].g) / 3.0;
    se->acc[2] += (in.c[0].b + in.c[1].b + in.c[2].b) / 3.0;
  }
  ++se->accN;
  // Its screen words (a paused frame's redraw finds them; see above).
  if (se->liveVblank != vblanks_) {
    se->liveVblank = vblanks_;
    se->words.clear();
    se->lastInsts.clear();
  }
  se->words.insert(words, words + 3);
  // An instance drawn this ordering table already: one whose GTE states
  // (the id range of its bones') hold one of this polygon's.
  for (const ModelInst &d : modelDrawn_)
    if (d.blk == shp.geo.addr && d.key == shp.key)
      for (int i = 0; i < 3; ++i)
        if (ok[i] && vh[i].snap.id >= d.idLo && vh[i].snap.id <= d.idHi)
          return suppressModelPoly(in);
  if (anchorBone < 0) {
    ++modelMiss_;
    return false;
  }
  const modelrep::gtecap::Snap &S = vh[anchorV].snap;
  const int nb = static_cast<int>(shp.geo.origin.size());
  std::vector<uint64_t> snapOf(nb, 0);
  std::vector<modelrep::gtecap::Snap> snaps(nb);
  snapOf[anchorBone] = S.id;
  snaps[anchorBone] = S;
  ModelInst inst;
  inst.key = shp.key;
  inst.blk = shp.geo.addr;
  inst.idLo = inst.idHi = S.id;
  // Walk the GTE states before and after the anchor's: each one's first
  // vectors name its bone. One instance's bones come in group order, so a
  // bone out of that order is the neighbouring instance's.
  for (int dir = -1; dir <= 1; dir += 2) {
    int prev = se->groupPos[anchorBone], misses = 0;
    for (int d = 1; d <= nb * 4 + 16; ++d) {
      modelrep::gtecap::Snap sn;
      const uint64_t id = S.id + static_cast<uint64_t>(dir * d);
      if (!modelrep::gtecap::snapById(id, sn))
        break;
      int b = -1;
      if (sn.h == S.h && sn.ofx == S.ofx && sn.ofy == S.ofy)
        for (int k = 0; k < sn.nvec && b < 0; ++k)
          if (const auto it = se->vmap.find(pack(sn.vec[k])); it != se->vmap.end())
            b = it->second;
      if (b < 0) {
        if (++misses > 12)
          break;
        continue;
      }
      misses = 0;
      const int pos = se->groupPos[b];
      if (snapOf[b] || (dir < 0 ? pos >= prev : pos <= prev))
        break;
      prev = pos;
      snapOf[b] = id;
      snaps[b] = sn;
      inst.idLo = std::min(inst.idLo, id);
      inst.idHi = std::max(inst.idHi, id);
    }
  }
  // A walk that stopped early leaves bones for a later polygon to anchor a
  // second instance: if this one's states touch an instance already drawn,
  // it is that one's (widen its range) and nothing is drawn again.
  for (ModelInst &d : modelDrawn_)
    if (d.blk == shp.geo.addr && d.key == shp.key && inst.idLo <= d.idHi && inst.idHi >= d.idLo) {
      d.idLo = std::min(d.idLo, inst.idLo);
      d.idHi = std::max(d.idHi, inst.idHi);
      return suppressModelPoly(in);
    }
  // Bones the walk missed (two bones with one state, say): their vertices'
  // latest projection, if it is within this instance's states.
  for (int b = 0; b < nb; ++b) {
    if (snapOf[b] || !shp.boneHasVerts[b])
      continue;
    for (const auto &v : shp.geo.verts) {
      if (v[3] != b)
        continue;
      modelrep::gtecap::Hit hv;
      if (modelrep::gtecap::lookupVector(v.data(), hv) && hv.snap.id >= inst.idLo &&
          hv.snap.id <= inst.idHi) {
        snapOf[b] = hv.snap.id;
        snaps[b] = hv.snap;
        break;
      }
    }
  }
  // Each bone's own transform, bone space -> camera (G = R, TR); a bone
  // without a state follows its nearest posed ancestor (its rest offset
  // from it), else the anchor. Then the model's bind pose: G * IBM (or the
  // SHP's rest pose, minus the origin, if the file names no such joint).
  inst.bones.resize(nb);
  std::vector<double> G(static_cast<size_t>(nb) * 12, 0.0);
  std::vector<uint8_t> done(nb, 0);
  auto own = [&](int b) {
    for (int k = 0; k < 9; ++k)
      G[b * 12 + k] = snaps[b].r[k] / 4096.0;
    for (int k = 0; k < 3; ++k)
      G[b * 12 + 9 + k] = snaps[b].tr[k];
    done[b] = 1;
  };
  for (int b = 0; b < nb; ++b)
    if (snapOf[b])
      own(b);
  std::function<void(int)> derive = [&](int b) {
    if (done[b])
      return;
    int a = shp.parent[b];
    if (a >= 0 && a != b) {
      done[b] = 2; // (a guard against loops)
      derive(a);
    }
    if (a < 0 || a == b)
      a = anchorBone;
    const auto &ob = shp.geo.origin[b], &oa = shp.geo.origin[a];
    const double off[3] = {static_cast<double>(ob[0] - oa[0]), static_cast<double>(ob[1] - oa[1]),
                           static_cast<double>(ob[2] - oa[2])};
    for (int k = 0; k < 9; ++k)
      G[b * 12 + k] = G[a * 12 + k];
    for (int r = 0; r < 3; ++r)
      G[b * 12 + 9 + r] = G[a * 12 + 9 + r] + G[a * 12 + r * 3] * off[0] +
                          G[a * 12 + r * 3 + 1] * off[1] + G[a * 12 + r * 3 + 2] * off[2];
    done[b] = 1;
  };
  int posed = 0;
  for (int b = 0; b < nb; ++b) {
    if (!done[b])
      derive(b);
    ModelInst::Bone &mb = inst.bones[b];
    mb.ok = snapOf[b] != 0;
    mb.snap = snapOf[b];
    mb.hidden = !mb.ok && shp.boneHasVerts[b];
    posed += mb.ok;
    const double *g = &G[b * 12];
    double L[9], t[3];
    if (b < static_cast<int>(model->hasIbm.size()) && model->hasIbm[b]) {
      const auto &ib = model->ibm[b];
      for (int k = 0; k < 9; ++k)
        L[k] = ib[k];
      for (int k = 0; k < 3; ++k)
        t[k] = ib[9 + k];
    } else {
      L[0] = L[4] = L[8] = 1;
      L[1] = L[2] = L[3] = L[5] = L[6] = L[7] = 0;
      for (int k = 0; k < 3; ++k)
        t[k] = -shp.geo.origin[b][k];
    }
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 3; ++c)
        mb.r[r * 3 + c] =
            g[r * 3] * L[c] + g[r * 3 + 1] * L[3 + c] + g[r * 3 + 2] * L[6 + c];
      mb.t[r] = g[9 + r] + g[r * 3] * t[0] + g[r * 3 + 1] * t[1] + g[r * 3 + 2] * t[2];
    }
  }
  inst.anchor = anchorBone;
  if (se->accN > 1) { // last frame's colour (this polygon's on the first)
    se->light = {static_cast<uint8_t>(std::clamp(se->acc[0] / se->accN, 0.0, 255.0)),
                 static_cast<uint8_t>(std::clamp(se->acc[1] / se->accN, 0.0, 255.0)),
                 static_cast<uint8_t>(std::clamp(se->acc[2] / se->accN, 0.0, 255.0))};
  } else if (se->accN == 1) {
    se->light = {static_cast<uint8_t>(se->acc[0]), static_cast<uint8_t>(se->acc[1]),
                 static_cast<uint8_t>(se->acc[2])};
  }
  se->acc[0] = se->acc[1] = se->acc[2] = 0;
  se->accN = 0;
  drawModel(*model, inst, S, se->light, in.blend ? blendMode_ : -1);
  se->lastInsts.push_back({inst, S, se->light, in.blend ? blendMode_ : -1});
  ++modelInst_;
  // (Its own counter: room groups drawn first bump modelInst_ past a shared
  // cap, so which frame the character's first pose lands in -- a save
  // state's moment, say -- must not decide whether its lines are logged.)
  static int charLogged = 0;
  if (log && charLogged++ < 60)
    fmt::print(stderr,
               "[modelrep] vblank {} character {:016x} at {:#x}: anchor bone {}, {}/{} bones posed, "
               "states {}..{}, light {},{},{}{}\n",
               vblanks_, shp.key, shp.geo.addr, anchorBone, posed, nb, inst.idLo, inst.idHi,
               se->light.r, se->light.g, se->light.b, in.blend ? " (semi-transparent)" : "");
  modelDrawn_.push_back(std::move(inst));
  return suppressModelPoly(in);
}

bool GPU::suppressModelPoly(const HiResTri &in) {
  {
    // The original stays in 1x VRAM only. Its blocks in the N x shadow are
    // made current first (the 1x pixel there, i.e. what is under it), so
    // its 1x pass re-tags them instead of showing its own pixels.
    ++modelPolys_;
    hrRetagCheck_ = true;
    if (hiResActive()) {
      HiResTri f = in;
      f.precise = f.persp = false;
      f.textured = f.gouraud = false;
      f.rep = nullptr;
      hrMaterializeOnly_ = true;
      hiResTriangle(f);
      hrMaterializeOnly_ = false;
    }
    if (wideActive()) {
      const int s = currentSlot();
      if (s >= 0) {
        wide_[s].p43.store(pillarbox_, std::memory_order_relaxed);
        if (prim3D_ && primSqueezed_)
          wide_[s].n3d.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }
  return true;
}

void GPU::drawModel(const modelrep::Model &m, const ModelInst &inst,
                    const modelrep::gtecap::Snap &s, Color24 light, int blend) {
  shadowJoin();
  const int n = hrScale_;
  if (hiResActive()) // the VRAM-shaped shadow: squeezed X, as the GTE drew
    rasterModel(m, inst, s, light,
                {hrVram_.data(), static_cast<size_t>(VRAM_WIDTH) * n,
                 static_cast<size_t>(VRAM_HEIGHT) * n, drawAreaX1_ * n, drawAreaY1_ * n,
                 drawAreaX2_ * n + n - 1, drawAreaY2_ * n + n - 1, true, 0, 0},
                true, drawOffsetX_, drawOffsetY_, blend,
                inst.vcol ? &roomZFor(hrVram_.data()) : nullptr);
  if (wideActive()) { // the wide buffer: the unsqueezed X
    const int sl = currentSlot();
    if (sl < 0)
      return;
    const RasterTarget t = wideTarget(sl);
    rasterModel(m, inst, s, light, t, false, drawOffsetX_ - t.dOffX + primShift(sl),
                drawOffsetY_ - t.dOffY, blend, inst.vcol ? &roomZFor(t.pix) : nullptr);
  }
}

modelrep::depth::Buffer &GPU::roomZFor(const void *target) {
  for (auto &b : roomZ_)
    if (b.target == target)
      return b;
  if (roomZ_.size() >= 8) // (a slot count never gets here)
    return roomZ_[0];
  roomZ_.emplace_back();
  roomZ_.back().target = target;
  return roomZ_.back();
}

const modelrep::depth::Buffer *GPU::roomZLive(const void *target) const {
  for (const auto &b : roomZ_)
    if (b.target == target)
      return roomZIsLive(b) ? &b : nullptr;
  return nullptr;
}

void GPU::primDepth(HiResTri &tri) const {
  // Each vertex's 1/z from the GTE state that projected it: found by its
  // screen word, and only believed if that state puts the input vector
  // within two pixels of the vertex (a word is shared by whatever else
  // landed on the same pixel).
  tri.hasIz = false;
  float iz[3];
  for (int i = 0; i < 3; ++i) {
    const int px = tri.v[i].x - drawOffsetX_, py = tri.v[i].y - drawOffsetY_;
    const uint32_t word = (static_cast<uint32_t>(static_cast<uint16_t>(py)) << 16) |
                          static_cast<uint16_t>(px);
    modelrep::gtecap::Hit h;
    double z;
    // (A word the room itself projected may be a room vertex sharing the pixel: no depth then.)
    if (!modelrep::gtecap::lookup(word, h) || h.snap.id == roomBind_.cam.id ||
        std::find(roomBind_.ownIds.begin(), roomBind_.ownIds.end(), h.snap.id) != roomBind_.ownIds.end() ||
        !modelrep::depth::matches(h.snap, h.v, px, py, 2.0, z))
      return;
    iz[i] = static_cast<float>(1.0 / z);
  }
  std::copy_n(iz, 3, tri.iz);
  tri.hasIz = true;
}

void GPU::rasterModel(const modelrep::Model &m, const ModelInst &inst,
                      const modelrep::gtecap::Snap &s, Color24 light, const RasterTarget &t,
                      bool squeezed, double xOff, double yOff, int blend,
                      modelrep::depth::Buffer *shared) {
  const int n = hrScale_;
  const double ofx = s.ofx / 65536.0, ofy = s.ofy / 65536.0, H = s.h;
  const double sq = squeezed && s.sqDen ? static_cast<double>(s.sqNum) / s.sqDen : 1.0;
  const bool bilinear = filterSettings().current() == ScreenFilter::Bilinear;
  struct PV {
    double x, y, iz;
    double c[3]; // camera space (for the near-plane clip)
    float shade;
    float col[3];
    bool ok;    // not a hidden body part
    bool front; // in front of the near plane (x, y, iz are valid)
  };
  // Triangles are clipped to this camera depth (GTE units): vertices behind
  // it have no projection.
  constexpr double kNear = 8.0;
  bool crosses = false; // a triangle may reach past its vertices' projection
  // PS1_ROOM_LEGACY=1 (diagnostic, for A/B pictures): a room draws as it
  // did before the depth ordering and the near-plane clip: painter's order
  // at its first polygon, a triangle with a corner behind the eye dropped.
  static const bool legacy = [] {
    const char *e = std::getenv("PS1_ROOM_LEGACY");
    return e && *e && *e != '0';
  }();
  const bool legacyRoom = legacy && inst.vcol;
  // PS1_ROOM_SKIP_GROUPS=3,14 (diagnostic): the room groups listed are not
  // drawn (to find which group a stray polygon belongs to).
  static const uint64_t skipGroups = [] {
    uint64_t m = 0;
    if (const char *e = std::getenv("PS1_ROOM_SKIP_GROUPS"))
      for (const char *q = e; *q;) {
        char *end = nullptr;
        const long g = std::strtol(q, &end, 10);
        if (end == q) {
          ++q;
          continue;
        }
        if (g >= 0 && g < 64)
          m |= uint64_t{1} << g;
        q = end;
      }
    return m;
  }();
  if (inst.vcol && inst.group >= 0 && inst.group < 64 && ((skipGroups >> inst.group) & 1))
    return;
  // PS1_ROOM_NOCULL=1 (diagnostic, for A/B pictures): no back-face culling.
  static const bool cullOff = [] {
    const char *e = std::getenv("PS1_ROOM_NOCULL");
    return e && *e && *e != '0';
  }();
  if (legacyRoom)
    shared = nullptr;
  // The target region the model covers: its own z-buffer (nearer wins).
  const int cx0 = std::max(0, t.clipX0), cy0 = std::max(0, t.clipY0);
  const int cx1 = std::min(static_cast<int>(t.stride) - 1, t.clipX1);
  const int cy1 = std::min(static_cast<int>(t.rows) - 1, t.clipY1);
  if (cx0 > cx1 || cy0 > cy1)
    return;
  std::vector<std::vector<PV>> pvs(m.meshes.size());
  double bx0 = 1e18, by0 = 1e18, bx1 = -1e18, by1 = -1e18;
  for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
    const modelrep::Mesh &me = m.meshes[mi];
    if (inst.group != -2 && me.group != inst.group)
      continue; // (a room group not drawn now)
    const size_t nv = me.pos.size() / 3;
    std::vector<PV> &pv = pvs[mi];
    pv.resize(nv);
    for (size_t i = 0; i < nv; ++i) {
      const float *p = &me.pos[i * 3];
      // The vertex's transform: its bones' blended (skinned), else the
      // anchor bone's.
      double R[9], T[3];
      bool hidden = false;
      if (me.bones.empty()) {
        const ModelInst::Bone &mb = inst.bones[inst.anchor];
        std::copy_n(mb.r, 9, R);
        std::copy_n(mb.t, 3, T);
      } else {
        std::fill_n(R, 9, 0.0);
        std::fill_n(T, 3, 0.0);
        double wmax = 0;
        for (int k = 0; k < 4; ++k) {
          const double w = me.weights[i][k];
          if (w <= 0)
            continue;
          const int b = me.bones[i][k];
          const ModelInst::Bone &mb =
              inst.bones[b < static_cast<int>(inst.bones.size()) ? b : inst.anchor];
          if (w > wmax) { // (a body part the game doesn't draw: left out)
            wmax = w;
            hidden = mb.hidden;
          }
          for (int j = 0; j < 9; ++j)
            R[j] += w * mb.r[j];
          for (int j = 0; j < 3; ++j)
            T[j] += w * mb.t[j];
        }
      }
      double c[3];
      for (int r = 0; r < 3; ++r)
        c[r] = R[r * 3] * p[0] + R[r * 3 + 1] * p[1] + R[r * 3 + 2] * p[2] + T[r];
      PV &v = pv[i];
      v.ok = !hidden;
      std::copy_n(c, 3, v.c);
      v.front = c[2] >= kNear;
      if (!v.ok)
        continue;
      // Shading: the game's colour for the weapon, darker where the surface
      // turns away from the eye.
      // (Normals go through R's cofactor matrix, its inverse transpose up
      // to scale: right under the non-uniform scale battle mode gives.)
      const float *q = &me.nrm[i * 3];
      const double C[9] = {R[4] * R[8] - R[5] * R[7], R[5] * R[6] - R[3] * R[8],
                           R[3] * R[7] - R[4] * R[6], R[2] * R[7] - R[1] * R[8],
                           R[0] * R[8] - R[2] * R[6], R[1] * R[6] - R[0] * R[7],
                           R[1] * R[5] - R[2] * R[4], R[2] * R[3] - R[0] * R[5],
                           R[0] * R[4] - R[1] * R[3]};
      double nc[3];
      for (int r = 0; r < 3; ++r)
        nc[r] = C[r * 3] * q[0] + C[r * 3 + 1] * q[1] + C[r * 3 + 2] * q[2];
      const double nl = std::sqrt(nc[0] * nc[0] + nc[1] * nc[1] + nc[2] * nc[2]);
      const double cl = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
      v.shade = nl > 0 ? static_cast<float>(
                             0.55 + 0.45 * std::abs(nc[0] * c[0] + nc[1] * c[1] + nc[2] * c[2]) /
                                        (nl * cl))
                       : 1.0f;
      // A room: the game's baked vertex colours (/128 as the GPU modulates)
      // are its light, with no view shading.
      v.col[0] = v.col[1] = v.col[2] = 1.0f;
      if (inst.vcol) {
        v.shade = 1.0f;
        if (!me.col.empty())
          std::copy_n(&me.col[i * 3], 3, v.col);
      }
      if (!v.front) {
        crosses = true;
        continue;
      }
      double sx = ofx + H * c[0] / c[2];
      sx = ofx + (sx - ofx) * sq;
      const double sy = ofy + H * c[1] / c[2];
      v.x = (sx + xOff - 0.5) * n;
      v.y = (sy + yOff - 0.5) * n;
      v.iz = 1.0 / c[2];
      bx0 = std::min(bx0, v.x);
      by0 = std::min(by0, v.y);
      bx1 = std::max(bx1, v.x);
      by1 = std::max(by1, v.y);
    }
  }
  // The z-buffer's region: the model's bounds, or the whole clip rectangle
  // (a shared buffer; a triangle cut by the near plane reaches anywhere).
  int zx0, zy0, zx1, zy1;
  if (shared || crosses) {
    zx0 = cx0;
    zy0 = cy0;
    zx1 = cx1;
    zy1 = cy1;
  } else {
    zx0 = std::max<int>(cx0, static_cast<int>(std::floor(std::max(bx0, -1e6))));
    zy0 = std::max<int>(cy0, static_cast<int>(std::floor(std::max(by0, -1e6))));
    zx1 = std::min<int>(cx1, static_cast<int>(std::ceil(std::min(bx1, 1e6))));
    zy1 = std::min<int>(cy1, static_cast<int>(std::ceil(std::min(by1, 1e6))));
  }
  if (zx0 > zx1 || zy0 > zy1)
    return;
  const int zw = zx1 - zx0 + 1, zh = zy1 - zy0 + 1;
  if (static_cast<int64_t>(zw) * zh > (int64_t{1} << 26))
    return; // (a model filling the whole screen many times over: skip)
  std::vector<float> zLocal;
  float *zb;
  if (shared) { // the game's later primitives test against it (shadowTriangle)
    // (One room drawn in groups through the VBlank keeps its buffer.)
    const uint64_t rk = roomBind_.room ? roomBind_.room->key : 0;
    if (!(inst.group != -2 && shared->vblank == vblanks_ && shared->key == rk &&
          shared->target == t.pix && shared->x0 == zx0 && shared->y0 == zy0 && shared->w == zw &&
          shared->h == zh))
      shared->reset(t.pix, zx0, zy0, zw, zh, vblanks_);
    shared->key = rk;
    zb = shared->z.data();
  } else {
    zLocal.assign(static_cast<size_t>(zw) * zh, 0.0f);
    zb = zLocal.data();
  }
  // A replacement character or weapon behind this VBlank's replacement room
  // (roomZ_, same target) is hidden where the room is nearer.
  // Only for the room's own camera (a menu's model has its own projection).
  const modelrep::depth::Buffer *roomZ = (!inst.vcol && !legacy) ? roomZLive(t.pix) : nullptr;
  if (roomZ && (s.h != roomBind_.cam.h || s.ofx != roomBind_.cam.ofx || s.ofy != roomBind_.cam.ofy))
    roomZ = nullptr;
  const bool maskCheck = maskCheck_;
  const uint16_t maskSet = maskSet_;
  // Semi-transparent meshes (Mesh::blend) go after the opaque ones: they
  // blend with what is already there and do not write depth.
  std::vector<size_t> meshOrder(m.meshes.size());
  for (size_t i = 0; i < meshOrder.size(); ++i)
    meshOrder[i] = i;
  // (Only a room's meshes: a character's or weapon's glTF blend is not used, its
  // fade is the game's.)
  auto meshBlend = [&](const modelrep::Mesh &me) { return inst.vcol ? me.blend : -1; };
  std::stable_sort(meshOrder.begin(), meshOrder.end(), [&](size_t a, size_t b) {
    return (meshBlend(m.meshes[a]) >= 0) < (meshBlend(m.meshes[b]) >= 0);
  });
  for (const size_t mi : meshOrder) {
    const modelrep::Mesh &me = m.meshes[mi];
    if (inst.group != -2 && me.group != inst.group)
      continue;
    const int mb = meshBlend(me);
    if ((inst.phase == 1 && mb >= 0) || (inst.phase == 2 && mb < 0))
      continue;
    const std::vector<PV> &pv = pvs[mi];
    const texrep::RgbaImage *img =
        me.image >= 0 && me.image < static_cast<int>(m.images.size()) ? &m.images[me.image] : nullptr;
    const float kr = me.color[0] * light.r / 128.0f, kg = me.color[1] * light.g / 128.0f,
                kb = me.color[2] * light.b / 128.0f;
    auto texel = [&](double u, double v, float out[4]) {
      if (!img || img->w <= 0 || img->h <= 0) {
        out[0] = out[1] = out[2] = out[3] = 255.0f;
        return;
      }
      const int W = img->w, Hh = img->h;
      auto at = [&](int x, int y) {
        x = ((x % W) + W) % W; // glTF's default sampler repeats
        y = ((y % Hh) + Hh) % Hh;
        return &img->rgba[(static_cast<size_t>(y) * W + x) * 4];
      };
      const double X = u * W, Y = v * Hh;
      if (!bilinear) {
        const uint8_t *p = at(static_cast<int>(std::floor(X)), static_cast<int>(std::floor(Y)));
        for (int k = 0; k < 4; ++k)
          out[k] = p[k];
        return;
      }
      const double fx0 = std::floor(X - 0.5), fy0 = std::floor(Y - 0.5);
      const float fx = static_cast<float>(X - 0.5 - fx0), fy = static_cast<float>(Y - 0.5 - fy0);
      const int ix = static_cast<int>(fx0), iy = static_cast<int>(fy0);
      const uint8_t *a = at(ix, iy), *b = at(ix + 1, iy), *c = at(ix, iy + 1),
                    *d = at(ix + 1, iy + 1);
      for (int k = 0; k < 4; ++k)
        out[k] = (a[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (c[k] * (1 - fx) + d[k] * fx) * fy;
    };
    // A projected triangle corner: screen position, 1/z, raw UV, shading.
    struct RV {
      double x, y, iz, u, v;
      float shade;
      float col[3];
    };
    // A room's single-sided mesh draws front faces only: the game's NCLIP
    // test (MAC0 = this area, for the polygon's corners in its order) culls a
    // polygon whose MAC0 is negative unless its double-sided bit is set; the
    // dumper's triangles are the game's reversed, so the same sign applies.
    const bool ownBlend = mb >= 0;
    const bool cullBack = inst.vcol && !me.doubleSided && !cullOff;
    auto emit = [&](const RV &a, const RV &b, const RV &c) {
      const double area = (c.x - a.x) * (b.y - a.y) - (c.y - a.y) * (b.x - a.x);
      if (std::abs(area) < 1e-9 || (cullBack && area < 0))
        return;
      const double inv = 1.0 / area;
      const int x0 = std::max(zx0, static_cast<int>(std::ceil(std::min({a.x, b.x, c.x})))),
                x1 = std::min(zx1, static_cast<int>(std::floor(std::max({a.x, b.x, c.x})))),
                y0 = std::max(zy0, static_cast<int>(std::ceil(std::min({a.y, b.y, c.y})))),
                y1 = std::min(zy1, static_cast<int>(std::floor(std::max({a.y, b.y, c.y}))));
      const double u0 = a.u * a.iz, v0 = a.v * a.iz;
      const double u1 = b.u * b.iz, v1 = b.v * b.iz;
      const double u2 = c.u * c.iz, v2 = c.v * c.iz;
      for (int sy = y0; sy <= y1; ++sy) {
        const size_t rowIdx = static_cast<size_t>(sy % static_cast<int>(t.rows)) * t.stride;
        const uint32_t pixRow = static_cast<uint32_t>((sy / n) % VRAM_HEIGHT) * VRAM_WIDTH;
        for (int sx = x0; sx <= x1; ++sx) {
          // Barycentric weights (each edge function over the area).
          const double l0 = ((sx - b.x) * (c.y - b.y) - (sy - b.y) * (c.x - b.x)) * inv;
          const double l1 = ((sx - c.x) * (a.y - c.y) - (sy - c.y) * (a.x - c.x)) * inv;
          const double l2 = 1.0 - l0 - l1;
          if (ownBlend ? (l0 < -1e-12 || l1 < -1e-12 || l2 < -1e-12) : (l0 < 0 || l1 < 0 || l2 < 0))
            continue;
          if (ownBlend && (l0 < 1e-12 || l1 < 1e-12 || l2 < 1e-12)) {
            // A pixel on an edge belongs to one of the two triangles that share it
            // (so a blend is not applied twice): the one whose inward normal for the
            // edge points right (or, if it points straight along y, i.e. the edge is
            // horizontal, down). Near-zero values (|l| <= 1e-12) are decided here on
            // both triangles, so float noise cannot leave a crack.
            auto owns = [&](double l, double nx, double ny) {
              return l >= 1e-12 || nx * inv > 0 || (nx == 0 && ny * inv > 0);
            };
            if (!owns(l0, c.y - b.y, -(c.x - b.x)) || !owns(l1, a.y - c.y, -(a.x - c.x)) ||
                !owns(l2, b.y - a.y, -(b.x - a.x)))
              continue;
          }
          const double iz = l0 * a.iz + l1 * b.iz + l2 * c.iz;
          float &z = zb[static_cast<size_t>(sy - zy0) * zw + (sx - zx0)];
          if (iz <= z)
            continue;
          if (roomZ && roomZ->has(sx, sy) && modelrep::depth::hidden(roomZ->at(sx, sy), iz))
            continue;
          float tx[4];
          texel((l0 * u0 + l1 * u1 + l2 * u2) / iz, (l0 * v0 + l1 * v1 + l2 * v2) / iz, tx);
          if (mb != 4 && tx[3] < 128.0f)
            continue; // a hole
          // A mesh with its own semi-transparency: modes 0..3 blend the texels
          // that have the STP bit (the dump's alpha 128..254), as the GPU does;
          // mode 4 is an alpha blend. Blended pixels test depth but do not
          // write it.
          int bmode = blend;
          float alpha = 1.0f;
          bool blended = blend >= 0; // (the game's fade wins where the mesh leaves a texel opaque)
          bool meshBlended = false;
          if (mb == 4) {
            alpha = tx[3] * (1.0f / 255.0f) * me.color[3];
            if (alpha < 1.0f / 512.0f)
              continue;
            if (alpha < 0.998f) {
              meshBlended = blended = true;
              bmode = 4;
            }
          } else if (mb >= 0 && tx[3] < 192.0f) { // (STP texels; 192 as native texture replacement)
            meshBlended = blended = true;
            bmode = mb;
          }
          if (!meshBlended)
            z = static_cast<float>(iz);
          const float sh = static_cast<float>(l0 * a.shade + l1 * b.shade + l2 * c.shade);
          float vc[3] = {1, 1, 1};
          if (inst.vcol)
            for (int k = 0; k < 3; ++k)
              vc[k] = static_cast<float>(l0 * a.col[k] + l1 * b.col[k] + l2 * c.col[k]);
          const int r = std::clamp(static_cast<int>(tx[0] * kr * sh * vc[0]), 0, 255);
          const int g = std::clamp(static_cast<int>(tx[1] * kg * sh * vc[1]), 0, 255);
          const int bl = std::clamp(static_cast<int>(tx[2] * kb * sh * vc[2]), 0, 255);
          if (t.tags) {
            const uint32_t idx = pixRow + static_cast<uint32_t>((sx / n) % VRAM_WIDTH);
            if (hrTag_[idx] != vram_[idx].raw)
              materializeHiRes(idx);
          }
          Color16 &dst = t.pix[rowIdx + static_cast<size_t>(sx)];
          if (maskCheck && (dst.raw & 0x8000))
            continue;
          int r5 = r >> 3, g5 = g >> 3, b5 = bl >> 3;
          if (blended) { // a fading model, or a semi-transparent mesh: the GPU's modes (4: alpha)
            const int br = dst.raw & 31, bg = (dst.raw >> 5) & 31, bb = (dst.raw >> 10) & 31;
            auto mix = [&](int B, int F) {
              switch (bmode) {
              case 4: return static_cast<int>(B + (F - B) * alpha + 0.5f);
              case 0: return (B + F) >> 1;
              case 1: return std::min(31, B + F);
              case 2: return std::max(0, B - F);
              default: return std::min(31, B + (F >> 2));
              }
            };
            r5 = mix(br, r5);
            g5 = mix(bg, g5);
            b5 = mix(bb, b5);
          }
          dst.raw = static_cast<uint16_t>(r5 | (g5 << 5) | (b5 << 10) | maskSet);
        }
      }
    };
    // Each triangle: whole if all its corners are in front of the near plane,
    // cut to it (the polygon's corners, then a fan) if some are, else out.
    auto corner = [&](const PV &p, uint32_t i) {
      RV r{p.x, p.y, p.iz, me.uv[i * 2], me.uv[i * 2 + 1], p.shade, {p.col[0], p.col[1], p.col[2]}};
      return r;
    };
    for (size_t ti = 0; ti + 2 < me.idx.size(); ti += 3) {
      const uint32_t i0 = me.idx[ti], i1 = me.idx[ti + 1], i2 = me.idx[ti + 2];
      if (inst.skip && mi < inst.skip->size() && ti / 3 < (*inst.skip)[mi].size() && (*inst.skip)[mi][ti / 3])
        continue; // (an animated polygon: the original draws it)
      const PV &a = pv[i0], &b = pv[i1], &c = pv[i2];
      if (!a.ok || !b.ok || !c.ok)
        continue; // (a body part the game doesn't draw)
      if (legacyRoom && !(a.front && b.front && c.front))
        continue;
      if (a.front && b.front && c.front) {
        emit(corner(a, i0), corner(b, i1), corner(c, i2));
        continue;
      }
      if (!a.front && !b.front && !c.front)
        continue;
      modelrep::clip::Vert in[3], poly[4];
      const PV *pp[3] = {&a, &b, &c};
      const uint32_t ii[3] = {i0, i1, i2};
      for (int k = 0; k < 3; ++k) {
        std::copy_n(pp[k]->c, 3, in[k].c);
        in[k].a[0] = me.uv[ii[k] * 2];
        in[k].a[1] = me.uv[ii[k] * 2 + 1];
        in[k].a[2] = pp[k]->shade;
        for (int j = 0; j < 3; ++j)
          in[k].a[3 + j] = pp[k]->col[j];
      }
      const int np = modelrep::clip::nearPlane(in, kNear, poly);
      RV rv[4];
      for (int k = 0; k < np; ++k) {
        const double *q = poly[k].c;
        double sx = ofx + H * q[0] / q[2];
        sx = ofx + (sx - ofx) * sq;
        const double sy = ofy + H * q[1] / q[2];
        rv[k] = {(sx + xOff - 0.5) * n,
                 (sy + yOff - 0.5) * n,
                 1.0 / q[2],
                 poly[k].a[0],
                 poly[k].a[1],
                 static_cast<float>(poly[k].a[2]),
                 {static_cast<float>(poly[k].a[3]), static_cast<float>(poly[k].a[4]),
                  static_cast<float>(poly[k].a[5])}};
      }
      for (int k = 1; k + 1 < np; ++k)
        emit(rv[0], rv[k], rv[k + 1]);
    }
  }
}

void GPU::swapWinding(HiResTri &t) {
  std::swap(t.v[1], t.v[2]);
  std::swap(t.t[1], t.t[2]);
  std::swap(t.c[1], t.c[2]);
  std::swap(t.px[1], t.px[2]);
  std::swap(t.py[1], t.py[2]);
  std::swap(t.fox[1], t.fox[2]);
  std::swap(t.z[1], t.z[2]);
  std::swap(t.iz[1], t.iz[2]);
}

void GPU::rasterShadow(const HiResTri &in, const RasterTarget &t, const RasterEnv &env) {
  // PS1_PRESENT_TIMING: the shadow pass's own cost.
  struct Timer {
    const GPU &g;
    std::chrono::steady_clock::time_point t0;
    ~Timer() {
      if (g.hrTiming_)
        g.hrNanos_.fetch_add(static_cast<uint64_t>(
                                 std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - t0)
                                     .count()),
                             std::memory_order_relaxed);
    }
  } timer{*this, hrTiming_ ? std::chrono::steady_clock::now()
                           : std::chrono::steady_clock::time_point{}};
  const int n = env.n;
  // Vertices in units of 1/S sample: S = 1 for whole PS1 pixels, kSub for
  // Clean geometry's sub-pixel vertices. Those are moved half a pixel up
  // and left, so they sit around the whole pixel the console draws them at
  // (which truncates), never more than half a pixel off it.
  constexpr int kSub = 16;
  const int S = in.precise ? kSub : 1;
  auto fix = [&](int32_t v16) {
    return static_cast<int>(floorDiv((static_cast<int64_t>(v16) - 32768) * n * kSub + 32768, 65536));
  };
  Vertex a, b, c;
  if (in.precise) {
    a = {fix(in.px[0]), fix(in.py[0])};
    b = {fix(in.px[1]), fix(in.py[1])};
    c = {fix(in.px[2]), fix(in.py[2])};
  } else {
    a = {in.v[0].x * n, in.v[0].y * n};
    b = {in.v[1].x * n, in.v[1].y * n};
    c = {in.v[2].x * n, in.v[2].y * n};
  }
  int64_t area =
      static_cast<int64_t>(c.x - a.x) * (b.y - a.y) - static_cast<int64_t>(c.y - a.y) * (b.x - a.x);
  // (Sub-pixel vertices may wind the other way than their whole pixels.)
  HiResTri swapped;
  const HiResTri *tp = &in;
  if (in.precise && area < 0) {
    swapped = in;
    swapWinding(swapped);
    std::swap(b, c);
    area = -area;
    tp = &swapped;
  }
  const HiResTri &tri = *tp;
  if (area <= 0)
    return;
  // The clip in shadow samples: 1x pixel x covers samples x*n .. x*n+n-1.
  // (VRAM shadow: X2 is at most 1023, so a sample column always lies inside
  // the buffer; Y2 may reach 1023, so rows wrap as VRAM rows do.)
  const int minX = std::max<int64_t>(t.clipX0, floorDiv(std::min({a.x, b.x, c.x}), S));
  const int minY = std::max<int64_t>(t.clipY0, floorDiv(std::min({a.y, b.y, c.y}), S));
  const int maxX = std::min<int64_t>(t.clipX1, floorDiv(std::max({a.x, b.x, c.x}), S));
  const int maxY = std::min<int64_t>(t.clipY1, floorDiv(std::max({a.y, b.y, c.y}), S));
  if (minX > maxX || minY > maxY)
    return;
  const size_t hw = t.stride, hh = t.rows;
  const bool tags = t.tags;
  const int dOffX = t.dOffX, dOffY = t.dOffY, dOffXs = t.dOffX * n, dOffYs = t.dOffY * n;

  // The three edge functions w(p) = (px - p0.x)*(p1.y - p0.y) - (py - p0.y)*(p1.x - p0.x)
  // (w0: b->c, w1: c->a, w2: a->b), stepped: +ey per sample, -ex per row. A
  // sample is inside an edge when w >= bias, the integer form of the
  // rasterizers' rule (w > 0, or w == 0 on a top or left edge).
  struct Edge {
    int64_t row; // w at (minX, the current row)
    int64_t ey, ex;
    int64_t bias;
  } e[3];
  const Vertex *ends[3][2] = {{&b, &c}, {&c, &a}, {&a, &b}};
  for (int i = 0; i < 3; ++i) {
    const Vertex &p0 = *ends[i][0], &p1 = *ends[i][1];
    const int dx = p1.x - p0.x, dy = p1.y - p0.y;
    e[i].ey = static_cast<int64_t>(dy) * S;
    e[i].ex = static_cast<int64_t>(dx) * S;
    e[i].bias = (dy > 0 || (dy == 0 && dx < 0)) ? 0 : 1;
    e[i].row = (static_cast<int64_t>(minX) * S - p0.x) * dy -
               (static_cast<int64_t>(minY) * S - p0.y) * dx;
  }

  // A replacement room drawn this VBlank (roomZ_): the samples where it is
  // nearer than this polygon stay as they are. 1/z is linear over the
  // screen, so a plane through the three vertices gives it at each sample.
  const modelrep::depth::Buffer *rd = tri.hasIz && env.live ? roomZLive(t.pix) : nullptr;
  modelrep::depth::Plane zPlane;
  if (rd) {
    const double px[3] = {static_cast<double>(a.x) / S, static_cast<double>(b.x) / S,
                          static_cast<double>(c.x) / S};
    const double py[3] = {static_cast<double>(a.y) / S, static_cast<double>(b.y) / S,
                          static_cast<double>(c.y) / S};
    const double iz3[3] = {tri.iz[0], tri.iz[1], tri.iz[2]};
    zPlane = modelrep::depth::planeOf(px, py, iz3);
    if (!zPlane.ok)
      rd = nullptr;
  }
  // What is fixed for the triangle, out of the sample loop.
  const bool hrDitherOn = env.hrDither;
  const bool dither = env.dither;
  const uint32_t tpX = (tri.tpage & 0xF) * 64, tpY = ((tri.tpage >> 4) & 1) * 256;
  const uint32_t depth = (tri.tpage >> 7) & 3;
  const uint32_t clutX = (tri.clut & 0x3F) * 16;
  const size_t clutRow = static_cast<size_t>(((tri.clut >> 6) & 0x1FF) % VRAM_HEIGHT) * VRAM_WIDTH;
  // The E2 texture window (sampleTexel's; a no-op when mask and offset are 0).
  const int wmx = env.wmx, wox = env.wox;
  const int wmy = env.wmy, woy = env.woy;
  const Color16 *vram = env.vram;
  auto fetch = [&](int u, int v) -> uint16_t { // sampleTexel
    u = (u & ~wmx) | wox;
    v = (v & ~wmy) | woy;
    const uint32_t ty = (tpY + static_cast<uint32_t>(v)) % VRAM_HEIGHT;
    if (depth == 0) { // 4-bit CLUT
      const uint32_t tx = (tpX + (static_cast<uint32_t>(u) >> 2)) % VRAM_WIDTH;
      const uint32_t index = (vram[ty * VRAM_WIDTH + tx].raw >> ((u & 3) * 4)) & 0xF;
      return vram[clutRow + (clutX + index) % VRAM_WIDTH].raw;
    }
    if (depth == 1) { // 8-bit CLUT
      const uint32_t tx = (tpX + (static_cast<uint32_t>(u) >> 1)) % VRAM_WIDTH;
      const uint32_t index = (vram[ty * VRAM_WIDTH + tx].raw >> ((u & 1) * 8)) & 0xFF;
      return vram[clutRow + (clutX + index) % VRAM_WIDTH].raw;
    }
    return vram[ty * VRAM_WIDTH + (tpX + static_cast<uint32_t>(u)) % VRAM_WIDTH].raw;
  };
  // shade(): dither, clamp, cut to 15 bits.
  auto pack = [&](int r, int g, int bl, int dx, int dy, uint16_t stp) -> uint16_t {
    if (dither) {
      const int o = kDither[dy & 3][dx & 3];
      r += o;
      g += o;
      bl += o;
    }
    r = std::clamp(r, 0, 255);
    g = std::clamp(g, 0, 255);
    bl = std::clamp(bl, 0, 255);
    return static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((bl >> 3) << 10) | stp);
  };

  // The span loop, specialised on texturing and shading.
  auto raster = [&](auto texturedTag, auto gouraudTag, auto perspTag, auto repTag,
                    auto filtTag) {
    constexpr bool kTex = decltype(texturedTag)::value;
    constexpr bool kGou = decltype(gouraudTag)::value;
    // Clean geometry: UV interpolated perspective-correct, as u/z and 1/z
    // (the barycentric weights over each vertex's depth).
    constexpr bool kPersp = kTex && decltype(perspTag)::value;
    // Texture replacement: sampled at sub-texel positions (affine UV in
    // 8.8), from the replacement instead of VRAM.
    constexpr bool kRep = kTex && decltype(repTag)::value;
    // Texture filtering (bilinear on 3D, from VRAM): UV at sub-texel
    // precision like the replacement path, four taps through the CLUT.
    constexpr bool kFilt = kTex && !kRep && decltype(filtTag)::value;
    constexpr bool kSub = kRep || kFilt;
    constexpr int kUs = kSub ? 256 : 1;
    // Taps are clamped to the polygon's own texel box (one texel in from the
    // far UV, which a quad maps one past its last texel) so neighbouring
    // textures in the page never bleed in; an axis with a texture window
    // wraps through the window instead (seamless tiling).
    int fuLo = 0, fuHi = 0, fvLo = 0, fvHi = 0, fuMax = 0, fvMax = 0;
    if constexpr (kFilt) {
      fuLo = std::min({tri.t[0].u, tri.t[1].u, tri.t[2].u});
      fuMax = std::max({tri.t[0].u, tri.t[1].u, tri.t[2].u});
      fuHi = std::max(fuLo, fuMax - 1);
      fvLo = std::min({tri.t[0].v, tri.t[1].v, tri.t[2].v});
      fvMax = std::max({tri.t[0].v, tri.t[1].v, tri.t[2].v});
      fvHi = std::max(fvLo, fvMax - 1);
    }
    // Colour: the four taps averaged over the OPAQUE ones only (weights
    // renormalised: premultiplied by coverage), so a transparent texel
    // (colour 0, whose "black" is not a colour) never darkens an edge.
    // Coverage: the nearest texel decides, so the cut-out silhouette is the
    // original's, hard-edged. The STP bit is the nearest texel's. False:
    // a hole.
    auto filtSample = [&](int ui, int fu, int vi, int fv, int &r, int &g, int &b,
                          uint16_t &stp) -> bool {
      if constexpr (kFilt) {
        const int64_t X = static_cast<int64_t>(ui) * 65536 + fu - 32768; // texel centres
        const int64_t Y = static_cast<int64_t>(vi) * 65536 + fv - 32768;
        const int ix = static_cast<int>(X >> 16), iy = static_cast<int>(Y >> 16);
        const int tx = static_cast<int>(X & 0xFFFF), ty = static_cast<int>(Y & 0xFFFF);
        auto tap = [&](int x, int y) -> uint16_t {
          x = wmx ? (x & 0xFF) : std::clamp(x, fuLo, fuHi);
          y = wmy ? (y & 0xFF) : std::clamp(y, fvLo, fvHi);
          return fetch(x, y);
        };
        const uint16_t t[4] = {tap(ix, iy), tap(ix + 1, iy), tap(ix, iy + 1), tap(ix + 1, iy + 1)};
        // The nearest texel is what Off samples: clamped to the polygon's
        // inclusive UV box (the far texel itself is reachable), unlike the
        // neighbour taps above, which stop one short of the far edge.
        const int nx = ix + (tx >= 32768 ? 1 : 0), ny = iy + (ty >= 32768 ? 1 : 0);
        const uint16_t nearest = fetch(wmx ? (nx & 0xFF) : std::clamp(nx, fuLo, fuMax),
                                       wmy ? (ny & 0xFF) : std::clamp(ny, fvLo, fvMax));
        if (nearest == 0)
          return false;
        const int64_t wt[4] = {int64_t(65536 - tx) * (65536 - ty), int64_t(tx) * (65536 - ty),
                               int64_t(65536 - tx) * ty, int64_t(tx) * ty};
        int64_t sr = 0, sg = 0, sb = 0, sw = 0;
        for (int i = 0; i < 4; ++i) {
          if (t[i] == 0)
            continue;
          sr += wt[i] * ((t[i] & 0x1F) << 3);
          sg += wt[i] * (((t[i] >> 5) & 0x1F) << 3);
          sb += wt[i] * (((t[i] >> 10) & 0x1F) << 3);
          sw += wt[i];
        }
        if (sw == 0) { // the nearest (a far-edge texel) is opaque, the four taps are not
          r = (nearest & 0x1F) << 3;
          g = ((nearest >> 5) & 0x1F) << 3;
          b = ((nearest >> 10) & 0x1F) << 3;
        } else {
          r = static_cast<int>(sr / sw);
          g = static_cast<int>(sg / sw);
          b = static_cast<int>(sb / sw);
        }
        stp = nearest & 0x8000;
        return true;
      } else {
        (void)ui; (void)fu; (void)vi; (void)fv; (void)r; (void)g; (void)b; (void)stp;
        return false;
      }
    };
    RepSampler rs;
    if constexpr (kRep)
      rs.init(*tri.rep, tri.repU0, tri.repV0, std::min({tri.t[0].u, tri.t[1].u, tri.t[2].u}),
              std::max({tri.t[0].u, tri.t[1].u, tri.t[2].u}),
              std::min({tri.t[0].v, tri.t[1].v, tri.t[2].v}),
              std::max({tri.t[0].v, tri.t[1].v, tri.t[2].v}), n, wmx, env.rawOx, wmy,
              env.rawOy);
    // Locals: stores through the shadow row could otherwise alias them.
    const bool raw = tri.raw, blend = tri.blend, maskCheck = env.maskCheck;
    const bool matOnly = env.matOnly;
    const uint16_t flat = tri.flat.raw, maskSet = env.maskSet;
    auto dNum = [&](int q0, int q1, int q2) {
      return e[0].ey * q0 + e[1].ey * q1 + e[2].ey * q2;
    };
    SpanLerp lu, lv, lr, lg, lb;
    if constexpr (kTex && !kPersp) {
      lu.setStep(dNum(tri.t[0].u * kUs, tri.t[1].u * kUs, tri.t[2].u * kUs), area);
      lv.setStep(dNum(tri.t[0].v * kUs, tri.t[1].v * kUs, tri.t[2].v * kUs), area);
    }
    // kPersp: numerators of u and v and the denominator, per sample.
    double iz[3] = {}, pu = 0, pv = 0, pw = 0, dpu = 0, dpv = 0, dpw = 0;
    int uLo = 0, uHi = 0, vLo = 0, vHi = 0;
    if constexpr (kPersp) {
      for (int k = 0; k < 3; ++k) {
        iz[k] = 1.0 / tri.z[k];
        dpu += static_cast<double>(e[k].ey) * iz[k] * tri.t[k].u;
        dpv += static_cast<double>(e[k].ey) * iz[k] * tri.t[k].v;
        dpw += static_cast<double>(e[k].ey) * iz[k];
      }
      uLo = std::min({tri.t[0].u, tri.t[1].u, tri.t[2].u});
      uHi = std::max({tri.t[0].u, tri.t[1].u, tri.t[2].u});
      vLo = std::min({tri.t[0].v, tri.t[1].v, tri.t[2].v});
      vHi = std::max({tri.t[0].v, tri.t[1].v, tri.t[2].v});
    }
    if constexpr (kGou) {
      lr.setStep(dNum(tri.c[0].r, tri.c[1].r, tri.c[2].r), area);
      lg.setStep(dNum(tri.c[0].g, tri.c[1].g, tri.c[2].g), area);
      lb.setStep(dNum(tri.c[0].b, tri.c[1].b, tri.c[2].b), area);
    }
    for (int sy = minY; sy <= maxY;
         ++sy, e[0].row -= e[0].ex, e[1].row -= e[1].ex, e[2].row -= e[2].ex) {
      // A shadow worker's band: only the 1x rows y % K == its id (the row's
      // edge functions still step in the loop's increment).
      if (env.bandK > 1 &&
          static_cast<int>(static_cast<uint32_t>(sy / n) % VRAM_HEIGHT) % env.bandK != env.bandId)
        continue;
      // The row's span: each edge bounds it on one side (or not at all).
      int64_t lo = minX, hi = maxX;
      for (const Edge &E : e) {
        if (E.ey > 0)
          lo = std::max(lo, minX - floorDiv(E.row - E.bias, E.ey));
        else if (E.ey < 0)
          hi = std::min(hi, minX + floorDiv(E.row - E.bias, -E.ey));
        else if (E.row < E.bias)
          hi = lo - 1;
      }
      if (lo > hi)
        continue;
      const int xl = static_cast<int>(lo), xr = static_cast<int>(hi);
      const int64_t off = xl - minX;
      const int64_t w0 = e[0].row + off * e[0].ey, w1 = e[1].row + off * e[1].ey,
                    w2 = e[2].row + off * e[2].ey;
      if constexpr (kPersp) {
        const double b0 = static_cast<double>(w0) * iz[0], b1 = static_cast<double>(w1) * iz[1],
                     b2 = static_cast<double>(w2) * iz[2];
        pu = b0 * tri.t[0].u + b1 * tri.t[1].u + b2 * tri.t[2].u;
        pv = b0 * tri.t[0].v + b1 * tri.t[1].v + b2 * tri.t[2].v;
        pw = b0 + b1 + b2;
      } else if constexpr (kTex) {
        lu.start((w0 * tri.t[0].u + w1 * tri.t[1].u + w2 * tri.t[2].u) * kUs, area);
        lv.start((w0 * tri.t[0].v + w1 * tri.t[1].v + w2 * tri.t[2].v) * kUs, area);
      }
      if constexpr (kGou) {
        lr.start(w0 * tri.c[0].r + w1 * tri.c[1].r + w2 * tri.c[2].r, area);
        lg.start(w0 * tri.c[0].g + w1 * tri.c[1].g + w2 * tri.c[2].g, area);
        lb.start(w0 * tri.c[0].b + w1 * tri.c[1].b + w2 * tri.c[2].b, area);
      }
      // The 1x pixel row (the tag and the dither go by it) and the shadow row.
      const int y = sy / n;
      const uint32_t pixRow = static_cast<uint32_t>(y % VRAM_HEIGHT) * VRAM_WIDTH;
      Color16 *dstRow = t.pix + (static_cast<size_t>(sy) % hh) * hw;
      int px = xl / n, sub = xl - px * n; // the 1x column and the sample in it
      uint32_t lastIdx = ~0u;
      int lastU = -1, lastV = -1;
      uint16_t lastTex = 0;
      // kPersp: the exact UV every kSeg samples (and at the span's last),
      // stepped linearly in 16.16 texels in between: one divide per segment.
      constexpr int kSeg = 8;
      int segLeft = 0;
      int32_t uf = 0, vf = 0, duf = 0, dvf = 0;
      // (A hair over, so a texel boundary at a vertex doesn't round down;
      // clamped, so rounding never reads outside the polygon's UV.)
      auto uvAt = [&](double U, double V, double Wd, int32_t &uo, int32_t &vo) {
        const double r = 65536.0 / Wd;
        uo = static_cast<int32_t>(std::clamp(U * r + 64.0, uLo * 65536.0, uHi * 65536.0 + 65535.0));
        vo = static_cast<int32_t>(std::clamp(V * r + 64.0, vLo * 65536.0, vHi * 65536.0 + 65535.0));
      };
      auto advance = [&] {
        if constexpr (kPersp) {
          pu += dpu;
          pv += dpv;
          pw += dpw;
          uf += duf;
          vf += dvf;
          --segLeft;
        } else if constexpr (kTex) {
          lu.step(area);
          lv.step(area);
        }
        if constexpr (kGou) {
          lr.step(area);
          lg.step(area);
          lb.step(area);
        }
        if (++sub == n) {
          sub = 0;
          ++px;
        }
      };
      for (int sx = xl; sx <= xr; ++sx, advance()) {
        const int dx = hrDitherOn ? sx + dOffXs : px + dOffX,
                  dy = hrDitherOn ? sy + dOffYs : y + dOffY;
        // A block is made current once; its other samples on this row skip it.
        // Transparent samples count: the 1x pass rounds texture coordinates
        // its own way, so it may draw (and re-tag) a pixel whose samples here
        // are all holes, and a stale block must not come back to life.
        const uint32_t idx = pixRow + static_cast<uint32_t>(px);
        if (tags && idx != lastIdx) {
          if (env.tags[idx] != vram[idx].raw) { // materializeHiRes, on the env's buffers
            const uint16_t w = vram[idx].raw;
            const size_t hwn = static_cast<size_t>(VRAM_WIDTH) * n;
            const size_t bx = idx % VRAM_WIDTH, by = idx / VRAM_WIDTH;
            for (int j = 0; j < n; ++j)
              std::fill_n(env.hrBase + (by * n + j) * hwn + bx * n, n, Color16{w});
            env.tags[idx] = w;
          }
          lastIdx = idx;
        }
        uint16_t out = flat;
        if constexpr (kTex) {
          // Neighbouring samples mostly share a texel (VRAM can't change
          // during the pass), so the last one is kept.
          int u, v;
          if constexpr (kPersp) {
            if (segLeft <= 0) {
              const int len = std::min(kSeg, xr - sx);
              uvAt(pu, pv, pw, uf, vf);
              if (len > 0) {
                int32_t u1, v1;
                uvAt(pu + len * dpu, pv + len * dpv, pw + len * dpw, u1, v1);
                duf = (u1 - uf) / len;
                dvf = (v1 - vf) / len;
              } else {
                duf = dvf = 0;
              }
              segLeft = std::max(len, 1);
            }
            u = uf >> 16;
            v = vf >> 16;
          } else {
            u = static_cast<int>(lu.q);
            v = static_cast<int>(lv.q);
          }
          if constexpr (kSub) {
            int ui, fu, vi, fv;
            if constexpr (kPersp) {
              ui = uf >> 16;
              fu = uf & 0xFFFF;
              vi = vf >> 16;
              fv = vf & 0xFFFF;
            } else {
              ui = u >> 8;
              fu = (u & 0xFF) << 8;
              vi = v >> 8;
              fv = (v & 0xFF) << 8;
            }
            int tr, tg, tb;
            uint16_t stp;
            bool opaque;
            if constexpr (kRep)
              opaque = rs.sample(ui, fu, vi, fv, tr, tg, tb, stp);
            else
              opaque = filtSample(ui, fu, vi, fv, tr, tg, tb, stp);
            if (!opaque)
              continue; // transparent
            if (raw) {
              out = static_cast<uint16_t>((tr >> 3) | ((tg >> 3) << 5) | ((tb >> 3) << 10) | stp);
            } else {
              int r, g, bl;
              if constexpr (kGou) {
                r = static_cast<int>(lr.q);
                g = static_cast<int>(lg.q);
                bl = static_cast<int>(lb.q);
              } else {
                r = tri.c[0].r;
                g = tri.c[0].g;
                bl = tri.c[0].b;
              }
              out = pack(tr * r / 128, tg * g / 128, tb * bl / 128, dx, dy, stp);
            }
          } else {
          if (u != lastU || v != lastV) {
            lastTex = fetch(u, v);
            lastU = u;
            lastV = v;
          }
          const uint16_t tex = lastTex;
          if (tex == 0)
            continue; // transparent texel
          out = tex;
          if (!raw) {
            int r, g, bl;
            if constexpr (kGou) {
              r = static_cast<int>(lr.q);
              g = static_cast<int>(lg.q);
              bl = static_cast<int>(lb.q);
            } else {
              r = tri.c[0].r;
              g = tri.c[0].g;
              bl = tri.c[0].b;
            }
            out = pack((((tex & 0x1F) << 3) * r) / 128, ((((tex >> 5) & 0x1F) << 3) * g) / 128,
                       ((((tex >> 10) & 0x1F) << 3) * bl) / 128, dx, dy, tex & 0x8000);
          }
          } // !kSub
        } else if constexpr (kGou) {
          out = pack(std::clamp(static_cast<int>(lr.q), 0, 255),
                     std::clamp(static_cast<int>(lg.q), 0, 255),
                     std::clamp(static_cast<int>(lb.q), 0, 255), dx, dy, 0);
        }
        if (matOnly)
          continue; // (a replaced model's polygon: its 1x pass re-tags)
        if (rd && rd->has(sx, sy) &&
            modelrep::depth::hidden(rd->at(sx, sy), zPlane.at(sx, sy)))
          continue; // behind the replacement room
        Color16 &dst = dstRow[sx];
        if (maskCheck && (dst.raw & 0x8000))
          continue;
        // Untextured polygons always blend; textured ones only where the
        // texel's bit 15 is set (as the 1x rasterizers).
        Color16 o{out};
        if (blend && (!kTex || (out & 0x8000)))
          o = applyBlendMode(env.blendMode, o, dst);
        o.raw |= maskSet;
        dst = o;
      }
    }
  };
  using T = std::true_type;
  using F = std::false_type;
  // Texture filtering: textured 3D polygons (Clean geometry's tagged ones),
  // not sprites or 2D quads, and not a replacement texture.
  const bool filt = tri.textured && !tri.rep && tri.precise && n > 1 && env.texFilter;
  if (tri.textured && tri.rep) {
    if (tri.precise && tri.persp)
      tri.gouraud ? raster(T{}, T{}, T{}, T{}, F{}) : raster(T{}, F{}, T{}, T{}, F{});
    else
      tri.gouraud ? raster(T{}, T{}, F{}, T{}, F{}) : raster(T{}, F{}, F{}, T{}, F{});
  } else if (filt) {
    if (tri.persp)
      tri.gouraud ? raster(T{}, T{}, T{}, F{}, T{}) : raster(T{}, F{}, T{}, F{}, T{});
    else
      tri.gouraud ? raster(T{}, T{}, F{}, F{}, T{}) : raster(T{}, F{}, F{}, F{}, T{});
  } else if (tri.textured && tri.precise && tri.persp)
    tri.gouraud ? raster(T{}, T{}, T{}, F{}, F{}) : raster(T{}, F{}, T{}, F{}, F{});
  else if (tri.textured)
    tri.gouraud ? raster(T{}, T{}, F{}, F{}, F{}) : raster(T{}, F{}, F{}, F{}, F{});
  else
    tri.gouraud ? raster(F{}, T{}, F{}, F{}, F{}) : raster(F{}, F{}, F{}, F{}, F{});
}

bool GPU::hiResDisplayable(const DisplayState &ds) const {
  if (hrScale_ <= 1 || ds.blanked || (ds.modeSet && (ds.stat & (1u << 21))) ||
      displayLines480(ds))
    return false;
  uint32_t dw = 0, dh = 0;
  displaySize(ds, dw, dh);
  const uint32_t n = static_cast<uint32_t>(hrScale_);
  return dw > 0 && dh > 0 && dw * n <= 2048 /* the N x limit before widescreen */ && dh * n <= kHiResMaxH;
}

void GPU::buildHiResFrame(const DisplayState &ds, HiResFrame &f, bool seal) const {
  uint32_t dw = 0, dh = 0;
  displaySize(ds, dw, dh);
  // With the worker: the jobs that can touch the display area are done (the
  // later ones don't touch it), and the words come from the worker's VRAM,
  // which agrees with the tags. (Game thread: the snapshot and the tests.)
  if (sq_)
    const_cast<GPU *>(this)->shadowWaitDisplay(ds);
  const Color16 *vramWords = sq_ ? wvs_[0].data() : vram_.data();
  const uint32_t n = static_cast<uint32_t>(hrScale_);
  f.n = n;
  f.w = dw;
  f.h = dh;
  f.direct = false;
  // GPU replay: the tags and words only; the presenter has the samples.
  f.gpu = grOnPub_.load(std::memory_order_acquire);
  f.x0 = ds.x0 % VRAM_WIDTH;
  f.y0 = ds.y0 % VRAM_HEIGHT;
  f.word.resize(static_cast<size_t>(dw) * dh);
  f.tag.resize(f.word.size());
  f.pix.resize(f.gpu ? 0 : f.word.size() * n * n);
  const uint32_t hw = VRAM_WIDTH * n, sw = dw * n;
  // Row by row in at most two pieces (the display area may wrap at x=1024).
  const uint32_t firstW = std::min(dw, VRAM_WIDTH - ds.x0 % VRAM_WIDTH);
  for (uint32_t y = 0; y < dh; ++y) {
    const uint32_t line = ((ds.y0 + y) % VRAM_HEIGHT) * VRAM_WIDTH, x0 = ds.x0 % VRAM_WIDTH;
    uint16_t *word = f.word.data() + static_cast<size_t>(y) * dw;
    uint16_t *tag = f.tag.data() + static_cast<size_t>(y) * dw;
    std::memcpy(word, &vramWords[line + x0], firstW * 2);
    std::memcpy(tag, &hrTag_[line + x0], firstW * 2);
    if (firstW < dw) {
      std::memcpy(word + firstW, &vramWords[line], (dw - firstW) * 2);
      std::memcpy(tag + firstW, &hrTag_[line], (dw - firstW) * 2);
    }
    if (f.gpu)
      continue;
    for (uint32_t j = 0; j < n; ++j) {
      const size_t src = (static_cast<size_t>(line / VRAM_WIDTH) * n + j) * hw;
      uint16_t *out = f.pix.data() + (static_cast<size_t>(y) * n + j) * sw;
      std::memcpy(out, &hrVram_[src + x0 * n], firstW * n * 2);
      if (firstW < dw)
        std::memcpy(out + firstW * n, &hrVram_[src], (dw - firstW) * n * 2);
    }
  }
  // Every tag copied above was set by a polygon recorded before this seal.
  if (f.gpu && seal) {
    bool dropped = false;
    f.gpuSeq = grQ_->seal(&dropped);
    grSnapSealed_ = true;
    // Packets were dropped (the presenter fell behind or lost its target)
    // and the game thread has not started over yet: the tags may point at
    // samples that never reach the GPU, so this frame shows 1x.
    if (dropped)
      for (size_t i = 0; i < f.tag.size(); ++i)
        f.tag[i] = static_cast<uint16_t>(~f.word[i]);
  }
}

void composeHiResFrame(const HiResFrame &f, std::vector<uint8_t> &rgb) {
  const uint32_t n = f.n, w = f.w * n, h = f.h * n;
  rgb.resize(static_cast<size_t>(w) * h * 3);
  auto x5 = [](uint32_t c) { return static_cast<uint8_t>((c << 3) | (c >> 2)); };
  if (f.direct && f.gpu) { // only the presenter has it: black here
    std::fill(rgb.begin(), rgb.end(), uint8_t{0});
    return;
  }
  if (f.direct) { // widescreen: the samples are the picture
    uint8_t *out = rgb.data();
    for (size_t i = 0, e = static_cast<size_t>(w) * h; i < e; ++i, out += 3) {
      const uint16_t p = f.pix[i];
      out[0] = x5(p & 0x1F);
      out[1] = x5((p >> 5) & 0x1F);
      out[2] = x5((p >> 10) & 0x1F);
    }
    return;
  }
  // (A GPU-replay frame has no samples here: the presenter composes it. Off
  // its path, e.g. a presenter without replay, it shows the 1x words.)
  for (uint32_t sy = 0; sy < h; ++sy) {
    const size_t line = static_cast<size_t>(sy / n) * f.w;
    const uint16_t *pix = f.pix.data() + static_cast<size_t>(sy) * w;
    uint8_t *out = rgb.data() + static_cast<size_t>(sy) * w * 3;
    for (uint32_t x = 0; x < f.w; ++x) {
      const uint16_t word = f.word[line + x];
      const bool valid = !f.gpu && f.tag[line + x] == word;
      for (uint32_t k = 0; k < n; ++k, out += 3) {
        const uint16_t p = valid ? pix[x * n + k] : word;
        out[0] = x5(p & 0x1F);
        out[1] = x5((p >> 5) & 0x1F);
        out[2] = x5((p >> 10) & 0x1F);
      }
    }
  }
}

void GPU::composeHiRes(const DisplayState &ds, std::vector<uint8_t> &rgb, uint32_t &w,
                       uint32_t &h) const {
  HiResFrame f;
  buildHiResFrame(ds, f, false); // (with GPU replay: the 1x words)
  composeHiResFrame(f, rgb);
  w = f.w * f.n;
  h = f.h * f.n;
}

bool GPU::composeHiResDisplay(std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h) const {
  const DisplayState ds = liveDisplayState();
  if (!hiResActive() || ds.blanked || (ds.modeSet && (ds.stat & (1u << 21))))
    return false;
  composeHiRes(ds, rgb, w, h);
  return true;
}

bool GPU::copyHiResSnapshot(std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h) const {
  std::shared_ptr<const HiResFrame> f;
  {
    std::lock_guard<std::mutex> lock(displayMutex_);
    f = displayHi_;
  }
  if (!f)
    return false;
  if (f->gpu) { // GPU replay: the presenter's last composed picture
    std::lock_guard<std::mutex> l(grShotMu_);
    if (grShot_.empty())
      return false;
    rgb = grShot_;
    w = grShotW_;
    h = grShotH_;
    return true;
  }
  composeHiResFrame(*f, rgb);
  w = f->w * f->n;
  h = f->h * f->n;
  return true;
}

void GPU::applyTrueColor(bool on) {
  trueColor_ = on;
  // True-colour drawing skips the shadow buffer, so its blocks are stale.
  resetHiResTags();
  if (!on) {
    // The colours drawn so far are dropped on the next switch on.
    trueColorShown_.store(false, std::memory_order_release);
    return;
  }
  hiRgb_.resize(vram_.size()); // once: never reallocated afterwards
  hiTag_.resize(vram_.size());
  // A tag that can't match: every pixel shows its VRAM word until drawn.
  for (size_t i = 0; i < vram_.size(); ++i)
    hiTag_[i] = static_cast<uint16_t>(~vram_[i].raw);
  trueColorShown_.store(true, std::memory_order_release);
}

void GPU::plotTrue(uint32_t idx, int x, int y, int r, int g, int b, bool dither, bool blend,
                   uint16_t stp) {
  if (maskCheck_ && (vram_[idx].raw & 0x8000))
    return;
  if (dither && ditherEnable_ && ditherActive()) {
    const int o = kDither[y & 3][x & 3];
    r += o;
    g += o;
    b += o;
  }
  r = std::clamp(r, 0, 255);
  g = std::clamp(g, 0, 255);
  b = std::clamp(b, 0, 255);
  if (blend) {
    const uint32_t bg = hiColor(idx);
    r = blendChannel(blendMode_, r, static_cast<int>(bg & 0xFF));
    g = blendChannel(blendMode_, g, static_cast<int>((bg >> 8) & 0xFF));
    b = blendChannel(blendMode_, b, static_cast<int>((bg >> 16) & 0xFF));
  }
  const uint16_t word =
      static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | stp | maskSet_);
  vram_[idx].raw = word;
  hiRgb_[idx] = static_cast<uint32_t>(r | (g << 8) | (b << 16));
  hiTag_[idx] = word;
}

bool GPU::composeTrueColorDisplay(std::vector<uint8_t> &rgb) const {
  const DisplayState ds = liveDisplayState();
  if (!trueColor_ || ds.blanked || (ds.modeSet && (ds.stat & (1u << 21))))
    return false;
  composeTrueColor(ds, rgb);
  return true;
}

void GPU::composeTrueColor(const DisplayState &ds, std::vector<uint8_t> &rgb) const {
  uint32_t w = 0, h = 0;
  displaySize(ds, w, h);
  rgb.resize(static_cast<size_t>(w) * h * 3);
  const auto &lut = trueColorLut();
  for (uint32_t y = 0; y < h; ++y) {
    const uint32_t line = ((ds.y0 + y) % VRAM_HEIGHT) * VRAM_WIDTH;
    uint8_t *out = rgb.data() + static_cast<size_t>(y) * w * 3;
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t c = hiColor(line + (ds.x0 + x) % VRAM_WIDTH);
      out[x * 3 + 0] = lut[c & 0xFF];
      out[x * 3 + 1] = lut[(c >> 8) & 0xFF];
      out[x * 3 + 2] = lut[(c >> 16) & 0xFF];
    }
  }
}

void GPU::loadVram(const uint8_t *data) {
  if (recording())
    record('L', data, VRAM_WIDTH * VRAM_HEIGHT * sizeof(Color16));
  // Reinterpret the raw bytes as 16-bit pixels (little-endian matches PS1)
  std::memcpy(vram_.data(), data, VRAM_WIDTH * VRAM_HEIGHT * sizeof(Color16));
  texSrc_.reset(); // what was uploaded where is unknown now
  if (trueColor_)
    applyTrueColor(true); // no drawn colour survives a whole-VRAM load
  resetHiResTags();
}

template <class Ar> void GPU::stateIo(Ar &a) {
  a.block(vram_.data(), vram_.size() * sizeof(Color16));
  a.io(gpuStat_);
  a.io(gpuRead_);
  a.io(commandQueue_);
  a.io(expectedCommandWords_);
  a.io(isCommandExecuting_);
  a.io(polyline_);
  a.io(explicitDisplayOff_);
  a.io(polyIndex_);
  a.io(polyPrevV_);
  a.io(polyPrevC_);
  a.io(polyCurC_);
  a.io(drawOffsetX_);
  a.io(drawOffsetY_);
  a.io(drawAreaX1_);
  a.io(drawAreaY1_);
  a.io(drawAreaX2_);
  a.io(drawAreaY2_);
  a.io(ditherEnable_);
  a.io(blendMode_);
  a.io(currentTexpage_);
  a.io(displayModeSet_);
  a.io(displayAreaSet_);
  a.io(displayVRAMXStart_);
  a.io(displayVRAMYStart_);
  a.io(displayX1_);
  a.io(displayX2_);
  a.io(displayY1_);
  a.io(displayY2_);
  a.io(texWindowMaskX_);
  a.io(texWindowMaskY_);
  a.io(texWindowOffsetX_);
  a.io(texWindowOffsetY_);
  a.io(vramTransfer_);
  a.io(maskCheck_);
  a.io(maskSet_);
}

void GPU::saveState(state::Writer &w) const {
  w.begin("GPU ");
  const_cast<GPU *>(this)->stateIo(w);
  // Optional tail (older states end before it): which VRAM rectangles are
  // which textures, so texture packs cover the same after a load.
  std::vector<texrep::Tracker::Source> src = texSrc_.sources();
  w.io(src);
  w.end();
}

void GPU::loadState(state::Reader &r) {
  applyInternalRes(); // a pending switch, before this state's snapshot
  r.begin("GPU ");
  if (!r.ok())
    return;
  stateIo(r);
  texUpload_.clear(); // an upload in progress then hashes VRAM
  std::vector<texrep::Tracker::Source> src;
  const bool hasSources = r.ok() && r.sectionLeft() > 0;
  if (hasSources)
    r.io(src);
  r.end();
  if (!r.ok())
    return;
  // Derived, display-only state: drop it so the display falls back to the 1x
  // VRAM until the game draws again.
  polyLog_.clear();
  // A state from before the tail has no list: textures are then known again
  // as the game uploads them.
  texSrc_.reset();
  if (hasSources) {
    texSrc_.restore(std::move(src));
    if (texrep::controller().active())
      for (const auto &s : texSrc_.sources())
        texrep::controller().prefetch(s.hash, s.w, s.h);
  }
  gp0Addr_ = cmdAddr_ = 0;
  hrRetag_ = false;
  primClass_ = 1;
  notDrawn();
  roomZDrop();
  for (WideSlot &ws : wide_) {
    ws.key.store(0, std::memory_order_relaxed);
    ws.n3d.store(0, std::memory_order_relaxed);
    ws.ncopy.store(0, std::memory_order_relaxed);
    ws.p43.store(false, std::memory_order_relaxed);
    ws.used = 0;
    ws.shown = false;
    ws.cleared = false;
  }
  std::fill(packetTags_.begin(), packetTags_.end(), PacketTag{});
  curSlot_ = -2;
  wholeSlot_ = -1;
  winX1_ = winY1_ = 1;
  winX2_ = winY2_ = 0;
  if (tagOverlay_)
    std::fill(cls_.begin(), cls_.end(), uint8_t{0});
  if (trueColor_)
    applyTrueColor(true);
  resetHiResTags();
  {
    std::lock_guard<std::mutex> lock(displayMutex_);
    displayHi_.reset();
    displayRgb_.clear();
  }
  snapshotDisplayBuffer();
}

void GPU::writeVramWords(int x, int y, int w, int h, const uint16_t *words) {
  if (recording() && w > 0 && h > 0) {
    const int32_t rect[4] = {x, y, w, h};
    record('W', rect, sizeof(rect), words, static_cast<size_t>(w) * h * 2);
  }
  for (int j = 0; j < h; ++j) {
    if (y + j < 0 || y + j >= static_cast<int>(VRAM_HEIGHT))
      continue;
    for (int i = 0; i < w; ++i)
      if (x + i >= 0 && x + i < static_cast<int>(VRAM_WIDTH)) {
        const uint32_t idx = (y + j) * VRAM_WIDTH + x + i;
        vram_[idx].raw = words[j * w + i];
        forgetTrueColor(idx);
        forgetHiRes(idx);
      }
  }
  texSource(x, y, w, h, words, static_cast<size_t>(w));
  shadowFlush();
}

void GPU::snapshotDisplayBuffer() {
  // The VBlank thread's and loadState's (game thread) snapshots share the
  // spare frame, so they take turns; the counter still covers the buffers.
  std::lock_guard<std::mutex> one(snapMutex_);
  hrSnapBusy_.fetch_add(1, std::memory_order_seq_cst);
  const bool hiAllowed = !hrSwitching_.load(std::memory_order_seq_cst);
  // While the game thread swaps the shadow buffers, this frame shows 1x; in
  // widescreen the last good frame stays (1x would be the squeezed picture).
  // (A snapshot that is refused the buffers lets go at once, so the
  // switching thread's wait drains even when snapshots keep arriving.)
  if (!hiAllowed)
    hrSnapBusy_.fetch_sub(1, std::memory_order_seq_cst);
  grSnapSealed_ = false;
  // (So does a wide buffer whose picture went when the high-res pass moved
  // between the CPU and the GPU, until the game draws it again.)
  sinceFlip_.fetch_add(1, std::memory_order_relaxed);
  auto overflowed = [&] {
    std::lock_guard<std::mutex> l(grQ_->mu);
    return grQ_->overflowed();
  };
  bool held = false;
  if (hiAllowed && wsW_ > 320) {
    std::shared_ptr<const HiResFrame> last;
    {
      std::lock_guard<std::mutex> lock(displayMutex_);
      last = displayHi_;
    }
    // (Nor may a frame be shown whose recording the presenter dropped.)
    if (const int s = last ? wideShown(liveDisplayState()) : -1; s >= 0)
      held = wideHeld(s) ||
             (grOnPub_.load(std::memory_order_acquire) && overflowed());
  }
  if ((hiAllowed || wsW_ <= 320) && !held)
    snapshotDisplayBufferImpl(hiAllowed);
  // GPU replay: every snapshot seals what was recorded, also when it shows
  // no replayed frame (widescreen, 1x modes, FMV), so the open packet never
  // grows without bound and the presenter keeps draining it.
  if (!grSnapSealed_ && grOnPub_.load(std::memory_order_acquire))
    grQ_->seal();
  if (hiAllowed)
    hrSnapBusy_.fetch_sub(1, std::memory_order_seq_cst);
}

void GPU::snapshotDisplayBufferImpl(bool hiAllowed) {
  // Internal resolution: the display area's shadow samples, copied before
  // taking the lock into a frame no consumer holds (the composition to RGB
  // runs later, on the presenter's thread). The game thread may be drawing
  // meanwhile, so the frame can be half drawn, as the VRAM copy can; the
  // scale changes only inside a snapshot-free window (applyInternalRes). Not for true colour (it wins), a 24-bit,
  // blanked, switched-off, interlaced or too-wide display: those show 1x.
  // Widescreen: a buffer that got 3D since it was last shown is the wide
  // picture instead (wideShown); the overlay (setTagOverlay) shows 1x.
  // kind: -1 none, -2 the N x picture, else the wide slot.
  auto kindOf = [&](const DisplayState &ds) {
    if (!hiAllowed)
      return -1;
    if (const int s = wideShown(ds); s >= 0)
      return s;
    return hiResDisplayable(ds) && !tagOverlay_ && !explicitDisplayOff_ &&
                   !trueColorShown_.load(std::memory_order_acquire)
               ? -2
               : -1;
  };
  auto build = [&](const DisplayState &ds, int kind, HiResFrame &f) {
    if (kind >= 0)
      buildWideFrame(ds, kind, f);
    else
      buildHiResFrame(ds, f);
  };
  std::shared_ptr<HiResFrame> hi;
  const DisplayState builtFor = liveDisplayState();
  const int builtKind = kindOf(builtFor);
  {
    const DisplayState &ds = builtFor;
    if (builtKind != -1) {
      if (hrSpare_ && hrSpare_.use_count() == 1) {
        // Pairs with the last consumer's release of its reference, so its
        // reads of the frame happen before these writes.
        std::atomic_thread_fence(std::memory_order_acquire);
        hi = std::move(hrSpare_);
      } else {
        hi = std::make_shared<HiResFrame>();
      }
      build(ds, builtKind, *hi);
    }
  }
  // Released after the lock (declared before it): no frame is freed under it.
  std::shared_ptr<const HiResFrame> old;
  std::shared_ptr<HiResFrame> unused;
  std::lock_guard<std::mutex> lock(displayMutex_);
  // Copy the full VRAM to the display buffer.
  // The renderer will select the display region from this buffer.
  // While the game has turned the display off (GP1(03h)), the screen is
  // black: Vagrant Story blanks it around movies, and showing VRAM then put
  // leftover title textures at the bottom of the screen.
  if (explicitDisplayOff_)
    std::fill(displayVram_.begin(), displayVram_.end(), Color16{0});
  else
    std::copy(vram_.begin(), vram_.end(), displayVram_.begin());
  displaySnap_ = liveDisplayState();
  if (tagOverlay_ && !explicitDisplayOff_)
    tintOverlay(displaySnap_);
  // True colour: the display area with the 8-bit colours. Not for a 24-bit
  // display (MDEC movies: VRAM holds bytes, not pixels) or a blanked one.
  const bool rgb24 = displaySnap_.modeSet && (displaySnap_.stat & (1u << 21));
  // (This runs on the VBlank thread: trueColorShown_, not trueColor_.)
  if (trueColorShown_.load(std::memory_order_acquire) && !explicitDisplayOff_ && !rgb24)
    composeTrueColor(displaySnap_, displayRgb_);
  else
    displayRgb_.clear();
  // The frame must match this snapshot's display state. If the game flipped
  // (or changed mode) while it was copied, it is copied again here, under
  // the lock: rare, and better than a 1x frame popping in.
  const DisplayState &a = displaySnap_, &b = builtFor;
  const int kind = kindOf(a);
  const bool want = kind != -1;
  // (GPUSTAT's display-mode bits only: the others move with drawing.)
  const bool moved = ((a.stat ^ b.stat) & 0x00FF0000u) != 0 || a.x0 != b.x0 || a.y0 != b.y0 ||
                     a.x1 != b.x1 || a.x2 != b.x2 || a.y1 != b.y1 || a.y2 != b.y2 ||
                     a.modeSet != b.modeSet || a.blanked != b.blanked || kind != builtKind;
  if (!want) {
    unused = std::move(hi);
  } else if (!hi || moved) {
    if (!hi)
      hi = std::make_shared<HiResFrame>();
    build(a, kind, *hi);
  }
  old = std::move(displayHi_);
  displayHi_ = hi;
  // The previous frame becomes the spare (reused once no consumer holds it).
  if (old)
    hrSpare_ = std::const_pointer_cast<HiResFrame>(std::move(old));
  else if (unused && !hrSpare_)
    hrSpare_ = std::move(unused);
}

DisplayState GPU::liveDisplayState() const {
  DisplayState d;
  d.stat = gpuStat_; // (the display-mode bits; not readGPUSTAT's drawing ones)
  getDisplayArea(d.x0, d.y0);
  getDisplayRange(d.x1, d.x2, d.y1, d.y2);
  d.modeSet = isDisplayModeSet();
  d.blanked = isDisplayBlanked();
  return d;
}

uint32_t GPU::readGPUSTAT() const {
  uint32_t s = gpuStat_ & ~(0x3FFu | 1u << 25 | 1u << 27);
  s |= currentTexpage_ | (ditherEnable_ ? 1u << 9 : 0u); // GP0(E1h)
  // Every command is done at once, so bits 26 and 28 (ready) are always set.
  if (vramTransfer_.isReadingFromVRAM)
    s |= 1u << 27;
  // The DMA request, by GP1(04h) direction: off, FIFO not full, bit 28, bit 27.
  switch ((s >> 29) & 3) {
  case 1:
    s |= 1u << 25;
    break;
  case 2:
    s |= (s >> 28 & 1) << 25;
    break;
  case 3:
    s |= (s >> 27 & 1) << 25;
    break;
  }
  return s;
}

void GPU::setTexpage(uint32_t tpage) {
  currentTexpage_ = tpage & 0x1FF;
  blendMode_ = (tpage >> 5) & 3;
  const bool off = texDisableAllowed_ && (tpage & (1u << 11));
  if (off != ((gpuStat_ >> 15 & 1) != 0))
    gpuStat_ ^= 1u << 15;
}

void GPU::onVBlank() {
  constexpr uint32_t kInterlace = 1u << 22, kOdd = 1u << 31, kField = 1u << 13;
  if (recording())
    record('V', nullptr, 0); // a frame marker for the replay's checkpoints
  ++vblanks_;
  ps1::prof::onVBlank(vblanks_, hrNanos_.load(std::memory_order_relaxed), hrScale_);
  if (tagging_)
    gtetag::tick();
  // The wide pass's line segments (the battle sphere is lines): how many
  // were placed as 3D (unsqueezed) and how many as 2D, per 300 VBlanks.
  if (wideActive() && vblanks_ % 300 == 0 && (wideLines3D_ || wideLines2D_)) {
    fmt::print(stderr, "[widescreen] lines vblank {}: {} 3D, {} 2D, {} battle-sphere spans unsqueezed\n", vblanks_,
               wideLines3D_, wideLines2D_, sphereSpans_);
    wideLines3D_ = wideLines2D_ = sphereSpans_ = 0;
  }
  if (wideActive() && vblanks_ % 60 == 0) {
    fmt::print(stderr, "[wide] edge-wrap n={}\n", edgeWrapped_);
    edgeWrapped_ = 0;
  }
  if (grOn_ && vblanks_ % 600 == 0) {
    fmt::print(stderr,
               "[hr-gpu] vblank {}: {} polygons, {} block fills, {} texture uploads, {} segment "
               "cuts, {} polygons with the mask check (not emulated) in 600 VBlanks\n",
               vblanks_, grTris_, grMats_, grUploads_, grSegs_, grMaskCheck_);
    grTris_ = grMats_ = grUploads_ = grSegs_ = grMaskCheck_ = 0;
  }
  modelrep::gtecap::tick();
  modelDrawn_.clear();
  if (vblanks_ % 600 == 0 && modelrep::gtecap::g_on)
    fmt::print(stderr,
               "[modelrep] vblank {}: {} model instances drawn, {} original polygons left out, "
               "{} polygons without a transform\n",
               vblanks_, modelInst_, modelPolys_, modelMiss_);
  if (vblanks_ % 600 == 0 && texrep::controller().active())
    fmt::print(stderr,
               "[texrep] vblank {}: {} sources; textured primitives {} looked up, {} in a "
               "source, {} in the pack, {} ready, {} drawn replaced; {} dumped this run\n",
               vblanks_, texSrc_.size(), texLookups_, texFound_, texCovered_, texHit_, texDrawn_,
               texrep::controller().dumpedThisRun());
  // PS1_FRAME_TIMES=1: per VBlank, the game thread's wall time since the
  // last one and the part of it spent on texture-pack work (indexing,
  // decoding in sync mode, taking finished decodes): a hitch shows here.
  static const bool frameTimes = [] {
    const char *e = std::getenv("PS1_FRAME_TIMES");
    return e && *e && std::strcmp(e, "0") != 0;
  }();
  if (frameTimes) {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(now - last).count();
    last = now;
    fmt::print(stderr, "[frametime] v={} ms={:.2f} pack={:.2f}\n", vblanks_, ms,
               static_cast<double>(texrep::controller().takePackNs()) / 1e6);
  }
  if (gpuStat_ & kInterlace) {
    gpuStat_ ^= kOdd;
    gpuStat_ = (gpuStat_ & ~kField) | ((gpuStat_ & kOdd) ? kField : 0);
  } else {
    // Progressive: bit 13 reads 1 (psx-spx); bit 31 toggles per scanline on
    // hardware, which isn't modelled.
    gpuStat_ |= kField;
  }
}

uint32_t GPU::readGPUREAD() {
  if (recording())
    record('R', nullptr, 0);
  if (vramTransfer_.isReadingFromVRAM) {
    auto takePixel = [&]() -> uint16_t {
      uint32_t x = vramTransfer_.currX;
      uint32_t y = vramTransfer_.currY;
      uint16_t p = vram_[(y % VRAM_HEIGHT) * VRAM_WIDTH + x % VRAM_WIDTH].raw;

      vramTransfer_.currX++;
      if (vramTransfer_.currX >= vramTransfer_.srcX + vramTransfer_.width) {
        vramTransfer_.currX = vramTransfer_.srcX;
        vramTransfer_.currY++;
      }
      return p;
    };

    uint16_t p1 = takePixel();
    uint16_t p2 = takePixel();

    vramTransfer_.transferWordsRemaining--;
    if (vramTransfer_.transferWordsRemaining == 0) {
      vramTransfer_.isReadingFromVRAM = false;
    }

    return p1 | (p2 << 16);
  }
  return gpuRead_;
}

void GPU::writeGP0(uint32_t val) {
  if (recording())
    record('P', &val, 4);
  syncTrueColor();
  // `PS1_GP0_TRACE=<hex opcode>` prints a host backtrace on the first few
  // GP0 commands with that opcode.  Crash writes GP0 directly rather than
  // through DMA, so the backtrace names the recompiled guest function that
  // emitted the primitive -- which is how you find the renderer for content
  // that is missing from the screen without guessing at function roles.
  {
    static const int traceOp = []() {
      const char *e = std::getenv("PS1_GP0_TRACE");
      return (e && *e) ? (int)std::strtol(e, nullptr, 16) : -1;
    }();
    if (traceOp >= 0 && !vramTransfer_.isWritingToVRAM &&
        !isCommandExecuting_ && (int)(val >> 24) == traceOp) {
      static int traced = 0;
      if (traced < 4) {
        ++traced;
        fmt::print(stderr, "[GP0-TRACE] #{} op=0x{:02X} val=0x{:08X}\n", traced,
                   val >> 24, val);
        void *fr[24];
        int d = backtrace(fr, 24);
        char **sy = backtrace_symbols(fr, d);
        for (int i = 1; i < d && i < 12; ++i)
          fmt::print(stderr, "[GP0-TRACE]   #{} {}\n", i, sy ? sy[i] : "?");
        free(sy);
      }
    }
  }
  {
    static int gp0Count = 0;
    static std::unordered_map<uint8_t, int> opcodeHist;
    gp0Count++;
    gp0Words_.fetch_add(1, std::memory_order_relaxed);
    if (!vramTransfer_.isWritingToVRAM && !isCommandExecuting_) {
      uint8_t op = val >> 24;
      opcodeHist[op]++;
      gp0Hist_[op].fetch_add(1, std::memory_order_relaxed);
    }
    if (gp0Count == 500 || gp0Count == 2000 || gp0Count == 5000) {
      fmt::print(stderr, "[GPU] GP0 command histogram after {} calls:\n", gp0Count);
      for (auto& [op, cnt] : opcodeHist) {
        fmt::print(stderr, "  opcode 0x{:02X}: {} times\n", op, cnt);
      }
    }
  }
  if (vramTransfer_.isWritingToVRAM) {
    uint16_t p1 = val & 0xFFFF;
    uint16_t p2 = (val >> 16) & 0xFFFF;

    auto putPixel = [&](uint16_t p) {
      uint32_t x = vramTransfer_.currX % VRAM_WIDTH;
      uint32_t y = vramTransfer_.currY % VRAM_HEIGHT;
      const uint32_t idx = y * VRAM_WIDTH + x;
      const bool masked = maskCheck_ && (vram_[idx].raw & 0x8000);
      plot(idx, Color16{p}); // CPU-to-VRAM obeys the mask bits
      if (!masked)
        forgetTrueColor(idx);
      if (texUpload_.size() < texUpload_.capacity())
        texUpload_.push_back(p);
      vramTransfer_.currX++;
      if (vramTransfer_.currX >= vramTransfer_.destX + vramTransfer_.width) {
        vramTransfer_.currX = vramTransfer_.destX;
        vramTransfer_.currY++;
      }
    };

    putPixel(p1);
    putPixel(p2);

    vramTransfer_.transferWordsRemaining--;
    if (vramTransfer_.transferWordsRemaining == 0) {
      vramTransfer_.isWritingToVRAM = false;
      shadowFlush();
      const size_t n = static_cast<size_t>(vramTransfer_.width) * vramTransfer_.height;
      texSource(static_cast<int>(vramTransfer_.destX), static_cast<int>(vramTransfer_.destY),
                static_cast<int>(vramTransfer_.width), static_cast<int>(vramTransfer_.height),
                texUpload_.size() >= n && !maskCheck_ ? texUpload_.data() : nullptr, vramTransfer_.width);
      if (wideActive())
        wideBlit(static_cast<int>(vramTransfer_.destX), static_cast<int>(vramTransfer_.destY),
                 static_cast<int>(vramTransfer_.width), static_cast<int>(vramTransfer_.height));
    }
    return;
  }

  // Push word to command queue
  if (commandQueue_.empty())
    cmdAddr_ = gp0Addr_;
  commandQueue_.push_back(val);

  if (isCommandExecuting_ && polyline_) {
    // A poly-line ends at a word matching 0x5000_5000 in the place of the next
    // vertex (flat) or the next colour (shaded; the hardware accepts it in
    // either slot), never before its first segment (psx-spx, "GPU Render Line
    // Commands"). Parsing it as one fixed-size segment fed the terminator and
    // the remaining vertices to the command decoder: VS's speech balloons are
    // outlined with poly-lines, and the balloon's fill triangles after them
    // were swallowed or drawn as garbage. Segments are drawn as each vertex
    // arrives, so a poly-line of any length keeps only its last vertex.
    commandQueue_.pop_back(); // only the header stays queued
    const uint32_t idx = polyIndex_++;
    const bool shaded = ((commandQueue_.front() >> 24) & 0x10) != 0;
    const bool blend = ((commandQueue_.front() >> 24) & 0x02) != 0;
    if (packetDump_)
      polyLog_ += fmt::format(" {:08X}", val);
    const bool end = (shaded ? idx >= 4 : idx >= 3) &&
                     (val & 0xF000F000u) == 0x50005000u;
    if (end) {
      if (packetDump_) {
        packetLog_ += polyLog_;
        packetLog_ += '\n';
        ++packetLines_;
      }
      commandQueue_.clear();
      isCommandExecuting_ = false;
      polyline_ = false;
      return;
    }
    // Flat: colour, v0, v1, v2...  Shaded: c0, v0, c1, v1, c2, v2...
    const bool isVertex = shaded ? (idx & 1) != 0 : idx >= 1;
    if (!isVertex) {
      polyCurC_ = val & 0xFFFFFF; // shaded: the next vertex's colour
    } else if (idx == 1) {
      polyPrevV_ = val;
    } else {
      const uint32_t c = shaded ? polyCurC_ : polyPrevC_;
      if (tagging_) {
        const uint32_t words[2] = {polyPrevV_, val};
        classify(words, 2, true);
      }
      drawLineSegment((int16_t)(polyPrevV_ & 0xFFFF), (int16_t)(polyPrevV_ >> 16),
                      polyPrevC_, (int16_t)(val & 0xFFFF), (int16_t)(val >> 16), c,
                      shaded, blend);
      polyPrevV_ = val;
      polyPrevC_ = c;
    }
    return;
  }

  if (!isCommandExecuting_) {
    // Start decoding a new command
    uint32_t opcode = val >> 24;
    switch (opcode) {
    case 0x00:
      expectedCommandWords_ = 1;
      break; // NOP
    case 0x01:
      expectedCommandWords_ = 1;
      break; // Clear Cache
    case 0x02:
      expectedCommandWords_ = 3;
      break; // Fill Rectangle in VRAM
    case 0x20:
    case 0x21:
    case 0x22:
    case 0x23:
      expectedCommandWords_ = 4;
      break; // Monochrome 3-point polygon
    case 0x24:
    case 0x25:
    case 0x26:
    case 0x27:
      expectedCommandWords_ = 7;
      break; // Textured 3-point polygon
    case 0x28:
    case 0x29:
    case 0x2A:
    case 0x2B:
      expectedCommandWords_ = 5;
      break; // Monochrome 4-point polygon
    case 0x2C:
    case 0x2D:
    case 0x2E:
    case 0x2F:
      expectedCommandWords_ = 9;
      break; // Textured 4-point polygon
    case 0x30:
    case 0x31:
    case 0x32:
    case 0x33:
      expectedCommandWords_ = 6;
      break; // Gouraud 3-point polygon
    case 0x34:
    case 0x35:
    case 0x36:
    case 0x37:
      expectedCommandWords_ = 9;
      break; // Gouraud Textured 3-point polygon
    case 0x38:
    case 0x39:
    case 0x3A:
    case 0x3B:
      expectedCommandWords_ = 8;
      break; // Gouraud 4-point polygon
    case 0x3C:
    case 0x3D:
    case 0x3E:
    case 0x3F:
      expectedCommandWords_ = 12;
      ++censusGt4Start_;
      break; // Gouraud Textured 4-point polygon
    case 0x40:
    case 0x41:
    case 0x42:
    case 0x43:
    case 0x44:
    case 0x45:
    case 0x46:
    case 0x47:
      expectedCommandWords_ = 3;
      break; // Monochrome Line
    case 0x48:
    case 0x49:
    case 0x4A:
    case 0x4B:
    case 0x4C:
    case 0x4D:
    case 0x4E:
    case 0x4F:
      expectedCommandWords_ = 3; // first segment; more until the terminator
      polyline_ = true;
      break;
    case 0x50:
    case 0x51:
    case 0x52:
    case 0x53:
    case 0x54:
    case 0x55:
    case 0x56:
    case 0x57:
      expectedCommandWords_ = 4;
      break; // Gouraud Line
    case 0x58:
    case 0x59:
    case 0x5A:
    case 0x5B:
    case 0x5C:
    case 0x5D:
    case 0x5E:
    case 0x5F:
      expectedCommandWords_ = 4; // first segment; more until the terminator
      polyline_ = true;
      break;
    case 0x60:
    case 0x61:
    case 0x62:
    case 0x63:
      expectedCommandWords_ = 3;
      break; // Variable Rect
    case 0x64:
    case 0x65:
    case 0x66:
    case 0x67:
      expectedCommandWords_ = 4;
      break; // Variable Tex Rect
    case 0x68:
    case 0x69:
    case 0x6A:
    case 0x6B:
      expectedCommandWords_ = 2;
      break; // 1x1 Rect
    case 0x6C:
    case 0x6D:
    case 0x6E:
    case 0x6F:
      expectedCommandWords_ = 3;
      break; // 1x1 Tex Rect
    case 0x70:
    case 0x71:
    case 0x72:
    case 0x73:
      expectedCommandWords_ = 2;
      break; // 8x8 Rect
    case 0x74:
    case 0x75:
    case 0x76:
    case 0x77:
      expectedCommandWords_ = 3;
      break; // 8x8 Tex Rect
    case 0x78:
    case 0x79:
    case 0x7A:
    case 0x7B:
      expectedCommandWords_ = 2;
      break; // 16x16 Rect
    case 0x7C:
    case 0x7D:
    case 0x7E:
    case 0x7F:
      expectedCommandWords_ = 3;
      break; // 16x16 Tex Rect
    case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85:
    case 0x86: case 0x87: case 0x88: case 0x89: case 0x8A: case 0x8B:
    case 0x8C: case 0x8D: case 0x8E: case 0x8F: case 0x90: case 0x91:
    case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
    case 0x98: case 0x99: case 0x9A: case 0x9B: case 0x9C: case 0x9D:
    case 0x9E: case 0x9F:
      expectedCommandWords_ = 4;
      break; // Copy Rectangle (VRAM to VRAM)
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5:
    case 0xA6: case 0xA7: case 0xA8: case 0xA9: case 0xAA: case 0xAB:
    case 0xAC: case 0xAD: case 0xAE: case 0xAF: case 0xB0: case 0xB1:
    case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD:
    case 0xBE: case 0xBF:
      expectedCommandWords_ = 3;
      break; // Copy Rectangle (CPU to VRAM)
    case 0xC0: case 0xC1: case 0xC2: case 0xC3: case 0xC4: case 0xC5:
    case 0xC6: case 0xC7: case 0xC8: case 0xC9: case 0xCA: case 0xCB:
    case 0xCC: case 0xCD: case 0xCE: case 0xCF: case 0xD0: case 0xD1:
    case 0xD2: case 0xD3: case 0xD4: case 0xD5: case 0xD6: case 0xD7:
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD:
    case 0xDE: case 0xDF:
      expectedCommandWords_ = 3;
      break; // Copy Rectangle (VRAM to CPU)
    case 0xE1:
      expectedCommandWords_ = 1;
      break; // Draw Mode setting
    case 0xE2:
      expectedCommandWords_ = 1;
      break; // Texture Window setting
    case 0xE3:
      expectedCommandWords_ = 1;
      break; // Set Drawing Area top left
    case 0xE4:
      expectedCommandWords_ = 1;
      break; // Set Drawing Area bottom right
    case 0xE5:
      expectedCommandWords_ = 1;
      break; // Set Drawing Offset
    case 0xE6:
      expectedCommandWords_ = 1;
      break; // Mask Bit setting
    default:
      // Unknown or unimplemented command
      fmt::print("[GPU] WARNING: Unknown GP0 opcode 0x{:02X}\n", opcode);
      expectedCommandWords_ = 1;
      break;
    }
    isCommandExecuting_ = true;
    if (polyline_) {
      // Collected word by word above until its terminator.
      polyIndex_ = 1;
      polyPrevC_ = val & 0xFFFFFF;
      if (packetDump_)
        polyLog_ = fmt::format("{:08X}", val);
      return;
    }
  }

  if (commandQueue_.size() >= expectedCommandWords_) {
    {
      ps1::prof::Scope prof_(ps1::prof::Gpu);
      executeGP0Command();
      shadowFlush(); // so a snapshot from another thread sees this command's 1x writes
    }
    commandQueue_.clear();
    isCommandExecuting_ = false;
  }
}

void GPU::writeGP1(uint32_t val) {
  if (recording())
    record('Q', &val, 4);
  uint32_t opcode = (val >> 24) & 0x3F; // 40h-FFh mirror 00h-3Fh
  if (opcode >= 0x10 && opcode <= 0x1F)
    opcode = 0x10; // and 11h-1Fh mirror 10h
  switch (opcode) {
  case 0x00: // Reset GPU
    // Full hardware reset, but preserve display enable and area so we always
    // get a picture. On real hardware the BIOS re-sends GP1(0x03/0x05/...) after
    // reset; our HLE BIOS skips that, so the screen would go black otherwise.
    {
      uint32_t savedStat    = gpuStat_;
      uint32_t savedX       = displayVRAMXStart_;
      uint32_t savedY       = displayVRAMYStart_;
      uint32_t savedX1      = displayX1_;
      uint32_t savedX2      = displayX2_;
      uint32_t savedY1      = displayY1_;
      uint32_t savedY2      = displayY2_;
      bool     savedModeSet = displayModeSet_;
      bool     savedAreaSet = displayAreaSet_;
      const bool savedTexDisable = texDisableAllowed_;
      reset();
      texDisableAllowed_ = savedTexDisable; // a reset leaves GP1(09h) alone (psx-spx)
      // Restore display pipeline state so the renderer keeps showing frames.
      gpuStat_           = (gpuStat_ & ~(1u << 23)) | (savedStat & (1u << 23));
      displayVRAMXStart_ = savedX;
      displayVRAMYStart_ = savedY;
      displayX1_         = savedX1;
      displayX2_         = savedX2;
      displayY1_         = savedY1;
      displayY2_         = savedY2;
      displayModeSet_    = savedModeSet;
      displayAreaSet_    = savedAreaSet;
    }
    break;
  case 0x01: // Reset Command Buffer
    commandQueue_.clear();
    isCommandExecuting_ = false;
    polyline_ = false;
    if (vramTransfer_.isWritingToVRAM) // an upload cut short still wrote
      for (int wy : {0, -static_cast<int>(VRAM_HEIGHT)})
        for (int wx : {0, -static_cast<int>(VRAM_WIDTH)})
          texSrc_.invalidate(static_cast<int>(vramTransfer_.destX) + wx,
                             static_cast<int>(vramTransfer_.destY) + wy,
                             static_cast<int>(vramTransfer_.width),
                             static_cast<int>(vramTransfer_.height));
    vramTransfer_.isWritingToVRAM = false;
    vramTransfer_.isReadingFromVRAM = false;
    break;
  case 0x03: // Display Enable
    // Bit 0: 0=On, 1=Off. Updates GPUSTAT bit 23.
    gpuStat_ = (gpuStat_ & ~(1 << 23)) | ((val & 1) << 23);
    explicitDisplayOff_ = (val & 1) != 0;
    break;
  case 0x04: // DMA Direction
    // Update GPUSTAT bits 29-30
    gpuStat_ = (gpuStat_ & ~(3 << 29)) | ((val & 3) << 29);
    break;
  case 0x05: { // Start of Display Area (in VRAM)
    const uint32_t oldX = displayVRAMXStart_, oldY = displayVRAMYStart_;
    if (displayVRAMXStart_ != (val & 0x3FF) || displayVRAMYStart_ != ((val >> 10) & 0x1FF))
      bumpPicture(); // (a flip: the game finished a picture)
    displayVRAMXStart_ = val & 0x3FF;
    displayVRAMYStart_ = (val >> 10) & 0x1FF;
    displayAreaSet_ = true;
    if (wsW_ > 320)
      onDisplayArea(oldX, oldY);
    { static int cnt=0; if(cnt++<20) fmt::print(stderr,"[GPU] GP1(0x05) (sample, first 20): display area -> ({},{})\n",
      displayVRAMXStart_, displayVRAMYStart_); }
    ps1::metrics::count("gp1.display_area");
    ps1::metrics::setState("display.x", static_cast<int64_t>(displayVRAMXStart_));
    ps1::metrics::setState("display.y", static_cast<int64_t>(displayVRAMYStart_));
    break;
  }
  case 0x06: // Horizontal Display Range
    displayX1_ = val & 0xFFF;
    displayX2_ = (val >> 12) & 0xFFF;
    break;
  case 0x07: // Vertical Display Range
    displayY1_ = val & 0x3FF;
    displayY2_ = (val >> 10) & 0x3FF;
    break;
  case 0x08: // Display Mode
    // Bit 0-1 Horizontal Resolution 1 + 2
    // Bit 2   Vertical Resolution
    // Bit 3   Video Mode (NTSC/PAL)
    // Bit 4   Display Area Color Depth (0=15bit, 1=24bit)
    // Bit 5   Vertical Interlace
    // Bit 6   Horizontal Resolution 2
    // Bit 7   Reverseflag (0=Normal, 1=Distorted)
    // psx-spx: bits 0-5 -> GPUSTAT 17-22 (hres1, vres, PAL, 24-bit,
    // interlace), bit 6 (hres2, 368 wide) -> GPUSTAT 16, bit 7 -> 14.
    // Shifting all seven by 17 put hres2 on bit 23 (display disable).
    gpuStat_ = (gpuStat_ & ~0x007F4000u) | ((val & 0x3F) << 17) |
               (((val >> 6) & 1) << 16) | (((val >> 7) & 1) << 14);
    displayModeSet_ = true;
    break;
  case 0x09: // Allow texture disable: GP0(E1h) bit 11 reaches GPUSTAT bit 15
    texDisableAllowed_ = (val & 1) != 0;
    break;
  case 0x10: // Get GPU Info
  {
    // As a v2 GPU answers (psx-spx): bits 0-3 pick the register.
    switch (val & 0x0F) {
    case 2: // Texture Window
      gpuRead_ = (texWindowMaskX_ / 8u) | (texWindowMaskY_ / 8u) << 5 |
                 (texWindowOffsetX_ / 8u) << 10 | (texWindowOffsetY_ / 8u) << 15;
      break;
    case 3: // Draw Area Top Left
      gpuRead_ = ((uint32_t)drawAreaX1_) | ((uint32_t)drawAreaY1_ << 10);
      break;
    case 4: // Draw Area Bottom Right
      gpuRead_ = ((uint32_t)drawAreaX2_) | ((uint32_t)drawAreaY2_ << 10);
      break;
    case 5: // Draw Offset
      gpuRead_ = ((uint32_t)(drawOffsetX_ & 0x7FF)) |
                 ((uint32_t)(drawOffsetY_ & 0x7FF) << 11);
      break;
    case 7: // GPU Type (usually 2)
      gpuRead_ = 2;
      break;
    case 8:
      gpuRead_ = 0;
      break;
    default: // nothing: GPUREAD keeps its old value
      break;
    }
    break;
  }
  default:
    fmt::print("[GPU] WARNING: Unknown GP1 opcode 0x{:02X}\n", opcode);
    break;
  }
}

uint32_t GPU::processLinkedList(uint32_t startAddr, const uint8_t *ram) {
  modelDrawn_.clear(); // model replacement: one instance per ordering table
  // An address with bit 23 set ends the list: FFFFFFh is the usual marker, and
  // any other is past the 8 MB RAM region (psx-spx "Linked List DMA").
  constexpr uint32_t kEnd = 0x800000;
  uint32_t nextAddr = startAddr & 0xFFFFFF;
  uint32_t maxNodes = 0x10000; // safety net to prevent infinite loops
  static int llCallCount = 0;
  int nodeCount = 0;
  int totalWords = 0;

  while (!(nextAddr & kEnd) && maxNodes-- > 0) {
    const uint32_t currentAddr = nextAddr & 0x1FFFFC;
    uint32_t header =
        (ram[currentAddr] | (ram[currentAddr + 1] << 8) |
         (ram[currentAddr + 2] << 16) | (ram[currentAddr + 3] << 24));

    nextAddr = header & 0xFFFFFF;
    uint32_t numWords = header >> 24;

    for (uint32_t i = 1; i <= numWords; ++i) {
      uint32_t wordAddr = (currentAddr + i * 4) & 0x1FFFFC;
      uint32_t word = (ram[wordAddr] | (ram[wordAddr + 1] << 8) |
                       (ram[wordAddr + 2] << 16) | (ram[wordAddr + 3] << 24));
      gp0Addr_ = wordAddr;
      writeGP0(word);
      gp0Addr_ = 0;
      totalWords++;
    }
    nodeCount++;
  }

  llCallCount++;
  if (llCallCount <= 10) {
    fmt::print(stderr, "[GPU] LinkedList #{}: startAddr=0x{:06X}, nodes={}, GP0 words={}\n",
               llCallCount, startAddr, nodeCount, totalWords);
  }
  return nextAddr;
}

void GPU::executeGP0Command() {
  if (commandQueue_.size() < expectedCommandWords_) {
    fmt::print(stderr, "[GPU] BUG: executeGP0Command called with queue={} < expected={}\n",
               commandQueue_.size(), expectedCommandWords_);
    return;
  }
  uint32_t cmd = commandQueue_.front();
  uint32_t opcode = cmd >> 24;
  if (packetDump_ && opcode != 0x00) {
    for (uint32_t i = 0; i < expectedCommandWords_; ++i)
      packetLog_ += i ? fmt::format(" {:08X}", commandQueue_[i]) : fmt::format("{:08X}", commandQueue_[i]);
    packetLog_ += '\n';
    ++packetLines_;
  }
  // GTE tags (widescreen.h): 3D or 2D, from the primitive's vertex words.
  if (tagging_) {
    notDrawn();
    if (opcode >= 0x20 && opcode < 0x40) { // polygons
      const int stride = 1 + ((opcode & 0x04) ? 1 : 0) + ((opcode & 0x10) ? 1 : 0);
      const int verts = (opcode & 0x08) ? 4 : 3;
      uint32_t words[4];
      for (int i = 0; i < verts; ++i)
        words[i] = commandQueue_[1 + i * stride];
      classify(words, verts, true, cmdAddr_); // 11-bit, as the rasteriser
      // PS1_PGXP_MISS=<n> (diagnostic): the first n polygons drawn without
      // sub-pixel data for every vertex, with their packet address and each
      // vertex's gtetag::state, for finding what Clean geometry misses.
      static const long missMax = [] {
        const char *e = std::getenv("PS1_PGXP_MISS");
        return e ? std::strtol(e, nullptr, 10) : 0L;
      }();
      if (missMax > 0) {
        static long missN = 0;
        std::string st, w;
        bool all = true;
        for (int i = 0; i < verts; ++i) {
          st += gtetag::state(words[i]);
          all = all && st.back() == 'P';
          w += fmt::format(" ({},{})", static_cast<int16_t>(words[i] & 0xFFFF),
                           static_cast<int16_t>(words[i] >> 16));
        }
        if ((!all || !primPrecise_) && missN++ < missMax)
          fmt::print("[pgxp-miss] vs={} op={:02X} addr={:08X} 3d={} v={}{}\n", vblanks_, opcode,
                     cmdAddr_, prim3D_ ? 1 : 0, st, w);
      }
    } else if (opcode >= 0x40 && opcode < 0x60) { // a line's first segment
      const uint32_t words[2] = {commandQueue_[1], commandQueue_[(opcode & 0x10) ? 3 : 2]};
      classify(words, 2, true);
      lineNeighbour(opcode, commandQueue_[0], words);
    } else if (opcode >= 0x60 && opcode < 0x80) {
      // Sprites are always 2D: one vertex matches a recent GTE output by
      // chance too often (HUD digits moved). A sprite placed at a projected
      // point (a particle) keeps its 4:3 position.
      primClass_ = 1;
    }
  }

  if (opcode >= 0x20 && opcode < 0x80)
    texDrawCheck(opcode);
  switch (opcode) {
  case 0x00: // NOP
    break;
  case 0x01: // Clear Cache
    executeClearCache();
    break;
  case 0x02: // Fill Rect
    executeFillRect();
    break;

  // Polygons
  // Opcode bits: [27:25] = type, [24] = gouraud, [23] unused
  // Bit 0 = raw texture, Bit 1 = semi-transparent, Bit 2 = textured

  // Monochrome triangles (all combinations)
  case 0x20:
  case 0x21:
  case 0x22:
  case 0x23:
    executeMonochromePoly3();
    break;
  // Textured triangles
  case 0x24:
  case 0x25:
  case 0x26:
  case 0x27:
    executeTexturedPoly3();
    break;
  // Monochrome quads (all combinations)
  case 0x28:
  case 0x29:
  case 0x2A:
  case 0x2B:
    executeMonochromePoly4();
    break;
  // Textured quads
  case 0x2C:
  case 0x2D:
  case 0x2E:
  case 0x2F:
    executeTexturedPoly4();
    break;

  // Gouraud triangles
  case 0x30:
  case 0x31:
  case 0x32:
  case 0x33:
    executeGouraudPoly3();
    break;
  // Gouraud textured triangles
  case 0x34:
  case 0x35:
  case 0x36:
  case 0x37:
    executeGouraudTexturedPoly3();
    break;
  // Gouraud quads
  case 0x38:
  case 0x39:
  case 0x3A:
  case 0x3B:
    executeGouraudPoly4();
    break;
  // Gouraud textured quads
  case 0x3C:
  case 0x3D:
  case 0x3E:
  case 0x3F:
    executeGouraudTexturedPoly4();
    break;

  // Lines
  case 0x40:
  case 0x41:
  case 0x42:
  case 0x43: // Mono line
  case 0x44:
  case 0x45:
  case 0x46:
  case 0x47:
  case 0x48:
  case 0x49:
  case 0x4A:
  case 0x4B: // Mono poly-line
  case 0x4C:
  case 0x4D:
  case 0x4E:
  case 0x4F:
  case 0x50:
  case 0x51:
  case 0x52:
  case 0x53: // Gouraud line
  case 0x54:
  case 0x55:
  case 0x56:
  case 0x57:
  case 0x58:
  case 0x59:
  case 0x5A:
  case 0x5B: // Gouraud poly-line
  case 0x5C:
  case 0x5D:
  case 0x5E:
  case 0x5F:
    executeLine();
    break;

  // Rectangles
  case 0x60:
  case 0x61:
  case 0x62:
  case 0x63: // Variable size rect
  case 0x64:
  case 0x65:
  case 0x66:
  case 0x67: // Variable size textured rect
  case 0x68:
  case 0x69:
  case 0x6A:
  case 0x6B: // 1x1 dot
  case 0x6C:
  case 0x6D:
  case 0x6E:
  case 0x6F: // 1x1 textured
  case 0x70:
  case 0x71:
  case 0x72:
  case 0x73: // 8x8 rect
  case 0x74:
  case 0x75:
  case 0x76:
  case 0x77: // 8x8 textured rect
  case 0x78:
  case 0x79:
  case 0x7A:
  case 0x7B: // 16x16 rect
  case 0x7C:
  case 0x7D:
  case 0x7E:
  case 0x7F: // 16x16 textured rect
    executeRect();
    break;

  // VRAM Transfers
  case 0x80:
  case 0x81:
  case 0x82:
  case 0x83:
  case 0x84:
  case 0x85:
  case 0x86:
  case 0x87:
  case 0x88:
  case 0x89:
  case 0x8A:
  case 0x8B:
  case 0x8C:
  case 0x8D:
  case 0x8E:
  case 0x8F:
  case 0x90:
  case 0x91:
  case 0x92:
  case 0x93:
  case 0x94:
  case 0x95:
  case 0x96:
  case 0x97:
  case 0x98:
  case 0x99:
  case 0x9A:
  case 0x9B:
  case 0x9C:
  case 0x9D:
  case 0x9E:
  case 0x9F:
    executeCopyVRAM();
    break;
  case 0xA0:
  case 0xA1:
  case 0xA2:
  case 0xA3:
  case 0xA4:
  case 0xA5:
  case 0xA6:
  case 0xA7:
  case 0xA8:
  case 0xA9:
  case 0xAA:
  case 0xAB:
  case 0xAC:
  case 0xAD:
  case 0xAE:
  case 0xAF:
  case 0xB0:
  case 0xB1:
  case 0xB2:
  case 0xB3:
  case 0xB4:
  case 0xB5:
  case 0xB6:
  case 0xB7:
  case 0xB8:
  case 0xB9:
  case 0xBA:
  case 0xBB:
  case 0xBC:
  case 0xBD:
  case 0xBE:
  case 0xBF:
    executeCPUToVRAM();
    break;
  case 0xC0:
  case 0xC1:
  case 0xC2:
  case 0xC3:
  case 0xC4:
  case 0xC5:
  case 0xC6:
  case 0xC7:
  case 0xC8:
  case 0xC9:
  case 0xCA:
  case 0xCB:
  case 0xCC:
  case 0xCD:
  case 0xCE:
  case 0xCF:
  case 0xD0:
  case 0xD1:
  case 0xD2:
  case 0xD3:
  case 0xD4:
  case 0xD5:
  case 0xD6:
  case 0xD7:
  case 0xD8:
  case 0xD9:
  case 0xDA:
  case 0xDB:
  case 0xDC:
  case 0xDD:
  case 0xDE:
  case 0xDF:
    executeVRAMToCPU();
    break;

  // GPU Environment Commands
  case 0xE1: // Draw Mode / Texpage
    ditherEnable_ = (cmd & (1 << 9)) != 0;
    gpuStat_ = (gpuStat_ & ~(1u << 10)) | (cmd & (1u << 10));
    // Bits 0-8 (tex page X/Y base, semi-transparency, color depth) are the
    // current texture page used by textured sprites, which carry no tpage word.
    setTexpage(cmd);
    break;
  case 0xE2: // Set Texture Window
    executeTextureWindow();
    break;
  case 0xE3: // Set Drawing Area top left
    drawAreaX1_ = cmd & 0x3FF;
    drawAreaY1_ = (cmd >> 10) & 0x3FF;
    curSlot_ = -2;
    break;
  case 0xE4: // Set Drawing Area bottom right
    drawAreaX2_ = cmd & 0x3FF;
    drawAreaY2_ = (cmd >> 10) & 0x3FF;
    curSlot_ = -2;
    break;
  case 0xE5: // Set Drawing Offset
    drawOffsetX_ = cmd & 0x7FF;
    if (drawOffsetX_ & 0x400)
      drawOffsetX_ |= 0xFFFFF800; // Sign extend 11-bit
    drawOffsetY_ = (cmd >> 11) & 0x7FF;
    if (drawOffsetY_ & 0x400)
      drawOffsetY_ |= 0xFFFFF800; // Sign extend 11-bit
    break;
  case 0xE6: // Mask Bit (psx-spx "GP0(E6h) Mask Bit Setting")
    // Bit 0: set mask while drawing (force bit 15 = 1); bit 1: check mask
    // before drawing (never draw over a pixel with bit 15 set). Polygons,
    // lines, rectangles and both copy commands obey it; fills don't.
    maskSet_ = (cmd & 1) ? 0x8000 : 0;
    maskCheck_ = (cmd & 2) != 0;
    gpuStat_ = (gpuStat_ & ~(3u << 11)) | ((cmd & 3u) << 11); // GPUSTAT 11-12
    break;

  default:
    fmt::print(stderr, "[GPU] Unknown GP0 opcode: 0x{:02X} (cmd=0x{:08X})\n",
               opcode, cmd);
    break;
  }
}

void GPU::executeTextureWindow() {
  uint32_t cmd = commandQueue_.front();
  texWindowMaskX_ = (cmd & 0x1F) * 8;
  texWindowMaskY_ = ((cmd >> 5) & 0x1F) * 8;
  texWindowOffsetX_ = ((cmd >> 10) & 0x1F) * 8;
  texWindowOffsetY_ = ((cmd >> 15) & 0x1F) * 8;
}

void GPU::executeMonochromePoly3() {
  uint32_t c = commandQueue_[0] & 0xFFFFFF;
  Color16 c16;
  c16.raw = ((c & 0xFF) >> 3) | ((((c >> 8) & 0xFF) >> 3) << 5) |
            ((((c >> 16) & 0xFF) >> 3) << 10);

  Vertex v[3];
  for (int i = 0; i < 3; i++) {
    const int x = polyCoord(commandQueue_[1 + i] & 0xFFFF);
    const int y = polyCoord(commandQueue_[1 + i] >> 16);
    v[i].x = x + drawOffsetX_;
    v[i].y = y + drawOffsetY_;
  }
  uint32_t opcode = commandQueue_[0] >> 24;
  bool isBlend = (opcode & 2) != 0;

  rasterizeTriangle(v[0], v[1], v[2], c16, extractColor24(c), isBlend);
}

void GPU::executeMonochromePoly4() {
  uint32_t c = commandQueue_[0] & 0xFFFFFF;
  Color16 c16;
  c16.raw = ((c & 0xFF) >> 3) | ((((c >> 8) & 0xFF) >> 3) << 5) |
            ((((c >> 16) & 0xFF) >> 3) << 10);

  Vertex v[4];
  for (int i = 0; i < 4; i++) {
    const int x = polyCoord(commandQueue_[1 + i] & 0xFFFF);
    const int y = polyCoord(commandQueue_[1 + i] >> 16);
    v[i].x = x + drawOffsetX_;
    v[i].y = y + drawOffsetY_;
  }

  uint32_t opcode = commandQueue_[0] >> 24;
  bool isBlend = (opcode & 2) != 0;

  // Draw as two triangles: (0, 1, 2) and (1, 2, 3) because PS1 quadrilaterals
  // are usually ordered like Z
  rasterizeTriangle(v[0], v[1], v[2], c16, extractColor24(c), isBlend);
  rasterizeTriangle(v[1], v[2], v[3], c16, extractColor24(c), isBlend);
}

void GPU::executeTexturedPoly3() {
  uint32_t c = commandQueue_[0] & 0xFFFFFF;

  Vertex v[3];
  TexCoord t[3];
  uint16_t clut, tpage;

  v[0].x = polyCoord(commandQueue_[1] & 0xFFFF) + drawOffsetX_;
  v[0].y = polyCoord(commandQueue_[1] >> 16) + drawOffsetY_;
  t[0].u = commandQueue_[2] & 0xFF;
  t[0].v = (commandQueue_[2] >> 8) & 0xFF;
  clut = (commandQueue_[2] >> 16) & 0xFFFF;

  v[1].x = polyCoord(commandQueue_[3] & 0xFFFF) + drawOffsetX_;
  v[1].y = polyCoord(commandQueue_[3] >> 16) + drawOffsetY_;
  t[1].u = commandQueue_[4] & 0xFF;
  t[1].v = (commandQueue_[4] >> 8) & 0xFF;
  tpage = (commandQueue_[4] >> 16) & 0xFFFF;

  v[2].x = polyCoord(commandQueue_[5] & 0xFFFF) + drawOffsetX_;
  v[2].y = polyCoord(commandQueue_[5] >> 16) + drawOffsetY_;
  t[2].u = commandQueue_[6] & 0xFF;
  t[2].v = (commandQueue_[6] >> 8) & 0xFF;

  uint32_t opcode = commandQueue_[0] >> 24;
  bool isRaw = (opcode & 1) != 0;
  bool isBlend = (opcode & 2) != 0;

  rasterizeTexturedTriangle(v[0], v[1], v[2], t[0], t[1], t[2], extractColor24(c),
                            clut, tpage, isRaw, isBlend);
}

void GPU::executeTexturedPoly4() {
  uint32_t c = commandQueue_[0] & 0xFFFFFF;

  Vertex v[4];
  TexCoord t[4];
  uint16_t clut, tpage;

  v[0].x = polyCoord(commandQueue_[1] & 0xFFFF) + drawOffsetX_;
  v[0].y = polyCoord(commandQueue_[1] >> 16) + drawOffsetY_;
  t[0].u = commandQueue_[2] & 0xFF;
  t[0].v = (commandQueue_[2] >> 8) & 0xFF;
  clut = (commandQueue_[2] >> 16) & 0xFFFF;

  v[1].x = polyCoord(commandQueue_[3] & 0xFFFF) + drawOffsetX_;
  v[1].y = polyCoord(commandQueue_[3] >> 16) + drawOffsetY_;
  t[1].u = commandQueue_[4] & 0xFF;
  t[1].v = (commandQueue_[4] >> 8) & 0xFF;
  tpage = (commandQueue_[4] >> 16) & 0xFFFF;

  v[2].x = polyCoord(commandQueue_[5] & 0xFFFF) + drawOffsetX_;
  v[2].y = polyCoord(commandQueue_[5] >> 16) + drawOffsetY_;
  t[2].u = commandQueue_[6] & 0xFF;
  t[2].v = (commandQueue_[6] >> 8) & 0xFF;

  v[3].x = polyCoord(commandQueue_[7] & 0xFFFF) + drawOffsetX_;
  v[3].y = polyCoord(commandQueue_[7] >> 16) + drawOffsetY_;
  t[3].u = commandQueue_[8] & 0xFF;
  t[3].v = (commandQueue_[8] >> 8) & 0xFF;

  uint32_t opcode = commandQueue_[0] >> 24;
  bool isRaw = (opcode & 1) != 0;
  bool isBlend = (opcode & 2) != 0;

  rasterizeTexturedTriangle(v[0], v[1], v[2], t[0], t[1], t[2], extractColor24(c),
                            clut, tpage, isRaw, isBlend);
  rasterizeTexturedTriangle(v[1], v[2], v[3], t[1], t[2], t[3], extractColor24(c),
                            clut, tpage, isRaw, isBlend);
}

static int edgeFunction(const Vertex &a, const Vertex &b, const Vertex &c) {
  return (c.x - a.x) * (b.y - a.y) - (c.y - a.y) * (b.x - a.x);
}

// Top-left fill rule, as the PS1 GPU does: a pixel exactly on an edge is
// drawn only for a top or left edge, so right and bottom edges are left out
// and the diagonal a quad's two triangles share is drawn once (twice
// double-blended semi-transparent quads along it). `w` is edgeFunction(a, b,
// p), positive inside; the edge is left if the inside lies to its right
// (dy > 0), top if it is horizontal with the inside below (dy == 0, dx < 0).
static inline bool insideEdge(int w, const Vertex &a, const Vertex &b) {
  const int dx = b.x - a.x, dy = b.y - a.y;
  return w > 0 || (w == 0 && (dy > 0 || (dy == 0 && dx < 0)));
}

namespace {
// Vertex values (Gouraud colour, texture coordinates) across a triangle, as the
// console steps them: 12 fraction bits, one gradient per axis cut towards zero,
// starting half a step up at the leftmost vertex. That reproduces every pixel
// of ps1-tests' gpu/triangle and gpu/uv-interpolation; for the start vertex see
// also SwanStation's gpu_sw_backend.c. The half step outweighs the cut
// gradients' error over the largest polygon, so a value stays within 0-255.
template <size_t N> class VertexPlane {
public:
  using Values = std::array<int, N>;
  // Vertices in the order the game sent them (it decides ties).
  VertexPlane(const Vertex &v0, const Vertex &v1, const Vertex &v2, const Values &a0,
              const Values &a1, const Values &a2) {
    const int64_t area = static_cast<int64_t>(v1.x - v0.x) * (v2.y - v1.y) -
                         static_cast<int64_t>(v2.x - v1.x) * (v1.y - v0.y);
    if (area == 0)
      return;
    const int first = v1.x <= v0.x ? (v2.x <= v1.x ? 2 : 1) : (v2.x < v0.x ? 2 : 0);
    const Vertex &o = first == 0 ? v0 : first == 1 ? v1 : v2;
    const Values &start = first == 0 ? a0 : first == 1 ? a1 : a2;
    for (size_t i = 0; i < N; ++i) {
      const int64_t d10 = a1[i] - a0[i], d21 = a2[i] - a1[i];
      dx_[i] = (d10 * (v2.y - v1.y) - d21 * (v1.y - v0.y)) * kOne / area;
      dy_[i] = ((v1.x - v0.x) * d21 - (v2.x - v1.x) * d10) * kOne / area;
      at0_[i] = start[i] * kOne + kOne / 2 - dx_[i] * o.x - dy_[i] * o.y;
    }
  }
  int at(size_t i, int x, int y) const {
    return static_cast<int>((at0_[i] + dx_[i] * x + dy_[i] * y) >> 12);
  }

private:
  static constexpr int64_t kOne = 1 << 12;
  std::array<int64_t, N> at0_{}, dx_{}, dy_{};
};

struct ColorPlane : VertexPlane<3> {
  ColorPlane(const Vertex &v0, const Vertex &v1, const Vertex &v2, const Color24 &c0,
             const Color24 &c1, const Color24 &c2)
      : VertexPlane(v0, v1, v2, {c0.r, c0.g, c0.b}, {c1.r, c1.g, c1.b}, {c2.r, c2.g, c2.b}) {}
  int r(int x, int y) const { return at(0, x, y); }
  int g(int x, int y) const { return at(1, x, y); }
  int b(int x, int y) const { return at(2, x, y); }
};

struct TexPlane : VertexPlane<2> {
  TexPlane(const Vertex &v0, const Vertex &v1, const Vertex &v2, const TexCoord &t0,
           const TexCoord &t1, const TexCoord &t2)
      : VertexPlane(v0, v1, v2, {t0.u, t0.v}, {t1.u, t1.v}, {t2.u, t2.v}) {}
  int u(int x, int y) const { return at(0, x, y); }
  int v(int x, int y) const { return at(1, x, y); }
};
} // namespace

Color16 GPU::shade(int r, int g, int b, int x, int y, bool dither, uint16_t stp) const {
  if (dither && ditherEnable_ && ditherActive()) {
    // psx-spx "Dithering": the 4x4 offsets go onto the 8-bit colour, which
    // is then clamped and cut to 5 bits per channel.
    const int o = kDither[y & 3][x & 3];
    r += o;
    g += o;
    b += o;
  }
  r = std::clamp(r, 0, 255);
  g = std::clamp(g, 0, 255);
  b = std::clamp(b, 0, 255);
  Color16 c;
  c.raw = static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | stp);
  return c;
}

Color16 GPU::applyBlendMode(int mode, Color16 fg, Color16 bg) {
  int rF = (fg.raw & 0x1F) << 3;
  int gF = ((fg.raw >> 5) & 0x1F) << 3;
  int bF = ((fg.raw >> 10) & 0x1F) << 3;

  int rB = (bg.raw & 0x1F) << 3;
  int gB = ((bg.raw >> 5) & 0x1F) << 3;
  int bB = ((bg.raw >> 10) & 0x1F) << 3;

  int rOut = rF, gOut = gF, bOut = bF;

  switch (mode) {
  case 0: // 0.5 * B + 0.5 * F
    rOut = (rB + rF) / 2;
    gOut = (gB + gF) / 2;
    bOut = (bB + bF) / 2;
    break;
  case 1: // 1.0 * B + 1.0 * F
    rOut = rB + rF;
    gOut = gB + gF;
    bOut = bB + bF;
    break;
  case 2: // 1.0 * B - 1.0 * F
    rOut = rB - rF;
    gOut = gB - gF;
    bOut = bB - bF;
    break;
  case 3: // 1.0 * B + 0.25 * F
    rOut = rB + (rF / 4);
    gOut = gB + (gF / 4);
    bOut = bB + (bF / 4);
    break;
  }

  if (rOut < 0)
    rOut = 0;
  else if (rOut > 255)
    rOut = 255;
  if (gOut < 0)
    gOut = 0;
  else if (gOut > 255)
    gOut = 255;
  if (bOut < 0)
    bOut = 0;
  else if (bOut > 255)
    bOut = 255;

  Color16 c;
  c.raw = ((rOut >> 3) & 0x1F) | (((gOut >> 3) & 0x1F) << 5) |
          (((bOut >> 3) & 0x1F) << 10) | (fg.raw & 0x8000);
  return c;
}

void GPU::censusTriangle(const Vertex &v0, const Vertex &v1, const Vertex &v2,
                         bool degenerate) {
  if (degenerate) {
    ++censusDegenerate_;
    return;
  }
  const int minX = std::min({v0.x, v1.x, v2.x});
  const int minY = std::min({v0.y, v1.y, v2.y});
  const int maxX = std::max({v0.x, v1.x, v2.x});
  const int maxY = std::max({v0.y, v1.y, v2.y});
  if (maxX < drawAreaX1_ || minX > drawAreaX2_ || maxY < drawAreaY1_ ||
      minY > drawAreaY2_) {
    ++censusClipped_;
    // Triangles get their own budget: sprites are far more numerous and would
    // otherwise exhaust a shared one before a single triangle is logged --
    // which is exactly how an earlier pass wrongly concluded that no 3D
    // geometry was being clipped.
    ++censusClippedTri_;
    if (++censusClipPrints_ <= 12)
      fmt::print(stderr,
                 "[clip-tri] #{} v0=({},{}) v1=({},{}) v2=({},{}) area=({},{})-({},{})\n",
                 censusClippedTri_, v0.x, v0.y, v1.x, v1.y, v2.x, v2.y,
                 drawAreaX1_, drawAreaY1_, drawAreaX2_, drawAreaY2_);
    return;
  }
  ++censusDrawn_;
  ++censusTri_;
  // Centroid into the grid, in display-relative coordinates.
  const int cx = ((v0.x + v1.x + v2.x) / 3) - drawAreaX1_;
  const int cy = ((v0.y + v1.y + v2.y) / 3) - drawAreaY1_;
  const int gx = cx * kCensusW / 512;
  const int gy = cy * kCensusH / 240;
  if (gx >= 0 && gx < kCensusW && gy >= 0 && gy < kCensusH) {
    ++censusGrid_[gy][gx];
    ++censusGridTri_[gy][gx];
  }
}

void GPU::censusRect(int x, int y, int w, int h) {
  if (w <= 0 || h <= 0) {
    ++censusDegenerate_;
    return;
  }
  if (x + w < drawAreaX1_ || x > drawAreaX2_ || y + h < drawAreaY1_ ||
      y > drawAreaY2_) {
    ++censusClipped_;
    return;
  }
  ++censusDrawn_;
  const int gx = (x + w / 2 - drawAreaX1_) * kCensusW / 512;
  const int gy = (y + h / 2 - drawAreaY1_) * kCensusH / 240;
  if (gx >= 0 && gx < kCensusW && gy >= 0 && gy < kCensusH)
    ++censusGrid_[gy][gx];
}

void GPU::censusReset() {
  std::memset(censusGrid_, 0, sizeof(censusGrid_));
  std::memset(censusGridTri_, 0, sizeof(censusGridTri_));
  censusTri_ = 0;
  censusGt4Start_ = censusGt4Exec_ = 0;
  censusClippedTri_ = 0;
  censusClipPrints_ = 0;
  censusDrawn_ = censusDegenerate_ = censusClipped_ = 0;
}

void GPU::censusDump(const char *path) const {
  FILE *f = std::fopen(path, "w");
  if (!f)
    return;
  std::fprintf(f, "drawn %lu degenerate %lu clipped %lu tri %lu\n",
               (unsigned long)censusDrawn_, (unsigned long)censusDegenerate_,
               (unsigned long)censusClipped_, (unsigned long)censusTri_);
  std::fprintf(f, "gt4_start %lu gt4_exec %lu clipped_tri %lu\n",
               (unsigned long)censusGt4Start_, (unsigned long)censusGt4Exec_,
               (unsigned long)censusClippedTri_);
  for (int y = 0; y < kCensusH; ++y) {
    for (int x = 0; x < kCensusW; ++x)
      std::fprintf(f, "%u ", censusGrid_[y][x]);
    std::fprintf(f, "\n");
  }
  for (int y = 0; y < kCensusH; ++y) {
    for (int x = 0; x < kCensusW; ++x)
      std::fprintf(f, "%u ", censusGridTri_[y][x]);
    std::fprintf(f, "\n");
  }
  std::fclose(f);
}

// The hardware skips a polygon (each triangle of a quad separately) whose
// vertices are 1024 or more apart horizontally or 512 or more vertically
// (psx-spx, "GPU Render Polygon Commands"). Vertices already include the
// drawing offset.
static inline bool polygonTooLarge(const Vertex &a, const Vertex &b,
                                   const Vertex &c) {
  const int minX = std::min({a.x, b.x, c.x}), maxX = std::max({a.x, b.x, c.x});
  const int minY = std::min({a.y, b.y, c.y}), maxY = std::max({a.y, b.y, c.y});
  return maxX - minX >= 1024 || maxY - minY >= 512;
}

void GPU::rasterizeTriangle(Vertex v0, Vertex v1, Vertex v2, Color16 color,
                            Color24 color24, bool blend) {
  // Check winding and swap if necessary so we have CCW
  int area = edgeFunction(v0, v1, v2);
  censusTriangle(v0, v1, v2, area == 0);
  // (Clean geometry: whole pixels in a line may be a sub-pixel triangle,
  // drawn in the shadow only.)
  if (area == 0 && !(primPrecise_ && shadowActive()))
    return; // Degenerate
  if (polygonTooLarge(v0, v1, v2))
    return;
  if (area < 0) {
    std::swap(v1, v2); // Make CCW
  }
  if (shadowActive()) {
    shadowTriangle({{v0, v1, v2}, {}, {color24, color24, color24}, color, false, false, false,
                   blend, 0, 0});
    if (area == 0)
      return;
    hrRetag_ = !hrWideOnly_;
  }
  RetagGuard retag{hrRetag_};

  // Bounding box
  int minX = std::min({v0.x, v1.x, v2.x});
  int minY = std::min({v0.y, v1.y, v2.y});
  int maxX = std::max({v0.x, v1.x, v2.x});
  int maxY = std::max({v0.y, v1.y, v2.y});

  // Clip against draw area (DrawAreaX1, Y1 / X2, Y2)
  minX = std::max(minX, drawAreaX1_);
  minY = std::max(minY, drawAreaY1_);
  maxX = std::min(maxX, drawAreaX2_);
  maxY = std::min(maxY, drawAreaY2_);

  // Rasterize
  Vertex p;
  for (p.y = minY; p.y <= maxY; ++p.y) {
    for (p.x = minX; p.x <= maxX; ++p.x) {
      int w0 = edgeFunction(v1, v2, p);
      int w1 = edgeFunction(v2, v0, p);
      int w2 = edgeFunction(v0, v1, p);

      if (insideEdge(w0, v1, v2) && insideEdge(w1, v2, v0) && insideEdge(w2, v0, v1)) {
        // Draw pixel (flat untextured: never dithered)
        Color16 finalColor = color;

        uint32_t idx = (p.y % VRAM_HEIGHT) * VRAM_WIDTH + (p.x % VRAM_WIDTH);
        if (trueColor_) {
          plotTrue(idx, p.x, p.y, color24.r, color24.g, color24.b, false, blend, 0);
          continue;
        }
        if (blend) {
          Color16 bg = vram_[idx];
          finalColor = applyBlend(finalColor, bg);
        }

        plot(idx, finalColor);
      }
    }
  }
}

void GPU::rasterizeTexturedTriangle(Vertex v0, Vertex v1, Vertex v2,
                                    TexCoord t0, TexCoord t1, TexCoord t2,
                                    Color24 color, uint16_t clut,
                                    uint16_t tpage, bool isRaw, bool blend) {
  // The Texpage attribute sets the draw mode (semi-transparency included) as
  // GP0(E1h) does, even if the polygon is then culled.
  setTexpage(tpage);
  int area = edgeFunction(v0, v1, v2);
  censusTriangle(v0, v1, v2, area == 0);
  if (area == 0 && !(primPrecise_ && shadowActive()))
    return;
  if (polygonTooLarge(v0, v1, v2))
    return;
  const TexPlane tex(v0, v1, v2, t0, t1, t2);
  if (area < 0) {
    std::swap(v1, v2);
    std::swap(t1, t2);
    area = -area;
  }
  texLookup(tpage, clut, std::min({t0.u, t1.u, t2.u}), std::max({t0.u, t1.u, t2.u}),
            std::min({t0.v, t1.v, t2.v}), std::max({t0.v, t1.v, t2.v}));
  if (shadowActive()) {
    shadowTriangle({{v0, v1, v2}, {t0, t1, t2}, {color, color, color}, {}, true, false, isRaw,
                   blend, tpage, clut});
    if (area == 0)
      return;
    hrRetag_ = !hrWideOnly_;
  }
  RetagGuard retag{hrRetag_};

  int minX = std::max({drawAreaX1_, std::min({v0.x, v1.x, v2.x})});
  int minY = std::max({drawAreaY1_, std::min({v0.y, v1.y, v2.y})});
  int maxX = std::min({drawAreaX2_, std::max({v0.x, v1.x, v2.x})});
  int maxY = std::min({drawAreaY2_, std::max({v0.y, v1.y, v2.y})});


  uint32_t tpX = (tpage & 0xF) * 64;
  uint32_t tpY = ((tpage >> 4) & 1) * 256;
  uint32_t depth = (tpage >> 7) & 3;

  uint32_t clutX = (clut & 0x3F) * 16;
  uint32_t clutY = (clut >> 6) & 0x1FF;

  // The full 8-bit colour modulates (psx-spx: texel * colour / 0x80), as for
  // rectangles and Gouraud-textured polygons.
  const int cR = color.r, cG = color.g, cB = color.b;

  for (int y = minY; y <= maxY; ++y) {
    for (int x = minX; x <= maxX; ++x) {
      Vertex p{x, y};
      int w0 = edgeFunction(v1, v2, p);
      int w1 = edgeFunction(v2, v0, p);
      int w2 = edgeFunction(v0, v1, p);

      if (insideEdge(w0, v1, v2) && insideEdge(w1, v2, v0) && insideEdge(w2, v0, v1)) {
        int u = tex.u(x, y);
        int v = tex.v(x, y);

        // Apply Texture Window (E2) masking and offsets
        if (texWindowMaskX_ != 0 || texWindowOffsetX_ != 0) {
          u = (u & ~(texWindowMaskX_)) | (texWindowOffsetX_ & texWindowMaskX_);
        }
        if (texWindowMaskY_ != 0 || texWindowOffsetY_ != 0) {
          v = (v & ~(texWindowMaskY_)) | (texWindowOffsetY_ & texWindowMaskY_);
        }

        Color16 texColor;
        if (depth == 0) { // 4-bit
          uint32_t tx = tpX + (u / 4);
          uint32_t ty = tpY + v;
          uint16_t block =
              vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)].raw;
          uint8_t index = (block >> ((u % 4) * 4)) & 0xF;
          texColor = vram_[(clutY % VRAM_HEIGHT) * VRAM_WIDTH +
                           ((clutX + index) % VRAM_WIDTH)];
        } else if (depth == 1) { // 8-bit
          uint32_t tx = tpX + (u / 2);
          uint32_t ty = tpY + v;
          uint16_t block =
              vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)].raw;
          uint8_t index = (block >> ((u % 2) * 8)) & 0xFF;
          texColor = vram_[(clutY % VRAM_HEIGHT) * VRAM_WIDTH +
                           ((clutX + index) % VRAM_WIDTH)];
        } else { // 15-bit
          uint32_t tx = tpX + u;
          uint32_t ty = tpY + v;
          texColor = vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)];
        }

        if (texColor.raw == 0)
          continue; // Transparency

        uint32_t idx = (y % VRAM_HEIGHT) * VRAM_WIDTH + (x % VRAM_WIDTH);

        if (trueColor_) {
          int r = (texColor.raw & 0x1F) << 3, g = ((texColor.raw >> 5) & 0x1F) << 3,
              b = ((texColor.raw >> 10) & 0x1F) << 3;
          if (!isRaw) {
            r = r * cR / 128;
            g = g * cG / 128;
            b = b * cB / 128;
          }
          plotTrue(idx, x, y, r, g, b, !isRaw, blend && (texColor.raw & 0x8000),
                   texColor.raw & 0x8000);
          continue;
        }

        Color16 finalColor = texColor;
        if (!isRaw) {
          // Modulate: texel * colour / 128 per channel (0x80 = identity).
          const int mR = (((texColor.raw & 0x1F) << 3) * cR) / 128;
          const int mG = ((((texColor.raw >> 5) & 0x1F) << 3) * cG) / 128;
          const int mB = ((((texColor.raw >> 10) & 0x1F) << 3) * cB) / 128;
          finalColor = shade(mR, mG, mB, p.x, p.y, true, texColor.raw & 0x8000);
        }
        // Only texels with the semi-transparency flag blend.
        if (blend && (texColor.raw & 0x8000))
          finalColor = applyBlend(finalColor, vram_[idx]);
        plot(idx, finalColor);
      }
    }
  }
}

void GPU::executeLine() {
  // A single segment: GP0 40-47 (colour, v0, v1) or 50-57 (c0, v0, c1, v1).
  const uint32_t opcode = commandQueue_[0] >> 24;
  const bool gouraud = (opcode & 0x10) != 0;
  const uint32_t w0 = commandQueue_[1];
  const uint32_t w1 = commandQueue_[gouraud ? 3 : 2];
  const uint32_t c0 = commandQueue_[0] & 0xFFFFFF;
  const uint32_t c1 = gouraud ? (commandQueue_[2] & 0xFFFFFF) : c0;
  drawLineSegment((int16_t)(w0 & 0xFFFF), (int16_t)(w0 >> 16), c0,
                  (int16_t)(w1 & 0xFFFF), (int16_t)(w1 >> 16), c1, gouraud,
                  (opcode & 0x02) != 0);
}

void GPU::drawLineSegment(int x0, int y0, uint32_t c0, int x1, int y1,
                          uint32_t c1, bool gouraud, bool blend) {
  // Vertices are 11-bit signed; the hardware skips a line longer than
  // 1023 x 511 (psx-spx).
  x0 = ((x0 << 21) >> 21) + drawOffsetX_;
  y0 = ((y0 << 21) >> 21) + drawOffsetY_;
  x1 = ((x1 << 21) >> 21) + drawOffsetX_;
  y1 = ((y1 << 21) >> 21) + drawOffsetY_;
  if (std::abs(x1 - x0) >= 1024 || std::abs(y1 - y0) >= 512)
    return;
  if (wideActive())
    wideLine(x0, y0, c0, x1, y1, c1, gouraud, blend);

  // The console's walk, always from left to right: one pixel per step along
  // the longer axis, with x and y in 32 fraction bits (steps rounded away from
  // zero, starting a hair under half a pixel in) and the colour in 12 (as
  // ColorPlane). It reproduces every pixel of ps1-tests' gpu/lines whose
  // colours its program sets; the constants are Mednafen's, by way of
  // SwanStation's gpu_sw_backend.c.
  const int steps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
  if (steps > 0 && x0 >= x1) {
    std::swap(x0, x1);
    std::swap(y0, y1);
    std::swap(c0, c1);
  }
  auto posStep = [steps](int d) -> int64_t {
    const int64_t v = d * (int64_t{1} << 32);
    return steps == 0 ? 0 : (v + (v > 0 ? steps - 1 : v < 0 ? 1 - steps : 0)) / steps;
  };
  const int64_t xStep = posStep(x1 - x0), yStep = posStep(y1 - y0);
  int64_t xf = x0 * (int64_t{1} << 32) + (int64_t{1} << 31) - 1024;
  int64_t yf = y0 * (int64_t{1} << 32) + (int64_t{1} << 31) - (yStep < 0 ? 1024 : 0);
  int col[3], colStep[3];
  for (int i = 0; i < 3; ++i) {
    const int from = (c0 >> (8 * i)) & 0xFF, to = (c1 >> (8 * i)) & 0xFF;
    col[i] = (from << 12) + (1 << 11);
    colStep[i] = gouraud && steps > 0 ? (to - from) * 4096 / steps : 0;
  }
  for (int n = 0; n <= steps; ++n) {
    const int x = static_cast<int>(xf >> 32), y = static_cast<int>(yf >> 32);
    if (x >= drawAreaX1_ && x <= drawAreaX2_ && y >= drawAreaY1_ && y <= drawAreaY2_) {
      const uint32_t idx = (y % VRAM_HEIGHT) * VRAM_WIDTH + (x % VRAM_WIDTH);
      const int r = col[0] >> 12, g = col[1] >> 12, b = col[2] >> 12;
      // Flat lines are dithered too, unlike flat polygons (psx-spx).
      if (trueColor_) {
        plotTrue(idx, x, y, r, g, b, true, blend, 0);
      } else {
        Color16 px = shade(r, g, b, x, y, true);
        if (blend)
          px = applyBlend(px, vram_[idx]);
        plot(idx, px);
      }
    }
    xf += xStep;
    yf += yStep;
    for (int i = 0; i < 3; ++i)
      col[i] += colStep[i];
  }
}

void GPU::executeRect() {
  uint32_t c = commandQueue_[0] & 0xFFFFFF;
  uint32_t opcode = commandQueue_[0] >> 24;
  Color16 c16;
  c16.raw = ((c & 0xFF) >> 3) | ((((c >> 8) & 0xFF) >> 3) << 5) |
            ((((c >> 16) & 0xFF) >> 3) << 10);

  Vertex v;
  v.x = polyCoord(commandQueue_[1] & 0xFFFF) + drawOffsetX_;
  v.y = polyCoord(commandQueue_[1] >> 16) + drawOffsetY_;

  int w = 0, h = 0;
  bool isTextured = (opcode & 0x04) != 0;
  bool isBlend = (opcode & 0x02) != 0;
  const bool isRaw = (opcode & 0x01) != 0;
  const int cR = c & 0xFF, cG = (c >> 8) & 0xFF, cB = (c >> 16) & 0xFF;
  int sizeWordIdx = isTextured ? 3 : 2;

  switch ((opcode >> 3) & 3) {
  case 0: // Variable size
    w = commandQueue_[sizeWordIdx] & 0xFFFF;
    h = commandQueue_[sizeWordIdx] >> 16;
    break;
  case 1: // 1x1
    w = 1;
    h = 1;
    break;
  case 2: // 8x8
    w = 8;
    h = 8;
    break;
  case 3: // 16x16
    w = 16;
    h = 16;
    break;
  }

  censusRect(v.x, v.y, w, h);

  // Textured sprites carry a UV base + CLUT in word[2] and sample from the
  // current texture page (GP0 0xE1). Untextured rects use the flat command
  // color. Prior to this, textured rects were filled with the command color
  // (0x808080 neutral -> gray), so title/HUD sprites rendered as gray blocks.
  int uBase = 0, vBase = 0;
  uint16_t clut = 0;
  if (isTextured) {
    uBase = commandQueue_[2] & 0xFF;
    vBase = (commandQueue_[2] >> 8) & 0xFF;
    clut = (commandQueue_[2] >> 16) & 0xFFFF;
    // `PS1_TEX_WATCH=x,y,w,h[;x,y,w,h...]` (VRAM words): log textured sprites
    // that sample inside one of those rects -- which screens draw a given
    // texture (button icons).
    static const std::vector<std::array<int, 4>> watches = [] {
      std::vector<std::array<int, 4>> out;
      if (const char *e = std::getenv("PS1_TEX_WATCH"))
        for (const char *p = e; p && *p; p = std::strchr(p, ';') ? std::strchr(p, ';') + 1 : nullptr) {
          std::array<int, 4> r{};
          if (std::sscanf(p, "%d,%d,%d,%d", &r[0], &r[1], &r[2], &r[3]) == 4 && r[2] > 0)
            out.push_back(r);
        }
      return out;
    }();
    for (const auto &watch : watches) {
      const int depth = (currentTexpage_ >> 7) & 3; // 0: 4bpp, 1: 8bpp, 2: 15bpp
      const int perWord = depth == 0 ? 4 : depth == 1 ? 2 : 1;
      const int wx0 = (currentTexpage_ & 0xF) * 64 + uBase / perWord;
      const int wx1 = (currentTexpage_ & 0xF) * 64 + (uBase + w - 1) / perWord;
      const int wy0 = ((currentTexpage_ >> 4) & 1) * 256 + vBase;
      const int wy1 = wy0 + h - 1;
      if (wx1 >= watch[0] && wx0 < watch[0] + watch[2] && wy1 >= watch[1] &&
          wy0 < watch[1] + watch[3]) {
        static long hits = 0;
        if (++hits <= 60 || hits % 1000 == 0)
          fmt::print(stderr,
                     "[texwatch] #{} sprite at ({},{}) {}x{} samples words ({},{}) uv=({},{}) "
                     "clut=({},{}) depth={}\n",
                     hits, v.x, v.y, w, h, wx0, wy0, uBase, vBase, (clut & 0x3F) * 16,
                     (clut >> 6) & 0x1FF, depth);
      }
    }
  }

  // Texture dump / replacement: a replaced sprite is drawn into the wide
  // buffer and the N x shadow, and its 1x pass then keeps the shadow's
  // blocks (as a polygon's does).
  texUse_ = {};
  if (isTextured && w > 0 && h > 0) {
    const bool wrapU = uBase + w - 1 > 255, wrapV = vBase + h - 1 > 255;
    texLookup(currentTexpage_, clut, wrapU ? 0 : uBase, wrapU ? 255 : uBase + w - 1,
              wrapV ? 0 : vBase, wrapV ? 255 : vBase + h - 1);
  }
  if (wideActive())
    wideRect(v, w, h, isTextured, isBlend, isRaw, c16, cR, cG, cB, uBase, vBase, clut);
  if (isTextured && w > 0 && h > 0) {
    if (texUse_.rep && hiResActive()) {
      shadowSpriteRep(v, w, h, uBase, vBase, isRaw, isBlend, cR, cG, cB);
      hrRetag_ = true;
      hrRetagCheck_ = false;
    }
  }
  RetagGuard retag{hrRetag_};

  for (int dy = 0; dy < h; ++dy) {
    for (int dx = 0; dx < w; ++dx) {
      int px = v.x + dx;
      int py = v.y + dy;
      if (px < drawAreaX1_ || px > drawAreaX2_ || py < drawAreaY1_ ||
          py > drawAreaY2_)
        continue;
      uint32_t idx = (py % VRAM_HEIGHT) * VRAM_WIDTH + (px % VRAM_WIDTH);
      if (trueColor_) {
        if (!isTextured) {
          plotTrue(idx, px, py, cR, cG, cB, false, isBlend, 0);
          continue;
        }
        const Color16 texel = sampleTexel((uBase + dx) & 0xFF, (vBase + dy) & 0xFF,
                                          currentTexpage_, clut);
        if (texel.raw == 0)
          continue;
        int r = (texel.raw & 0x1F) << 3, g = ((texel.raw >> 5) & 0x1F) << 3,
            b = ((texel.raw >> 10) & 0x1F) << 3;
        if (!isRaw) {
          r = std::min(r * cR / 128, 255);
          g = std::min(g * cG / 128, 255);
          b = std::min(b * cB / 128, 255);
        }
        plotTrue(idx, px, py, r, g, b, false, isBlend && (texel.raw & 0x8000),
                 texel.raw & 0x8000);
        continue;
      }
      Color16 finalColor;
      if (isTextured) {
        // Texture coordinates are 8-bit and wrap (psx-spx, "Rectangle").
        Color16 texel = sampleTexel((uBase + dx) & 0xFF, (vBase + dy) & 0xFF,
                                    currentTexpage_, clut);
        if (texel.raw == 0)
          continue; // fully-transparent texel
        finalColor = texel;
        if (!isRaw) {
          // Modulate: texel * colour / 128 per channel (0x80 = identity).
          const int mR = std::min((((texel.raw & 0x1F) << 3) * cR) / 128, 255);
          const int mG = std::min(((((texel.raw >> 5) & 0x1F) << 3) * cG) / 128, 255);
          const int mB = std::min(((((texel.raw >> 10) & 0x1F) << 3) * cB) / 128, 255);
          finalColor.raw = static_cast<uint16_t>((mR >> 3) | ((mG >> 3) << 5) |
                                                 ((mB >> 3) << 10) | (texel.raw & 0x8000));
        }
        // Only texels with the semi-transparency flag blend.
        if (isBlend && (texel.raw & 0x8000))
          finalColor = applyBlend(finalColor, vram_[idx]);
      } else {
        finalColor = c16;
        if (isBlend)
          finalColor = applyBlend(finalColor, vram_[idx]);
      }
      plot(idx, finalColor); // rectangles are never dithered
    }
  }
}

// Samples a single 16-bit texel from VRAM for the given texture page and CLUT,
// honouring the E2 texture window. Returns raw==0 for a fully-transparent
// texel (caller skips it). Mirrors the sampler in rasterizeTexturedTriangle.
Color16 GPU::sampleTexel(int u, int v, uint16_t tpage, uint16_t clut) const {
  if (texWindowMaskX_ != 0 || texWindowOffsetX_ != 0)
    u = (u & ~texWindowMaskX_) | (texWindowOffsetX_ & texWindowMaskX_);
  if (texWindowMaskY_ != 0 || texWindowOffsetY_ != 0)
    v = (v & ~texWindowMaskY_) | (texWindowOffsetY_ & texWindowMaskY_);

  uint32_t tpX = (tpage & 0xF) * 64;
  uint32_t tpY = ((tpage >> 4) & 1) * 256;
  uint32_t depth = (tpage >> 7) & 3;
  uint32_t clutX = (clut & 0x3F) * 16;
  uint32_t clutY = (clut >> 6) & 0x1FF;

  if (depth == 0) { // 4-bit CLUT
    uint32_t tx = tpX + (u / 4), ty = tpY + v;
    uint16_t block = vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)].raw;
    uint8_t index = (block >> ((u % 4) * 4)) & 0xF;
    return vram_[(clutY % VRAM_HEIGHT) * VRAM_WIDTH + ((clutX + index) % VRAM_WIDTH)];
  } else if (depth == 1) { // 8-bit CLUT
    uint32_t tx = tpX + (u / 2), ty = tpY + v;
    uint16_t block = vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)].raw;
    uint8_t index = (block >> ((u % 2) * 8)) & 0xFF;
    return vram_[(clutY % VRAM_HEIGHT) * VRAM_WIDTH + ((clutX + index) % VRAM_WIDTH)];
  }
  // 15-bit direct
  uint32_t tx = tpX + u, ty = tpY + v;
  return vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)];
}

void GPU::executeClearCache() {
  // Clears the texture cache. NOP for our accurate software rasterizer since we
  // read directly from VRAM.
}

void GPU::executeFillRect() {
  uint32_t color = commandQueue_[0] & 0xFFFFFF;
  uint32_t pos = commandQueue_[1];
  uint32_t size = commandQueue_[2];

  uint32_t x = pos & 0x3FF;
  uint32_t y = (pos >> 16) & 0x1FF;
  // GP0(02h) size semantics differ from the A0h/C0h transfer commands: there a
  // zero dimension means "the full 1024/512", here it means "fill nothing".
  // Height is masked to 9 bits (psx-spx, Fill Rectangle in VRAM).
  //
  // Treating a zero height as 512 is what erased the game's texture pages: the
  // per-frame clear at (0,12)/(512,12) became 512 rows tall, wrapped past the
  // bottom of VRAM through the `% VRAM_HEIGHT` below, and wiped y=384..511 --
  // exactly where the two 256x128 texture pages are uploaded. Sprites then
  // sampled transparent texels and drew nothing.
  // Deviation left in place: a console also starts at a multiple of 16 and
  // rounds the width up to one. Our ClearImage (psyq_libgpu.cpp) fills any
  // width with this command, where PsyQ draws a rectangle, so it would then
  // clear too much.
  uint32_t w = size & 0x3FF;
  uint32_t h = (size >> 16) & 0x1FF;
  if (w == 0 || h == 0) {
    ps1::metrics::count("fill_rect_zero");
    return;
  }

  static int fillCount = 0;
  if (++fillCount <= 10)
    fmt::print(stderr, "[GPU] FillRect #{} (sample, first 10): color=0x{:06X} pos=({},{}) size={}x{}\n",
               fillCount, color, x, y, w, h);
  ps1::metrics::count("fill_rect");

  // Convert 24-bit RGB to 15-bit
  uint16_t r5 = (color & 0xFF) >> 3;
  uint16_t g5 = ((color >> 8) & 0xFF) >> 3;
  uint16_t b5 = ((color >> 16) & 0xFF) >> 3;
  uint16_t a1 = 0; // Fill commands don't set the mask bit usually

  Color16 c16;
  c16.raw = r5 | (g5 << 5) | (b5 << 10) | (a1 << 15);

  // PS1_PGXP_PROBE=1 (diagnostic, N x only): a frame clear (a fill of at
  // least 256x200) paints the shadow magenta and keeps it current, so a
  // sample no polygon covers afterwards shows magenta in the N x picture:
  // the cracks tools/pgxp_holes.py counts. VRAM is unchanged.
  static const bool probe = [] {
    const char *e = std::getenv("PS1_PGXP_PROBE");
    return e && *e && *e != '0';
  }();
  const bool probeFill = probe && hrScale_ > 1 && w >= 256 && h >= 200;
  if (probeFill)
    shadowJoin();
  for (uint32_t dy = 0; dy < h; ++dy) {
    for (uint32_t dx = 0; dx < w; ++dx) {
      uint32_t px = (x + dx) % VRAM_WIDTH;
      uint32_t py = (y + dy) % VRAM_HEIGHT;
      vram_[py * VRAM_WIDTH + px] = c16;
      if (probeFill) {
        const uint32_t idx = py * VRAM_WIDTH + px;
        if (grOn_)
          grMarkDirty(idx);
        materializeHiRes(idx);
        const size_t hw = static_cast<size_t>(VRAM_WIDTH) * hrScale_;
        for (int j = 0; j < hrScale_; ++j)
          std::fill_n(hrVram_.begin() + (py * hrScale_ + j) * hw + px * hrScale_, hrScale_,
                      Color16{0x7C1F});
      } else {
        forgetHiRes(py * VRAM_WIDTH + px);
      }
      if (trueColor_) { // the fill colour at 8 bits
        hiRgb_[py * VRAM_WIDTH + px] = color;
        hiTag_[py * VRAM_WIDTH + px] = c16.raw;
      }
    }
  }
  if (probeFill && sq_)
    shadowResync(); // the worker's VRAM follows the write above
  if (wideActive())
    // (PS1_PGXP_PROBE: the wide buffers' frame clear is magenta too, so the
    // wide picture's cracks show; VRAM is unchanged.)
    wideFill(static_cast<int>(x), static_cast<int>(y), static_cast<int>(w), static_cast<int>(h),
             probeFill ? Color16{0x7C1F} : c16);
  // A fill is no texture: the sources under it (and its wrapped parts) go.
  for (int wy : {static_cast<int>(y), static_cast<int>(y) - static_cast<int>(VRAM_HEIGHT)})
    for (int wx : {static_cast<int>(x), static_cast<int>(x) - static_cast<int>(VRAM_WIDTH)})
      texSrc_.invalidate(wx, wy, static_cast<int>(w), static_cast<int>(h));
}

namespace {
// The size word of the A0h, 80h and C0h transfers: cut to 10 and 9 bits, with
// 0 meaning all 1024 or 512 (psx-spx, "Masking for COPY Commands parameters").
uint32_t transferWidth(uint32_t size) { return ((size - 1) & 0x3FF) + 1; }
uint32_t transferHeight(uint32_t size) { return (((size >> 16) - 1) & 0x1FF) + 1; }
} // namespace

void GPU::executeCPUToVRAM() {
  uint32_t pos = commandQueue_[1];
  uint32_t size = commandQueue_[2];

  static int cpuVramCount = 0;
  if (++cpuVramCount <= 20) {
    fmt::print(stderr, "[GPU] CPU->VRAM #{} (sample, first 20): dest=({},{}) size={}x{} (opcode=0x{:02X})\n",
               cpuVramCount, pos & 0x3FF, (pos >> 16) & 0x1FF,
               size & 0xFFFF, (size >> 16) & 0xFFFF,
               commandQueue_[0] >> 24);
  }
  ps1::metrics::count("cpu_to_vram");

  vramTransfer_.destX = pos & 0x3FF;
  vramTransfer_.destY = (pos >> 16) & 0x1FF;

  const uint32_t w = transferWidth(size), h = transferHeight(size);

  vramTransfer_.width = w;
  vramTransfer_.height = h;

  vramTransfer_.currX = vramTransfer_.destX;
  vramTransfer_.currY = vramTransfer_.destY;

  uint32_t pixels = w * h;
  vramTransfer_.transferWordsRemaining = (pixels + 1) / 2;
  vramTransfer_.isWritingToVRAM = true;
  texUpload_.clear();
  if (w <= VRAM_WIDTH && h <= VRAM_HEIGHT) // else: no buffer (the key hashes VRAM)
    texUpload_.reserve(pixels + 1);
}

void GPU::executeCopyVRAM() {
  uint32_t srcPos = commandQueue_[1];
  uint32_t dstPos = commandQueue_[2];
  uint32_t size = commandQueue_[3];

  uint32_t sx = srcPos & 0x3FF;
  uint32_t sy = (srcPos >> 16) & 0x1FF;
  uint32_t dx = dstPos & 0x3FF;
  uint32_t dy = (dstPos >> 16) & 0x1FF;

  const uint32_t w = transferWidth(size), h = transferHeight(size);

  // Rows go top to bottom, pixels from the right when the destination is to
  // the right of the source: so an overlapping copy moves a row whole, but
  // smears downwards. ps1-tests' gpu/vram-to-vram-overlap, on every pixel (a
  // copy across VRAM's edge isn't covered).
  const bool fromRight = sx < dx;
  for (uint32_t py = 0; py < h; ++py) {
    for (uint32_t i = 0; i < w; ++i) {
      const uint32_t px = fromRight ? w - 1 - i : i;
      uint32_t s_idx =
          ((sy + py) % VRAM_HEIGHT) * VRAM_WIDTH + ((sx + px) % VRAM_WIDTH);
      uint32_t d_idx =
          ((dy + py) % VRAM_HEIGHT) * VRAM_WIDTH + ((dx + px) % VRAM_WIDTH);
      if (trueColor_) {
        // The copy keeps the source's 8-bit colour.
        if (maskCheck_ && (vram_[d_idx].raw & 0x8000))
          continue;
        const uint32_t c = hiColor(s_idx);
        const uint16_t word = vram_[s_idx].raw | maskSet_;
        vram_[d_idx].raw = word;
        hiRgb_[d_idx] = c;
        hiTag_[d_idx] = word;
        continue;
      }
      plot(d_idx, vram_[s_idx]); // VRAM-to-VRAM obeys the mask bits
    }
  }
  if (wideActive())
    wideBlit(static_cast<int>(dx), static_cast<int>(dy), static_cast<int>(w),
             static_cast<int>(h));
  // The copy's key: a whole tracked source copied keeps that source's
  // hash (the words as first sent); else the source rect's words, unchanged
  // by the copy unless the two overlap. With mask check on, skipped texels
  // make VRAM differ from both: then the destination's VRAM words.
  const bool srcIn = sx + w <= VRAM_WIDTH && sy + h <= VRAM_HEIGHT;
  const bool apart = sx + w <= dx || dx + w <= sx || sy + h <= dy || dy + h <= sy;
  const bool clean = srcIn && apart && !maskCheck_;
  uint64_t whole = 0;
  bool haveWhole = false;
  if (clean)
    if (const texrep::Tracker::Source *ts =
            texSrc_.find(static_cast<int>(sx), static_cast<int>(sy), static_cast<int>(sx + w - 1),
                         static_cast<int>(sy + h - 1));
        ts && ts->x == static_cast<int>(sx) && ts->y == static_cast<int>(sy) &&
        ts->w == static_cast<int>(w) && ts->h == static_cast<int>(h)) {
      whole = ts->hash;
      haveWhole = true;
    }
  texSource(static_cast<int>(dx), static_cast<int>(dy), static_cast<int>(w),
            static_cast<int>(h),
            clean ? reinterpret_cast<const uint16_t *>(vram_.data()) +
                        static_cast<size_t>(sy) * VRAM_WIDTH + sx
                  : nullptr,
            VRAM_WIDTH, haveWhole ? &whole : nullptr);
}

void GPU::executeVRAMToCPU() {
  uint32_t pos = commandQueue_[1];
  uint32_t size = commandQueue_[2];

  vramTransfer_.srcX = pos & 0x3FF;
  vramTransfer_.srcY = (pos >> 16) & 0x1FF;

  const uint32_t w = transferWidth(size), h = transferHeight(size);

  vramTransfer_.width = w;
  vramTransfer_.height = h;

  vramTransfer_.currX = vramTransfer_.srcX;
  vramTransfer_.currY = vramTransfer_.srcY;

  uint32_t pixels = w * h;
  vramTransfer_.transferWordsRemaining = (pixels + 1) / 2;
  vramTransfer_.isReadingFromVRAM = true;
}

// Gouraud Shading Polygons

void GPU::executeGouraudPoly3() {
  // Word layout: c0+cmd, v0, c1, v1, c2, v2
  Color24 c[3];
  Vertex v[3];
  c[0] = extractColor24(commandQueue_[0]);
  v[0].x = polyCoord(commandQueue_[1] & 0xFFFF) + drawOffsetX_;
  v[0].y = polyCoord(commandQueue_[1] >> 16) + drawOffsetY_;
  c[1] = extractColor24(commandQueue_[2]);
  v[1].x = polyCoord(commandQueue_[3] & 0xFFFF) + drawOffsetX_;
  v[1].y = polyCoord(commandQueue_[3] >> 16) + drawOffsetY_;
  c[2] = extractColor24(commandQueue_[4]);
  v[2].x = polyCoord(commandQueue_[5] & 0xFFFF) + drawOffsetX_;
  v[2].y = polyCoord(commandQueue_[5] >> 16) + drawOffsetY_;

  uint32_t opcode = commandQueue_[0] >> 24;
  bool isBlend = (opcode & 2) != 0;

  rasterizeGouraudTriangle(v[0], v[1], v[2], c[0], c[1], c[2], isBlend);
}

namespace {
struct RowTint {
  std::atomic<bool> on{false};
  int width = 0, n = 0;
  uint32_t from[4] = {}, to[4] = {};
} g_rowTint;

// The `to` colour for `c`, or -1 when `c` isn't a tinted colour.
int64_t rowTintFor(uint32_t c) {
  for (int i = 0; i < g_rowTint.n; ++i)
    if (g_rowTint.from[i] == (c & 0xFFFFFF))
      return g_rowTint.to[i];
  return -1;
}
} // namespace

void setRowTint(bool on, int width, const uint32_t *from, const uint32_t *to, int n) {
  if (on && from && to && n > 0 && n <= 4) {
    g_rowTint.on.store(false);
    g_rowTint.width = width;
    g_rowTint.n = n;
    for (int i = 0; i < n; ++i) {
      g_rowTint.from[i] = from[i] & 0xFFFFFF;
      g_rowTint.to[i] = to[i] & 0xFFFFFF;
    }
  }
  g_rowTint.on.store(on && g_rowTint.n > 0);
}

void GPU::executeGouraudPoly4() {
  // Word layout: c0+cmd, v0, c1, v1, c2, v2, c3, v3
  if (g_rowTint.on.load(std::memory_order_relaxed) &&
      static_cast<int16_t>(commandQueue_[3] & 0xFFFF) -
              static_cast<int16_t>(commandQueue_[1] & 0xFFFF) ==
          g_rowTint.width) {
    int64_t to[4];
    bool all = true;
    for (int i = 0; i < 4 && all; ++i)
      all = (to[i] = rowTintFor(commandQueue_[i * 2])) >= 0;
    if (all)
      for (int i = 0; i < 4; ++i)
        commandQueue_[i * 2] = (commandQueue_[i * 2] & 0xFF000000u) | static_cast<uint32_t>(to[i]);
  }
  Color24 c[4];
  Vertex v[4];
  c[0] = extractColor24(commandQueue_[0]);
  v[0].x = polyCoord(commandQueue_[1] & 0xFFFF) + drawOffsetX_;
  v[0].y = polyCoord(commandQueue_[1] >> 16) + drawOffsetY_;
  c[1] = extractColor24(commandQueue_[2]);
  v[1].x = polyCoord(commandQueue_[3] & 0xFFFF) + drawOffsetX_;
  v[1].y = polyCoord(commandQueue_[3] >> 16) + drawOffsetY_;
  c[2] = extractColor24(commandQueue_[4]);
  v[2].x = polyCoord(commandQueue_[5] & 0xFFFF) + drawOffsetX_;
  v[2].y = polyCoord(commandQueue_[5] >> 16) + drawOffsetY_;
  c[3] = extractColor24(commandQueue_[6]);
  v[3].x = polyCoord(commandQueue_[7] & 0xFFFF) + drawOffsetX_;
  v[3].y = polyCoord(commandQueue_[7] >> 16) + drawOffsetY_;

  uint32_t opcode = commandQueue_[0] >> 24;
  bool isBlend = (opcode & 2) != 0;

  rasterizeGouraudTriangle(v[0], v[1], v[2], c[0], c[1], c[2], isBlend);
  rasterizeGouraudTriangle(v[1], v[2], v[3], c[1], c[2], c[3], isBlend);
}

void GPU::executeGouraudTexturedPoly3() {
  // Word layout: c0+cmd, v0, uv0+clut, c1, v1, uv1+tpage, c2, v2, uv2
  Color24 c[3];
  Vertex v[3];
  TexCoord t[3];
  uint16_t clut, tpage;

  c[0] = extractColor24(commandQueue_[0]);
  v[0].x = polyCoord(commandQueue_[1] & 0xFFFF) + drawOffsetX_;
  v[0].y = polyCoord(commandQueue_[1] >> 16) + drawOffsetY_;
  t[0].u = commandQueue_[2] & 0xFF;
  t[0].v = (commandQueue_[2] >> 8) & 0xFF;
  clut = (commandQueue_[2] >> 16) & 0xFFFF;

  c[1] = extractColor24(commandQueue_[3]);
  v[1].x = polyCoord(commandQueue_[4] & 0xFFFF) + drawOffsetX_;
  v[1].y = polyCoord(commandQueue_[4] >> 16) + drawOffsetY_;
  t[1].u = commandQueue_[5] & 0xFF;
  t[1].v = (commandQueue_[5] >> 8) & 0xFF;
  tpage = (commandQueue_[5] >> 16) & 0xFFFF;

  c[2] = extractColor24(commandQueue_[6]);
  v[2].x = polyCoord(commandQueue_[7] & 0xFFFF) + drawOffsetX_;
  v[2].y = polyCoord(commandQueue_[7] >> 16) + drawOffsetY_;
  t[2].u = commandQueue_[8] & 0xFF;
  t[2].v = (commandQueue_[8] >> 8) & 0xFF;

  uint32_t opcode = commandQueue_[0] >> 24;
  bool isRaw = (opcode & 1) != 0;
  bool isBlend = (opcode & 2) != 0;

  rasterizeGouraudTexturedTriangle(v[0], v[1], v[2], t[0], t[1], t[2], c[0],
                                   c[1], c[2], clut, tpage, isRaw, isBlend);
}

void GPU::executeGouraudTexturedPoly4() {
  ++censusGt4Exec_;
  // Word layout: c0+cmd, v0, uv0+clut, c1, v1, uv1+tpage, c2, v2, uv2, c3,
  // v3, uv3
  Color24 c[4];
  Vertex v[4];
  TexCoord t[4];
  uint16_t clut, tpage;

  c[0] = extractColor24(commandQueue_[0]);
  v[0].x = polyCoord(commandQueue_[1] & 0xFFFF) + drawOffsetX_;
  v[0].y = polyCoord(commandQueue_[1] >> 16) + drawOffsetY_;
  t[0].u = commandQueue_[2] & 0xFF;
  t[0].v = (commandQueue_[2] >> 8) & 0xFF;
  clut = (commandQueue_[2] >> 16) & 0xFFFF;

  c[1] = extractColor24(commandQueue_[3]);
  v[1].x = polyCoord(commandQueue_[4] & 0xFFFF) + drawOffsetX_;
  v[1].y = polyCoord(commandQueue_[4] >> 16) + drawOffsetY_;
  t[1].u = commandQueue_[5] & 0xFF;
  t[1].v = (commandQueue_[5] >> 8) & 0xFF;
  tpage = (commandQueue_[5] >> 16) & 0xFFFF;

  c[2] = extractColor24(commandQueue_[6]);
  v[2].x = polyCoord(commandQueue_[7] & 0xFFFF) + drawOffsetX_;
  v[2].y = polyCoord(commandQueue_[7] >> 16) + drawOffsetY_;
  t[2].u = commandQueue_[8] & 0xFF;
  t[2].v = (commandQueue_[8] >> 8) & 0xFF;

  c[3] = extractColor24(commandQueue_[9]);
  v[3].x = polyCoord(commandQueue_[10] & 0xFFFF) + drawOffsetX_;
  v[3].y = polyCoord(commandQueue_[10] >> 16) + drawOffsetY_;
  t[3].u = commandQueue_[11] & 0xFF;
  t[3].v = (commandQueue_[11] >> 8) & 0xFF;

  uint32_t opcode = commandQueue_[0] >> 24;
  bool isRaw = (opcode & 1) != 0;
  bool isBlend = (opcode & 2) != 0;

  rasterizeGouraudTexturedTriangle(v[0], v[1], v[2], t[0], t[1], t[2], c[0],
                                   c[1], c[2], clut, tpage, isRaw, isBlend);
  rasterizeGouraudTexturedTriangle(v[1], v[2], v[3], t[1], t[2], t[3], c[1],
                                   c[2], c[3], clut, tpage, isRaw, isBlend);
}

void GPU::rasterizeGouraudTriangle(Vertex v0, Vertex v1, Vertex v2, Color24 c0,
                                   Color24 c1, Color24 c2, bool blend) {
  int area = edgeFunction(v0, v1, v2);
  censusTriangle(v0, v1, v2, area == 0);
  if (area == 0 && !(primPrecise_ && shadowActive()))
    return;
  if (polygonTooLarge(v0, v1, v2))
    return;
  const ColorPlane shading(v0, v1, v2, c0, c1, c2);
  if (area < 0) {
    std::swap(v1, v2);
    std::swap(c1, c2);
    area = -area;
  }
  if (shadowActive()) {
    shadowTriangle({{v0, v1, v2}, {}, {c0, c1, c2}, {}, false, true, false, blend, 0, 0});
    if (area == 0)
      return;
    hrRetag_ = !hrWideOnly_;
  }
  RetagGuard retag{hrRetag_};

  int minX = std::max(drawAreaX1_, std::min({v0.x, v1.x, v2.x}));
  int minY = std::max(drawAreaY1_, std::min({v0.y, v1.y, v2.y}));
  int maxX = std::min(drawAreaX2_, std::max({v0.x, v1.x, v2.x}));
  int maxY = std::min(drawAreaY2_, std::max({v0.y, v1.y, v2.y}));

  for (int y = minY; y <= maxY; ++y) {
    for (int x = minX; x <= maxX; ++x) {
      Vertex p{x, y};
      int w0 = edgeFunction(v1, v2, p);
      int w1 = edgeFunction(v2, v0, p);
      int w2 = edgeFunction(v0, v1, p);

      if (insideEdge(w0, v1, v2) && insideEdge(w1, v2, v0) && insideEdge(w2, v0, v1)) {
        const int r = shading.r(x, y);
        const int g = shading.g(x, y);
        const int b = shading.b(x, y);

        uint32_t idx = (y % VRAM_HEIGHT) * VRAM_WIDTH + (x % VRAM_WIDTH);
        if (trueColor_) {
          plotTrue(idx, x, y, r, g, b, true, blend, 0);
          continue;
        }
        Color16 finalColor = shade(r, g, b, x, y, true);

        if (blend) {
          finalColor = applyBlend(finalColor, vram_[idx]);
        }
        plot(idx, finalColor);
      }
    }
  }
}

void GPU::rasterizeGouraudTexturedTriangle(Vertex v0, Vertex v1, Vertex v2,
                                           TexCoord t0, TexCoord t1,
                                           TexCoord t2, Color24 c0, Color24 c1,
                                           Color24 c2, uint16_t clut,
                                           uint16_t tpage, bool isRaw,
                                           bool blend) {
  // The Texpage attribute sets the draw mode (semi-transparency included) as
  // GP0(E1h) does, even if the polygon is then culled.
  setTexpage(tpage);
  int area = edgeFunction(v0, v1, v2);
  censusTriangle(v0, v1, v2, area == 0);
  if (area == 0 && !(primPrecise_ && shadowActive()))
    return;
  if (polygonTooLarge(v0, v1, v2))
    return;
  const TexPlane tex(v0, v1, v2, t0, t1, t2);
  const ColorPlane shading(v0, v1, v2, c0, c1, c2);
  if (area < 0) {
    std::swap(v1, v2);
    std::swap(t1, t2);
    std::swap(c1, c2);
    area = -area;
  }
  texLookup(tpage, clut, std::min({t0.u, t1.u, t2.u}), std::max({t0.u, t1.u, t2.u}),
            std::min({t0.v, t1.v, t2.v}), std::max({t0.v, t1.v, t2.v}));
  if (shadowActive()) {
    shadowTriangle({{v0, v1, v2}, {t0, t1, t2}, {c0, c1, c2}, {}, true, true, isRaw, blend,
                   tpage, clut});
    if (area == 0)
      return;
    hrRetag_ = !hrWideOnly_;
  }
  RetagGuard retag{hrRetag_};

  int minX = std::max(drawAreaX1_, std::min({v0.x, v1.x, v2.x}));
  int minY = std::max(drawAreaY1_, std::min({v0.y, v1.y, v2.y}));
  int maxX = std::min(drawAreaX2_, std::max({v0.x, v1.x, v2.x}));
  int maxY = std::min(drawAreaY2_, std::max({v0.y, v1.y, v2.y}));


  uint32_t tpX = (tpage & 0xF) * 64;
  uint32_t tpY = ((tpage >> 4) & 1) * 256;
  uint32_t depth = (tpage >> 7) & 3;

  uint32_t clutX = (clut & 0x3F) * 16;
  uint32_t clutY = (clut >> 6) & 0x1FF;

  for (int y = minY; y <= maxY; ++y) {
    for (int x = minX; x <= maxX; ++x) {
      Vertex p{x, y};
      int w0 = edgeFunction(v1, v2, p);
      int w1 = edgeFunction(v2, v0, p);
      int w2 = edgeFunction(v0, v1, p);

      if (insideEdge(w0, v1, v2) && insideEdge(w1, v2, v0) && insideEdge(w2, v0, v1)) {
        int u = tex.u(x, y);
        int v = tex.v(x, y);

        // Apply Texture Window
        if (texWindowMaskX_ != 0 || texWindowOffsetX_ != 0) {
          u = (u & ~(texWindowMaskX_)) | (texWindowOffsetX_ & texWindowMaskX_);
        }
        if (texWindowMaskY_ != 0 || texWindowOffsetY_ != 0) {
          v = (v & ~(texWindowMaskY_)) | (texWindowOffsetY_ & texWindowMaskY_);
        }

        // Texture lookup (same as flat-textured)
        Color16 texColor;
        if (depth == 0) { // 4-bit
          uint32_t tx = tpX + (u / 4);
          uint32_t ty = tpY + v;
          uint16_t block =
              vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)].raw;
          uint8_t index = (block >> ((u % 4) * 4)) & 0xF;
          texColor = vram_[(clutY % VRAM_HEIGHT) * VRAM_WIDTH +
                           ((clutX + index) % VRAM_WIDTH)];
        } else if (depth == 1) { // 8-bit
          uint32_t tx = tpX + (u / 2);
          uint32_t ty = tpY + v;
          uint16_t block =
              vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)].raw;
          uint8_t index = (block >> ((u % 2) * 8)) & 0xFF;
          texColor = vram_[(clutY % VRAM_HEIGHT) * VRAM_WIDTH +
                           ((clutX + index) % VRAM_WIDTH)];
        } else { // 15-bit
          uint32_t tx = tpX + u;
          uint32_t ty = tpY + v;
          texColor = vram_[(ty % VRAM_HEIGHT) * VRAM_WIDTH + (tx % VRAM_WIDTH)];
        }

        if (texColor.raw == 0)
          continue; // Transparency

        uint32_t idx = (y % VRAM_HEIGHT) * VRAM_WIDTH + (x % VRAM_WIDTH);

        if (trueColor_) {
          int r = (texColor.raw & 0x1F) << 3, g = ((texColor.raw >> 5) & 0x1F) << 3,
              b = ((texColor.raw >> 10) & 0x1F) << 3;
          if (!isRaw) {
            r = r * shading.r(x, y) / 128;
            g = g * shading.g(x, y) / 128;
            b = b * shading.b(x, y) / 128;
          }
          plotTrue(idx, x, y, r, g, b, !isRaw, blend && (texColor.raw & 0x8000),
                   texColor.raw & 0x8000);
          continue;
        }
        if (isRaw) {
          // Raw textures aren't modulated or dithered, but still blend.
          Color16 finalColor = texColor;
          if (blend && (texColor.raw & 0x8000))
            finalColor = applyBlend(finalColor, vram_[idx]);
          plot(idx, finalColor);
        } else {
          // Modulate texture color with interpolated vertex color
          const int r = shading.r(x, y);
          const int g = shading.g(x, y);
          const int b = shading.b(x, y);

          // Extract texel RGB
          int tR = (texColor.raw & 0x1F) << 3;
          int tG = ((texColor.raw >> 5) & 0x1F) << 3;
          int tB = ((texColor.raw >> 10) & 0x1F) << 3;

          // Modulate: (tex * vertex) / 128; dithered, then cut to 15 bits.
          Color16 finalColor =
              shade((tR * r) / 128, (tG * g) / 128, (tB * b) / 128, x, y, true,
                    texColor.raw & 0x8000);
          if (blend && (texColor.raw & 0x8000)) {
            finalColor = applyBlend(finalColor, vram_[idx]);
          }
          plot(idx, finalColor);
        }
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Widescreen (setWidescreen; docs/notes/hardware-renderer.md, increment 7)

void GPU::setWidescreen(int wideWidth) {
  wsW_ = std::clamp(wideWidth & ~1, 320, 640);
  wsM_ = (wsW_ - 320) / 2;
  // The GTE squeezes screen X by 320 / wideWidth about OFX.
  pillarbox_ = false;
  gtetag::setSqueeze(wsW_ > 320 ? 320 : 1, wsW_ > 320 ? wsW_ : 1);
  std::vector<PacketTag>().swap(packetTags_);
  updateTagging();
  configureWide();
}

void GPU::setPillarbox(bool on) {
  if (wsW_ <= 320 || on == pillarbox_)
    return;
  pillarbox_ = on;
  // The cut: projections from now on are the game's own (4:3) or squeezed.
  // Each 3D vertex remembers which (gtetag), so a frame whose projections
  // straddle the switch still shows right (wideShown).
  gtetag::setSqueeze(on ? 1 : 320, on ? 1 : wsW_);
}

void GPU::setTagOverlay(bool on) {
  tagOverlay_ = on;
  if (on)
    cls_.assign(vram_.size(), uint8_t{0});
  updateTagging();
}

void GPU::updateTagging() {
  // An internal resolution turns the tags on for Clean geometry, which can
  // then be switched at any time (setPreciseGeometry).
  gtetag::setOn(wsW_ > 320 || tagOverlay_ || hrScale_ > 1);
  tagging_ = gtetag::on();
  if (wsW_ > 320 || hrScale_ > 1) {
    if (packetTags_.empty())
      packetTags_.assign(size_t{1} << kPacketTagBits, PacketTag{});
  } else {
    std::vector<PacketTag>().swap(packetTags_);
  }
}

void GPU::configureWide() {
  const size_t size =
      wsW_ > 320 ? static_cast<size_t>(wsW_) * hrScale_ * kWideRows * hrScale_ : 0;
  for (WideSlot &w : wide_) {
    w.key.store(0, std::memory_order_relaxed);
    w.n3d.store(0, std::memory_order_relaxed);
    w.ncopy.store(0, std::memory_order_relaxed);
    w.p43.store(false, std::memory_order_relaxed);
    w.shown = false;
    w.cleared = false;
    w.wasWide = false;
    w.hold.store(0, std::memory_order_relaxed);
    w.pix.assign(size, Color16{0});
    if (!size)
      w.pix.shrink_to_fit();
  }
  curSlot_ = -2;
  std::lock_guard<std::mutex> lock(displayMutex_);
  displayHi_.reset();
}

// The battle targeting sphere is a set of short 0x42 line segments, green
// (R == B, G >= 3 R, brightening along the arc). One end of a segment is a
// GTE output; the other is a point the game steps or interpolates off it
// (it is a pixel or a few away), so classify() calls the line 2D and the
// sphere was drawn squeezed in the wide picture (a never-stretch violation).
// The other end is linear in the GTE's squeezed X, so it is unsqueezed about
// the matched end. Only this colour signature gets the one-end rule: a 3D scene
// covers most screen positions, so one matching end alone would catch HUD
// lines by chance.
void GPU::lineNeighbour(uint32_t opcode, uint32_t cmdWord, const uint32_t *words) {
  if (prim3D_ || opcode != 0x42 || !tagging_ || wsW_ <= 320 ||
      gtetag::g_squeezeNum == gtetag::g_squeezeDen)
    return;
  const uint32_t r = cmdWord & 0xFF, g = (cmdWord >> 8) & 0xFF, b = (cmdWord >> 16) & 0xFF;
  if (r != b || g < 3 * r || g == 0)
    return;
  int32_t ox[2] = {};
  bool hit[2] = {}, sq[2] = {};
  for (int i = 0; i < 2; ++i)
    hit[i] = gtetag::lookup(words[i], ox[i], &sq[i]);
  if (hit[0] == hit[1])
    return;
  const int miss = hit[0] ? 1 : 0, ok = 1 - miss;
  if (!sq[ok])
    return;
  const int x = (static_cast<int16_t>(words[miss] & 0xFFFF) << 21) >> 21;
  // Relative to the matched end: the squeeze is linear in X, so the distance
  // between two points scales by den / num whatever OFX is.
  const int xo = (static_cast<int16_t>(words[ok] & 0xFFFF) << 21) >> 21;
  ox[miss] = ox[ok] + (x - xo) * gtetag::g_squeezeDen / gtetag::g_squeezeNum;
  prim3D_ = true;
  primSqueezed_ = true;
  wideMapN_ = 0;
  for (int i = 0; i < 2; ++i) {
    const int xi = (static_cast<int16_t>(words[i] & 0xFFFF) << 21) >> 21;
    const int yi = (static_cast<int16_t>(words[i] >> 16) << 21) >> 21;
    wideMap_[wideMapN_++] = {xi + drawOffsetX_, yi + drawOffsetY_, ox[i] + drawOffsetX_};
  }
  primClass_ = 2;
  ++sphereSpans_;
}

void GPU::classify(const uint32_t *words, int count, bool sext11, uint32_t addr) {
  prim3D_ = count > 0;
  primSqueezed_ = primPrecise_ = false;
  wideMapN_ = precMapN_ = 0;
  primSprite_ = false;
  primX0_ = primY0_ = 1 << 20;
  primX1_ = primY1_ = -(1 << 20);
  for (int i = 0; i < count; ++i) {
    const uint32_t w = words[i];
    int x = static_cast<int16_t>(w & 0xFFFF), y = static_cast<int16_t>(w >> 16);
    if (sext11) {
      x = (x << 21) >> 21;
      y = (y << 21) >> 21;
    }
    x += drawOffsetX_;
    y += drawOffsetY_;
    primX0_ = std::min(primX0_, x);
    primX1_ = std::max(primX1_, x);
    primY0_ = std::min(primY0_, y);
    primY1_ = std::max(primY1_, y);
    int32_t ox = 0;
    bool squeezed = false;
    if (prim3D_ && gtetag::lookup(w, ox, &squeezed)) {
      wideMap_[wideMapN_++] = {x, y, ox + drawOffsetX_};
      primSqueezed_ = primSqueezed_ || squeezed;
    } else {
      prim3D_ = false;
    }
  }
  if (!prim3D_) {
    wideMapN_ = 0;
    primSqueezed_ = false;
  }
  // Clean geometry: a polygon whose every vertex has its sub-pixel data. The
  // word must be the GTE's own (a copy masked to 11 bits draws in the same
  // place but carries no sub-pixel data, so it is left out).
  const bool pgxp = count >= 3 && pgxp_.load(std::memory_order_relaxed);
  auto exactWord = [](uint32_t w) {
    const int x = static_cast<int16_t>(w & 0xFFFF), y = static_cast<int16_t>(w >> 16);
    return x == ((x << 21) >> 21) && y == ((y << 21) >> 21);
  };
  // A vertex without it (an ambiguous or saturated word) keeps its whole
  // pixel and the polygon its affine UV, but the others stay sub-pixel:
  // every polygon then draws a vertex word at the same place, so neighbours
  // that share it meet without a gap (precMap_ holds every vertex; z == 0
  // for one without data).
  // An ambiguous word with two points (a far and a near surface on that
  // whole pixel) takes the one nearer in depth to the polygon's vertices
  // that have a single point; with none of those it has no data. (So two
  // neighbours can still draw such a word at different places, up to a
  // pixel apart: one with a single-point vertex, one without.)
  int nPrecise = 0;
  if (prim3D_ && pgxp) {
    gtetag::Precise cand[4][2];
    int32_t candOx[4][2] = {};
    int nCand[4] = {};
    for (int i = 0; i < count; ++i)
      nCand[i] = exactWord(words[i]) ? gtetag::lookupCandidates(words[i], candOx[i], cand[i]) : 0;
    auto relDiff = [](uint16_t a, uint16_t b) {
      return static_cast<float>(std::abs(static_cast<int>(a) - static_cast<int>(b))) /
             static_cast<float>(std::max(a, b));
    };
    for (int i = 0; i < count; ++i) {
      gtetag::Precise p;
      if (nCand[i] == 1) {
        p = cand[i][0];
      } else if (nCand[i] == 2) {
        float best[2] = {2.f, 2.f};
        for (int j = 0; j < count; ++j)
          if (nCand[j] == 1)
            for (int k = 0; k < 2; ++k)
              best[k] = std::min(best[k], relDiff(cand[i][k].z, cand[j][0].z));
        if (best[0] < 2.f) {
          const int k = best[1] < best[0] ? 1 : 0;
          p = cand[i][k];
          // (the wide pass: the chosen point's unsqueezed X, whole part too)
          if (i < wideMapN_)
            wideMap_[i].ox = candOx[i][k] + drawOffsetX_;
        }
      }
      if (p.z)
        ++nPrecise;
      precMap_[precMapN_++] = {polyCoord(words[i] & 0xFFFF) + drawOffsetX_,
                               polyCoord(words[i] >> 16) + drawOffsetY_, p};
    }
    // PS1_PGXP_LEGACY=1 (diagnostic, A/B against increment 1): all vertices
    // with a single point or the whole polygon whole-pixel.
    static const bool legacy = [] {
      const char *e = std::getenv("PS1_PGXP_LEGACY");
      return e && *e && *e != '0';
    }();
    bool single = true;
    for (int i = 0; i < count; ++i)
      single = single && nCand[i] == 1;
    primPrecise_ = legacy ? single : nPrecise > 0;
    if (!primPrecise_)
      precMapN_ = 0;
  }
  if (hrTiming_ && count >= 3 && prim3D_) {
    hrPolys3D_.fetch_add(1, std::memory_order_relaxed);
    if (nPrecise == count)
      hrPolysPrecise_.fetch_add(1, std::memory_order_relaxed);
    else if (nPrecise > 0)
      hrPolysMixed_.fetch_add(1, std::memory_order_relaxed);
  }
  // packetTags_: remember a 3D polygon by its address; a polygon drawn again
  // from the same packet, unchanged, after its tags aged out is still 3D.
  if (addr && count > 0 && count <= 4 && !packetTags_.empty()) {
    PacketTag &e = packetTags_[((addr >> 2) * 0x9E3779B1u) >> (32 - kPacketTagBits)];
    if (prim3D_) {
      e.addr = addr;
      e.n = static_cast<uint8_t>(count);
      e.squeezed = primSqueezed_;
      for (int i = 0; i < count; ++i) {
        e.words[i] = words[i];
        e.orig[i] = wideMap_[i].ox - drawOffsetX_;
      }
      e.hasP = primPrecise_;
      for (int i = 0; i < precMapN_; ++i)
        e.p[i] = precMap_[i].p;
    } else if (e.addr == addr && e.n == count &&
               std::equal(words, words + count, e.words)) {
      prim3D_ = true;
      primSqueezed_ = e.squeezed;
      wideMapN_ = 0;
      for (int i = 0; i < count; ++i) {
        int x = static_cast<int16_t>(words[i] & 0xFFFF), y = static_cast<int16_t>(words[i] >> 16);
        wideMap_[wideMapN_++] = {x + drawOffsetX_, y + drawOffsetY_, e.orig[i] + drawOffsetX_};
      }
      if (e.hasP && pgxp) {
        primPrecise_ = true;
        for (int i = 0; i < count; ++i)
          precMap_[precMapN_++] = {wideMap_[i].x, wideMap_[i].y, e.p[i]};
      }
    }
  }
  primClass_ = prim3D_ ? 2 : 1;
}

int GPU::currentSlot() {
  if (curSlot_ != -2)
    return curSlot_;
  curSlot_ = -1;
  // Slots can overlap (a stale buffer origin, e.g. (512,16) from a load
  // screen, covers the right half of the field's (320,0) buffer). A draw
  // area inside several picks, in order: the slot whose origin it starts
  // at (a whole buffer), the slot the last whole-buffer draw area went to
  // (a window in the frame being drawn: the minimap), the one shown last.
  int rank = -1;
  for (int i = 0; i < kWideSlots; ++i) {
    const uint32_t k = wide_[i].key.load(std::memory_order_relaxed);
    if (!k)
      continue;
    const int ax = static_cast<int>(k & 0x3FF), ay = static_cast<int>((k >> 16) & 0x1FF);
    if (!(drawAreaX1_ >= ax && drawAreaX1_ < ax + 320 && drawAreaY1_ >= ay &&
          drawAreaY1_ < ay + kWideRows))
      continue;
    const int r = (drawAreaX1_ == ax && drawAreaY1_ == ay) ? 2 : i == wholeSlot_ ? 1 : 0;
    if (r > rank || (r == rank && wide_[i].used > wide_[curSlot_].used)) {
      rank = r;
      curSlot_ = i;
    }
  }
  if (curSlot_ >= 0 && !partialArea(curSlot_)) {
    wholeSlot_ = curSlot_;
  } else if (curSlot_ >= 0) {
    winX1_ = drawAreaX1_;
    winY1_ = drawAreaY1_;
    winX2_ = drawAreaX2_;
    winY2_ = drawAreaY2_;
  }
  // A whole 320-wide buffer drawn before the display has shown it (the
  // first frame into each buffer): its slot starts now, so that frame is
  // wide too (onDisplayArea then finds it).
  if (curSlot_ < 0 && drawAreaX2_ - drawAreaX1_ == 319 && drawAreaY2_ >= drawAreaY1_ &&
      drawAreaY2_ - drawAreaY1_ < kWideRows && drawAreaX1_ % 64 == 0) {
    curSlot_ = allocSlot(0x80000000u | (static_cast<uint32_t>(drawAreaY1_) << 16) |
                         static_cast<uint32_t>(drawAreaX1_));
    wholeSlot_ = curSlot_;
  }
  return curSlot_;
}

GPU::RasterTarget GPU::wideTarget(int slot) const {
  const WideSlot &w = wide_[slot];
  const uint32_t k = w.key.load(std::memory_order_relaxed);
  const int ax = static_cast<int>(k & 0x3FF), ay = static_cast<int>((k >> 16) & 0x1FF);
  const int n = hrScale_, W = wsW_ * n, H = kWideRows * n;
  RasterTarget t{const_cast<Color16 *>(w.pix.data()), static_cast<size_t>(W),
                 static_cast<size_t>(H), 0, 0, W - 1, H - 1, false, ax - wsM_, ay};
  // A draw area across the whole buffer clips at the wide edges; a smaller
  // one (a window, a minimap) where it is in the 4:3 picture.
  if (!(drawAreaX1_ <= ax && drawAreaX2_ >= ax + 319)) {
    const int sh = hudShift(slot, drawAreaX1_, drawAreaY1_, drawAreaX2_, drawAreaY2_);
    t.clipX0 = std::max(0, (drawAreaX1_ - ax + wsM_ + sh) * n);
    t.clipX1 = std::min(W - 1, (drawAreaX2_ - ax + wsM_ + sh) * n + n - 1);
  }
  t.clipY0 = std::max(0, (drawAreaY1_ - ay) * n);
  t.clipY1 = std::min(H - 1, (drawAreaY2_ - ay) * n + n - 1);
  return t;
}

int GPU::hudShift(int slot, int x0, int y0, int x1, int y1, bool corners) const {
  // Vagrant Story's HUD corners in the 320x224 picture (docs/notes/
  // hardware-renderer.md, "HUD anchoring"): a 2D piece whose centre lies in
  // one moves out by the margin, so it keeps its padding from the picture's
  // edge; anything as wide as half the screen, or elsewhere, stays centred.
  const uint32_t k = wide_[slot].key.load(std::memory_order_relaxed);
  const int ax = static_cast<int>(k & 0x3FF), ay = static_cast<int>((k >> 16) & 0x1FF);
  if (x1 - x0 >= 160 || pillarbox_) // a full-screen menu shows its own 4:3
    return 0;
  // A cinematic has no HUD: the 2D pieces near its top corners are the
  // backdrop's (the sky's mosaic of 32 px tiles), and moving them apart left
  // black holes between the tiles (docs/notes/widescreen-cutscenes.md, D1).
  if (cutscene_.load(std::memory_order_relaxed))
    return 0;
  const int cx = (x0 + x1) / 2 - ax, cy = (y0 + y1) / 2 - ay;
  // HP / MP / RISK (rows 11-30, left); the mode label BATTLE MODE / MENU /
  // COMMAND (rows 9-16, right). The COMMAND menu's entries start at row 21
  // on the right and stay centred with the rest of the menu.
  if (cx < 160 && cy < 34)
    return -wsM_;
  if (cx >= 160 && cy < 20)
    return wsM_;
  if (!corners)
    return 0;
  // A menu row's bar (vs_battle_renderMenuItem: a 126 x 12 gouraud quad; a
  // scrollable row: 126-wide lines) is no minimap piece, however low its row:
  // with a main-game row list COMMAND's SETTINGS is at y 146, and its bar
  // moved out while its label and shadow (sprites) stayed.
  if (x1 - x0 >= 112 && y1 - y0 <= 12) // (the minimap frame is 98 wide)
    return 0;
  if (cy >= 140 && cx >= 200) // the minimap, the bottom-right corner
    return wsM_;
  if (cy >= 190 && cx < 80) // Ashley's silhouette (not CAUTION, in its box)
    return -wsM_;
  return 0;
}

bool GPU::partialArea(int slot) const {
  const int ax = static_cast<int>(wide_[slot].key.load(std::memory_order_relaxed) & 0x3FF);
  return !(drawAreaX1_ <= ax && drawAreaX2_ >= ax + 319);
}

int GPU::primShift(int slot) const {
  // A window (a draw area smaller than the screen, e.g. the minimap) moves
  // as one piece, its 3D too.
  if (partialArea(slot))
    return hudShift(slot, drawAreaX1_, drawAreaY1_, drawAreaX2_, drawAreaY2_);
  return prim3D_ ? 0 : hudShift(slot, primX0_, primY0_, primX1_, primY1_, !primSprite_);
}

void GPU::markCleared(int slot) {
  // An offscreen buffer's wide picture counts from its last full clear: its
  // 3D and copies before it are gone.
  WideSlot &w = wide_[slot];
  w.cleared = true;
  if (!w.shown) {
    w.n3d.store(0, std::memory_order_relaxed);
    w.ncopy.store(0, std::memory_order_relaxed);
  }
}

bool GPU::fullWidth2D(int slot) const {
  // Vagrant Story's backdrops are a 2D quad over the whole screen with a
  // 2x2 texel patch (the sky colour, Snowfly Forest's fog colour), drawn
  // before the room; the fades and the glow buffer's clear are flat. At 4:3
  // position the wide margins would keep stale pictures. Only primitives
  // that look the same at any width (flat, gouraud, or a tiny texture
  // patch: see wideTriangle) are widened, so nothing is stretched.
  if (prim3D_ || partialArea(slot))
    return false;
  const int ax = static_cast<int>(wide_[slot].key.load(std::memory_order_relaxed) & 0x3FF);
  return primX0_ <= ax && primX1_ >= ax + 320; // (a polygon's right edge is exclusive)
}

int GPU::layerX(int slot, int x) const {
  const int ax = static_cast<int>(wide_[slot].key.load(std::memory_order_relaxed) & 0x3FF);
  const int64_t rel = x - ax - 160;
  return wsW_ / 2 + static_cast<int>(rel * wsW_ / 320);
}

int GPU::wideX(int slot, int x, int y) const {
  const int ax = static_cast<int>(wide_[slot].key.load(std::memory_order_relaxed) & 0x3FF);
  const int shift = primShift(slot);
  if (prim3D_)
    for (int i = 0; i < wideMapN_; ++i)
      if (wideMap_[i].x == x && wideMap_[i].y == y)
        return wideMap_[i].ox - ax + wsM_ + shift;
  return x - ax + wsM_ + shift;
}

void GPU::onDisplayArea(uint32_t oldX, uint32_t oldY) {
  const uint32_t newKey = 0x80000000u | (displayVRAMYStart_ << 16) | displayVRAMXStart_;
  const uint32_t oldKey = 0x80000000u | (oldY << 16) | oldX;
  int found = -1;
  for (int i = 0; i < kWideSlots; ++i) {
    const uint32_t k = wide_[i].key.load(std::memory_order_relaxed);
    // The buffer just hidden is drawn again from now on: its next frame
    // counts its own 3D.
    if (k == oldKey && oldKey != newKey) {
      wide_[i].wasWide = slotWide(i);
      wide_[i].n3d.store(0, std::memory_order_relaxed);
      wide_[i].ncopy.store(0, std::memory_order_relaxed);
      wide_[i].hold.store(0, std::memory_order_relaxed);
    }
    if (k == newKey)
      found = i;
  }
  if (oldKey != newKey)
    sinceFlip_.store(0, std::memory_order_relaxed);
  if (found < 0) // a new buffer
    found = allocSlot(newKey);
  wide_[found].used = ++wideClock_;
  snowPrev_[found] = snowRects_[found]; // the frame just drawn into it
  snowRects_[found] = 0;
  wide_[found].shown = true;
}

int GPU::allocSlot(uint32_t key) {
  int found = 0; // a free slot, else the least recently shown one
  for (int i = 1; i < kWideSlots; ++i) {
    const bool freeI = wide_[i].key.load(std::memory_order_relaxed) == 0;
    const bool freeF = wide_[found].key.load(std::memory_order_relaxed) == 0;
    if (freeI != freeF ? freeI : wide_[i].used < wide_[found].used)
      found = i;
  }
  WideSlot &w = wide_[found];
  w.key.store(0, std::memory_order_relaxed);
  w.n3d.store(0, std::memory_order_relaxed);
  w.ncopy.store(0, std::memory_order_relaxed);
  w.p43.store(false, std::memory_order_relaxed);
  w.shown = false;
  w.cleared = false;
  w.used = 0;
  w.hold.store(0, std::memory_order_relaxed);
  w.wasWide = false;
  snowRects_[found] = snowPrev_[found] = 0;
  if (wholeSlot_ == found)
    wholeSlot_ = -1;
  if (grOn_) {
    GrRect r;
    r.w = wsW_;
    r.h = kWideRows;
    r.masked = false;
    grWideRect(found, r, 0, 0, wsW_ * hrScale_ - 1, kWideRows * hrScale_ - 1);
  } else {
    std::fill(w.pix.begin(), w.pix.end(), Color16{0});
  }
  w.key.store(key, std::memory_order_relaxed);
  curSlot_ = -2;
  return found;
}

void GPU::wideTriangle(const HiResTri &tri) {
  const int s = currentSlot();
  if (s < 0)
    return;
  wide_[s].p43.store(pillarbox_, std::memory_order_relaxed);
  const int ay = static_cast<int>((wide_[s].key.load(std::memory_order_relaxed) >> 16) & 0x1FF);
  HiResTri t = tri;
  // A full-screen 2D layer covers the margins too, if widening can't show:
  // untextured, or a texture patch at most 4 texels across.
  bool layer = fullWidth2D(s);
  if (layer && tri.textured) {
    const int u0 = std::min({tri.t[0].u, tri.t[1].u, tri.t[2].u});
    const int u1 = std::max({tri.t[0].u, tri.t[1].u, tri.t[2].u});
    layer = u1 - u0 <= 4;
  }
  for (int i = 0; i < 3; ++i)
    t.v[i] = {layer ? layerX(s, tri.v[i].x) : wideX(s, tri.v[i].x, tri.v[i].y),
              tri.v[i].y - ay};
  // Clean geometry: the unsqueezed X's whole part is wideX's.
  if (t.precise && (layer || !prim3D_))
    t.precise = t.persp = false;
  if (t.precise)
    for (int i = 0; i < 3; ++i) {
      t.px[i] = t.v[i].x * 65536 + tri.fox[i];
      t.py[i] = tri.py[i] - ay * 65536;
    }
  if (layer && !tri.blend && primY0_ <= ay && primY1_ >= ay + 224)
    markCleared(s);
  // (The unsqueezed X keeps the winding; rounding could only flatten it.)
  const int64_t area = static_cast<int64_t>(t.v[2].x - t.v[0].x) * (t.v[1].y - t.v[0].y) -
                       static_cast<int64_t>(t.v[2].y - t.v[0].y) * (t.v[1].x - t.v[0].x);
  if (area < 0)
    swapWinding(t);
  if (grOn_)
    grWideTriangle(s, t, wideTarget(s));
  else
    rasterShadow(t, wideTarget(s), liveEnv());
  if (prim3D_ && primSqueezed_)
    wide_[s].n3d.fetch_add(1, std::memory_order_relaxed);
}

namespace {
// A 15-bit colour as GrRect's 8-bit channels (packed back exactly).
uint32_t wordChannels(Color16 c) {
  return (c.raw & 0x1Fu) << 3 | ((c.raw >> 5) & 0x1Fu) << 11 | ((c.raw >> 10) & 0x1Fu) << 19;
}
} // namespace

void GPU::wideBlock(const RasterTarget &t, int X, int Y, Color16 fg, bool blend) {
  const int n = hrScale_;
  if (X * n < t.clipX0 || X * n > t.clipX1 || Y * n < t.clipY0 || Y * n > t.clipY1)
    return;
  for (int j = 0; j < n; ++j) {
    Color16 *row =
        t.pix + static_cast<size_t>(Y * n + j) * t.stride + static_cast<size_t>(X) * n;
    for (int k = 0; k < n; ++k) {
      Color16 &d = row[k];
      if (maskCheck_ && (d.raw & 0x8000))
        continue;
      Color16 o = blend ? applyBlend(fg, d) : fg;
      o.raw |= maskSet_;
      d = o;
    }
  }
}

void GPU::wideRect(const Vertex &v, int w, int h, bool textured, bool blend, bool raw,
                   Color16 flat, int cR, int cG, int cB, int uBase, int vBase, uint16_t clut) {
  grSync();
  const int s = currentSlot();
  if (s < 0)
    return;
  wide_[s].p43.store(pillarbox_, std::memory_order_relaxed);
  if (textured && wideFramebufferRect(s, v, w, h, blend, raw, cR, cG, cB, uBase, vBase))
    return;
  const RasterTarget t = wideTarget(s);
  // A flat rectangle of 1x pixels at wide column X, slot row Y.
  auto flatRect = [&](int X, int Y, int rw, int rh) {
    if (grOn_) {
      GrRect r;
      r.x = X;
      r.y = Y;
      r.w = rw;
      r.h = rh;
      r.colour = wordChannels(flat);
      r.blend = blend;
      grWideRect(s, r, t.clipX0, t.clipY0, t.clipX1, t.clipY1);
      return;
    }
    for (int dy = 0; dy < rh; ++dy)
      for (int dx = 0; dx < rw; ++dx)
        wideBlock(t, X + dx, Y + dy, flat, blend);
  };
  // Text skips the bottom corners (hudShift), but a tiny flat rectangle
  // inside the last window (a draw area smaller than the screen) is that
  // window's own: Ashley's "+" marker (two 1x3 / 3x1 GP0 60 rectangles
  // drawn after the minimap's draw area is reset to the screen) moves with
  // the minimap.
  primSprite_ = textured || w > 4 || h > 4 || v.x < winX1_ || v.x + w - 1 > winX2_ ||
                v.y < winY1_ || v.y + h - 1 > winY2_;
  primX0_ = v.x;
  primY0_ = v.y;
  primX1_ = v.x + w - 1;
  primY1_ = v.y + h - 1;
  const int ax = static_cast<int>(wide_[s].key.load(std::memory_order_relaxed) & 0x3FF);
  if (!textured && !partialArea(s) && v.x <= ax && v.x + w >= ax + 320) {
    // A flat rectangle across the whole picture (a fade, the glow buffer's
    // clear) covers the margins too.
    const int X0 = layerX(s, v.x), X1 = layerX(s, v.x + w), Y0 = v.y - t.dOffY;
    flatRect(X0, Y0, X1 - X0, h);
    if (!blend && v.y <= t.dOffY && v.y + h >= t.dOffY + 224)
      markCleared(s);
    return;
  }
  // Falling snow (Snowfly Forest): 1x1 / 2x2 translucent flat rectangles the
  // game spawns across the 4:3 picture's 320 columns only, so the wide margins
  // stayed empty (and the HUD-corner shift pushed the top rows' flakes apart).
  // When a frame of this buffer drew a snowfall's worth of them (kSnowMin; a
  // spark or a glint is a few), they keep their 4:3 place, and one in the
  // outer wsM_ columns of an edge is repeated one picture width over, in the
  // opposite margin: the pattern wraps at the same density and size (nothing
  // is stretched). Rectangles in the last window (the minimap's markers,
  // primSprite_ false) or in a HUD corner zone (hudShift) keep the old path.
  constexpr int kSnowMin = 24;
  if (edgeWrap_ && !textured && blend && w <= 2 && h <= 2 && wsM_ > 0 && !pillarbox_ &&
      primSprite_ && !partialArea(s) && hudShift(s, v.x, v.y, v.x + w, v.y + h) == 0) {
    ++snowRects_[s];
    if (snowPrev_[s] >= kSnowMin) {
      const int rel = v.x - ax, SX = rel + wsM_, SY = v.y - t.dOffY;
      flatRect(SX, SY, w, h);
      int dX = 0;
      if (rel >= 0 && rel < 320) {
        if (rel + w > 320 - wsM_)
          dX = -320; // a flake at the right edge: also in the left margin
        else if (rel < wsM_)
          dX = 320; // at the left edge: also in the right margin
      }
      if (dX) {
        ++edgeWrapped_;
        flatRect(SX + dX, SY, w, h);
      }
      return;
    }
  }
  const int X0 = wideX(s, v.x, v.y), Y0 = v.y - t.dOffY;
  if (textured && texUse_.rep) {
    wideRectRep(t, X0, Y0, w, h, uBase, vBase, blend, raw, cR, cG, cB);
    ++texReplaced_;
    if (prim3D_ && primSqueezed_)
      wide_[s].n3d.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (!textured) {
    flatRect(X0, Y0, w, h);
  } else if (grOn_) {
    GrRect r;
    r.src = GrRect::Texture;
    r.x = X0;
    r.y = Y0;
    r.w = w;
    r.h = h;
    r.colour = static_cast<uint32_t>(cR) | static_cast<uint32_t>(cG) << 8 |
               static_cast<uint32_t>(cB) << 16;
    r.blend = blend;
    r.raw = raw;
    r.u = uBase & 0xFF;
    r.v = vBase & 0xFF;
    r.clut = clut;
    grWideRect(s, r, t.clipX0, t.clipY0, t.clipX1, t.clipY1);
  } else {
    for (int dy = 0; dy < h; ++dy)
      for (int dx = 0; dx < w; ++dx) { // as executeRect's 1x pass
        const Color16 texel =
            sampleTexel((uBase + dx) & 0xFF, (vBase + dy) & 0xFF, currentTexpage_, clut);
        if (texel.raw == 0)
          continue;
        Color16 c = texel;
        if (!raw) {
          const int mR = std::min((((texel.raw & 0x1F) << 3) * cR) / 128, 255);
          const int mG = std::min(((((texel.raw >> 5) & 0x1F) << 3) * cG) / 128, 255);
          const int mB = std::min(((((texel.raw >> 10) & 0x1F) << 3) * cB) / 128, 255);
          c.raw = static_cast<uint16_t>((mR >> 3) | ((mG >> 3) << 5) | ((mB >> 3) << 10) |
                                        (texel.raw & 0x8000));
        }
        wideBlock(t, X0 + dx, Y0 + dy, c, blend && (texel.raw & 0x8000));
      }
  }
  if (prim3D_ && primSqueezed_)
    wide_[s].n3d.fetch_add(1, std::memory_order_relaxed);
}

void GPU::wideRectRep(const RasterTarget &t, int X0, int Y0, int w, int h, int uBase, int vBase,
                      bool blend, bool raw, int cR, int cG, int cB) {
  // A sprite with a replacement texture (texture_replace.h) in the wide
  // buffer: each 1x texel's N x N block samples the replacement, as
  // shadowSpriteRep does in the N x shadow (same placement as the 1x path).
  const int n = hrScale_;
  RepSampler rs;
  const bool wrapU = uBase + w - 1 > 255, wrapV = vBase + h - 1 > 255;
  rs.init(*texUse_.rep, texUse_.u0, texUse_.v0, wrapU ? 0 : uBase, wrapU ? 255 : uBase + w - 1,
          wrapV ? 0 : vBase, wrapV ? 255 : vBase + h - 1, n, texWindowMaskX_, texWindowOffsetX_,
          texWindowMaskY_, texWindowOffsetY_);
  texRepDrawn();
  for (int dy = 0; dy < h; ++dy) {
    const int Y = Y0 + dy, vi = (vBase + dy) & 0xFF;
    if (Y * n < t.clipY0 || Y * n > t.clipY1)
      continue;
    for (int dx = 0; dx < w; ++dx) {
      const int X = X0 + dx, ui = (uBase + dx) & 0xFF;
      if (X * n < t.clipX0 || X * n > t.clipX1)
        continue;
      for (int j = 0; j < n; ++j) {
        Color16 *row =
            t.pix + static_cast<size_t>(Y * n + j) * t.stride + static_cast<size_t>(X) * n;
        for (int k = 0; k < n; ++k) {
          int r, g, b;
          uint16_t stp;
          if (!rs.sample(ui, k * 65536 / n, vi, j * 65536 / n, r, g, b, stp))
            continue;
          if (!raw) { // rectangles are never dithered
            r = std::min(r * cR / 128, 255);
            g = std::min(g * cG / 128, 255);
            b = std::min(b * cB / 128, 255);
          }
          Color16 o{static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | stp)};
          Color16 &d = row[k];
          if (maskCheck_ && (d.raw & 0x8000))
            continue;
          if (blend && stp)
            o = applyBlend(o, d);
          o.raw |= maskSet_;
          d = o;
        }
      }
    }
  }
}

int GPU::slotHolding(int x, int y, int w, int h) const {
  for (int i = 0; i < kWideSlots; ++i) {
    const uint32_t k = wide_[i].key.load(std::memory_order_relaxed);
    if (!k)
      continue;
    const int ax = static_cast<int>(k & 0x3FF), ay = static_cast<int>((k >> 16) & 0x1FF);
    if (x >= ax && x + w <= ax + 320 && y >= ay && y + h <= ay + kWideRows)
      return i;
  }
  return -1;
}

bool GPU::wideFramebufferRect(int dst, const Vertex &v, int w, int h, bool blend, bool raw,
                              int cR, int cG, int cB, int uBase, int vBase) {
  // The framebuffer as a texture (docs/notes/framebuffer-effects.md): the
  // COMMAND menu's crossfade and the MAP fade redraw a display buffer as
  // 15-bit sprites. Copying the 1x (squeezed) VRAM would put a squeezed
  // picture into the wide one (the map screen's ghosts), so such a sprite
  // samples the source buffer's wide picture instead, margins included where
  // it covers the whole width. No texture window (VS sets one only on
  // fight-room geometry).
  if (((currentTexpage_ >> 7) & 3) != 2 || texWindowMaskX_ || texWindowMaskY_ || w <= 0 ||
      h <= 0)
    return false;
  const int tpX = (currentTexpage_ & 0xF) * 64, tpY = ((currentTexpage_ >> 4) & 1) * 256;
  if (uBase + w > 256 || vBase + h > 256)
    return false; // wraps inside the page: not a plain copy
  const int sx = tpX + uBase, sy = tpY + vBase;
  if (sx + w > static_cast<int>(VRAM_WIDTH) || sy + h > static_cast<int>(VRAM_HEIGHT))
    return false;
  const int src = slotHolding(sx, sy, w, h);
  // A buffer the display has shown, or an offscreen one (the cutscene glow's
  // at (704,256)) once a full-width layer has covered its margins.
  if (src < 0 || !slotWide(src) || !(wide_[src].shown || wide_[src].cleared))
    return false;
  const uint32_t ks = wide_[src].key.load(std::memory_order_relaxed);
  const uint32_t kd = wide_[dst].key.load(std::memory_order_relaxed);
  const int sax = static_cast<int>(ks & 0x3FF), say = static_cast<int>((ks >> 16) & 0x1FF);
  const int dax = static_cast<int>(kd & 0x3FF), day = static_cast<int>((kd >> 16) & 0x1FF);
  const int n = hrScale_, W = wsW_ * n;
  RasterTarget t = wideTarget(dst);
  // Wide columns of the sprite's first texel in each picture; a sprite at
  // both buffers' left (right) edge also covers the left (right) margin.
  const int sc = sx - sax + wsM_, dc = v.x - dax + wsM_;
  // (Within a few pixels: the glow draws its buffer back offset by 2.)
  int from = 0, to = w;
  if (sx == sax && v.x <= dax + 4)
    from = -wsM_;
  if (sx + w == sax + 320 && v.x + w >= dax + 320 - 4)
    to = w + wsM_;
  if (grOn_) {
    // The same clipping as below, as one rectangle.
    const int d0 = std::max({from, -sc, -dc}), d1 = std::min({to, wsW_ - sc, wsW_ - dc});
    const int r0 = std::max(0, day - v.y), r1 = std::min(h, kWideRows + day - v.y);
    if (d0 < d1 && r0 < r1) {
      GrRect r;
      r.src = GrRect::Slot;
      r.slot = src;
      r.x = dc + d0;
      r.y = v.y + r0 - day;
      r.w = d1 - d0;
      r.h = r1 - r0;
      r.u = sc + d0;
      r.v = sy + r0 - say;
      r.colour = static_cast<uint32_t>(cR) | static_cast<uint32_t>(cG) << 8 |
                 static_cast<uint32_t>(cB) << 16;
      r.blend = blend;
      r.raw = raw;
      grWideRect(dst, r, t.clipX0, t.clipY0, t.clipX1, t.clipY1);
    }
    wide_[dst].ncopy.fetch_add(1, std::memory_order_relaxed);
    return true;
  }
  const Color16 *sp = wide_[src].pix.data();
  for (int dy = 0; dy < h; ++dy) {
    const int srow = sy + dy - say, drow = v.y + dy - day;
    if (drow < 0 || drow >= kWideRows)
      continue;
    for (int j = 0; j < n; ++j) {
      const int dY = drow * n + j;
      if (dY < t.clipY0 || dY > t.clipY1)
        continue;
      const Color16 *srcRow = sp + static_cast<size_t>(srow * n + j) * W;
      Color16 *dstRow = t.pix + static_cast<size_t>(dY) * t.stride;
      for (int dx = from; dx < to; ++dx) {
        const int scol = sc + dx, dcol = dc + dx;
        if (scol < 0 || scol >= wsW_ || dcol < 0 || dcol >= wsW_)
          continue;
        for (int k = 0; k < n; ++k) {
          const int dX = dcol * n + k;
          if (dX < t.clipX0 || dX > t.clipX1)
            continue;
          const Color16 texel = srcRow[scol * n + k];
          if (texel.raw == 0)
            continue;
          Color16 c = texel;
          if (!raw) {
            const int mR = std::min((((texel.raw & 0x1F) << 3) * cR) / 128, 255);
            const int mG = std::min(((((texel.raw >> 5) & 0x1F) << 3) * cG) / 128, 255);
            const int mB = std::min(((((texel.raw >> 10) & 0x1F) << 3) * cB) / 128, 255);
            c.raw = static_cast<uint16_t>((mR >> 3) | ((mG >> 3) << 5) | ((mB >> 3) << 10) |
                                          (texel.raw & 0x8000));
          }
          Color16 &d = dstRow[dX];
          if (maskCheck_ && (d.raw & 0x8000))
            continue;
          Color16 o = blend && (texel.raw & 0x8000) ? applyBlend(c, d) : c;
          o.raw |= maskSet_;
          d = o;
        }
      }
    }
  }
  wide_[dst].ncopy.fetch_add(1, std::memory_order_relaxed);
  return true;
}

void GPU::wideLine(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, bool gouraud,
                   bool blend) {
  grSync();
  const int s = currentSlot();
  if (s < 0)
    return;
  wide_[s].p43.store(pillarbox_, std::memory_order_relaxed);
  ++(prim3D_ ? wideLines3D_ : wideLines2D_);
  const RasterTarget t = wideTarget(s);
  const int X0 = wideX(s, x0, y0), X1 = wideX(s, x1, y1);
  const int Y0 = y0 - t.dOffY, Y1 = y1 - t.dOffY;
  const int r0 = c0 & 0xFF, g0 = (c0 >> 8) & 0xFF, b0 = (c0 >> 16) & 0xFF;
  const int r1 = c1 & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = (c1 >> 16) & 0xFF;
  const int dx = std::abs(X1 - X0), sx = X0 < X1 ? 1 : -1;
  const int dy = -std::abs(Y1 - Y0), sy = Y0 < Y1 ? 1 : -1;
  const int steps = std::max(dx, -dy);
  int err = dx + dy;
  int x = X0, y = Y0;
  // GPU replay: pixels of one colour in a row or a column go as one
  // rectangle (a line never covers a pixel twice).
  GrRect run;
  run.blend = blend;
  auto flush = [&] {
    if (run.w)
      grWideRect(s, run, t.clipX0, t.clipY0, t.clipX1, t.clipY1);
    run.w = 0;
  };
  auto record = [&](int X, int Y, uint32_t colour) {
    if (run.w && run.colour == colour) {
      if (run.h == 1 && Y == run.y && (X == run.x + run.w || X == run.x - 1)) {
        run.x = std::min(run.x, X);
        ++run.w;
        return;
      }
      if (run.w == 1 && X == run.x && (Y == run.y + run.h || Y == run.y - 1)) {
        run.y = std::min(run.y, Y);
        ++run.h;
        return;
      }
    }
    flush();
    run.x = X;
    run.y = Y;
    run.w = run.h = 1;
    run.colour = colour;
  };
  // (Its own exact walk, and flat lines undithered: dithering would break the
  // recorded runs into single pixels.)
  for (int i = 0;; ++i) {
    Color16 px;
    if (gouraud)
      px = steps > 0 ? shade(r0 + (r1 - r0) * i / steps, g0 + (g1 - g0) * i / steps,
                             b0 + (b1 - b0) * i / steps, x + t.dOffX, y + t.dOffY, true)
                     : shade(r0, g0, b0, x + t.dOffX, y + t.dOffY, true);
    else
      px.raw = static_cast<uint16_t>((r0 >> 3) | ((g0 >> 3) << 5) | ((b0 >> 3) << 10));
    if (grOn_)
      record(x, y, wordChannels(px));
    else
      wideBlock(t, x, y, px, blend);
    if (x == X1 && y == Y1)
      break;
    const int e2 = 2 * err;
    if (e2 >= dy) {
      err += dy;
      x += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y += sy;
    }
  }
  flush();
  if (prim3D_ && primSqueezed_)
    wide_[s].n3d.fetch_add(1, std::memory_order_relaxed);
}

void GPU::wideFill(int x, int y, int w, int h, Color16 c) {
  grSync();
  const int n = hrScale_;
  for (WideSlot &ws : wide_) {
    const uint32_t k = ws.key.load(std::memory_order_relaxed);
    if (!k)
      continue;
    const int ax = static_cast<int>(k & 0x3FF), ay = static_cast<int>((k >> 16) & 0x1FF);
    const int y0 = std::max(y, ay), y1 = std::min(y + h, ay + kWideRows);
    const int x0 = std::max(x, ax), x1 = std::min(x + w, ax + 320);
    if (y0 >= y1 || x0 >= x1)
      continue;
    // A fill across the whole buffer (the frame's clear) covers the margins.
    const int sh = hudShift(static_cast<int>(&ws - wide_.data()), x0, y0, x1 - 1, y1 - 1);
    int X0 = x0 - ax + wsM_ + sh, X1 = x1 - ax + wsM_ + sh;
    if (x <= ax && x + w >= ax + 320) {
      X0 = 0;
      X1 = wsW_;
      if (y <= ay && y + h >= ay + 224)
        markCleared(static_cast<int>(&ws - wide_.data()));
    }
    if (grOn_) {
      GrRect r;
      r.x = X0;
      r.y = y0 - ay;
      r.w = X1 - X0;
      r.h = y1 - y0;
      r.colour = wordChannels(c);
      r.masked = false;
      grWideRect(static_cast<int>(&ws - wide_.data()), r, 0, 0, wsW_ * n - 1, kWideRows * n - 1);
      continue;
    }
    for (int sy = (y0 - ay) * n; sy < (y1 - ay) * n; ++sy)
      std::fill_n(ws.pix.begin() + static_cast<size_t>(sy) * wsW_ * n + X0 * n,
                  (X1 - X0) * n, c);
  }
}

void GPU::wideBlit(int x, int y, int w, int h) {
  grSync();
  const int n = hrScale_;
  for (WideSlot &ws : wide_) {
    const uint32_t k = ws.key.load(std::memory_order_relaxed);
    if (!k)
      continue;
    const int ax = static_cast<int>(k & 0x3FF), ay = static_cast<int>((k >> 16) & 0x1FF);
    const int y0 = std::max(y, ay);
    const int y1 = std::min({y + h, ay + kWideRows, static_cast<int>(VRAM_HEIGHT)});
    const int x0 = std::max(x, ax);
    const int x1 = std::min({x + w, ax + 320, static_cast<int>(VRAM_WIDTH)});
    if (y0 >= y1 || x0 >= x1)
      continue;
    const int sh = hudShift(static_cast<int>(&ws - wide_.data()), x0, y0, x1 - 1, y1 - 1);
    if (grOn_) {
      GrRect r;
      r.src = GrRect::Vram;
      r.x = x0 - ax + wsM_ + sh;
      r.y = y0 - ay;
      r.w = x1 - x0;
      r.h = y1 - y0;
      r.u = x0;
      r.v = y0;
      r.raw = true;
      r.masked = false;
      grWideRect(static_cast<int>(&ws - wide_.data()), r, 0, 0, wsW_ * n - 1, kWideRows * n - 1);
      continue;
    }
    for (int py = y0; py < y1; ++py)
      for (int px = x0; px < x1; ++px) {
        const Color16 c = vram_[static_cast<size_t>(py) * VRAM_WIDTH + px];
        for (int j = 0; j < n; ++j)
          std::fill_n(ws.pix.begin() + static_cast<size_t>((py - ay) * n + j) * wsW_ * n +
                          (px - ax + wsM_ + sh) * n,
                      n, c);
      }
  }
}

int GPU::wideShown(const DisplayState &ds) const {
  if (wsW_ <= 320 || tagOverlay_ || ds.blanked || explicitDisplayOff_ ||
      (ds.modeSet && (ds.stat & (1u << 21))) || displayLines480(ds) ||
      trueColorShown_.load(std::memory_order_acquire))
    return -1;
  uint32_t dw = 0, dh = 0;
  displaySize(ds, dw, dh);
  if (dw != 320 || dh == 0 || dh > static_cast<uint32_t>(kWideRows))
    return -1;
  const uint32_t key = 0x80000000u | (ds.y0 << 16) | ds.x0;
  for (int i = 0; i < kWideSlots; ++i)
    if (wide_[i].key.load(std::memory_order_relaxed) == key && slotWide(i))
      return i;
  return -1;
}

bool GPU::wideHeld(int slot) {
  std::atomic<int> &h = wide_[slot].hold;
  int left = h.load(std::memory_order_relaxed);
  return left > 0 && h.compare_exchange_strong(left, left - 1, std::memory_order_relaxed);
}

void GPU::buildWideFrame(const DisplayState &ds, int slot, HiResFrame &f) const {
  uint32_t dw = 0, dh = 0;
  displaySize(ds, dw, dh);
  const uint32_t n = static_cast<uint32_t>(hrScale_);
  f.n = n;
  f.h = dh;
  f.direct = true;
  f.word.clear();
  f.tag.clear();
  f.gpu = grOnPub_.load(std::memory_order_acquire);
  if (f.gpu) {
    // GPU replay: the picture is in the presenter's atlas. The margin rules
    // below, as a first column and the lit columns.
    const bool p43 = wide_[slot].p43.load(std::memory_order_relaxed);
    f.pix.clear();
    f.w = p43 ? 320u : static_cast<uint32_t>(wsW_);
    f.x0 = p43 ? static_cast<uint32_t>(wsM_) * n : 0u;
    f.y0 = static_cast<uint32_t>(slot * kWideRows) * n;
    f.lit0 = 0;
    f.lit1 = f.w * n;
    if (!p43 && blackPage(ds, static_cast<int>(dh))) {
      f.lit0 = static_cast<uint32_t>(wsM_) * n;
      f.lit1 = static_cast<uint32_t>(wsM_ + 320) * n;
    }
    f.gpuSeq = grQ_->seal();
    grSnapSealed_ = true;
    return;
  }
  if (wide_[slot].p43.load(std::memory_order_relaxed)) {
    // Drawn while a full-screen menu was up: its centre 4:3 (the wide
    // picture keeps what it copied from wide frames unsqueezed).
    f.w = 320;
    const size_t W = static_cast<size_t>(wsW_) * n, w = static_cast<size_t>(f.w) * n;
    f.pix.resize(w * dh * n);
    for (size_t y = 0; y < static_cast<size_t>(dh) * n; ++y)
      std::memcpy(f.pix.data() + y * w, wide_[slot].pix.data() + y * W + wsM_ * n, w * 2);
    return;
  }
  f.w = static_cast<uint32_t>(wsW_);
  const size_t count = static_cast<size_t>(f.w) * n * dh * n;
  f.pix.resize(count);
  // Scan VRAM first: it is the freshest, the slot copy follows.
  const bool page = blackPage(ds, static_cast<int>(dh));
  std::memcpy(f.pix.data(), wide_[slot].pix.data(), count * 2);
  if (page)
    blackPageMargins(f);
}

bool GPU::blackPage(const DisplayState &ds, int rows) const {
  // Credits and text pages are a black screen with a few glyphs. The game
  // builds them in place (the display never flips), a full-screen clear and
  // then the backdrop's tile mosaic (14 x 7 gouraud tiles of 32 px, 448 px
  // wide, textured from a VRAM strip it only blackens under the 4:3 window)
  // and the glyph quads, all squeezed 3D primitives. The wide pass widens the
  // mosaic, so its outer tiles show that strip's stale pixels (the previous
  // room) in the margins; at 4:3 the window never shows them. In a cinematic
  // (no HUD there), a frame whose 4:3 picture is at least 85% black is such a
  // page: its margins go black. Only the margin columns are touched: the
  // centre of the wide picture is unsqueezed, so the squeezed 4:3 positions
  // say nothing about it. (Textured black is 0x8000: the opaque bit is not
  // colour.)
  if (!cutscene_.load(std::memory_order_relaxed) || rows <= 0 || ds.x0 + 320 > VRAM_WIDTH ||
      ds.y0 + rows > VRAM_HEIGHT)
    return false;
  int64_t black = 0;
  for (int y = 0; y < rows; ++y) {
    const Color16 *row = &vram_[static_cast<size_t>(ds.y0 + y) * VRAM_WIDTH + ds.x0];
    for (int x = 0; x < 320; ++x)
      black += (row[x].raw & 0x7FFF) == 0;
  }
  // (pages measure 89..100%, dark rooms up to 65%)
  return black * 100 >= static_cast<int64_t>(320) * rows * 85;
}

void GPU::blackPageMargins(HiResFrame &f) const {
  const int rows = static_cast<int>(f.h);
  const int n = static_cast<int>(f.n), W = static_cast<int>(f.w) * n;
  const int left = wsM_ * n, right = (wsM_ + 320) * n;
  for (int Y = 0; Y < rows * n; ++Y) {
    uint16_t *row = f.pix.data() + static_cast<size_t>(Y) * W;
    std::fill(row, row + std::min(left, W), uint16_t{0});
    if (right < W)
      std::fill(row + right, row + W, uint16_t{0});
  }
}

void GPU::tintOverlay(const DisplayState &ds) {
  if (ds.modeSet && (ds.stat & (1u << 21)))
    return;
  uint32_t dw = 0, dh = 0;
  displaySize(ds, dw, dh);
  for (uint32_t y = 0; y < dh; ++y)
    for (uint32_t x = 0; x < dw; ++x) {
      const size_t i = ((ds.y0 + y) % VRAM_HEIGHT) * VRAM_WIDTH + (ds.x0 + x) % VRAM_WIDTH;
      const uint16_t p = displayVram_[i].raw;
      int r = p & 0x1F, g = (p >> 5) & 0x1F, b = (p >> 10) & 0x1F;
      if (cls_[i] == 2) { // 3D: green
        r /= 2;
        g = (g + 31) / 2;
        b /= 2;
      } else if (cls_[i] == 1) { // 2D: magenta
        r = (r + 31) / 2;
        g /= 2;
        b = (b + 31) / 2;
      }
      displayVram_[i].raw = static_cast<uint16_t>(r | (g << 5) | (b << 10) | (p & 0x8000));
    }
}

void GPU::publishMetrics() const {
  // ps1::metrics::count() accumulates, so publish the delta since the last
  // call rather than the whole histogram: main_host calls this from both
  // shutdown paths, and re-publishing the totals doubled every gp0.op.XX.
  char name[16];
  for (int op = 0; op < 256; ++op) {
    const uint64_t n = gp0Hist_[op].load(std::memory_order_relaxed);
    const uint64_t delta = n - gp0HistPublished_[op];
    if (delta == 0)
      continue;
    gp0HistPublished_[op] = n;
    std::snprintf(name, sizeof(name), "gp0.op.%02X", op);
    ps1::metrics::count(name, delta);
  }
  const uint64_t words = gp0Words_.load(std::memory_order_relaxed);
  ps1::metrics::count("gp0.words", words - gp0WordsPublished_);
  gp0WordsPublished_ = words;
}

} // namespace ps1::gpu
