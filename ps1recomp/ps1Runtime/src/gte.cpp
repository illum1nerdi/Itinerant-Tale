// ps1Runtime -- GTE Runtime Implementation
// PS1-accurate fixed-point math for all 22 GTE commands

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <runtime/gte.h>
#include <runtime/gpu/widescreen.h>
#include <runtime/gpu/model_replace.h>

namespace ps1 {

// CLZ (Count Leading Zeros)

static int countLeadingZeros(uint32_t val) {
  if (val == 0)
    return 32;
#ifdef __GNUC__
  return __builtin_clz(val);
#else
  int n = 0;
  if ((val & 0xFFFF0000) == 0) {
    n += 16;
    val <<= 16;
  }
  if ((val & 0xFF000000) == 0) {
    n += 8;
    val <<= 8;
  }
  if ((val & 0xF0000000) == 0) {
    n += 4;
    val <<= 4;
  }
  if ((val & 0xC0000000) == 0) {
    n += 2;
    val <<= 2;
  }
  if ((val & 0x80000000) == 0) {
    n += 1;
  }
  return n;
#endif
}

// Newton-Raphson Division Table

// psx-spx, "GTE Division Inaccuracy", gives the console's table as this formula.
static constexpr std::array<uint8_t, 257> s_unrTable = [] {
  std::array<uint8_t, 257> table{};
  for (int i = 0; i < 257; i++)
    table[i] = static_cast<uint8_t>(std::max(0, (0x40000 / (i + 0x100) + 1) / 2 - 0x101));
  return table;
}();

// Register Access

// Registers narrower than 32 bits read back sign- or zero-extended, whatever
// was written to their upper half (psx-spx "GTE Registers"; checked against
// the console's own results, ps1-tests gte/test-all). The extension is done on
// reads, so code that fills cop2d/cop2c directly gets it too.
static uint32_t sext16(uint32_t v) {
  return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v)));
}

static uint32_t irToFiveBits(uint32_t ir) {
  return static_cast<uint32_t>(std::clamp(static_cast<int16_t>(ir) >> 7, 0, 0x1F));
}

uint32_t GTE::readData(CPUContext *ctx, uint8_t reg) {
  reg &= 0x1F;
  switch (reg) {
  case GTE_VZ0:
  case GTE_VZ1:
  case GTE_VZ2:
  case GTE_IR0:
  case GTE_IR1:
  case GTE_IR2:
  case GTE_IR3:
    return sext16(ctx->cop2d[reg]);
  case GTE_OTZ:
  case GTE_SZ0:
  case GTE_SZ1:
  case GTE_SZ2:
  case GTE_SZ3:
    return ctx->cop2d[reg] & 0xFFFF;
  case GTE_SXYP:
    return ctx->cop2d[GTE_SXY2];
  case GTE_IRGB:
  case GTE_ORGB:
    return irToFiveBits(ctx->cop2d[GTE_IR1]) |
           (irToFiveBits(ctx->cop2d[GTE_IR2]) << 5) |
           (irToFiveBits(ctx->cop2d[GTE_IR3]) << 10);
  case GTE_LZCS:
    return ctx->cop2d[GTE_LZCS];
  case GTE_LZCR: {
    int32_t val = static_cast<int32_t>(ctx->cop2d[GTE_LZCS]);
    if (val >= 0)
      return countLeadingZeros(val);
    return countLeadingZeros(~static_cast<uint32_t>(val));
  }
  default:
    return ctx->cop2d[reg];
  }
}

void GTE::writeData(CPUContext *ctx, uint8_t reg, uint32_t val) {
  reg &= 0x1F;
  switch (reg) {
  case GTE_IRGB:
    ctx->cop2d[GTE_IR1] = (val & 0x1F) * 0x80;
    ctx->cop2d[GTE_IR2] = ((val >> 5) & 0x1F) * 0x80;
    ctx->cop2d[GTE_IR3] = ((val >> 10) & 0x1F) * 0x80;
    break;
  case GTE_ORGB:
  case GTE_LZCR:
    break; // read-only
  case GTE_SXYP:
    ctx->cop2d[GTE_SXY0] = ctx->cop2d[GTE_SXY1];
    ctx->cop2d[GTE_SXY1] = ctx->cop2d[GTE_SXY2];
    ctx->cop2d[GTE_SXY2] = val;
    break;
  default:
    ctx->cop2d[reg] = val;
    break;
  }
}

uint32_t GTE::readControl(CPUContext *ctx, uint8_t reg) {
  reg &= 0x1F;
  switch (reg) {
  case GTE_RT33:
  case GTE_L33:
  case GTE_LB3:
  case GTE_H: // unsigned, but the console sign-extends it on reads
  case GTE_DQA:
  case GTE_ZSF3:
  case GTE_ZSF4:
    return sext16(ctx->cop2c[reg]);
  default:
    return ctx->cop2c[reg];
  }
}

void GTE::writeControl(CPUContext *ctx, uint8_t reg, uint32_t val) {
  reg &= 0x1F;
  if (reg == GTE_FLAG) {
    // Bits 0-11 do not exist and bit 31 is always the summary of the others.
    val &= 0x7FFFF000;
    if (val & 0x7F87E000)
      val |= gte_flag::ERROR_FLAG;
  }
  ctx->cop2c[reg] = val;
}

// Internal Helpers

void GTE::getVector(CPUContext *ctx, uint8_t v, int16_t &vx, int16_t &vy,
                    int16_t &vz) {
  switch (v) {
  case 0:
    vx = lo16(ctx->cop2d[GTE_VXY0]);
    vy = hi16(ctx->cop2d[GTE_VXY0]);
    vz = lo16(ctx->cop2d[GTE_VZ0]);
    break;
  case 1:
    vx = lo16(ctx->cop2d[GTE_VXY1]);
    vy = hi16(ctx->cop2d[GTE_VXY1]);
    vz = lo16(ctx->cop2d[GTE_VZ1]);
    break;
  case 2:
    vx = lo16(ctx->cop2d[GTE_VXY2]);
    vy = hi16(ctx->cop2d[GTE_VXY2]);
    vz = lo16(ctx->cop2d[GTE_VZ2]);
    break;
  case 3:
    vx = static_cast<int16_t>(ctx->cop2d[GTE_IR1]);
    vy = static_cast<int16_t>(ctx->cop2d[GTE_IR2]);
    vz = static_cast<int16_t>(ctx->cop2d[GTE_IR3]);
    break;
  }
}

void GTE::getMatrix(CPUContext *ctx, uint8_t m, int16_t mat[3][3]) {
  const uint8_t base = m * 8; // RT=0, L=8, LC=16
  if (m >= 3) {
    // There is no fourth matrix: the console multiplies by these leftovers
    // instead (psx-spx "MVMVA", mx=3).
    const int16_t red = static_cast<int16_t>((ctx->cop2d[GTE_RGBC] & 0xFF) << 4);
    mat[0][0] = static_cast<int16_t>(-red);
    mat[0][1] = red;
    mat[0][2] = static_cast<int16_t>(ctx->cop2d[GTE_IR0]);
    for (int i = 0; i < 3; i++) {
      mat[1][i] = lo16(ctx->cop2c[GTE_RT13RT21]);
      mat[2][i] = lo16(ctx->cop2c[GTE_RT22RT23]);
    }
    return;
  }
  mat[0][0] = lo16(ctx->cop2c[base + 0]);
  mat[0][1] = hi16(ctx->cop2c[base + 0]);
  mat[0][2] = lo16(ctx->cop2c[base + 1]);
  mat[1][0] = hi16(ctx->cop2c[base + 1]);
  mat[1][1] = lo16(ctx->cop2c[base + 2]);
  mat[1][2] = hi16(ctx->cop2c[base + 2]);
  mat[2][0] = lo16(ctx->cop2c[base + 3]);
  mat[2][1] = hi16(ctx->cop2c[base + 3]);
  mat[2][2] = lo16(ctx->cop2c[base + 4]);
}

void GTE::getTranslation(CPUContext *ctx, uint8_t tv, int32_t tr[3]) {
  switch (tv) {
  case 0:
    tr[0] = static_cast<int32_t>(ctx->cop2c[GTE_TRX]);
    tr[1] = static_cast<int32_t>(ctx->cop2c[GTE_TRY]);
    tr[2] = static_cast<int32_t>(ctx->cop2c[GTE_TRZ]);
    break;
  case 1:
    tr[0] = static_cast<int32_t>(ctx->cop2c[GTE_RBK]);
    tr[1] = static_cast<int32_t>(ctx->cop2c[GTE_GBK]);
    tr[2] = static_cast<int32_t>(ctx->cop2c[GTE_BBK]);
    break;
  case 2:
    tr[0] = static_cast<int32_t>(ctx->cop2c[GTE_RFC]);
    tr[1] = static_cast<int32_t>(ctx->cop2c[GTE_GFC]);
    tr[2] = static_cast<int32_t>(ctx->cop2c[GTE_BFC]);
    break;
  case 3:
    tr[0] = 0;
    tr[1] = 0;
    tr[2] = 0;
    break;
  }
}

// MAC0 is a 32-bit result: FLAG.16/15 say it did not fit.
void GTE::checkMAC0(CPUContext *ctx, int64_t val) {
  if (val > INT64_C(0x7FFFFFFF))
    ctx->cop2c[GTE_FLAG] |= gte_flag::MAC0_OF;
  else if (val < -INT64_C(0x80000000))
    ctx->cop2c[GTE_FLAG] |= gte_flag::MAC0_UF;
}

// MAC1-3 are summed in a 44-bit accumulator that is checked, and wraps, after
// every addition (psx-spx "GTE Saturation": FLAG.30-25, "larger than 43 bits").
int64_t GTE::accumulate(CPUContext *ctx, int64_t val, uint8_t macIdx) {
  constexpr int64_t kLimit = INT64_C(1) << 43;
  if (static_cast<uint64_t>(val + kLimit) >> 44) [[unlikely]] {
    ctx->cop2c[GTE_FLAG] |= (val < 0 ? gte_flag::MAC1_UF : gte_flag::MAC1_OF) >> (macIdx - 1);
    return static_cast<int64_t>(static_cast<uint64_t>(val) << 20) >> 20;
  }
  return val;
}

int32_t GTE::clampIR(CPUContext *ctx, int32_t val, uint8_t irIdx, bool lm) {
  int32_t lo = lm ? 0 : -0x8000;
  int32_t hi = 0x7FFF;
  if (irIdx == 0) {
    lo = 0;
    hi = 0x1000;
  }

  if (val < lo) {
    if (irIdx == 0)
      ctx->cop2c[GTE_FLAG] |= gte_flag::IR0_SATURATED;
    else if (irIdx == 1)
      ctx->cop2c[GTE_FLAG] |= gte_flag::IR1_SATURATED;
    else if (irIdx == 2)
      ctx->cop2c[GTE_FLAG] |= gte_flag::IR2_SATURATED;
    else if (irIdx == 3)
      ctx->cop2c[GTE_FLAG] |= gte_flag::IR3_SATURATED;
    return lo;
  }
  if (val > hi) {
    if (irIdx == 0)
      ctx->cop2c[GTE_FLAG] |= gte_flag::IR0_SATURATED;
    else if (irIdx == 1)
      ctx->cop2c[GTE_FLAG] |= gte_flag::IR1_SATURATED;
    else if (irIdx == 2)
      ctx->cop2c[GTE_FLAG] |= gte_flag::IR2_SATURATED;
    else if (irIdx == 3)
      ctx->cop2c[GTE_FLAG] |= gte_flag::IR3_SATURATED;
    return hi;
  }
  return val;
}

void GTE::setMAC(CPUContext *ctx, int64_t mac1, int64_t mac2, int64_t mac3,
                 bool sf) {
  int shift = sf ? 12 : 0;
  mac1 = accumulate(ctx, mac1, 1);
  mac2 = accumulate(ctx, mac2, 2);
  mac3 = accumulate(ctx, mac3, 3);
  ctx->cop2d[GTE_MAC1] =
      static_cast<uint32_t>(static_cast<int32_t>(mac1 >> shift));
  ctx->cop2d[GTE_MAC2] =
      static_cast<uint32_t>(static_cast<int32_t>(mac2 >> shift));
  ctx->cop2d[GTE_MAC3] =
      static_cast<uint32_t>(static_cast<int32_t>(mac3 >> shift));
}

void GTE::setIR(CPUContext *ctx, int32_t ir1, int32_t ir2, int32_t ir3,
                bool lm) {
  ctx->cop2d[GTE_IR1] = static_cast<uint32_t>(clampIR(ctx, ir1, 1, lm));
  ctx->cop2d[GTE_IR2] = static_cast<uint32_t>(clampIR(ctx, ir2, 2, lm));
  ctx->cop2d[GTE_IR3] = static_cast<uint32_t>(clampIR(ctx, ir3, 3, lm));
}

void GTE::setMAC0(CPUContext *ctx, int64_t val) {
  checkMAC0(ctx, val);
  ctx->cop2d[GTE_MAC0] = static_cast<uint32_t>(static_cast<int32_t>(val));
}

void GTE::setIR0(CPUContext *ctx, int32_t val, bool /*lm*/) {
  ctx->cop2d[GTE_IR0] = static_cast<uint32_t>(clampIR(ctx, val, 0, true));
}

void GTE::pushSXY(CPUContext *ctx, int32_t sx, int32_t sy) {
  ctx->cop2d[GTE_SXY0] = ctx->cop2d[GTE_SXY1];
  ctx->cop2d[GTE_SXY1] = ctx->cop2d[GTE_SXY2];
  int32_t csx = sx, csy = sy;
  if (sx < -0x400) {
    csx = -0x400;
    ctx->cop2c[GTE_FLAG] |= gte_flag::SX2_SATURATED;
  }
  if (sx > 0x3FF) {
    csx = 0x3FF;
    ctx->cop2c[GTE_FLAG] |= gte_flag::SX2_SATURATED;
  }
  if (sy < -0x400) {
    csy = -0x400;
    ctx->cop2c[GTE_FLAG] |= gte_flag::SY2_SATURATED;
  }
  if (sy > 0x3FF) {
    csy = 0x3FF;
    ctx->cop2c[GTE_FLAG] |= gte_flag::SY2_SATURATED;
  }
  ctx->cop2d[GTE_SXY2] =
      static_cast<uint32_t>((static_cast<uint16_t>(csx) & 0xFFFF) |
                            (static_cast<uint16_t>(csy) << 16));
}

void GTE::pushSZ(CPUContext *ctx, int32_t sz) {
  ctx->cop2d[GTE_SZ0] = ctx->cop2d[GTE_SZ1];
  ctx->cop2d[GTE_SZ1] = ctx->cop2d[GTE_SZ2];
  ctx->cop2d[GTE_SZ2] = ctx->cop2d[GTE_SZ3];
  if (sz < 0) {
    sz = 0;
    ctx->cop2c[GTE_FLAG] |= gte_flag::SZ3_OTZ_SAT;
  }
  if (sz > 0xFFFF) {
    sz = 0xFFFF;
    ctx->cop2c[GTE_FLAG] |= gte_flag::SZ3_OTZ_SAT;
  }
  ctx->cop2d[GTE_SZ3] = static_cast<uint32_t>(sz);
}

void GTE::pushRGB(CPUContext *ctx, uint8_t r, uint8_t g, uint8_t b,
                  uint8_t cd) {
  ctx->cop2d[GTE_RGB0] = ctx->cop2d[GTE_RGB1];
  ctx->cop2d[GTE_RGB1] = ctx->cop2d[GTE_RGB2];
  ctx->cop2d[GTE_RGB2] = r | (static_cast<uint32_t>(g) << 8) |
                         (static_cast<uint32_t>(b) << 16) |
                         (static_cast<uint32_t>(cd) << 24);
}

// Perspective division, `(H * 0x20000) / SZ3` as the hardware computes it:
// normalise the divisor, look up a seed reciprocal, then refine it with two
// Newton-Raphson steps. psx-spx, "GTE Division Inaccuracy":
//
//   z = count_leading_zeroes(SZ3)
//   n = H << z ; d = SZ3 << z
//   u = unr_table[(d - 0x7FC0) >> 7] + 0x101
//   d = (0x2000080 - d * u) >> 8
//   d = (0x0000080 + d * u) >> 8
//   n = min(0x1FFFF, (n * d + 0x8000) >> 16)
//
// Both refinement steps are what turn the ~0x101-scale seed into a 0x10000
// scale reciprocal. Without them the quotient comes out ~100x too small and
// every projected vertex collapses onto the screen origin, which makes each
// triangle degenerate -- measured in Crash Bandicoot as 99.6% of ~800k
// triangles with zero area, SX2 = -1 where the hardware gives -123.
uint32_t GTE::divide(CPUContext *ctx, uint16_t h, uint16_t sz3) {
  // Overflow when the result would not fit 1.17: H >= SZ3*2.
  if (sz3 == 0 || static_cast<uint32_t>(h) >= static_cast<uint32_t>(sz3) * 2) {
    ctx->cop2c[GTE_FLAG] |= gte_flag::DIV_OVERFLOW;
    return 0x1FFFF;
  }
  const int shift = countLeadingZeros(sz3) - 16;
  const uint64_t n = static_cast<uint64_t>(h) << shift;
  uint64_t d = static_cast<uint64_t>(sz3) << shift;

  // d is normalised to [0x8000, 0xFFFF], so the index lands in [0, 0x100].
  const uint32_t idx = static_cast<uint32_t>((d - 0x7FC0) >> 7);
  const uint64_t u = static_cast<uint64_t>(s_unrTable[idx]) + 0x101;

  d = (0x2000080 - d * u) >> 8;
  d = (0x0000080 + d * u) >> 8;

  return static_cast<uint32_t>(std::min<uint64_t>((n * d + 0x8000) >> 16, 0x1FFFF));
}

// MVMVA core

int64_t GTE::doMVMVA(CPUContext *ctx, uint8_t mx, uint8_t mv, uint8_t tv,
                     bool sf, bool lm) {
  int16_t mat[3][3];
  int16_t vx, vy, vz;
  int32_t tr[3];
  getMatrix(ctx, mx, mat);
  getVector(ctx, mv, vx, vy, vz);
  getTranslation(ctx, tv, tr);

  const int16_t v[3] = {vx, vy, vz};
  int64_t mac[3];
  for (int i = 0; i < 3; i++) {
    const uint8_t idx = static_cast<uint8_t>(i + 1);
    int64_t sum = accumulate(ctx, (static_cast<int64_t>(tr[i]) << 12) + mat[i][0] * v[0], idx);
    if (tv == 2) {
      // Hardware bug: with the far colour as translation, the first sum only
      // sets flags and is then dropped (psx-spx "MVMVA", cv=2).
      clampIR(ctx, static_cast<int32_t>(sum >> (sf ? 12 : 0)), idx, false);
      sum = 0;
    }
    sum = accumulate(ctx, sum + mat[i][1] * v[1], idx);
    mac[i] = accumulate(ctx, sum + mat[i][2] * v[2], idx);
  }

  setMAC(ctx, mac[0], mac[1], mac[2], sf);
  setIR(ctx, static_cast<int32_t>(ctx->cop2d[GTE_MAC1]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC2]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC3]), lm);
  return mac[2];
}

// RTPS core (single vertex)

void GTE::doRTPS(CPUContext *ctx, uint8_t vecIdx, bool sf, bool lm,
                 bool lastVertex) {
  // Rotation x Vector + Translation
  const uint32_t flagBefore = ctx->cop2c[GTE_FLAG];
  const int64_t mac3 = doMVMVA(ctx, 0, vecIdx, 0, sf, lm);

  // Depth is MAC3 >> 12 whatever sf says, and it alone decides FLAG.22, tested
  // against the signed range even with lm set (psx-spx "RTPS": the IR3 flag).
  const int32_t depth = static_cast<int32_t>(mac3 >> 12);
  ctx->cop2c[GTE_FLAG] = (ctx->cop2c[GTE_FLAG] & ~gte_flag::IR3_SATURATED) |
                         (flagBefore & gte_flag::IR3_SATURATED);
  clampIR(ctx, depth, 3, false);

  // Push SZ FIFO
  pushSZ(ctx, depth);

  // Perspective division: n = H * 0x20000 / SZ3
  uint32_t quotient = divide(ctx, static_cast<uint16_t>(ctx->cop2c[GTE_H]),
                             static_cast<uint16_t>(ctx->cop2d[GTE_SZ3]));

  // Screen X,Y: from the saturated IR1/IR2, not from MAC1/MAC2.
  int64_t sx = static_cast<int64_t>(static_cast<int16_t>(ctx->cop2d[GTE_IR1])) * quotient +
               static_cast<int32_t>(ctx->cop2c[GTE_OFX]);
  const int64_t sy =
      static_cast<int64_t>(static_cast<int16_t>(ctx->cop2d[GTE_IR2])) * quotient +
      static_cast<int32_t>(ctx->cop2c[GTE_OFY]);
  // Both sums go through MAC0, so they set its flags (on the unsqueezed X).
  checkMAC0(ctx, sx);
  checkMAC0(ctx, sy);
  if (ps1::gpu::gtetag::on()) {
    // Widescreen / the 3D-2D overlay (runtime/gpu/widescreen.h): squeeze X
    // about OFX (1/1 at 4:3), and remember the word with its original X.
    const int64_t ofx = static_cast<int64_t>(static_cast<int32_t>(ctx->cop2c[GTE_OFX]));
    const int64_t origFull = sx, orig = sx >> 16;
    if (ps1::gpu::gtetag::g_squeezeNum != ps1::gpu::gtetag::g_squeezeDen)
      sx = ofx + (sx - ofx) * ps1::gpu::gtetag::g_squeezeNum / ps1::gpu::gtetag::g_squeezeDen;
    pushSXY(ctx, static_cast<int32_t>(sx >> 16), static_cast<int32_t>(sy >> 16));
    // The sub-pixel part the SXY word drops (the Geometry setting's Clean
    // mode): only when the word is the unsaturated whole part of sx/sy, so
    // whole part + fraction is the point the console draws at.
    // A vertex nearer than H/2 overflows the divide (quotient 0x1FFFF): the
    // console draws it pulled in towards OFX, and so do we, at the depth
    // that projects it there (H / quotient), so that its texture maps
    // without a warp (the near-camera wall corners).
    const uint16_t h = static_cast<uint16_t>(ctx->cop2c[GTE_H]);
    const uint16_t sz3 = static_cast<uint16_t>(ctx->cop2d[GTE_SZ3]);
    const int64_t ix = sx >> 16, iy = sy >> 16;
    ps1::gpu::gtetag::Precise p;
    const bool overflow = static_cast<uint32_t>(h) >= static_cast<uint32_t>(sz3) * 2;
    const uint32_t z = overflow ? (static_cast<uint32_t>(h) << 16) / std::max<uint32_t>(quotient, 1)
                                : sz3;
    static const bool legacy = [] { // PS1_PGXP_LEGACY (gpu.cpp)
      const char *e = std::getenv("PS1_PGXP_LEGACY");
      return e && *e && *e != '0';
    }();
    const bool precise = z != 0 && !(legacy && overflow) && ix >= -0x400 && ix <= 0x3FF && iy >= -0x400 && iy <= 0x3FF &&
                         orig >= -4096 && orig <= 4095;
    if (precise) {
      p.fx = static_cast<uint16_t>(sx & 0xFFFF);
      p.fy = static_cast<uint16_t>(sy & 0xFFFF);
      p.fox = static_cast<uint16_t>(origFull & 0xFFFF);
      p.z = static_cast<uint16_t>(std::min<uint32_t>(z, 0xFFFF));
    }
    ps1::gpu::gtetag::record(ctx->cop2d[GTE_SXY2],
                             static_cast<int32_t>(std::clamp<int64_t>(orig, -4096, 4095)),
                             precise ? &p : nullptr);
  } else {
    pushSXY(ctx, static_cast<int32_t>(sx >> 16), static_cast<int32_t>(sy >> 16));
  }
  if (ps1::gpu::modelrep::gtecap::g_on) {
    // Model replacement (runtime/gpu/model_replace.h): the word with its
    // input vector and the state that projected it.
    const bool sq = ps1::gpu::gtetag::on();
    ps1::gpu::modelrep::gtecap::record(
        ctx->cop2d[GTE_SXY2], ctx->cop2c, static_cast<int16_t>(ctx->cop2d[vecIdx * 2]),
        static_cast<int16_t>(ctx->cop2d[vecIdx * 2] >> 16),
        static_cast<int16_t>(ctx->cop2d[vecIdx * 2 + 1]), sq ? ps1::gpu::gtetag::g_squeezeNum : 1,
        sq ? ps1::gpu::gtetag::g_squeezeDen : 1);
  }

  if (lastVertex) {
    // Depth queuing: MAC0 = DQB + DQA * quotient
    int64_t mac0val =
        static_cast<int64_t>(static_cast<int32_t>(ctx->cop2c[GTE_DQB])) +
        static_cast<int64_t>(static_cast<int16_t>(ctx->cop2c[GTE_DQA])) *
            quotient;
    setMAC0(ctx, mac0val);
    setIR0(ctx, static_cast<int32_t>(mac0val >> 12), lm);
  }
}

// Color clamp helper

static uint8_t clampColor(CPUContext *ctx, int32_t val, uint32_t satFlag) {
  if (val < 0) {
    ctx->cop2c[GTE_FLAG] |= satFlag;
    return 0;
  }
  if (val > 255) {
    ctx->cop2c[GTE_FLAG] |= satFlag;
    return 255;
  }
  return static_cast<uint8_t>(val);
}

// MAC1-3 / 16 into the colour FIFO, with RGBC's code byte.
void GTE::pushColorFromMAC(CPUContext *ctx) {
  const uint8_t r = clampColor(ctx, static_cast<int32_t>(ctx->cop2d[GTE_MAC1]) >> 4,
                               gte_flag::COLOR_R_SAT);
  const uint8_t g = clampColor(ctx, static_cast<int32_t>(ctx->cop2d[GTE_MAC2]) >> 4,
                               gte_flag::COLOR_G_SAT);
  const uint8_t b = clampColor(ctx, static_cast<int32_t>(ctx->cop2d[GTE_MAC3]) >> 4,
                               gte_flag::COLOR_B_SAT);
  pushRGB(ctx, r, g, b, static_cast<uint8_t>(ctx->cop2d[GTE_RGBC] >> 24));
}

// The last stage of the colour commands: MAC and IR from a full-precision
// value, then the colour FIFO.
void GTE::finishColor(CPUContext *ctx, const int64_t mac[3], bool sf, bool lm) {
  setMAC(ctx, mac[0], mac[1], mac[2], sf);
  setIR(ctx, static_cast<int32_t>(ctx->cop2d[GTE_MAC1]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC2]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC3]), lm);
  pushColorFromMAC(ctx);
}

// RGBC * IR1-3, in MAC scale (<< 4).
void GTE::colorTimesIR(CPUContext *ctx, int64_t mac[3]) {
  for (int i = 0; i < 3; i++)
    mac[i] = static_cast<int64_t>((ctx->cop2d[GTE_RGBC] >> (i * 8)) & 0xFF) *
             static_cast<int16_t>(ctx->cop2d[GTE_IR1 + i]) * 16;
}

// Depth cue: MAC + (FC - MAC) * IR0. The difference goes through IR1-3, so it
// saturates to 16 bits (always signed, whatever lm says) and sets their flags.
void GTE::depthCue(CPUContext *ctx, int64_t mac[3], bool sf, bool lm) {
  const int64_t ir0 = static_cast<int16_t>(ctx->cop2d[GTE_IR0]);
  int64_t diff[3];
  for (int i = 0; i < 3; i++)
    diff[i] = (static_cast<int64_t>(static_cast<int32_t>(ctx->cop2c[GTE_RFC + i])) << 12) - mac[i];
  setMAC(ctx, diff[0], diff[1], diff[2], sf);
  setIR(ctx, static_cast<int32_t>(ctx->cop2d[GTE_MAC1]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC2]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC3]), false);
  for (int i = 0; i < 3; i++)
    mac[i] += static_cast<int16_t>(ctx->cop2d[GTE_IR1 + i]) * ir0;
  finishColor(ctx, mac, sf, lm);
}

// Light matrix x normal (no translation), then BK + colour matrix x IR.
void GTE::lightNormal(CPUContext *ctx, uint8_t vecIdx, bool sf, bool lm) {
  doMVMVA(ctx, 1, vecIdx, 3, sf, lm);
  doMVMVA(ctx, 2, 3, 1, sf, lm);
}

void GTE::doNCS(CPUContext *ctx, uint8_t vecIdx, bool sf, bool lm) {
  lightNormal(ctx, vecIdx, sf, lm);
  pushColorFromMAC(ctx);
}

void GTE::doNCDS(CPUContext *ctx, uint8_t vecIdx, bool sf, bool lm) {
  lightNormal(ctx, vecIdx, sf, lm);
  int64_t mac[3];
  colorTimesIR(ctx, mac);
  depthCue(ctx, mac, sf, lm);
}

void GTE::doNCCS(CPUContext *ctx, uint8_t vecIdx, bool sf, bool lm) {
  lightNormal(ctx, vecIdx, sf, lm);
  int64_t mac[3];
  colorTimesIR(ctx, mac);
  finishColor(ctx, mac, sf, lm);
}

void GTE::doDPCS(CPUContext *ctx, bool sf, bool lm, uint8_t r, uint8_t g,
                 uint8_t b) {
  int64_t mac[3] = {static_cast<int64_t>(r) << 16, static_cast<int64_t>(g) << 16,
                    static_cast<int64_t>(b) << 16};
  depthCue(ctx, mac, sf, lm);
}

// PUBLIC GTE COMMANDS (22 total)

void GTE::RTPS(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doRTPS(ctx, 0, sf, lm, true);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::RTPT(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doRTPS(ctx, 0, sf, lm, false);
  doRTPS(ctx, 1, sf, lm, false);
  doRTPS(ctx, 2, sf, lm, true);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::NCLIP(CPUContext *ctx, bool /*sf*/, bool /*lm*/) {
  ctx->cop2c[GTE_FLAG] = 0;
  int16_t sx0 = lo16(ctx->cop2d[GTE_SXY0]), sy0 = hi16(ctx->cop2d[GTE_SXY0]);
  int16_t sx1 = lo16(ctx->cop2d[GTE_SXY1]), sy1 = hi16(ctx->cop2d[GTE_SXY1]);
  int16_t sx2 = lo16(ctx->cop2d[GTE_SXY2]), sy2 = hi16(ctx->cop2d[GTE_SXY2]);
  int64_t mac0 = static_cast<int64_t>(sx0) * (sy1 - sy2) +
                 static_cast<int64_t>(sx1) * (sy2 - sy0) +
                 static_cast<int64_t>(sx2) * (sy0 - sy1);
  setMAC0(ctx, mac0);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::OP(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  int16_t r11 = lo16(ctx->cop2c[GTE_RT11RT12]);
  int16_t r22 = lo16(ctx->cop2c[GTE_RT22RT23]);
  int16_t r33 = lo16(ctx->cop2c[GTE_RT33]);
  int16_t ir1 = static_cast<int16_t>(ctx->cop2d[GTE_IR1]);
  int16_t ir2 = static_cast<int16_t>(ctx->cop2d[GTE_IR2]);
  int16_t ir3 = static_cast<int16_t>(ctx->cop2d[GTE_IR3]);
  int64_t mac1 =
      static_cast<int64_t>(r22) * ir3 - static_cast<int64_t>(r33) * ir2;
  int64_t mac2 =
      static_cast<int64_t>(r33) * ir1 - static_cast<int64_t>(r11) * ir3;
  int64_t mac3 =
      static_cast<int64_t>(r11) * ir2 - static_cast<int64_t>(r22) * ir1;
  setMAC(ctx, mac1, mac2, mac3, sf);
  setIR(ctx, static_cast<int32_t>(ctx->cop2d[GTE_MAC1]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC2]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC3]), lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::DPCS(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  uint8_t r = ctx->cop2d[GTE_RGBC] & 0xFF;
  uint8_t g = (ctx->cop2d[GTE_RGBC] >> 8) & 0xFF;
  uint8_t b = (ctx->cop2d[GTE_RGBC] >> 16) & 0xFF;
  doDPCS(ctx, sf, lm, r, g, b);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::DPCT(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  for (int i = 0; i < 3; i++) {
    uint8_t r = ctx->cop2d[GTE_RGB0] & 0xFF;
    uint8_t g = (ctx->cop2d[GTE_RGB0] >> 8) & 0xFF;
    uint8_t b = (ctx->cop2d[GTE_RGB0] >> 16) & 0xFF;
    doDPCS(ctx, sf, lm, r, g, b);
  }
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::INTPL(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  int64_t mac[3];
  for (int i = 0; i < 3; i++)
    mac[i] = static_cast<int64_t>(static_cast<int16_t>(ctx->cop2d[GTE_IR1 + i])) << 12;
  depthCue(ctx, mac, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::MVMVA(CPUContext *ctx, uint8_t mx, uint8_t mv, uint8_t tv, bool sf,
                bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doMVMVA(ctx, mx, mv, tv, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::NCDS(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doNCDS(ctx, 0, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::NCDT(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doNCDS(ctx, 0, sf, lm);
  doNCDS(ctx, 1, sf, lm);
  doNCDS(ctx, 2, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::CDP(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doMVMVA(ctx, 2, 3, 1, sf, lm); // colour matrix x IR + BK
  int64_t mac[3];
  colorTimesIR(ctx, mac);
  depthCue(ctx, mac, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::NCCS(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doNCCS(ctx, 0, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::NCCT(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doNCCS(ctx, 0, sf, lm);
  doNCCS(ctx, 1, sf, lm);
  doNCCS(ctx, 2, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::CC(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doMVMVA(ctx, 2, 3, 1, sf, lm); // colour matrix x IR + BK
  int64_t mac[3];
  colorTimesIR(ctx, mac);
  finishColor(ctx, mac, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::NCS(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doNCS(ctx, 0, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::NCT(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  doNCS(ctx, 0, sf, lm);
  doNCS(ctx, 1, sf, lm);
  doNCS(ctx, 2, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::SQR(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  int16_t ir1 = static_cast<int16_t>(ctx->cop2d[GTE_IR1]);
  int16_t ir2 = static_cast<int16_t>(ctx->cop2d[GTE_IR2]);
  int16_t ir3 = static_cast<int16_t>(ctx->cop2d[GTE_IR3]);
  int64_t mac1 = static_cast<int64_t>(ir1) * ir1;
  int64_t mac2 = static_cast<int64_t>(ir2) * ir2;
  int64_t mac3 = static_cast<int64_t>(ir3) * ir3;
  setMAC(ctx, mac1, mac2, mac3, sf);
  setIR(ctx, static_cast<int32_t>(ctx->cop2d[GTE_MAC1]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC2]),
        static_cast<int32_t>(ctx->cop2d[GTE_MAC3]), lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::DCPL(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  int64_t mac[3];
  colorTimesIR(ctx, mac);
  depthCue(ctx, mac, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::averageZ(CPUContext *ctx, int16_t scale, uint32_t sum) {
  const int64_t mac0 = static_cast<int64_t>(scale) * sum;
  setMAC0(ctx, mac0);
  int64_t otz = mac0 >> 12;
  if (otz < 0 || otz > 0xFFFF) {
    otz = otz < 0 ? 0 : 0xFFFF;
    ctx->cop2c[GTE_FLAG] |= gte_flag::SZ3_OTZ_SAT;
  }
  ctx->cop2d[GTE_OTZ] = static_cast<uint32_t>(otz);
}

void GTE::AVSZ3(CPUContext *ctx, bool /*sf*/, bool /*lm*/) {
  ctx->cop2c[GTE_FLAG] = 0;
  averageZ(ctx, lo16(ctx->cop2c[GTE_ZSF3]),
           (ctx->cop2d[GTE_SZ1] & 0xFFFF) + (ctx->cop2d[GTE_SZ2] & 0xFFFF) +
               (ctx->cop2d[GTE_SZ3] & 0xFFFF));
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::AVSZ4(CPUContext *ctx, bool /*sf*/, bool /*lm*/) {
  ctx->cop2c[GTE_FLAG] = 0;
  averageZ(ctx, lo16(ctx->cop2c[GTE_ZSF4]),
           (ctx->cop2d[GTE_SZ0] & 0xFFFF) + (ctx->cop2d[GTE_SZ1] & 0xFFFF) +
               (ctx->cop2d[GTE_SZ2] & 0xFFFF) + (ctx->cop2d[GTE_SZ3] & 0xFFFF));
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

// GPF / GPL: base + IR0 * IR1-3, then the colour FIFO.
void GTE::interpolate(CPUContext *ctx, const int64_t base[3], bool sf, bool lm) {
  const int64_t ir0 = static_cast<int16_t>(ctx->cop2d[GTE_IR0]);
  int64_t mac[3];
  for (int i = 0; i < 3; i++)
    mac[i] = base[i] + ir0 * static_cast<int16_t>(ctx->cop2d[GTE_IR1 + i]);
  finishColor(ctx, mac, sf, lm);
}

void GTE::GPF(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  const int64_t base[3] = {0, 0, 0};
  interpolate(ctx, base, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

void GTE::GPL(CPUContext *ctx, bool sf, bool lm) {
  ctx->cop2c[GTE_FLAG] = 0;
  int64_t base[3];
  for (int i = 0; i < 3; i++)
    base[i] = static_cast<int64_t>(static_cast<int32_t>(ctx->cop2d[GTE_MAC1 + i]))
              << (sf ? 12 : 0);
  interpolate(ctx, base, sf, lm);
  ctx->cop2c[GTE_FLAG] |=
      (ctx->cop2c[GTE_FLAG] & 0x7F87E000) ? gte_flag::ERROR_FLAG : 0;
}

} // namespace ps1
