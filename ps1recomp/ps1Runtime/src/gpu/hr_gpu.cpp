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

void Queue::restart(int scale, int wideW) {
  cur = Segment{};
  open.segs.clear();
  open.reset = scale;
  open.wideW = scale ? wideW : 0;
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
    // (resetHiResTags below starts the stream over: an earlier restart
    // request is met.)
    std::lock_guard<std::mutex> l(grQ_->mu);
    grQ_->clearOverflow();
  } else {
    grOn_ = false;
    std::lock_guard<std::mutex> l(grQ_->mu);
    grQ_->restart(0);
  }
  // Either way, what the other path drew is gone: every block is stale, and
  // so is every wide buffer (they are drawn by one path at a time).
  resetHiResTags();
  wideHold();
  if (wideActive()) { // what the new path has of them is from its last turn
    for (int i = 0; i < kWideSlots; ++i)
      if (on) {
        GrRect r;
        r.w = wsW_;
        r.h = kWideRows;
        r.masked = false;
        grWideRect(i, r, 0, 0, wsW_ * hrScale_ - 1, kWideRows * hrScale_ - 1);
      } else {
        std::fill(wide_[i].pix.begin(), wide_[i].pix.end(), Color16{0});
      }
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
        ++s.uploads;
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

// PS1_PRESENT_TIMING / PS1_PROFILE: the recording's cost, in the counter the
// CPU pass feeds (so the two compare).
struct GPU::GrTimer {
  const GPU &g;
  std::chrono::steady_clock::time_point t0;
  explicit GrTimer(const GPU &gpu)
      : g(gpu), t0(gpu.hrTiming_ ? std::chrono::steady_clock::now()
                                 : std::chrono::steady_clock::time_point{}) {}
  ~GrTimer() {
    if (g.hrTiming_)
      g.hrNanos_.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                     std::chrono::steady_clock::now() - t0)
                                                     .count()),
                           std::memory_order_relaxed);
  }
};

namespace {
constexpr int kSub = 16;
}

bool GPU::grGeometry(const HiResTri &in, GrGeom &g) const {
  // The same set-up as rasterShadow (gpu.cpp): vertices in 1/S sample and
  // the winding.
  const int n = hrScale_;
  g.S = in.precise ? kSub : 1;
  auto fix = [&](int32_t v16) {
    return static_cast<int>(fdiv((static_cast<int64_t>(v16) - 32768) * n * kSub + 32768, 65536));
  };
  Vertex &a = g.a, &b = g.b, &c = g.c;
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
  g.tri = &in;
  if (in.precise && area < 0) {
    g.swapped = in;
    swapWinding(g.swapped);
    std::swap(b, c);
    area = -area;
    g.tri = &g.swapped;
  }
  return area > 0;
}

void GPU::grCatchUp() {
  hrgpu::Queue &q = *grQ_;
  if (!q.overflowed())
    return;
  // The presenter dropped packets: start over.
  q.clearOverflow();
  q.restart(hrScale_, grWideW());
  for (size_t i = 0; i < vram_.size(); ++i)
    hrTag_[i] = static_cast<uint16_t>(~vram_[i].raw);
  std::fill(grDirty_.begin(), grDirty_.end(), uint8_t{1});
  wideHold();
  fmt::print(stderr, "[hr-gpu] the presenter fell behind; the high-res picture restarts\n");
}

void GPU::grTexture(const HiResTri &tri) {
  if (!tri.textured)
    return;
  // Textures: the VRAM the polygon can sample goes to the GPU first, if the
  // CPU wrote it since it was last sent.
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
  grClut(depth, tri.clut);
}

void GPU::grClut(uint32_t depth, uint16_t clut) {
  if (depth >= 2)
    return;
  const int clutX = (clut & 0x3F) * 16, clutY = (clut >> 6) & 0x1FF;
  grUpload(clutX, clutY, clutX + (depth == 0 ? 15 : 255), clutY);
}

uint32_t GPU::grWindow() const {
  return static_cast<uint32_t>(texWindowMaskX_ & 0xFF) |
         static_cast<uint32_t>(texWindowMaskY_ & 0xFF) << 8 |
         static_cast<uint32_t>(texWindowOffsetX_ & texWindowMaskX_ & 0xFF) << 16 |
         static_cast<uint32_t>(texWindowOffsetY_ & texWindowMaskY_ & 0xFF) << 24;
}

hrgpu::Vert GPU::grVert(const GrGeom &g) const {
  const HiResTri &tri = *g.tri;
  const Vertex &a = g.a, &b = g.b, &c = g.c;
  const int S = g.S, n = hrScale_;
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
  if (S != 1)
    mode |= hrgpu::FlagPrecise;
  mode |= static_cast<uint32_t>(blendMode_ & 3) << 12;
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
    uint32_t r, gr, bl;
    if (!tri.textured && !tri.gouraud) {
      r = (tri.flat.raw & 0x1Fu) << 3;
      gr = ((tri.flat.raw >> 5) & 0x1Fu) << 3;
      bl = ((tri.flat.raw >> 10) & 0x1Fu) << 3;
    } else {
      const Color24 &col = tri.gouraud ? tri.c[k] : tri.c[0];
      r = col.r;
      gr = col.g;
      bl = col.b;
    }
    v.col[k] = r | gr << 8 | bl << 16;
    v.iz[k] = persp ? 4096.0f / static_cast<float>(tri.z[k]) : 1.0f; // (z > 0 when persp)
  }
  v.tex = static_cast<uint32_t>(tri.tpage) | static_cast<uint32_t>(tri.clut) << 16;
  v.mode = mode;
  v.win = grWindow();
  v.box = static_cast<uint32_t>(std::min({tri.t[0].u, tri.t[1].u, tri.t[2].u})) |
          static_cast<uint32_t>(std::max({tri.t[0].u, tri.t[1].u, tri.t[2].u})) << 8 |
          static_cast<uint32_t>(std::min({tri.t[0].v, tri.t[1].v, tri.t[2].v})) << 16 |
          static_cast<uint32_t>(std::max({tri.t[0].v, tri.t[1].v, tri.t[2].v})) << 24;
  return v;
}

void GPU::grTriangle(const HiResTri &in) {
  GrTimer timer(*this);
  // The set-up, the clip and the three stepped edge functions are
  // rasterShadow's (gpu.cpp). The span of each sample row is computed
  // exactly as there, so the blocks made current (and their tags) are the
  // CPU pass's, block for block.
  const int n = hrScale_;
  GrGeom geo;
  if (!grGeometry(in, geo))
    return;
  const int S = geo.S;
  const Vertex &a = geo.a, &b = geo.b, &c = geo.c;
  const HiResTri &tri = *geo.tri;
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
  grCatchUp();
  grTexture(tri);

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
  if (maskCheck_)
    ++grMaskCheck_; // (not emulated in the replay: counted)
  const uint32_t first = static_cast<uint32_t>(s.verts.size());
  s.verts.push_back(grVert(geo));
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

// ---- The wide buffers (GPU::WideSlot) -----------------------------------
// Drawn into the wide atlas instead of the slots' own pixels: no blocks, no
// tags, just draws in order (Segment::wide).

int GPU::grWideW() const { return wsW_ > 320 ? wsW_ : 0; }

void GPU::grWideOp(int slot, hrgpu::Vert v, int x0, int y0, int x1, int y1, bool blend) {
  // Clip (inclusive, in the slot's samples) and record into the atlas.
  const int n = hrScale_, band = slot * kWideRows * n;
  hrgpu::Segment &s = grQ_->cur;
  v.y0 += band * kSub;
  v.y1 += band * kSub;
  v.y2 += band * kSub;
  const bool textured = v.mode & hrgpu::FlagTextured;
  const int bm = blendMode_ & 3;
  if (maskCheck_)
    ++grMaskCheck_;
  hrgpu::Op op;
  op.kind = hrgpu::Op::Draw;
  op.blendMode = static_cast<uint8_t>(blend ? bm : 0);
  op.first = static_cast<uint32_t>(s.verts.size());
  op.count = 1;
  op.clipX0 = x0;
  op.clipY0 = y0 + band;
  op.clipX1 = x1;
  op.clipY1 = y1 + band;
  op.epoch = s.uploads;
  s.verts.push_back(v);
  ++grTris_;
  ++grWideVer_[slot];
  // The passes: see hrgpu::Pass. Records of one state in a row share theirs
  // (with Alpha last: every record of such a run writes the same bit 15).
  hrgpu::Pass pass[2] = {hrgpu::Pass::Opaque, hrgpu::Pass::Opaque};
  size_t np = 1;
  bool merge = true;
  if (blend && textured && bm == 2) {
    pass[0] = hrgpu::Pass::Sub2Opaque;
    pass[1] = hrgpu::Pass::Sub2Blend;
    np = 2;
    merge = false;
  } else if (blend) {
    pass[0] = hrgpu::Pass::Blend;
    if (!textured || maskSet_) {
      pass[1] = hrgpu::Pass::Alpha;
      np = 2;
    }
  }
  if (merge && s.wide.size() >= np) {
    hrgpu::Op *last = &s.wide[s.wide.size() - np];
    bool same = true;
    for (size_t i = 0; i < np && same; ++i)
      same = last[i].kind == hrgpu::Op::Draw && last[i].pass == pass[i] &&
             last[i].blendMode == op.blendMode && last[i].clipX0 == op.clipX0 &&
             last[i].clipY0 == op.clipY0 && last[i].clipX1 == op.clipX1 &&
             last[i].clipY1 == op.clipY1 && last[i].epoch == op.epoch &&
             last[i].first + last[i].count == op.first;
    // (A run with the mask bit set and one without differ in what Alpha writes.)
    if (same && np == 2)
      same = ((s.verts[last[0].first].mode ^ v.mode) & hrgpu::FlagMaskSet) == 0;
    if (same) {
      for (size_t i = 0; i < np; ++i)
        ++last[i].count;
      return;
    }
  }
  for (size_t i = 0; i < np; ++i) {
    op.pass = pass[i];
    s.wide.push_back(op);
  }
}

void GPU::grWideTriangle(int slot, const HiResTri &in, const RasterTarget &t) {
  GrTimer timer(*this);
  GrGeom geo;
  if (!grGeometry(in, geo))
    return;
  const Vertex &a = geo.a, &b = geo.b, &c = geo.c;
  if (std::max<int64_t>(t.clipX0, fdiv(std::min({a.x, b.x, c.x}), geo.S)) >
          std::min<int64_t>(t.clipX1, fdiv(std::max({a.x, b.x, c.x}), geo.S)) ||
      std::max<int64_t>(t.clipY0, fdiv(std::min({a.y, b.y, c.y}), geo.S)) >
          std::min<int64_t>(t.clipY1, fdiv(std::max({a.y, b.y, c.y}), geo.S)))
    return;
  std::lock_guard<std::mutex> lock(grQ_->mu);
  grCatchUp();
  grTexture(*geo.tri);
  hrgpu::Vert v = grVert(geo);
  // The dither goes by the VRAM position (by sample: n times it).
  const int k = (v.mode & hrgpu::FlagHrDither) ? hrScale_ : 1;
  v.mode |= static_cast<uint32_t>(t.dOffX * k & 3) << hrgpu::kDitherXShift |
            static_cast<uint32_t>(t.dOffY * k & 3) << hrgpu::kDitherYShift;
  grWideOp(slot, v, t.clipX0, t.clipY0, t.clipX1, t.clipY1, geo.tri->blend);
}

void GPU::grWideRect(int slot, const GrRect &r, int cx0, int cy0, int cx1, int cy1) {
  const int n = hrScale_;
  cx0 = std::max(cx0, r.x * n);
  cy0 = std::max(cy0, r.y * n);
  cx1 = std::min(cx1, (r.x + r.w) * n - 1);
  cy1 = std::min(cy1, (r.y + r.h) * n - 1);
  if (cx0 > cx1 || cy0 > cy1)
    return;
  std::lock_guard<std::mutex> lock(grQ_->mu);
  grCatchUp();
  hrgpu::Vert v{};
  v.x0 = r.x * n * kSub;
  v.y0 = r.y * n * kSub;
  v.x1 = (r.x + r.w) * n * kSub;
  v.y1 = (r.y + r.h) * n * kSub;
  v.col[0] = r.colour;
  v.mode = hrgpu::FlagRect | static_cast<uint32_t>(blendMode_ & 3) << 12;
  if (r.blend)
    v.mode |= hrgpu::FlagBlend;
  if (r.raw)
    v.mode |= hrgpu::FlagRaw;
  if (r.masked && maskSet_)
    v.mode |= hrgpu::FlagMaskSet;
  switch (r.src) {
  case GrRect::Flat: break;
  case GrRect::Texture: {
    v.mode |= hrgpu::FlagTextured;
    v.uv01 = static_cast<uint32_t>(r.u) | static_cast<uint32_t>(r.v) << 16;
    v.tex = static_cast<uint32_t>(currentTexpage_ & 0xFFFF) | static_cast<uint32_t>(r.clut) << 16;
    v.win = grWindow();
    const uint32_t depth = (currentTexpage_ >> 7) & 3;
    const int sh = depth == 0 ? 2 : depth == 1 ? 1 : 0;
    const int tpX = (currentTexpage_ & 0xF) * 64, tpY = ((currentTexpage_ >> 4) & 1) * 256;
    const bool allU = r.u + r.w > 256 || texWindowMaskX_, allV = r.v + r.h > 256 || texWindowMaskY_;
    grUpload(tpX + ((allU ? 0 : r.u) >> sh), tpY + (allV ? 0 : r.v),
             tpX + ((allU ? 255 : r.u + r.w - 1) >> sh), tpY + (allV ? 255 : r.v + r.h - 1));
    grClut(depth, r.clut);
    break;
  }
  case GrRect::Vram:
    v.mode |= hrgpu::FlagTextured | hrgpu::FlagCopy;
    v.uv01 = static_cast<uint32_t>(r.u) | static_cast<uint32_t>(r.v) << 16;
    grUpload(r.u, r.v, r.u + r.w - 1, r.v + r.h - 1);
    break;
  case GrRect::Slot: {
    v.mode |= hrgpu::FlagTextured | hrgpu::FlagWideSrc;
    v.uv01 = static_cast<uint32_t>(r.u * n) | static_cast<uint32_t>(r.v * n) << 16;
    // A draw can't sample the image it draws into: the slot is copied first
    // (once, while it isn't drawn into: the effects draw many tiles of the
    // buffer on show). A slot drawn into itself: only the tile, every time.
    if (r.slot == slot || grSrcSlot_ != r.slot || grSrcVer_ != grWideVer_[r.slot]) {
      const int band = r.slot * kWideRows * n;
      hrgpu::Op op;
      op.kind = hrgpu::Op::Copy;
      op.first = static_cast<uint32_t>(r.slot);
      op.clipX0 = r.slot == slot ? r.u * n : 0;
      op.clipY0 = band + (r.slot == slot ? r.v * n : 0);
      op.clipX1 = (r.slot == slot ? (r.u + r.w) * n : wsW_ * n) - 1;
      op.clipY1 = band + (r.slot == slot ? (r.v + r.h) * n : kWideRows * n) - 1;
      op.epoch = grQ_->cur.uploads;
      grQ_->cur.wide.push_back(op);
      grSrcSlot_ = r.slot == slot ? -1 : r.slot;
      grSrcVer_ = grWideVer_[r.slot];
    }
    break;
  }
  }
  grWideOp(slot, v, cx0, cy0, cx1, cy1, r.blend);
}

void GPU::wideHold() {
  for (WideSlot &w : wide_)
    if (w.key.load(std::memory_order_relaxed))
      w.hold.store(kWideHold, std::memory_order_relaxed);
  grSrcSlot_ = -1;
}

} // namespace ps1::gpu
