// The shadow worker (GPU::setShadowThread; PS1_SHADOW_THREAD): the N x shadow
// pass runs on a worker, fed in submission order, and must give the same
// picture as the inline path, sample for sample. These tests drive two GPUs
// with one pseudo-random GP0 stream (flat / Gouraud / textured polygons in
// 4-bit, 8-bit and 15-bit pages, semi-transparency, mask bits, dither,
// sprites, fills, VRAM copies and uploads, a double-buffered display with
// draws going on while another buffer shows, Clean geometry, texture
// filtering) and compare, every frame, the VRAM, the live N x picture and the
// VBlank snapshot's N x frame. Original streams only (no game data).
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/gte.h"
#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <string>
#include <vector>

using namespace ps1::gpu;

namespace {

uint32_t xy(int x, int y) { return (static_cast<uint32_t>(y & 0xFFFF) << 16) | (x & 0xFFFF); }

uint64_t fnv(const uint8_t *p, size_t n, uint64_t h = 0xCBF29CE484222325ull) {
  for (size_t i = 0; i < n; ++i)
    h = (h ^ p[i]) * 0x100000001B3ull;
  return h;
}

struct Opts {
  int scale = 4;
  bool filter = false, precise = false, dither = true;
  bool switchScales = false; // live scale changes during the run
  bool loadVram = false;     // a whole-VRAM load during the run
  bool drawIntoShown = false; // some frames draw into the buffer on show
  int frames = 24;
  uint32_t seed = 1;
};

struct Vertex_ {
  int x, y;
};

class Driver {
public:
  Driver(GPU &g, const Opts &o) : g_(g), o_(o), rng_(o.seed) {}

  // The per-frame hashes: 1x VRAM, the live N x picture, the snapshot's frame.
  std::vector<uint64_t> run() {
    std::vector<uint64_t> out;
    gtetag::clear();
    g_.reset();
    g_.setInternalRes(o_.scale);
    g_.setPreciseGeometry(o_.precise);
    g_.setTextureFilter(o_.filter);
    g_.setHiResDither(o_.dither);
    g_.writeGP1(0x08000001); // 320x240, NTSC, 15 bit
    uploadTextures();
    int shown = 0;
    for (int f = 0; f < o_.frames; ++f) {
      const int drawBuf = (o_.drawIntoShown && f % 5 == 4) ? shown : 1 - shown;
      showBuffer(shown);
      drawFrame(drawBuf, 40 + static_cast<int>(rng_() % 60));
      if (o_.switchScales && f % 6 == 3) {
        g_.requestInternalRes(2 + static_cast<int>(rng_() % 3));
        g_.writeGP0(0xE1000000 | currentTpage_); // the game thread applies it at its next word
      }
      if (o_.loadVram && f == o_.frames / 2) {
        std::vector<uint8_t> v(GPU::VRAM_WIDTH * GPU::VRAM_HEIGHT * 2);
        for (auto &b : v)
          b = static_cast<uint8_t>(rng_());
        g_.loadVram(v.data());
      }
      g_.snapshotDisplayBuffer();
      // The snapshot's picture, and the live one of the buffer on show.
      std::vector<uint8_t> rgb;
      uint32_t w = 0, h = 0;
      uint64_t hs = 1, hl = 2;
      if (g_.copyHiResSnapshot(rgb, w, h))
        hs = fnv(rgb.data(), rgb.size(), w * 31 + h);
      if (g_.composeHiResDisplay(rgb, w, h))
        hl = fnv(rgb.data(), rgb.size(), w * 31 + h);
      out.push_back(hs);
      out.push_back(hl);
      out.push_back(fnv(reinterpret_cast<const uint8_t *>(g_.getVRAM()),
                        GPU::VRAM_WIDTH * GPU::VRAM_HEIGHT * 2));
      // Whatever drew last, the other buffer shows next frame (a draw into
      // the shown one flips too, as a game that draws what it shows).
      shown = 1 - shown;
    }
    // A last full look at the whole picture from the buffer shown now.
    showBuffer(shown);
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    out.push_back(g_.composeHiResDisplay(rgb, w, h) ? fnv(rgb.data(), rgb.size()) : 3);
    return out;
  }

private:
  GPU &g_;
  Opts o_;
  std::mt19937 rng_;
  uint32_t currentTpage_ = 0;
  int bufY(int b) const { return b ? 256 : 0; }

  uint32_t rnd(uint32_t n) { return static_cast<uint32_t>(rng_() % n); }

  void showBuffer(int b) { g_.writeGP1(0x05000000 | (bufY(b) << 10)); }

  void area(int b) {
    g_.writeGP0(0xE3000000 | (bufY(b) << 10));
    g_.writeGP0(0xE4000000 | ((bufY(b) + 239) << 10) | 319);
    g_.writeGP0(0xE5000000 | (static_cast<uint32_t>(bufY(b)) << 11));
  }

  // Pages of random texels: 4-bit at x 512, 8-bit at x 640, 15-bit at x 768
  // (y 0..255), CLUTs at (0..255, 500..503). Some words transparent (0).
  void uploadTextures() {
    auto upload = [&](int x, int y, int w, int h, bool sparse) {
      g_.writeGP0(0xA0000000);
      g_.writeGP0(xy(x, y));
      g_.writeGP0(xy(w, h));
      for (int i = 0; i < (w * h + 1) / 2; ++i) {
        uint32_t a = rng_(), b = rng_();
        if (sparse) {
          if (rnd(5) == 0)
            a &= 0xFFFF0000u;
          if (rnd(5) == 0)
            a &= 0x0000FFFFu;
        }
        g_.writeGP0((a & 0xFFFF) | (b << 16));
      }
    };
    upload(512, 0, 64, 64, false);
    upload(640, 0, 64, 64, false);
    upload(768, 0, 64, 64, true);
    upload(0, 500, 256, 4, true);
  }

  Vertex_ randVert(int bx, int by, int spread) {
    return {bx + static_cast<int>(rnd(spread)) - spread / 2, by + static_cast<int>(rnd(spread)) - spread / 2};
  }

  void project(const Vertex_ &v) {
    gtetag::Precise p;
    p.fx = static_cast<uint16_t>(rng_());
    p.fox = p.fx;
    p.fy = static_cast<uint16_t>(rng_());
    p.z = static_cast<uint16_t>(100 + rnd(900));
    gtetag::record(xy(v.x, v.y), v.x, &p);
  }

  void drawFrame(int b, int prims) {
    area(b);
    g_.writeGP0(0xE1000200); // dither on
    const int by = bufY(b);
    // Draw mode: page, semi-transparency mode, dither on, draw to display
    // area allowed.
    for (int i = 0; i < prims; ++i) {
      const uint32_t kind = rnd(100);
      const int cx = 20 + static_cast<int>(rnd(280)), cy = by + 20 + static_cast<int>(rnd(200));
      const int spread = 8 + static_cast<int>(rnd(i % 7 == 0 ? 160 : 50));
      Vertex_ v[3] = {randVert(cx, cy, spread), randVert(cx, cy, spread), randVert(cx, cy, spread)};
      const bool threeD = rnd(3) != 0;
      if (threeD)
        for (const auto &p : v)
          project(p);
      const uint32_t semi = rnd(4) == 0 ? 0x02000000u : 0;
      const uint32_t col = rng_() & 0xFFFFFF;
      // E1: texpage (x/64 of the polygon's page, set per polygon below), the
      // dither bit and the semi-transparency mode; set before each polygon.
      const uint32_t mode = rnd(4);
      auto tpageFor = [&](uint32_t depth) {
        return (depth == 0 ? 8u : depth == 1 ? 10u : 12u) | (mode << 5) | (depth << 7);
      };
      if (rnd(12) == 0) // mask bits (E6): set / check
        g_.writeGP0(0xE6000000 | rnd(4));
      if (rnd(15) == 0) // texture window
        g_.writeGP0(0xE2000000 | (rnd(32) << 15) | (rnd(32) << 10) | rnd(32) | (rnd(32) << 5));
      if (rnd(20) == 0)
        g_.writeGP0(0xE2000000);
      if (kind < 18) { // flat triangle
        g_.writeGP0(0x20000000 | semi | col);
        for (const auto &p : v)
          g_.writeGP0(xy(p.x, p.y));
      } else if (kind < 36) { // Gouraud triangle
        g_.writeGP0(0x30000000 | semi | col);
        g_.writeGP0(xy(v[0].x, v[0].y));
        g_.writeGP0(rng_() & 0xFFFFFF);
        g_.writeGP0(xy(v[1].x, v[1].y));
        g_.writeGP0(rng_() & 0xFFFFFF);
        g_.writeGP0(xy(v[2].x, v[2].y));
      } else if (kind < 70) { // textured triangle, flat or Gouraud, raw or modulated
        const uint32_t depth = rnd(3);
        const uint32_t clut = (500u + rnd(4)) << 6 | rnd(8);
        const uint32_t tp = tpageFor(depth);
        const bool gouraud = rnd(2), raw = rnd(5) == 0;
        const uint32_t u0 = rnd(48), v0 = rnd(48);
        const uint32_t uv[3] = {u0 | (v0 << 8), (u0 + rnd(16)) | (v0 << 8),
                                u0 | ((v0 + rnd(16)) << 8)};
        g_.writeGP0((gouraud ? 0x34000000u : 0x24000000u) | semi | (raw ? 0x01000000u : 0) | col);
        for (int k = 0; k < 3; ++k) {
          g_.writeGP0(xy(v[k].x, v[k].y));
          g_.writeGP0(uv[k] | (k == 0 ? clut << 16 : k == 1 ? tp << 16 : 0));
          if (gouraud && k < 2)
            g_.writeGP0(rng_() & 0xFFFFFF);
        }
        currentTpage_ = tp & 0x1FF;
      } else if (kind < 80) { // quad (two triangles), Gouraud
        Vertex_ q = randVert(cx, cy, spread);
        if (threeD)
          project(q);
        g_.writeGP0(0x38000000 | semi | col);
        g_.writeGP0(xy(v[0].x, v[0].y));
        g_.writeGP0(rng_() & 0xFFFFFF);
        g_.writeGP0(xy(v[1].x, v[1].y));
        g_.writeGP0(rng_() & 0xFFFFFF);
        g_.writeGP0(xy(v[2].x, v[2].y));
        g_.writeGP0(rng_() & 0xFFFFFF);
        g_.writeGP0(xy(q.x, q.y));
      } else if (kind < 88) { // sprite (1x only; drops the block)
        g_.writeGP0(0xE1000000 | tpageFor(rnd(3)));
        g_.writeGP0(0x64000000 | semi | col);
        g_.writeGP0(xy(cx, cy));
        g_.writeGP0(((500u + rnd(4)) << 6) << 16 | rnd(32) | (rnd(32) << 8));
        g_.writeGP0(xy(8 + rnd(24), 8 + rnd(24)));
      } else if (kind < 92) { // flat rectangle
        g_.writeGP0(0x60000000 | semi | col);
        g_.writeGP0(xy(cx, cy));
        g_.writeGP0(xy(4 + rnd(40), 4 + rnd(40)));
      } else if (kind < 94) { // fill
        g_.writeGP0(0x02000000 | col);
        g_.writeGP0(xy(rnd(20) * 16, by + rnd(14) * 16));
        g_.writeGP0(xy(16 * (1 + rnd(5)), 1 + rnd(48)));
      } else if (kind < 97) { // VRAM to VRAM copy (a block of the picture moves)
        g_.writeGP0(0x80000000);
        g_.writeGP0(xy(rnd(256), by + rnd(160)));
        g_.writeGP0(xy(rnd(256), by + rnd(160)));
        g_.writeGP0(xy(8 + rnd(60), 8 + rnd(60)));
      } else if (kind < 99) { // an upload over a drawn block
        const int w = 2 * (1 + rnd(12)), h = 1 + rnd(12);
        g_.writeGP0(0xA0000000);
        g_.writeGP0(xy(rnd(260), by + rnd(200)));
        g_.writeGP0(xy(w, h));
        for (int k = 0; k < (w * h + 1) / 2; ++k)
          g_.writeGP0(rng_());
      } else { // a line
        g_.writeGP0(0x40000000 | semi | col);
        g_.writeGP0(xy(v[0].x, v[0].y));
        g_.writeGP0(xy(v[1].x, v[1].y));
      }
      if (rnd(16) == 0)
        g_.writeGP0(0xE6000000); // masks off again
    }
    g_.writeGP0(0xE1000000);
  }
};

// Runs `o` on the inline path and on K workers (1, 2 and 4: one worker, and
// the bands split two and four ways) and compares every frame.
void expectSame(Opts o, const char *what) {
  std::vector<uint64_t> a;
  {
    GPU g;
    g.setShadowThread(false);
    a = Driver(g, o).run();
    EXPECT_FALSE(g.shadowThread());
  }
  for (int k : {1, 2, 4}) {
    std::vector<uint64_t> b;
    {
      GPU g;
      g.setShadowThreads(k);
      b = Driver(g, o).run();
      if (o.scale > 1 && !o.switchScales) {
        EXPECT_TRUE(g.shadowThread()) << what;
        EXPECT_EQ(g.shadowThreadCount(), k) << what;
      }
    }
    ASSERT_EQ(a.size(), b.size()) << what << " K=" << k;
    for (size_t i = 0; i < a.size(); ++i)
      ASSERT_EQ(a[i], b[i]) << what << ": K=" << k << " scale " << o.scale << " seed " << o.seed
                            << " entry " << i << " (frame " << i / 3 << ", "
                            << (i % 3 == 0 ? "snapshot" : i % 3 == 1 ? "live" : "vram") << ")";
  }
}

} // namespace

TEST(GpuShadowThread, SameAsInlineAt2xAnd4x) {
  for (int scale : {2, 4})
    for (uint32_t seed : {1u, 2u, 3u}) {
      Opts o;
      o.scale = scale;
      o.seed = seed;
      expectSame(o, "flat geometry");
    }
}

TEST(GpuShadowThread, SameWithCleanGeometryAndFiltering) {
  for (int scale : {2, 4})
    for (bool filter : {false, true})
      for (uint32_t seed : {11u, 12u}) {
        Opts o;
        o.scale = scale;
        o.precise = true;
        o.filter = filter;
        o.seed = seed;
        expectSame(o, filter ? "clean + filter" : "clean");
      }
}

TEST(GpuShadowThread, SameWhenTheShownBufferIsDrawnInto) {
  for (uint32_t seed : {21u, 22u, 23u}) {
    Opts o;
    o.scale = 3;
    o.precise = seed % 2 == 0;
    o.drawIntoShown = true;
    o.seed = seed;
    expectSame(o, "draw into the shown buffer");
  }
}

TEST(GpuShadowThread, SameThroughLiveScaleSwitchesAndVramLoads) {
  for (uint32_t seed : {31u, 32u}) {
    Opts o;
    o.scale = 2;
    o.precise = true;
    o.filter = seed == 32;
    o.switchScales = true;
    o.loadVram = true;
    o.frames = 30;
    o.seed = seed;
    expectSame(o, "switches and loads");
  }
}

TEST(GpuShadowThread, DitherOffAndOnOneXIsInert) {
  Opts o;
  o.scale = 1;
  o.dither = false;
  expectSame(o, "1x");
  o.scale = 3;
  expectSame(o, "dither off");
}

TEST(GpuShadowThread, EnvSwitchTurnsTheWorkerOff) {
  GPU g;
  g.setShadowThread(false);
  g.setInternalRes(3);
  EXPECT_FALSE(g.shadowThread());
  g.setInternalRes(1);
  g.setShadowThread(true);
  g.setInternalRes(2);
  EXPECT_TRUE(g.shadowThread());
  g.setInternalRes(1);
  EXPECT_FALSE(g.shadowThread()); // no shadow at 1x, no worker
}

// The game's VBlank snapshot may come from another thread than the one that
// draws: 1x draws after the last polygon (a HUD sprite over 3D) must be in it.
TEST(GpuShadowThread, SnapshotFromAnotherThreadSeesTrailingSprites) {
  auto frame = [](int workers) {
    GPU g;
    g.setShadowThreads(workers);
    g.setInternalRes(3);
    g.writeGP1(0x08000001);
    g.writeGP0(0xE3000000);
    g.writeGP0(0xE4000000 | (239 << 10) | 319);
    g.writeGP0(0xE5000000);
    g.writeGP0(0x30FF0000);
    g.writeGP0(xy(10, 10));
    g.writeGP0(0x00FF00);
    g.writeGP0(xy(200, 20));
    g.writeGP0(0x0000FF);
    g.writeGP0(xy(60, 200));
    g.writeGP0(0x60FFFFFF); // a white rectangle over it, after the last polygon
    g.writeGP0(xy(30, 30));
    g.writeGP0(xy(40, 40));
    std::vector<uint8_t> rgb;
    uint32_t w = 0, h = 0;
    std::thread t([&] {
      g.snapshotDisplayBuffer();
      g.copyHiResSnapshot(rgb, w, h);
    });
    t.join();
    return fnv(rgb.data(), rgb.size(), w * 31 + h);
  };
  for (int k : {1, 2, 4})
    EXPECT_EQ(frame(0), frame(k)) << "K=" << k;
}
