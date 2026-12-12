// GPU replay of the high-res pass: the queue and the game thread's side
// (include/runtime/gpu/hr_gpu.h, docs/notes/hardware-renderer.md).
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/hr_gpu.h"
#include "runtime/gpu/model_replace.h"
#include "runtime/gpu/texture_replace.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>

namespace ps1::gpu {

namespace hrgpu {

void Queue::cut() {
  if (!cur.empty()) {
    open.segs.push_back(std::move(cur));
    cur = Segment{};
  }
  if (++segId == 0)
    segId = 1; // (the stamps then may see an old id: only an extra cut)
}

uint64_t Queue::seal(bool *dropped) {
  std::lock_guard<std::mutex> l(mu);
  cut();
  open.seq = ++seq_;
  size_t b = 0;
  for (const Segment &s : open.segs)
    b += s.bytes();
  bytes_ += b;
  sealed_.push_back(std::move(open));
  open = Packet{};
  if (bytes_ > kMaxBytes) { // the presenter is not keeping up (or not taking)
    sealed_.clear();
    bytes_ = 0;
    overflow_ = true;
  }
  if (dropped)
    *dropped = overflow_;
  return seq_;
}

std::vector<Packet> Queue::take(uint64_t upTo) {
  std::lock_guard<std::mutex> l(mu);
  std::vector<Packet> out;
  size_t k = 0;
  while (k < sealed_.size() && sealed_[k].seq <= upTo)
    ++k;
  if (k == 0)
    return out;
  out.reserve(k);
  for (size_t i = 0; i < k; ++i) {
    for (const Segment &s : sealed_[i].segs)
      bytes_ -= std::min(bytes_, s.bytes());
    out.push_back(std::move(sealed_[i]));
  }
  sealed_.erase(sealed_.begin(), sealed_.begin() + static_cast<ptrdiff_t>(k));
  return out;
}

void Queue::restart(int scale) {
  cur = Segment{};
  open.segs.clear();
  open.reset = scale;
  if (++segId == 0)
    segId = 1;
}

} // namespace hrgpu

namespace {

inline int64_t fdiv(int64_t a, int64_t b) { // floor(a / b), b > 0
  return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// The PGXP crack probe (gpu.cpp) paints the CPU shadow: not with replay.
bool probeOn() {
  static const bool on = [] {
    const char *e = std::getenv("PS1_PGXP_PROBE");
    return e && *e && *e != '0';
  }();
  return on;
}

} // namespace

bool GPU::grAllowed() const {
  return grAvail_.load(std::memory_order_acquire) && grWant_.load(std::memory_order_acquire) &&
         hrScale_ > 1 && !trueColor_ && !tagOverlay_ && !modelrep::gtecap::g_on &&
         !texrep::controller().active() && !probeOn();
}

void GPU::grSync() {
  const bool want = grAllowed();
  if (want != grOn_)
    grSwitch(want);
}

void GPU::grSwitch(bool on) {
  if (on) {
    shadowStop(); // the CPU samples are not drawn while replaying
    grOn_ = true;
  } else {
    grOn_ = false;
    std::lock_guard<std::mutex> l(grQ_->mu);
    grQ_->restart(0);
  }
  // Either way, what the other path drew is gone: every block is stale.
  resetHiResTags();
  if (on) { // (resetHiResTags started the stream over: an earlier restart request is met)
    std::lock_guard<std::mutex> l(grQ_->mu);
    grQ_->clearOverflow();
  }
  if (!on && hrScale_ > 1 && shadowThreadsWanted_ > 0 && !sq_)
    shadowStart();
  grOnPub_.store(on, std::memory_order_release);
  fmt::print(stderr, "[hr-gpu] high-res pass on the {} at {}x\n", on ? "GPU" : "CPU", hrScale_);
}

void GPU::grNewSegment() {
  grQ_->cut();
  ++grSegs_;
}

void GPU::grUpload(int x0, int y0, int x1, int y1) {
  // Tiles of 16x16 VRAM words; a rectangle past the edge wraps (as the
  // texture fetch does), split into at most four pieces.
  auto piece = [&](int ax, int ay, int bx, int by) {
    hrgpu::Segment &s = grQ_->cur;
    for (int ty = ay >> 4; ty <= by >> 4; ++ty)
      for (int tx = ax >> 4; tx <= bx >> 4; ++tx) {
        uint8_t &d = grDirty_[static_cast<size_t>(ty) * (VRAM_WIDTH / 16) + tx];
        if (!d)
          continue;
        d = 0;
        // Runs of dirty tiles in this tile row go as one rectangle.
        int ex = tx;
        while (ex + 1 <= (bx >> 4) && grDirty_[static_cast<size_t>(ty) * (VRAM_WIDTH / 16) + ex + 1]) {
          ++ex;
          grDirty_[static_cast<size_t>(ty) * (VRAM_WIDTH / 16) + ex] = 0;
        }
        hrgpu::Op op;
        op.kind = hrgpu::Op::Upload;
        op.x = static_cast<uint16_t>(tx * 16);
        op.y = static_cast<uint16_t>(ty * 16);
        op.w = static_cast<uint16_t>((ex - tx + 1) * 16);
        op.h = 16;
        op.first = static_cast<uint32_t>(s.words.size());
        for (int r = 0; r < 16; ++r) {
          const Color16 *row = vram_.data() + static_cast<size_t>(ty * 16 + r) * VRAM_WIDTH + tx * 16;
          s.words.insert(s.words.end(), reinterpret_cast<const uint16_t *>(row),
                         reinterpret_cast<const uint16_t *>(row) + op.w);
        }
        s.ops.push_back(op);
        ++grUploads_;
        tx = ex;
      }
  };
  const int w = x1 - x0, h = y1 - y0; // (x1, y1 may be past the edge)
  x0 &= VRAM_WIDTH - 1;
  y0 &= VRAM_HEIGHT - 1;
  const int xs[2][2] = {{x0, std::min(x0 + w, static_cast<int>(VRAM_WIDTH) - 1)},
                        {0, x0 + w - static_cast<int>(VRAM_WIDTH)}};
  const int ys[2][2] = {{y0, std::min(y0 + h, static_cast<int>(VRAM_HEIGHT) - 1)},
                        {0, y0 + h - static_cast<int>(VRAM_HEIGHT)}};
  for (const auto &yr : ys)
    for (const auto &xr : xs)
      if (xr[1] >= xr[0] && yr[1] >= yr[0])
        piece(xr[0], yr[0], std::min(xr[1], static_cast<int>(VRAM_WIDTH) - 1),
              std::min(yr[1], static_cast<int>(VRAM_HEIGHT) - 1));
}

void GPU::grTriangle(const HiResTri &in) {
  // PS1_PRESENT_TIMING / PS1_PROFILE: the recording's cost, in the counter
  // the CPU pass feeds (so the two compare).
  struct Timer {
    const GPU &g;
    std::chrono::steady_clock::time_point t0;
    ~Timer() {
      if (g.hrTiming_)
        g.hrNanos_.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                       std::chrono::steady_clock::now() - t0)
                                                       .count()),
                             std::memory_order_relaxed);
    }
  } timer{*this, hrTiming_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}};
  // The same set-up as rasterShadow (gpu.cpp): vertices in 1/S sample, the
  // winding, the clip and the three stepped edge functions. The span of each
  // sample row is computed exactly as there, so the blocks made current
  // (and their tags) are the CPU pass's, block for block.
  const int n = hrScale_;
  constexpr int kSub = 16;
  const int S = in.precise ? kSub : 1;
  auto fix = [&](int32_t v16) {
    return static_cast<int>(fdiv((static_cast<int64_t>(v16) - 32768) * n * kSub + 32768, 65536));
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
  const int clipX0 = drawAreaX1_ * n, clipY0 = drawAreaY1_ * n;
  const int clipX1 = drawAreaX2_ * n + n - 1, clipY1 = drawAreaY2_ * n + n - 1;
  const int minX = static_cast<int>(std::max<int64_t>(clipX0, fdiv(std::min({a.x, b.x, c.x}), S)));
  const int minY = static_cast<int>(std::max<int64_t>(clipY0, fdiv(std::min({a.y, b.y, c.y}), S)));
  const int maxX = static_cast<int>(std::min<int64_t>(clipX1, fdiv(std::max({a.x, b.x, c.x}), S)));
  const int maxY = static_cast<int>(std::min<int64_t>(clipY1, fdiv(std::max({a.y, b.y, c.y}), S)));
  if (minX > maxX || minY > maxY)
    return;
  struct Edge {
    int64_t row, ey, ex, bias;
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

  std::lock_guard<std::mutex> lock(grQ_->mu);
  hrgpu::Queue &q = *grQ_;
  if (q.overflowed()) { // the presenter dropped packets: start over
    q.clearOverflow();
    q.restart(n);
    for (size_t i = 0; i < vram_.size(); ++i)
      hrTag_[i] = static_cast<uint16_t>(~vram_[i].raw);
    std::fill(grDirty_.begin(), grDirty_.end(), uint8_t{1});
    fmt::print(stderr, "[hr-gpu] the presenter fell behind; the high-res picture restarts\n");
  }

  // Textures: the VRAM the polygon can sample goes to the GPU first, if the
  // CPU wrote it since it was last sent.
  if (tri.textured) {
    const uint32_t depth = (tri.tpage >> 7) & 3;
    const int tpX = (tri.tpage & 0xF) * 64, tpY = ((tri.tpage >> 4) & 1) * 256;
    int uLo = std::min({tri.t[0].u, tri.t[1].u, tri.t[2].u});
    int uHi = std::max({tri.t[0].u, tri.t[1].u, tri.t[2].u});
    int vLo = std::min({tri.t[0].v, tri.t[1].v, tri.t[2].v});
    int vHi = std::max({tri.t[0].v, tri.t[1].v, tri.t[2].v});
    // (A texture window can reach any texel of the page; filtering's taps
    // stay inside the polygon's UV box otherwise.)
    if (texWindowMaskX_) {
      uLo = 0;
      uHi = 255;
    }
    if (texWindowMaskY_) {
      vLo = 0;
      vHi = 255;
    }
    const int ppwShift = depth == 0 ? 2 : depth == 1 ? 1 : 0;
    grUpload(tpX + (uLo >> ppwShift), tpY + vLo, tpX + (uHi >> ppwShift), tpY + vHi);
    if (depth < 2) {
      const int clutX = (tri.clut & 0x3F) * 16, clutY = (tri.clut >> 6) & 0x1FF;
      grUpload(clutX, clutY, clutX + (depth == 0 ? 15 : 255), clutY);
    }
  }

  // The tag pass: the blocks this polygon's samples fall in. A stale one is
  // made current with its 1x word (the GPU fills it first); one already
  // drawn in this segment cuts the segment, so the fill can go first.
  // (The n sample rows of a block row mostly cover the same blocks: each row
  // visits only the blocks outside the interval the rows before it visited.)
  // A cut part-way through leaves the blocks visited before it stamped with
  // the old segment, though the polygon is drawn in the new one: they are
  // stamped again at the end, so a later fill of one still cuts.
  int visRow = -1, visLo = 0, visHi = -1;
  const uint32_t seg0 = q.segId;
  grVisited_.clear();
  auto visit = [&](uint32_t pixRow, int lo, int hi) {
    for (int px = lo; px <= hi; ++px) {
      const uint32_t idx = pixRow + static_cast<uint32_t>(px);
      const uint16_t w = vram_[idx].raw;
      grVisited_.push_back(idx);
      if (hrTag_[idx] != w) {
        if (grStamp_[idx] == q.segId)
          grNewSegment();
        q.cur.mat.push_back(idx);
        q.cur.mat.push_back(w);
        hrTag_[idx] = w;
        ++grMats_;
      }
      grStamp_[idx] = q.segId;
    }
  };
  for (int sy = minY; sy <= maxY;
       ++sy, e[0].row -= e[0].ex, e[1].row -= e[1].ex, e[2].row -= e[2].ex) {
    int64_t lo = minX, hi = maxX;
    for (const Edge &E : e) {
      if (E.ey > 0)
        lo = std::max(lo, minX - fdiv(E.row - E.bias, E.ey));
      else if (E.ey < 0)
        hi = std::min(hi, minX + fdiv(E.row - E.bias, -E.ey));
      else if (E.row < E.bias)
        hi = lo - 1;
    }
    if (lo > hi)
      continue;
    const int y = sy / n;
    const uint32_t pixRow = static_cast<uint32_t>(y % VRAM_HEIGHT) * VRAM_WIDTH;
    const int bl = static_cast<int>(lo) / n, bh = static_cast<int>(hi) / n;
    if (y != visRow || bh < visLo - 1 || bl > visHi + 1) {
      visit(pixRow, bl, bh); // a new block row, or a disjoint span
      visRow = y;
      visLo = bl;
      visHi = bh;
      continue;
    }
    if (bl < visLo) {
      visit(pixRow, bl, visLo - 1);
      visLo = bl;
    }
    if (bh > visHi) {
      visit(pixRow, visHi + 1, bh);
      visHi = bh;
    }
  }
  if (q.segId != seg0)
    for (const uint32_t idx : grVisited_)
      grStamp_[idx] = q.segId;

  // The polygon, as GPU vertices.
  hrgpu::Segment &s = q.cur;
  const bool filt = tri.textured && tri.precise && n > 1 && texFilter_.load(std::memory_order_relaxed);
  const bool persp = tri.textured && tri.precise && tri.persp;
  uint32_t mode = 0;
  if (tri.textured)
    mode |= hrgpu::FlagTextured;
  if (tri.gouraud)
    mode |= hrgpu::FlagGouraud;
  if (tri.raw)
    mode |= hrgpu::FlagRaw;
  if (tri.blend)
    mode |= hrgpu::FlagBlend;
  if (ditherEnable_ && ditherActive())
    mode |= hrgpu::FlagDither;
  if (hrDither_.load(std::memory_order_relaxed))
    mode |= hrgpu::FlagHrDither;
  if (persp)
    mode |= hrgpu::FlagPersp;
  if (filt)
    mode |= hrgpu::FlagFilter;
  if (maskSet_)
    mode |= hrgpu::FlagMaskSet;
  mode |= static_cast<uint32_t>(blendMode_ & 3) << 12;
  if (maskCheck_)
    ++grMaskCheck_; // (not emulated in the replay: counted)
  const uint32_t win = static_cast<uint32_t>(texWindowMaskX_ & 0xFF) |
                       static_cast<uint32_t>(texWindowMaskY_ & 0xFF) << 8 |
                       static_cast<uint32_t>(texWindowOffsetX_ & texWindowMaskX_ & 0xFF) << 16 |
                       static_cast<uint32_t>(texWindowOffsetY_ & texWindowMaskY_ & 0xFF) << 24;
  const uint32_t box =
      static_cast<uint32_t>(std::min({tri.t[0].u, tri.t[1].u, tri.t[2].u})) |
      static_cast<uint32_t>(std::max({tri.t[0].u, tri.t[1].u, tri.t[2].u})) << 8 |
      static_cast<uint32_t>(std::min({tri.t[0].v, tri.t[1].v, tri.t[2].v})) << 16 |
      static_cast<uint32_t>(std::max({tri.t[0].v, tri.t[1].v, tri.t[2].v})) << 24;
  if (S != 1)
    mode |= hrgpu::FlagPrecise;
  hrgpu::Vert v{};
  v.x0 = a.x * (kSub / S);
  v.y0 = a.y * (kSub / S);
  v.x1 = b.x * (kSub / S);
  v.y1 = b.y * (kSub / S);
  v.x2 = c.x * (kSub / S);
  v.y2 = c.y * (kSub / S);
  v.uv01 = static_cast<uint32_t>(tri.t[0].u) | static_cast<uint32_t>(tri.t[0].v) << 8 |
           static_cast<uint32_t>(tri.t[1].u) << 16 | static_cast<uint32_t>(tri.t[1].v) << 24;
  v.uv2 = static_cast<uint32_t>(tri.t[2].u) | static_cast<uint32_t>(tri.t[2].v) << 8;
  for (int k = 0; k < 3; ++k) {
    // Untextured flat: the 15-bit word, as 8-bit channels (packed back exactly).
    uint32_t r, g, bl;
    if (!tri.textured && !tri.gouraud) {
      r = (tri.flat.raw & 0x1Fu) << 3;
      g = ((tri.flat.raw >> 5) & 0x1Fu) << 3;
      bl = ((tri.flat.raw >> 10) & 0x1Fu) << 3;
    } else {
      const Color24 &col = tri.gouraud ? tri.c[k] : tri.c[0];
      r = col.r;
      g = col.g;
      bl = col.b;
    }
    v.col[k] = r | g << 8 | bl << 16;
    v.iz[k] = persp ? 4096.0f / static_cast<float>(tri.z[k]) : 1.0f; // (z > 0 when persp)
  }
  v.tex = static_cast<uint32_t>(tri.tpage) | static_cast<uint32_t>(tri.clut) << 16;
  v.mode = mode;
  v.win = win;
  v.box = box;
  const uint32_t first = static_cast<uint32_t>(s.verts.size());
  s.verts.push_back(v);
  // A draw op: appended to the last one when the state is the same.
  const bool sub2 = tri.blend && tri.textured && (blendMode_ & 3) == 2;
  const hrgpu::Pass pass = !tri.blend ? hrgpu::Pass::Opaque
                           : sub2     ? hrgpu::Pass::Sub2Opaque
                                      : hrgpu::Pass::Blend;
  hrgpu::Op op;
  op.kind = hrgpu::Op::Draw;
  op.pass = pass;
  op.blendMode = static_cast<uint8_t>(tri.blend ? (blendMode_ & 3) : 0);
  op.first = first;
  op.count = 1;
  op.clipX0 = clipX0;
  op.clipY0 = clipY0;
  op.clipX1 = clipX1;
  op.clipY1 = clipY1;
  if (!sub2 && !s.ops.empty()) {
    hrgpu::Op &last = s.ops.back();
    if (last.kind == hrgpu::Op::Draw && last.pass == op.pass && last.blendMode == op.blendMode &&
        last.clipX0 == op.clipX0 && last.clipY0 == op.clipY0 && last.clipX1 == op.clipX1 &&
        last.clipY1 == op.clipY1 && last.first + last.count == first) {
      last.count += 1;
      ++grTris_;
      return;
    }
  }
  s.ops.push_back(op);
  if (sub2) { // B - F on the texels with bit 15, after the others
    op.pass = hrgpu::Pass::Sub2Blend;
    s.ops.push_back(op);
  }
  ++grTris_;
}

} // namespace ps1::gpu
