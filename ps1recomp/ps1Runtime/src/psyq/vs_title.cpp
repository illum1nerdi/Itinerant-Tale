// Vagrant Story: the Settings menu from the title screen (ROADMAP "Settings
// menu on the title screen", "Settings as a real title-menu entry";
// runtime/ui/settings_menu.h).
//
// TITLE's main menu (rood-reverse vs_title_exec 0x80071334, CC0 names) is a
// rotating wheel of four baked text pictures (NEW GAME, CONTINUE, VIBRATION,
// SOUND) stepped with `& 3`. Each frame its while(1) loop ends with
// drawTitleMenu (0x8007093C), called from 0x800716DC: return address
// 0x800716E4, which no other call (the fade-in, drawAndSyncTitleMenu, the
// two submenus) shares. So an entry hook on drawTitleMenu that sees that
// return address runs once per frame exactly while the wheel waits for input.
//
// There the host may pause the game for the Settings menu: the hook calls
// the host's pause handler, which holds this (the game) thread until the
// menu closes. Nothing of the game's changes, and its VBlank clock stops
// with it (the title's idle-timeout counts VBlanks), so the title carries on
// exactly as it was.
//
// The fifth wheel entry, SETTINGS
// -------------------------------
// The game's title has ten text "slots" (menuItemStates, 0x800EFDF8, 8 bytes
// each); the wheel uses 0-3, the Vibration/Sound submenus 4-7, and slots 8 and
// 9 are art-only leftovers ("Easy" and "Normal"). Slot 8 becomes SETTINGS:
//   - its label (a 128x32 4-bit picture at VRAM (800,480)) is composed in RAM,
//     at the first wheel frame of each title visit, from letters of the
//     game's own NEW GAME / CONTINUE / SOUND pictures (all the letters but
//     the small G and S exist there; those two are the big ones scaled down).
//     Nothing is read from or written to disk; the art is never shipped.
//   - its glow is the game's own VIBRATION glow (the slot's four outline
//     table entries point at it).
//   - the colours, the diagonal wheel, the fades and the glow are all the
//     game's: slot 8 is drawn by the same code as the others.
// The wheel's rotation is done here instead of by the game (a ring of five
// instead of four): at VSync(-1) in the wheel loop (after the pad read, before
// the game decodes buttons) the hook takes the d-pad, moves the slots exactly
// as the game's own code does (setMenuItemFadeIn + Upper/Lower + ten
// drawAndSyncTitleMenu), and keeps the game's menuItem register ($s2) at the
// slot the selection means, so Cross/Start on NEW GAME, CONTINUE, VIBRATION
// and SOUND are the game's own code. For SOUND the hook swaps slots 0 and 8
// around the call (the submenu animates "slot 0" as the entry below it) and
// swaps back when it returns.
// Only the base release (USA); elsewhere the hint stays.

#include "runtime/cpu_context.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/psyq/vs_guest.h"

#include "runtime/release.h"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

// vs_title_exec's per-frame drawTitleMenu return; 0: not ported on this release.
uint32_t wheelFrameReturn() { return ps1::release::addr("vs.title_wheel_return", 0x800716E4); }

std::atomic<bool> g_wheelSeen{false};
std::atomic<uint32_t> g_wheelVsync{0};      // the VBlank the wheel last drew
std::atomic<uint32_t> g_requestUntil{0};    // a pending request, honoured until this VBlank
std::atomic<bool> g_requested{false};
void (*g_pauseHandler)() = nullptr;

uint32_t vsyncNow() {
  return ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
}

void hook_title_menu(recomp_context *ctx) {
  const uint32_t ret = wheelFrameReturn();
  if (ret == 0 || ctx->r[31] != ret)
    return;
  const uint32_t now = vsyncNow();
  g_wheelVsync.store(now, std::memory_order_relaxed);
  g_wheelSeen.store(true, std::memory_order_relaxed);
  if (!g_requested.exchange(false, std::memory_order_acq_rel))
    return;
  if (static_cast<int32_t>(g_requestUntil.load(std::memory_order_relaxed) - now) < 0)
    return; // asked too long ago (the title has moved on since)
  if (g_pauseHandler)
    g_pauseHandler();
}

// ---- the SETTINGS entry ----------------------------------------------------

// TITLE (USA) addresses. The wheel loop's VSync(-1) after the pad read, and
// the words around it that prove TITLE is the resident code.
constexpr uint32_t kWheelVsyncRa = 0x8007151C;
constexpr uint32_t kSigAddrA = 0x80071514, kSigWordA = 0x0C007DB1; // jal VSync
constexpr uint32_t kSigAddrB = 0x8007151C, kSigWordB = 0x8FC3EA88; // lw v1,-5496(fp)
constexpr uint32_t kButtons = 0x8005E238;          // vs_main_buttonsState
constexpr uint32_t kStates = 0x800EFDF8;           // menuItemStates[10], 8 bytes each
constexpr uint32_t kFnChangeSfx = 0x80068A68;      // playMenuChangeSfx
constexpr uint32_t kFnSelectSfx = 0x80068A8C;      // playMenuSelectSfx
constexpr uint32_t kFnDrawSync = 0x80070A58;       // drawAndSyncTitleMenu
// titleData.c's tables, 10 words each, in this order.
constexpr uint32_t kTables[6] = {0x80074B34, 0x80074B5C, 0x80074B84,
                                 0x80074BAC, 0x80074BD4, 0x80074BFC};
enum Table { kTextUvs, kTextTpages, kOutUvs, kOutTpages, kOutWhs, kOutXys };
constexpr uint32_t kTextUvs0 = 0x601EE080, kTextUvs8 = 0x621EE080;

// Slot field offsets.
enum { kEnabled = 0, kState = 1, kTextSat = 2, kOutSat = 3, kTextPos = 4, kTarget = 5,
       kOutPos = 6, kBlend = 7 };
enum { kStatic = 0, kUpper = 1, kLower = 2 };

// The ring of wheel entries, in order; the slot each one is.
constexpr int kRing[5] = {0, 1, 2, 3, 8};
constexpr int kSettingsIdx = 4;

const uint16_t *(*g_vramRead)() = nullptr;
void (*g_vramWrite)(int, int, int, int, const uint16_t *) = nullptr;

struct Entry {
  bool built = false;   // the art is in VRAM and the tables point at it
  int v = 0;            // the selected ring index
  bool swapped = false; // slots 0 and 8 swapped for the Sound submenu
  bool resync = false;  // a submenu was entered: put the ring back on return
  uint32_t quietUntil = 0; // ignore Cross/Start until this VBlank (after Settings)
  bool tried = false;   // built (or refused) for this visit to the title
};
Entry g_e;
std::atomic<bool> g_entryActive{false};

// The Cross/Start quiet window after Settings closes (<= 20 VBlanks ahead).
bool quietActive(uint32_t quietUntil, uint32_t now) {
  const int32_t d = static_cast<int32_t>(quietUntil - now);
  return d > 0 && d <= 20;
}

int ringAt(int i) { return kRing[((i % 5) + 5) % 5]; }

uint32_t stateAddr(int slot, int field) { return kStates + slot * 8 + field; }

// The game's setMenuItemFadeIn(slot, pos): the slot appears at `pos`.
void fadeIn(recomp_context *ctx, int slot, uint8_t pos) {
  using namespace ps1::psyq::guest;
  wr8(ctx, stateAddr(slot, kEnabled), 1);
  wr8(ctx, stateAddr(slot, kState), kStatic);
  wr8(ctx, stateAddr(slot, kTextSat), 0);
  wr8(ctx, stateAddr(slot, kOutSat), 0);
  wr8(ctx, stateAddr(slot, kTextPos), pos);
  wr8(ctx, stateAddr(slot, kTarget), pos);
  wr8(ctx, stateAddr(slot, kOutPos), pos);
  wr8(ctx, stateAddr(slot, kBlend), 0);
}

// A slot jumps to `pos` while hidden (positions 0 and 128 are both out of
// sight), keeping its fade state.
void reseat(recomp_context *ctx, int slot, uint8_t pos) {
  using namespace ps1::psyq::guest;
  wr8(ctx, stateAddr(slot, kState), kStatic);
  wr8(ctx, stateAddr(slot, kTextPos), pos);
  wr8(ctx, stateAddr(slot, kTarget), pos);
  wr8(ctx, stateAddr(slot, kOutPos), pos);
}

void setMotion(recomp_context *ctx, int slot, int state, int delta) {
  using namespace ps1::psyq::guest;
  const uint8_t pos = rd8(ctx, stateAddr(slot, kTextPos));
  wr8(ctx, stateAddr(slot, kState), static_cast<uint8_t>(state));
  wr8(ctx, stateAddr(slot, kTarget), static_cast<uint8_t>(pos + delta));
}

// Puts the five slots where selection `v` wants them (0, 32, 64, 96, 128 for
// ring[v-2..v+2]); a slot already there is left as it is.
void normalize(recomp_context *ctx, int v) {
  using namespace ps1::psyq::guest;
  for (int k = -2; k <= 2; ++k) {
    const int slot = ringAt(v + k);
    const uint8_t pos = static_cast<uint8_t>((k + 2) * 32);
    const bool there = rd8(ctx, stateAddr(slot, kEnabled)) != 0 &&
                       rd8(ctx, stateAddr(slot, kTextPos)) == pos &&
                       rd8(ctx, stateAddr(slot, kState)) == kStatic;
    if (!there)
      fadeIn(ctx, slot, pos);
  }
}

void swapSlots(recomp_context *ctx, int a, int b) {
  using namespace ps1::psyq::guest;
  for (int i = 0; i < 8; i += 4) {
    const uint32_t x = rd32(ctx, kStates + a * 8 + i), y = rd32(ctx, kStates + b * 8 + i);
    wr32(ctx, kStates + a * 8 + i, y);
    wr32(ctx, kStates + b * 8 + i, x);
  }
  for (uint32_t t : kTables) {
    const uint32_t x = rd32(ctx, t + a * 4), y = rd32(ctx, t + b * 4);
    wr32(ctx, t + a * 4, y);
    wr32(ctx, t + b * 4, x);
  }
}

// Reads one 4-bit 128x32 label from VRAM at halfword (hx, 480).
void readLabel(const uint16_t *vram, int hx, uint8_t *out) {
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 128; ++x) {
      const uint16_t w = vram[(480 + y) * 1024 + hx + x / 4];
      out[y * 128 + x] = (w >> (4 * (x % 4))) & 15;
    }
}

// Builds the label and points slot 8's tables at it. False: leave the hint.
bool buildEntry(recomp_context *ctx) {
  using namespace ps1::psyq::guest;
  if (!g_vramRead || !g_vramWrite)
    return false;
  if (rd32(ctx, kTables[kTextUvs]) != kTextUvs0 ||
      rd32(ctx, kTables[kTextUvs] + 8 * 4) != kTextUvs8)
    return false; // not the table we know
  static uint8_t nw[128 * 32], co[128 * 32], so[128 * 32], out[128 * 32];
  const uint16_t *vram = g_vramRead();
  readLabel(vram, 544, nw); // NewGame: tpage 512 + 128/4
  readLabel(vram, 576, co); // Continue: tpage 576
  readLabel(vram, 640, so); // Sound: tpage 640
  if (!vs_title_compose_settings(nw, co, so, out))
    return false;
  static uint16_t words[32 * 32];
  for (int y = 0; y < 32; ++y)
    for (int k = 0; k < 32; ++k) {
      uint16_t w = 0;
      for (int i = 0; i < 4; ++i)
        w |= static_cast<uint16_t>(out[y * 128 + k * 4 + i] << (4 * i));
      words[y * 32 + k] = w;
    }
  g_vramWrite(800, 480, 32, 32, words);
  // Slot 8's glow: the VIBRATION glow (slot 2).
  for (Table t : {kOutUvs, kOutTpages, kOutWhs, kOutXys})
    wr32(ctx, kTables[t] + 8 * 4, rd32(ctx, kTables[t] + 2 * 4));
  return true;
}

// The game's menuItem register ($s2) follows the selection (any slot for
// SETTINGS: its Cross/Start is cleared before the game looks).
void setMenuItem(recomp_context *) {
  psyq_entry_hook_set_reg(18, static_cast<uint32_t>(ringAt(g_e.v) == 8 ? 3 : ringAt(g_e.v)));
}

void drawFrames(recomp_context *ctx, int n) {
  for (int i = 0; i < n; ++i)
    ps1::psyq::guest::callGuest(ctx, kFnDrawSync);
}

constexpr uint32_t kMoveBits = 0x9000 | 0x6100, kConfirmBits = 0x820;

void openSettings(recomp_context *ctx) {
  ps1::psyq::guest::callGuest(ctx, kFnSelectSfx);
  fmt::print("[title] SETTINGS entry selected\n");
  if (g_pauseHandler)
    g_pauseHandler();
  g_e.quietUntil = vsyncNow() + 20;
}

void move(recomp_context *ctx, int dir) {
  using namespace ps1::psyq::guest;
  const int v = g_e.v;
  ps1::psyq::guest::callGuest(ctx, kFnChangeSfx);
  if (dir > 0) {
    reseat(ctx, ringAt(v - 2), 0x80);  // leaves by the top: waits at the bottom
    fadeIn(ctx, ringAt(v + 2), 0x80);  // enters from below
    for (int k = -1; k <= 2; ++k)
      setMotion(ctx, ringAt(v + k), kUpper, -32);
  } else {
    reseat(ctx, ringAt(v + 2), 0);     // leaves by the bottom: waits at the top
    fadeIn(ctx, ringAt(v - 2), 0);     // enters from above
    for (int k = -2; k <= 1; ++k)
      setMotion(ctx, ringAt(v + k), kLower, 32);
  }
  g_e.v = ((v + dir) % 5 + 5) % 5;
  drawFrames(ctx, 10);
}

} // namespace

// Entry hook on VSync, seen with the caller's $ra: the wheel loop's VSync(-1).
static void vs_title_wheel_vsync(recomp_context *ctx) {
  using namespace ps1::psyq::guest;
  if (ctx->r[31] != kWheelVsyncRa || !ps1::release::isBase())
    return;
  if (rd32(ctx, kSigAddrA) != kSigWordA || rd32(ctx, kSigAddrB) != kSigWordB)
    return; // not TITLE's wheel loop
  const uint32_t now = vsyncNow();
  const uint32_t last = g_wheelVsync.load(std::memory_order_relaxed);
  g_wheelVsync.store(now, std::memory_order_relaxed);
  g_wheelSeen.store(true, std::memory_order_relaxed);
  if (now - last > 600) // the wheel was gone for long: a refused entry may retry
    g_e.tried = false;
  // The Sound-submenu swap lives in guest RAM: read it from there (a state
  // saved in the submenu and loaded in a fresh process has it, the host not).
  if (vs_title_ram_swapped(rd32(ctx, kTables[kTextUvs]), rd32(ctx, kTables[kTextUvs] + 32))) {
    g_e.swapped = true;
    g_e.resync = true;
    g_e.built = true;
    g_entryActive.store(true, std::memory_order_relaxed);
  }

  // A fresh start of the wheel (the game cleared every slot): build the entry.
  if (rd8(ctx, stateAddr(8, kEnabled)) == 0 && !g_e.swapped && !(g_e.tried && !g_e.built)) {
    g_e.tried = true;
    g_e.built = false;
    g_entryActive.store(false, std::memory_order_relaxed);
    if (buildEntry(ctx)) {
      g_e.built = true;
      g_e.v = static_cast<int>(ctx->r[18] & 3);
      normalize(ctx, g_e.v);
      g_entryActive.store(true, std::memory_order_relaxed);
      fmt::print("[title] SETTINGS entry built (slot 8), wheel of five\n");
    } else {
      fmt::print("[title] SETTINGS entry off: the title art isn't the known one\n");
    }
  }
  // A state loaded with the five-row wheel up: slot 8 is already ours.
  if (!g_e.built && rd8(ctx, stateAddr(8, kEnabled)) != 0 &&
      rd32(ctx, kTables[kOutUvs] + 8 * 4) == rd32(ctx, kTables[kOutUvs] + 2 * 4) &&
      rd32(ctx, kTables[kTextUvs] + 8 * 4) == kTextUvs8) {
    g_e.built = true;
    g_entryActive.store(true, std::memory_order_relaxed);
  }
  if (!g_e.built)
    return;

  if (!g_e.swapped && !g_e.resync) { // the selection is the slot resting at 64
    for (int i = 0; i < 5; ++i)
      if (rd8(ctx, stateAddr(kRing[i], kTextPos)) == 64 &&
          rd8(ctx, stateAddr(kRing[i], kState)) == kStatic) {
        g_e.v = i;
        break;
      }
  }

  if (g_e.resync) {
    if (g_e.swapped) {
      swapSlots(ctx, 0, 8);
      g_e.swapped = false;
    }
    normalize(ctx, g_e.v);
    g_e.resync = false;
  }

  // The game's menuItem register follows the selection (any slot for SETTINGS:
  // its Cross/Start is cleared below).
  setMenuItem(ctx);

  uint32_t b = rd32(ctx, kButtons);
  const int dir = ((b & 0x9000) ? -1 : 0) + ((b & 0x6100) ? 1 : 0);
  if (dir != 0) {
    move(ctx, dir);
    // The ten drawAndSync calls re-read the pad: clear what it brought now.
    wr32(ctx, kButtons, rd32(ctx, kButtons) & ~(kMoveBits | kConfirmBits));
    setMenuItem(ctx);
    return;
  }
  if (b & kConfirmBits) {
    if (quietActive(g_e.quietUntil, now)) {
      wr32(ctx, kButtons, b & ~kConfirmBits);
      return;
    }
    if (g_e.v == kSettingsIdx) {
      wr32(ctx, kButtons, b & ~kConfirmBits);
      openSettings(ctx);
      return;
    }
    if (g_e.v == 3) { // SOUND: the submenu animates slot 0 as the entry below
      swapSlots(ctx, 0, 8);
      g_e.swapped = true;
      g_e.resync = true;
    } else if (g_e.v == 2) {
      g_e.resync = true;
    }
  }
}

bool vs_title_ram_swapped(uint32_t uvSlot0, uint32_t uvSlot8) {
  return uvSlot0 == kTextUvs8 && uvSlot8 == kTextUvs0;
}

bool vs_title_quiet_active(uint32_t quietUntil, uint32_t now) {
  return quietActive(quietUntil, now);
}

void vs_title_load_state() {
  g_e = Entry{};
  g_entryActive.store(false, std::memory_order_relaxed);
  g_wheelSeen.store(false, std::memory_order_relaxed);
}

void vs_title_test_set(bool swapped, bool resync, uint32_t quietUntil) {
  g_e.swapped = swapped;
  g_e.resync = resync;
  g_e.quietUntil = quietUntil;
  g_entryActive.store(true, std::memory_order_relaxed);
}

void vs_title_test_get(bool *swapped, bool *resync, uint32_t *quietUntil, bool *active) {
  *swapped = g_e.swapped;
  *resync = g_e.resync;
  *quietUntil = g_e.quietUntil;
  *active = g_entryActive.load(std::memory_order_relaxed);
}

bool vs_title_menu_active() {
  return g_wheelSeen.load(std::memory_order_relaxed) &&
         vsyncNow() - g_wheelVsync.load(std::memory_order_relaxed) <= 2;
}

void vs_title_settings_request(uint32_t forVblanks) {
  g_requestUntil.store(vsyncNow() + forVblanks, std::memory_order_relaxed);
  g_requested.store(true, std::memory_order_release);
}

void vs_title_set_pause_handler(void (*handler)()) { g_pauseHandler = handler; }

bool vs_title_settings_entry_active() {
  return g_entryActive.load(std::memory_order_relaxed) && vs_title_menu_active();
}

void vs_title_set_vram_access(const uint16_t *(*read)(),
                              void (*write)(int, int, int, int, const uint16_t *)) {
  g_vramRead = read;
  g_vramWrite = write;
}

// ---- the label --------------------------------------------------------------

namespace {

struct Img {
  int w, h;
  uint8_t px[32 * 32];
};

// Area-average downscale (PIL's BOX) of rows r0..r1 and columns x0..x1-1.
Img scaledGlyph(const uint8_t *src, int x0, int x1, int r0, int r1, int nh) {
  const int h = r1 - r0 + 1, w = x1 - x0;
  Img g{};
  g.h = nh;
  g.w = std::max(1, static_cast<int>(std::lround(double(w) * nh / h)));
  const double sx = double(w) / g.w, sy = double(h) / nh;
  for (int oy = 0; oy < nh; ++oy)
    for (int ox = 0; ox < g.w; ++ox) {
      double sum = 0, wsum = 0;
      for (int y = static_cast<int>(oy * sy); y < std::ceil((oy + 1) * sy) && y < h; ++y) {
        const double wy = std::min<double>(y + 1, (oy + 1) * sy) - std::max<double>(y, oy * sy);
        for (int x = static_cast<int>(ox * sx); x < std::ceil((ox + 1) * sx) && x < w; ++x) {
          const double wx =
              std::min<double>(x + 1, (ox + 1) * sx) - std::max<double>(x, ox * sx);
          sum += wx * wy * src[(r0 + y) * 128 + x0 + x];
          wsum += wx * wy;
        }
      }
      g.px[oy * g.w + ox] = static_cast<uint8_t>(std::lround(wsum > 0 ? sum / wsum : 0));
    }
  return g;
}

int ink(const uint8_t *img) {
  int n = 0;
  for (int i = 0; i < 128 * 32; ++i)
    n += img[i] != 0;
  return n;
}

void put(uint8_t *dst, int x, int top, const uint8_t *g, int gw, int gh, int stride) {
  for (int y = 0; y < gh; ++y)
    for (int xx = 0; xx < gw; ++xx) {
      const int dx = x + xx, dy = top + y;
      if (dx < 0 || dx >= 128 || dy < 0 || dy >= 32)
        continue;
      dst[dy * 128 + dx] = std::max(dst[dy * 128 + dx], g[y * stride + xx]);
    }
}

} // namespace

bool vs_title_compose_settings(const uint8_t *newGame, const uint8_t *cont, const uint8_t *sound,
                               uint8_t out[128 * 32]) {
  // Facts about the game's art (texel counts of its three pictures).
  if (ink(newGame) != 1108 || ink(cont) != 953 || ink(sound) != 691)
    return false;
  std::memset(out, 0, 128 * 32);
  int x = 33;
  auto plain = [&](const uint8_t *src, int x0, int x1) {
    put(out, x, 0, src + x0, x1 - x0, 32, 128);
    x += x1 - x0;
  };
  plain(sound, 38, 49); // S (the big one, as the wheel's own S of SOUND)
  plain(cont, 94, 102); // E
  plain(cont, 59, 68);  // T
  plain(cont, 59, 82);  // T I N
  // The small G and S don't exist at the wheel's size: the big ones, scaled
  // down to the small capitals' 12-pixel body.
  const Img g = scaledGlyph(newGame, 61, 73, 5, 26, 13);
  put(out, x, 12, g.px, g.w, g.h, g.w);
  x += g.w - 1;
  const Img s = scaledGlyph(sound, 38, 49, 1, 26, 14);
  put(out, x, 12, s.px, s.w, s.h, s.w);
  return true;
}

void psyq_register_title_settings() {
  psyq_register_entry_hook("vs_title_menu", &hook_title_menu);
  psyq_register_entry_hook("vs_title_wheel_vsync", &vs_title_wheel_vsync);
}
