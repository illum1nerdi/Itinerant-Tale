// Diagnostic entry hooks (configs/entry_hooks.txt), active only with their
// environment variable set. They observe; the hooked function still runs.
//
// PS1_ROOM_DIAG=1 -- Vagrant Story BATTLE room renderer (see
// docs/notes/battle-room-render.md): per second, how many mesh objects were
// walked, how many polygons passed the backface test (screen-rectangle
// check entered) and what the OTZ range check decided, with the OT bases
// used. Separates "the game culls the room" from "the room's packets are
// built but never drawn".

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"

#include <fmt/format.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>

namespace ps1::psyq {
namespace {

const bool kRoomDiag = std::getenv("PS1_ROOM_DIAG") != nullptr;

struct RoomStats {
  uint64_t objects = 0, rectChecks = 0, otzChecks = 0;
  uint64_t nearRej = 0, farRej = 0, accepted = 0;
  uint64_t rejBelow = 0, rejAbove = 0, rejLeft = 0, rejRight = 0, samples = 0;
  std::map<uint32_t, uint64_t> otBases;   // a2 of accepted polygons
  std::map<uint32_t, uint64_t> otzBucket; // otz / 64 of all checks
  struct Obj {
    uint64_t checks = 0, rejects = 0;
  };
  std::map<uint32_t, Obj> objs; // by object address (s1 at the emitter)
  uint32_t curObj = 0;
  std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
} g_room;
int g_objReports = 0;

const uint8_t *g_ram = nullptr; // main RAM, saved by the hooks

uint32_t ramRead32(recomp_context *, uint32_t addr) {
  uint32_t v = 0;
  std::memcpy(&v, g_ram + (addr & 0x1FFFFC), 4);
  return v;
}

void roomReport() {
  const auto now = std::chrono::steady_clock::now();
  if (now - g_room.last < std::chrono::seconds(1))
    return;
  g_room.last = now;
  std::string bases, buckets;
  for (auto &[b, n] : g_room.otBases)
    bases += fmt::format(" {:08X}:{}", b, n);
  for (auto &[b, n] : g_room.otzBucket)
    buckets += fmt::format(" {}:{}", b * 64, n);
  fmt::print(stderr,
             "[room-diag] objects={} backface-pass={} otz-checks={} near-rej={} "
             "far-rej={} accepted={} rect-rej below={} above={} left={} right={} ot:{} "
             "otz:{}\n",
             g_room.objects, g_room.rectChecks, g_room.otzChecks, g_room.nearRej,
             g_room.farRej, g_room.accepted, g_room.rejBelow, g_room.rejAbove, g_room.rejLeft,
             g_room.rejRight, bases, buckets);
  // Per object (a few reports only, when most polygons are off screen): flags,
  // reject ratio, matrix diagonal and translation (object +0x20 MATRIX).
  const uint64_t rej = g_room.rejBelow + g_room.rejAbove + g_room.rejLeft + g_room.rejRight;
  if (g_objReports < 3 && g_room.rectChecks > 1000 && rej * 2 > g_room.rectChecks) {
    ++g_objReports;
    for (auto &[a, o] : g_room.objs) {
      const uint32_t w0 = ramRead32(nullptr, a);
      auto m = [a](uint32_t off) {
        return static_cast<int16_t>(ramRead32(nullptr, a + off) >> ((off & 2) * 8));
      };
      fmt::print(stderr,
                 "[room-diag]   obj {:08X} flags={:04X} doff={} checks={} rej={} "
                 "m00={} m11={} m22={} t=({},{},{})\n",
                 a, w0 & 0xFFFF, static_cast<int16_t>(w0 >> 16), o.checks, o.rejects,
                 m(0x20), m(0x28), m(0x30), static_cast<int32_t>(ramRead32(nullptr, a + 0x34)),
                 static_cast<int32_t>(ramRead32(nullptr, a + 0x38)),
                 static_cast<int32_t>(ramRead32(nullptr, a + 0x3C)));
    }
  }
  g_room = RoomStats{};
  g_room.last = now;
}

// 0x80097388: one mesh object's triangles and quads.
void hook_room_object(recomp_context *ctx) {
  if (!kRoomDiag)
    return;
  g_ram = ctx->mem->ramPtr();
  ++g_room.objects;
  roomReport();
  g_room.curObj = ctx->r[17]; // s1: the object (0x8009723C's loop)
  // PS1_ROOM_OBJTRACE=<n>: the first n emitter calls: object, a1 (primitive
  // pointer), scratchpad[0] (its start, for the 64 KB budget), s2 (left), gp.
  static long objLeft = [] {
    const char *e = std::getenv("PS1_ROOM_OBJTRACE");
    return e ? std::strtol(e, nullptr, 10) : 0L;
  }();
  if (objLeft > 0) {
    --objLeft;
    uint32_t sp0 = 0;
    std::memcpy(&sp0, ctx->mem->scratchpadPtr(), 4);
    fmt::print(stderr, "[room-obj] s1={:08X} a1={:08X} sp0={:08X} s2={} gp={:08X}{}", ctx->r[17],
               ctx->r[5], sp0, ctx->r[18], ctx->r[28], '\n');
  }
}

// 0x80098014: screen-rectangle reject, entered once the backface test passed.
// t0..t3 = the vertices' SXY (y in the high half); default bounds 0..320 x 0..224.
void hook_room_rect(recomp_context *ctx) {
  if (!kRoomDiag)
    return;
  ++g_room.rectChecks;
  // PS1_ROOM_TRACE=<n>: the first n checks under a non-billboard matrix, in
  // tools/ds_ref.py --trace-at's layout (gpr t0..t3, GTE data then control).
  static const long traceLeft0 = [] {
    const char *e = std::getenv("PS1_ROOM_TRACE");
    return e ? std::strtol(e, nullptr, 10) : 0L;
  }();
  static long traceLeft = traceLeft0;
  if (traceLeft > 0 && ctx->cop2c[0] != 0x2400) {
    --traceLeft;
    std::string t;
    for (int i = 0; i < 32; ++i)
      t += fmt::format(" {:08X}", ctx->cop2d[i]);
    for (int i = 0; i < 32; ++i)
      t += fmt::format(" {:08X}", ctx->cop2c[i]);
    fmt::print(stderr, "[room-trace] t={:08X} {:08X} {:08X} {:08X} gte={}\n", ctx->r[8], ctx->r[9],
               ctx->r[10], ctx->r[11], t);
  }
  int16_t x[4], y[4];
  for (int i = 0; i < 4; ++i) {
    x[i] = static_cast<int16_t>(ctx->r[8 + i] & 0xFFFF);
    y[i] = static_cast<int16_t>(ctx->r[8 + i] >> 16);
  }
  auto all = [&](auto pred) {
    for (int i = 0; i < 4; ++i)
      if (!pred(i))
        return false;
    return true;
  };
  if (all([&](int i) { return y[i] >= 224; }))
    ++g_room.rejBelow;
  else if (all([&](int i) { return y[i] < 0; }))
    ++g_room.rejAbove;
  else if (all([&](int i) { return x[i] < 0; }))
    ++g_room.rejLeft;
  else if (all([&](int i) { return x[i] >= 320; }))
    ++g_room.rejRight;
  auto &o = g_room.objs[g_room.curObj];
  ++o.checks;
  if (all([&](int i) { return y[i] >= 224; }) || all([&](int i) { return y[i] < 0; }) ||
      all([&](int i) { return x[i] < 0; }) || all([&](int i) { return x[i] >= 320; }))
    ++o.rejects;
  // Full GTE state at a few fully-left rejects, to recompute RTPT offline.
  static int gteDumps = 0;
  if (gteDumps < 3 && all([&](int i) { return x[i] < 0; }) && g_room.rectChecks % 101 == 0) {
    ++gteDumps;
    std::string c, d;
    for (int i = 0; i < 32; ++i) {
      c += fmt::format(" {:08X}", ctx->cop2c[i]);
      d += fmt::format(" {:08X}", ctx->cop2d[i]);
    }
    fmt::print(stderr, "[room-gte] ctl{}\n[room-gte] dat{}\n", c, d);
  }
  if (g_room.samples < 4 && (g_room.rectChecks % 997) == 0) {
    ++g_room.samples;
    fmt::print(stderr, "[room-diag] sample sxy ({},{}) ({},{}) ({},{}) ({},{})\n", x[0], y[0],
               x[1], y[1], x[2], y[2], x[3], y[3]);
  }
}

// 0x800980F8: OTZ range check + AddPrim. t9 = max SZ, gp>>16 = depth offset,
// a2 = OT base; the range bounds are self-modified immediates.
void hook_room_otz(recomp_context *ctx) {
  if (!kRoomDiag)
    return;
  g_ram = ctx->mem->ramPtr();
  ++g_room.otzChecks;
  const int32_t minOt = static_cast<int16_t>(ramRead32(ctx, 0x800980FC) & 0xFFFF);
  const int32_t maxOt = static_cast<int16_t>(ramRead32(ctx, 0x8009810C) & 0xFFFF);
  int32_t otz = static_cast<int32_t>(ctx->r[25] >> 2);
  ++g_room.otzBucket[static_cast<uint32_t>(otz) / 64];
  if (otz < minOt) {
    ++g_room.nearRej;
    return;
  }
  otz += static_cast<int32_t>(ctx->r[28]) >> 16;
  if (otz >= maxOt || otz < minOt) {
    ++g_room.farRej;
    return;
  }
  ++g_room.accepted;
  ++g_room.otBases[ctx->r[6]];
}

// 0x8009874C RotMatrixYXZ_gte(SVECTOR *angles, MATRIX *m) and the
// MulMatrix2 copy 0x800989B8(m0, m1) that follows it in 0x800985AC: print the
// angles and the rotation it produced (m1 on entry), for an offline check.
uint32_t g_rotAngles = 0, g_rotZ = 0, g_rotOut = 0;
int g_rotDumps = 0;
void hook_room_rotyxz(recomp_context *ctx) {
  if (!kRoomDiag)
    return;
  g_ram = ctx->mem->ramPtr();
  // Register arguments (hand-written): v0 = x | y << 16, t8 = z; out in a1.
  g_rotAngles = ctx->r[2];
  g_rotZ = ctx->r[24];
  g_rotOut = ctx->r[5];
}
void hook_room_mul2(recomp_context *ctx) {
  if (!kRoomDiag || g_rotDumps >= 12 || ctx->r[5] != g_rotOut || !g_rotOut)
    return;
  g_rotOut = 0;
  const int ax = static_cast<int16_t>(g_rotAngles & 0xFFFF);
  const int ay = static_cast<int16_t>(g_rotAngles >> 16);
  const int az = static_cast<int32_t>(g_rotZ);
  if (ax == 0 && ay == 0 && az == 0)
    return;
  ++g_rotDumps;
  auto h = [](uint32_t a) {
    return static_cast<int16_t>(ramRead32(nullptr, a) >> ((a & 2) * 8));
  };
  const uint32_t m = ctx->r[5];
  fmt::print(stderr,
             "[room-rot] ang=({},{},{}) m=[{} {} {}; {} {} {}; {} {} {}]\n", ax, ay, az, h(m),
             h(m + 2), h(m + 4), h(m + 6), h(m + 8), h(m + 10), h(m + 12), h(m + 14),
             h(m + 16));
}

} // namespace
} // namespace ps1::psyq

void psyq_register_diag() {
  using namespace ps1::psyq;
  psyq_register_entry_hook("diag_room_object", &hook_room_object);
  psyq_register_entry_hook("diag_room_rect", &hook_room_rect);
  psyq_register_entry_hook("diag_room_otz", &hook_room_otz);
  psyq_register_entry_hook("diag_room_rotyxz", &hook_room_rotyxz);
  psyq_register_entry_hook("diag_room_mul2", &hook_room_mul2);
}
