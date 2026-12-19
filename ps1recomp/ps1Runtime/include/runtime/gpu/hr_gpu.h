#pragma once
// GPU replay of the high-res pass (docs/notes/hardware-renderer.md,
// increment 4, "GPU replay").
//
// With an internal resolution above 1x, the CPU's shadow pass draws every
// polygon again at N x N samples per pixel into a display-only copy of VRAM.
// In GPU replay mode the game thread does not draw those samples. It keeps
// doing everything else the shadow pass does on the CPU:
//   - the per-pixel tags (hrTag_), so the display still shows a block's
//     samples only while its tag equals the VRAM word;
//   - "materializing": a stale block a polygon touches is first filled with
//     its 1x word, here recorded as (VRAM index, word) for the GPU to fill;
// and records each polygon as GPU vertices. The presenter replays that
// stream, in order, into an N x render target, and composes the display
// area from it (tag current) or the 1x word (tag stale).
//
// Ordering. A segment's materializations are drawn first, then its ops in
// order. The game thread starts a new segment when a block to materialize
// was already drawn in the current one, so hoisting them is never seen.
// Textures are sampled from a GPU copy of 1x VRAM that is updated by
// Upload ops: before a textured polygon, the 16x16 tiles of VRAM it can
// sample that the CPU has written since they were last sent are sent.
//
// This file is backend-neutral: the stream (built on the game thread,
// replayed by GL or Vulkan on the presenter's thread) and the queue between
// them. Not used by the CPU shadow path.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace ps1::gpu::hrgpu {

// One triangle, as the replay shaders read it: one instance of six vertices
// (hr_replay.glsl hrCorner). The fragment shader has all three corners and
// computes each sample's coverage, texture coordinate and colour from exact
// integer edge functions, as the CPU raster does, instead of from
// interpolated floats.
struct Vert {
  // Positions in 1/16 of an N x sample. Sample (sx, sy) is the point the CPU
  // raster tests; the shader puts it at a pixel centre.
  int32_t x0, y0, x1, y1, x2, y2;
  uint32_t uv01;   // u0 | v0 << 8 | u1 << 16 | v1 << 24
  uint32_t uv2;    // u2 | v2 << 8
  uint32_t col[3]; // per corner: r | g << 8 | b << 16
  uint32_t tex;    // tpage (low 16) | clut << 16
  uint32_t mode;   // Flag* | blend mode << 12
  uint32_t win;    // mask x | mask y << 8 | offset x << 16 | offset y << 24 (texels)
  uint32_t box;    // the UV box: uLo | uHi << 8 | vLo << 16 | vHi << 24
  float iz[3];     // persp: each corner's 1/z (scaled)
  // FlagRect: an axis-aligned rectangle of 1x pixels instead (sprites, fills,
  // line pixels in the wide buffers): (x0, y0) its top left and (x1, y1) its
  // bottom right (exclusive), still in 1/16 sample. uv01: its first texel,
  // u | v << 16 (FlagCopy: a VRAM position; FlagWideSrc: a sample of the
  // wide-slot copy). col[0]: its colour.
};
static_assert(sizeof(Vert) == 72);

enum : uint32_t {
  FlagTextured = 1u << 0,
  FlagGouraud = 1u << 1,
  FlagRaw = 1u << 2,      // texture not modulated
  FlagBlend = 1u << 3,    // semi-transparent
  FlagDither = 1u << 4,   // the 4x4 dither (E1 and the primitive allow it)
  FlagHrDither = 1u << 5, // ... indexed by sample instead of 1x pixel
  FlagPersp = 1u << 6,    // (u, v, q) are u/z, v/z, 1/z
  FlagFilter = 1u << 7,   // bilinear texture filtering (CLUT-aware)
  FlagMaskSet = 1u << 8,  // E6: written samples get bit 15
  FlagPrecise = 1u << 9,  // positions are sub-sample (else whole samples x 16)
  FlagRect = 1u << 10,    // a rectangle (Vert)
  FlagCopy = 1u << 11,    // ... of VRAM words as they are, transparent ones too
  // (bits 12-13: the blend mode)
  // Bits 14-15, 16-17: added to the dither position (the wide buffers' origin
  // in VRAM).
  kDitherXShift = 14,
  kDitherYShift = 16,
  FlagWideSrc = 1u << 18, // a rectangle textured from the copy of a wide slot
};

// What a draw does with the destination, by blend state. A textured
// semi-transparent polygon blends only where the texel's bit 15 is set: the
// shader gives every fragment its own factor through alpha (see the replay
// shaders), except mode 2 (B - F), which needs two passes.
enum class Pass : uint8_t {
  Opaque = 0,       // no blending
  Blend = 1,        // blending, factor per fragment (modes 0, 1, 3; untextured 2)
  Sub2Opaque = 2,   // mode 2 textured: the texels without bit 15
  Sub2Blend = 3,    // mode 2 textured: the texels with bit 15, B - F
  // Wide buffers only, after a Blend draw of the same records: writes just
  // bit 15 (the target's alpha), which that draw's blending can't give
  // (untextured, or with the mask bit set by E6). Framebuffer effects read it.
  Alpha = 4,
};

// The wide buffers (GPU::WideSlot) are one image, the atlas: slot s is the
// rows [s * kWideRows * n, (s + 1) * kWideRows * n).
inline constexpr int kWideSlots = 4, kWideRows = 256;

struct Op {
  // Copy (wide list only): the atlas rectangle clipX0.. (inclusive) of slot
  // `first` to the same place in the slot copy FlagWideSrc samples.
  enum Kind : uint8_t { Draw, Upload, Copy } kind = Draw;
  Pass pass = Pass::Opaque;
  uint8_t blendMode = 0;
  // Draw: triangles (Segment::verts records) [first, first + count); clip
  // in samples (inclusive).
  uint32_t first = 0, count = 0;
  int32_t clipX0 = 0, clipY0 = 0, clipX1 = 0, clipY1 = 0;
  // Upload: a VRAM rectangle whose words follow in Segment::words at `first`.
  uint16_t x = 0, y = 0, w = 0, h = 0;
  // Wide list: how many of the segment's Upload ops come before this one.
  uint32_t epoch = 0;
};

// Materializations first (instanced N x N quads: VRAM index, word), then the
// ops in order. Draws into the wide atlas are a list of their own, so a
// replayer draws long runs into one target (switching render targets is
// costly, above all on phones): only the uploads tie the two lists together
// (Op::epoch).
struct Segment {
  std::vector<uint32_t> mat; // pairs: VRAM index, word
  std::vector<Vert> verts;
  std::vector<Op> ops;
  std::vector<Op> wide;
  std::vector<uint16_t> words;
  uint32_t uploads = 0; // Upload ops in `ops`
  bool empty() const { return mat.empty() && ops.empty() && wide.empty(); }
  size_t bytes() const {
    return mat.size() * 4 + verts.size() * sizeof(Vert) +
           (ops.size() + wide.size()) * sizeof(Op) + words.size() * 2;
  }
};

// Runs a segment's lists in an order both allow: `upload(i, j)` for the
// Upload ops [i, j), `draw(ops, i, j)` for a run of `ops`' draws, `wide(i, j)`
// for a run of the wide list. A draw never moves across an upload.
template <class Upload, class Draw, class Wide>
void runLists(const Segment &s, Upload upload, Draw draw, Wide wide) {
  size_t k = 0, w = 0;
  uint32_t done = 0; // uploads run so far
  for (;;) {
    size_t e = k;
    while (e < s.ops.size() && s.ops[e].kind != Op::Upload)
      ++e;
    if (e > k)
      draw(k, e);
    k = e;
    e = w;
    while (e < s.wide.size() && s.wide[e].epoch <= done)
      ++e;
    if (e > w)
      wide(w, e);
    w = e;
    if (k == s.ops.size())
      return; // (a wide op's epoch never passes the last upload)
    // The uploads up to the next wide op, or the whole run.
    const uint32_t stop = w < s.wide.size() ? s.wide[w].epoch : ~0u;
    e = k;
    while (e < s.ops.size() && s.ops[e].kind == Op::Upload && done < stop) {
      ++e;
      ++done;
    }
    upload(k, e);
    k = e;
  }
}

// Everything recorded up to one VBlank snapshot.
struct Packet {
  uint64_t seq = 0;
  // The replay target is (re)made at this scale before the segments: on a
  // mode or scale switch, a save state, a reset, or an overflow. Every block
  // is stale on the CPU then, so the target's old content is never shown,
  // and every VRAM tile is sent again before a polygon samples it.
  int reset = 0;
  // With `reset`: the wide atlas's width in 1x pixels (0: no widescreen).
  // Its content is kept when neither the scale nor the width changes.
  int wideW = 0;
  std::vector<Segment> segs;
};

// The game thread appends, the VBlank snapshot seals, the presenter takes.
class Queue {
public:
  std::mutex mu; // the game thread holds it while it records one polygon
  // Game thread, under mu: the segment being recorded.
  Segment cur;
  Packet open;        // the packet being recorded (its reset, its sealed segments)
  uint32_t segId = 1; // the current segment's id (game thread's stamps; under mu)
  // Ends the current segment (under mu).
  void cut();
  // Seals the open packet (under mu) and returns its sequence number. The
  // VBlank snapshot calls it after copying the tags, so every tag it saw
  // was set by a polygon whose ops are in a packet <= that number.
  // *dropped: the queue is (still) overflowed, so the tags the caller saw
  // may refer to dropped packets.
  uint64_t seal(bool *dropped = nullptr);
  // Presenter: every sealed packet with seq <= upTo, oldest first.
  std::vector<Packet> take(uint64_t upTo);
  // A presenter that falls behind by more than this drops what it has not
  // replayed; the game thread then starts over (all tags stale).
  static constexpr size_t kMaxBytes = 96u << 20;
  bool overflowed() const { return overflow_; } // under mu
  // Presenter: its target was lost (a new GL context): drops what is
  // queued, and the game thread starts over as after an overflow.
  void requestRestart() {
    std::lock_guard<std::mutex> l(mu);
    sealed_.clear();
    bytes_ = 0;
    overflow_ = true;
  }
  void clearOverflow() { overflow_ = false; }
  // Drops everything recorded and not taken; the next packet remakes the
  // target at `scale`, and the wide atlas `wideW` wide (under mu).
  void restart(int scale, int wideW = 0);

private:
  std::vector<Packet> sealed_;
  uint64_t seq_ = 0;
  size_t bytes_ = 0;
  bool overflow_ = false;
};

} // namespace ps1::gpu::hrgpu
