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
// SOUND and VIBRATION are gone from the wheel (ROADMAP "Remove SOUND and
// VIBRATION from the title menu"): the wheel is NEW GAME / CONTINUE /
// SETTINGS, and the game's two flags (vs_main_settings.monoSound and
// .vibrationOn, 0x8006002A / 0x8006002B) are set from the port Settings
// menu's Audio and Controller pages (vs_title_game_flags below). The three
// entries are laid on a ring of six slots (0, 1, 2, 9, 8, 3: NEW GAME,
// CONTINUE, SETTINGS, then the three again; slots 9 and 8 share the pictures
// of 0 and 1, slots 2 and 3 are SETTINGS) so five slots are
// always up and the wheel animates exactly like the game's own.
//
// The third wheel entry, SETTINGS
// -------------------------------
// The game's title has ten text "slots" (menuItemStates, 0x800EFDF8, 8 bytes
// each); the wheel uses 0-3, the Vibration/Sound submenus 4-7, and slots 8 and
// 9 are art-only leftovers ("Easy" and "Normal"). Slot 8 becomes SETTINGS
// (slots 2 and 3, the old VIBRATION and SOUND, carry it too; slot 8 becomes a
// CONTINUE twin and slot 9 a NEW GAME twin):
//   - its label (a 128x32 4-bit picture at VRAM (800,480)) is composed in RAM,
//     at the first wheel frame of each title visit, from letters of the
//     game's own NEW GAME / CONTINUE / SOUND pictures (all the letters but
//     the small G and S exist there; those two are the big ones scaled down).
//     Nothing is read from or written to disk; the art is never shipped.
//   - its glow is the game's own VIBRATION glow (the slot's four outline
//     table entries point at it).
//   - the colours, the diagonal wheel, the fades and the glow are all the
//     game's: slot 8 is drawn by the same code as the others.
// The wheel's rotation is done here instead of by the game (a ring of three
// entries on six slots instead of four): at VSync(-1) in the wheel loop (after the pad read, before
// the game decodes buttons) the hook takes the d-pad, moves the slots exactly
// as the game's own code does (setMenuItemFadeIn + Upper/Lower + ten
// drawAndSyncTitleMenu), and keeps the game's menuItem register ($s2) at the
// slot the selection means, so Cross/Start on NEW GAME and CONTINUE
// are the game's own code.
// Other releases: the addresses come from configs/release_addresses.toml
// ([groups.title]); a part that did not port stays off with one log line.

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

// This release's addresses (USA's, ported by tools/port_release.py:
// configs/release_addresses.toml [groups.title]); a part that didn't port is 0
// and stays off. Resolved at each hook entry (cheap lookups).
struct Addrs {
  // vs_main_settings (0x80060020): monoSound at +10, vibrationOn at +11; the
  // game's own setMonoSound, vibrationOnEffect and Sound_SetCdMixVolume.
  uint32_t monoSound = 0, vibrationOn = 0;
  uint32_t fnSetMono = 0, fnVibrationOnEffect = 0, fnSetCdMixVolume = 0;
  // The SETTINGS entry: the wheel loop's VSync(-1) return and the two words
  // around it proving TITLE is resident, the pad word, the slot array, the
  // sfx and drawAndSync functions, titleData.c's six tables.
  uint32_t wheelVsyncRa = 0, sigAddrA = 0, sigAddrB = 0, sigWordA = 0, sigWordB = 0;
  uint32_t buttons = 0, states = 0, fnChangeSfx = 0, fnSelectSfx = 0, fnDrawSync = 0;
  uint32_t tables[6] = {};
  bool flagsOk = false; // the sound/vibration flags and their calls are known
  bool entryOk = false; // the SETTINGS entry's addresses are all known
};
Addrs A;

void resolve() {
  using ps1::release::at;
  Addrs a;
  const uint32_t settings = at("BOOT", 0x80060020);
  a.monoSound = settings ? settings + 10 : 0;
  a.vibrationOn = settings ? settings + 11 : 0;
  a.fnSetMono = at("BOOT", 0x800468BC);
  a.fnVibrationOnEffect = at("BOOT", 0x800438C8);
  a.fnSetCdMixVolume = at("BOOT", 0x80013230);
  a.flagsOk = a.monoSound && a.fnSetMono && a.fnVibrationOnEffect && a.fnSetCdMixVolume;
  a.sigAddrA = ps1::release::addr("vs.title_sig_a", 0x80071514);
  a.sigAddrB = ps1::release::addr("vs.title_sig_b", 0x8007151C);
  a.sigWordA = ps1::release::addr("vs.title_sig_a.value", 0x0C007DB1); // jal VSync
  a.sigWordB = ps1::release::addr("vs.title_sig_b.value", 0x8FC3EA88); // lw v1,-5496(fp)
  a.wheelVsyncRa = a.sigAddrB;
  a.buttons = at("BOOT", 0x8005E238); // vs_main_buttonsState
  a.states = at("TITLE", 0x800EFDF8); // menuItemStates[10], 8 bytes each
  a.fnChangeSfx = at("TITLE", 0x80068A68);  // playMenuChangeSfx
  a.fnSelectSfx = at("TITLE", 0x80068A8C);  // playMenuSelectSfx
  a.fnDrawSync = at("TITLE", 0x80070A58);   // drawAndSyncTitleMenu
  static const uint32_t usTables[6] = {0x80074B34, 0x80074B5C, 0x80074B84,
                                       0x80074BAC, 0x80074BD4, 0x80074BFC};
  bool ok = a.sigAddrA && a.sigAddrB && a.sigWordA && a.sigWordB && a.buttons && a.states &&
            a.fnChangeSfx && a.fnSelectSfx && a.fnDrawSync;
  for (int i = 0; i < 6; ++i) {
    a.tables[i] = at("TITLE", usTables[i]);
    ok = ok && a.tables[i] != 0;
  }
  a.entryOk = ok;
  A = a;
}

uint8_t *g_ram = nullptr; // guest RAM, seen at the wheel's hooks

// Runs the host's Settings menu with the game paused, then makes the game
// take up the sound mode and vibration flag the menu may have written (the
// speaker mode lives in the SPU's setup: the game's own setMonoSound).
void runSettings(recomp_context *ctx) {
  using namespace ps1::psyq::guest;
  // The flags and the guest calls are this release's ported addresses; where
  // they didn't port only the pause handler runs.
  resolve();
  const bool ok = A.flagsOk;
  const uint8_t vib = ok ? rd8(ctx, A.vibrationOn) : 0;
  if (g_pauseHandler)
    g_pauseHandler();
  if (!ok)
    return;
  const uint8_t mono = rd8(ctx, A.monoSound), vib2 = rd8(ctx, A.vibrationOn);
  callGuest(ctx, A.fnSetMono, mono);
  callGuest(ctx, A.fnSetCdMixVolume, 0x7F);
  if (vib2 != 0 && vib == 0)
    callGuest(ctx, A.fnVibrationOnEffect, 0); // the pad's confirming buzz
}

void hook_title_menu(recomp_context *ctx) {
  const uint32_t ret = wheelFrameReturn();
  if (ret == 0 || ctx->r[31] != ret)
    return;
  g_ram = ps1::psyq::guest::ram(ctx);
  const uint32_t now = vsyncNow();
  g_wheelVsync.store(now, std::memory_order_relaxed);
  g_wheelSeen.store(true, std::memory_order_relaxed);
  if (!g_requested.exchange(false, std::memory_order_acq_rel))
    return;
  if (static_cast<int32_t>(g_requestUntil.load(std::memory_order_relaxed) - now) < 0)
    return; // asked too long ago (the title has moved on since)
  runSettings(ctx);
}

// ---- the SETTINGS entry ----------------------------------------------------

// titleData.c's tables (A.tables), 10 words each, in this order.
enum Table { kTextUvs, kTextTpages, kOutUvs, kOutTpages, kOutWhs, kOutXys };
constexpr uint32_t kTextUvs0 = 0x601EE080, kTextUvs8 = 0x621EE080;

// Slot field offsets.
enum { kEnabled = 0, kState = 1, kTextSat = 2, kOutSat = 3, kTextPos = 4, kTarget = 5,
       kOutPos = 6, kBlend = 7 };
enum { kStatic = 0, kUpper = 1, kLower = 2 };

// The ring: three entries (NEW GAME, CONTINUE, SETTINGS) twice over on six
// slots, in order; the slot each position is. Position p is entry p % 3.
// The game's fade-in (func_8006FEC4(s2)) shows slot s2 at 64, (s2+1)&3 at 96
// and (s2+3)&3 at 32: with slots 2 and 3 SETTINGS that is exactly this ring's
// neighbourhood for s2 = 0 and 1, so the wheel looks right from its first frame.
constexpr int kRingN = 6;
constexpr int kRing[kRingN] = {0, 1, 2, 9, 8, 3};
constexpr int kSettingsEntry = 2;

const uint16_t *(*g_vramRead)() = nullptr;
void (*g_vramWrite)(int, int, int, int, const uint16_t *) = nullptr;

struct Entry {
  bool built = false;   // the art is in VRAM and the tables point at it
  int v = 0;            // the selected ring index
  bool swapped = false; // slots 0 and 8 swapped for the Sound submenu
  bool resync = false;  // a submenu was entered: put the ring back on return
  uint32_t quietUntil = 0; // ignore Cross/Start until this VBlank (after Settings)
  bool tried = false;   // built (or refused) for this visit to the title
  int earlyTries = 0;   // fade-in attempts, while the pictures may not be loaded yet
};
Entry g_e;
std::atomic<bool> g_entryActive{false};

// The Cross/Start quiet window after Settings closes (<= 20 VBlanks ahead).
bool quietActive(uint32_t quietUntil, uint32_t now) {
  const int32_t d = static_cast<int32_t>(quietUntil - now);
  return d > 0 && d <= 20;
}

int ringAt(int i) { return kRing[((i % kRingN) + kRingN) % kRingN]; }

uint32_t stateAddr(int slot, int field) { return A.states + slot * 8 + field; }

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

// Reads one 4-bit 128x32 label from VRAM at halfword (hx, 480).
void readLabel(const uint16_t *vram, int hx, uint8_t *out) {
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 128; ++x) {
      const uint16_t w = vram[(480 + y) * 1024 + hx + x / 4];
      out[y * 128 + x] = (w >> (4 * (x % 4))) & 15;
    }
}

// A slot's text palette: the game keeps one row per slot (clut y = 384 + slot,
// x = 480) and writes it each frame for the slots that are enabled; a copied
// text UV word therefore takes its own slot's row.
constexpr uint32_t withClut(uint32_t uv, int slot) {
  return (uv & 0xFFFF) | (((static_cast<uint32_t>(384 + slot) << 6) | 30u) << 16);
}

// The tables are ours: slots 2 and 3 carry the SETTINGS label (once per load
// of TITLE, whose data the game restores).
bool tablesDone(recomp_context *ctx) {
  using namespace ps1::psyq::guest;
  return rd32(ctx, A.tables[kTextUvs] + 2 * 4) == withClut(kTextUvs8, 2) &&
         rd32(ctx, A.tables[kTextUvs] + 3 * 4) == withClut(kTextUvs8, 3);
}

uint16_t g_words[32 * 32]; // the composed label, as written to VRAM (800,480)
bool g_wordsValid = false;

// The label is in VRAM as composed and the tables are ours. After CONTINUE and
// cancel the game repaints (800,480) without reloading TITLE.
bool entryBuilt(recomp_context *ctx) {
  if (!g_wordsValid || !g_vramRead || !tablesDone(ctx))
    return false;
  const uint16_t *vram = g_vramRead();
  for (int y = 0; y < 32; ++y)
    if (std::memcmp(vram + (480 + y) * 1024 + 800, g_words + y * 32, 64) != 0)
      return false;
  return true;
}

// Builds the label and points the SETTINGS slots' tables at it (idempotent).
// False: leave the hint.
bool buildEntry(recomp_context *ctx) {
  using namespace ps1::psyq::guest;
  if (!g_vramRead || !g_vramWrite)
    return false;
  if (rd32(ctx, A.tables[kTextUvs]) != kTextUvs0 ||
      (rd32(ctx, A.tables[kTextUvs] + 8 * 4) != kTextUvs8 && !tablesDone(ctx)))
    return false; // not the table we know
  static uint8_t nw[128 * 32], co[128 * 32], so[128 * 32], out[128 * 32];
  const uint16_t *vram = g_vramRead();
  readLabel(vram, 544, nw); // NewGame: tpage 512 + 128/4
  readLabel(vram, 576, co); // Continue: tpage 576
  readLabel(vram, 640, so); // Sound: tpage 640
  if (!vs_title_compose_settings(nw, co, so, out))
    return false;
  uint16_t *words = g_words;
  for (int y = 0; y < 32; ++y)
    for (int k = 0; k < 32; ++k) {
      uint16_t w = 0;
      for (int i = 0; i < 4; ++i)
        w |= static_cast<uint16_t>(out[y * 128 + k * 4 + i] << (4 * i));
      words[y * 32 + k] = w;
    }
  g_vramWrite(800, 480, 32, 32, words);
  g_wordsValid = true;
  // The tables, once per load of TITLE: slots 2 and 3 are SETTINGS (the label
  // slot 8 pointed at; the glow is the game's VIBRATION glow, slot 2's own);
  // then slot 8 copies CONTINUE (1) and slot 9 NEW GAME (0).
  if (!tablesDone(ctx)) {
    for (int slot : {2, 3}) {
      wr32(ctx, A.tables[kTextUvs] + slot * 4, withClut(kTextUvs8, slot));
      wr32(ctx, A.tables[kTextTpages] + slot * 4, rd32(ctx, A.tables[kTextTpages] + 8 * 4));
    }
    for (Table t : {kOutUvs, kOutTpages, kOutWhs, kOutXys})
      wr32(ctx, A.tables[t] + 3 * 4, rd32(ctx, A.tables[t] + 2 * 4));
    const int twin[2][2] = {{8, 1}, {9, 0}};
    for (const auto &tw : twin)
      for (uint32_t t : A.tables)
        wr32(ctx, t + tw[0] * 4, rd32(ctx, t + tw[1] * 4));
    for (int slot : {8, 9}) { // their own palette rows
      const uint32_t a = A.tables[kTextUvs] + slot * 4;
      wr32(ctx, a, withClut(rd32(ctx, a), slot));
    }
  }
  return true;
}

// The game's menuItem register ($s2) follows the selection (any slot for
// SETTINGS: its Cross/Start is cleared before the game looks).
void setMenuItem(recomp_context *) {
  const int entry = g_e.v % 3;
  psyq_entry_hook_set_reg(18, static_cast<uint32_t>(entry == kSettingsEntry ? 3 : entry));
}

void drawFrames(recomp_context *ctx, int n) {
  for (int i = 0; i < n; ++i)
    ps1::psyq::guest::callGuest(ctx, A.fnDrawSync);
}

constexpr uint32_t kMoveBits = 0x9000 | 0x6100, kConfirmBits = 0x820;

void openSettings(recomp_context *ctx) {
  ps1::psyq::guest::callGuest(ctx, A.fnSelectSfx);
  fmt::print("[title] SETTINGS entry selected\n");
  runSettings(ctx);
  g_e.quietUntil = vsyncNow() + 20;
}

void move(recomp_context *ctx, int dir) {
  using namespace ps1::psyq::guest;
  const int v = g_e.v;
  ps1::psyq::guest::callGuest(ctx, A.fnChangeSfx);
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
  g_e.v = ((v + dir) % kRingN + kRingN) % kRingN;
  drawFrames(ctx, 10);
}

// The fade-in (the game's own code, before the wheel loop) shows the slots it
// knows: slot 3 above NEW GAME would be SOUND. So the tables and the label are
// made at the first VSync once the menu has started (slot 0 up, slot 8 not
// yet) and the pictures are in VRAM; the wheel's first frame lays the ring.
void earlyBuild(recomp_context *ctx) {
  using namespace ps1::psyq::guest;
  if (g_e.earlyTries > 240)
    return;
  if (g_e.tried && !g_e.built)
    return; // refused: the wheel hook's gap rule lets it retry
  if (g_e.built && entryBuilt(ctx))
    return; // already made, and still in VRAM
  if (rd32(ctx, A.sigAddrA) != A.sigWordA || rd32(ctx, A.sigAddrB) != A.sigWordB)
    return; // TITLE isn't resident
  if (rd8(ctx, stateAddr(0, kEnabled)) == 0 || rd8(ctx, stateAddr(8, kEnabled)) != 0 ||
      rd8(ctx, stateAddr(9, kEnabled)) != 0)
    return;
  ++g_e.earlyTries;
  if (buildEntry(ctx)) {
    g_e.tried = true;
    g_e.built = true;
    g_e.earlyTries = 0;
  }
}

} // namespace

// Entry hook on VSync, seen with the caller's $ra: the wheel loop's VSync(-1).
static void vs_title_wheel_vsync(recomp_context *ctx) {
  using namespace ps1::psyq::guest;
  resolve();
  if (!A.entryOk) {
    static bool said = false;
    if (!said && !ps1::release::isBase()) {
      said = true;
      fmt::print("[title] SETTINGS entry off: its addresses didn't port to this release\n");
    }
    return;
  }
  if (ctx->r[31] != A.wheelVsyncRa) {
    earlyBuild(ctx);
    return;
  }
  if (rd32(ctx, A.sigAddrA) != A.sigWordA || rd32(ctx, A.sigAddrB) != A.sigWordB)
    return; // not TITLE's wheel loop
  g_ram = ram(ctx);
  const uint32_t now = vsyncNow();
  const uint32_t last = g_wheelVsync.load(std::memory_order_relaxed);
  g_wheelVsync.store(now, std::memory_order_relaxed);
  g_wheelSeen.store(true, std::memory_order_relaxed);
  if (now - last > 600) // the wheel was gone for long: a refused entry may retry
    g_e.tried = false;
  // A fresh start of the wheel (the game cleared every slot; it never enables
  // slots 8 and 9, and the ring always enables one of them): build the entry.
  // buildEntry is idempotent, so a label the game repainted (CONTINUE, then
  // cancel, without reloading TITLE) is composed again.
  if (rd8(ctx, stateAddr(8, kEnabled)) == 0 && rd8(ctx, stateAddr(9, kEnabled)) == 0 &&
      !(g_e.tried && !g_e.built)) {
    g_e.tried = true;
    g_e.built = false;
    g_entryActive.store(false, std::memory_order_relaxed);
    if (buildEntry(ctx)) {
      g_e.built = true;
      g_e.v = ctx->r[18] == 1 ? 1 : 0; // NEW GAME, or CONTINUE when a save exists
      normalize(ctx, g_e.v);
      g_entryActive.store(true, std::memory_order_relaxed);
      fmt::print("[title] SETTINGS entry built (slots 2/3), wheel of three\n");
    } else {
      fmt::print("[title] SETTINGS entry off: the title art isn't the known one\n");
    }
  }
  // A state loaded with the three-entry wheel up: slots 2 and 3 are SETTINGS.
  if (!g_e.built &&
      (rd8(ctx, stateAddr(8, kEnabled)) != 0 || rd8(ctx, stateAddr(9, kEnabled)) != 0) &&
      tablesDone(ctx)) {
    g_e.built = true;
    g_entryActive.store(true, std::memory_order_relaxed);
  }
  if (!g_e.built)
    return;

  { // the selection is the slot resting at 64
    for (int i = 0; i < kRingN; ++i)
      if (rd8(ctx, stateAddr(kRing[i], kTextPos)) == 64 &&
          rd8(ctx, stateAddr(kRing[i], kState)) == kStatic) {
        g_e.v = i;
        break;
      }
  }

  // The game's menuItem register follows the selection (any slot for SETTINGS:
  // its Cross/Start is cleared below).
  setMenuItem(ctx);

  uint32_t b = rd32(ctx, A.buttons);
  const int dir = ((b & 0x9000) ? -1 : 0) + ((b & 0x6100) ? 1 : 0);
  if (dir != 0) {
    move(ctx, dir);
    // The ten drawAndSync calls re-read the pad: clear what it brought now.
    wr32(ctx, A.buttons, rd32(ctx, A.buttons) & ~(kMoveBits | kConfirmBits));
    setMenuItem(ctx);
    return;
  }
  if (b & kConfirmBits) {
    if (quietActive(g_e.quietUntil, now)) {
      wr32(ctx, A.buttons, b & ~kConfirmBits);
      return;
    }
    if (g_e.v % 3 == kSettingsEntry) {
      wr32(ctx, A.buttons, b & ~kConfirmBits);
      openSettings(ctx);
      return;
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

bool vs_title_resident(const uint8_t *ram) {
  if (!ram)
    return false;
  const uint32_t a = ps1::release::addr("vs.title_sig_a", 0x80071514);
  const uint32_t b = ps1::release::addr("vs.title_sig_b", 0x8007151C);
  const uint32_t wa = ps1::release::addr("vs.title_sig_a.value", 0x0C007DB1);
  const uint32_t wb = ps1::release::addr("vs.title_sig_b.value", 0x8FC3EA88);
  if (!a || !b || !wa || !wb)
    return false;
  uint32_t va, vb;
  std::memcpy(&va, ram + (a & 0x1FFFFC), 4);
  std::memcpy(&vb, ram + (b & 0x1FFFFC), 4);
  return va == wa && vb == wb;
}

bool vs_title_menu_active() {
  return g_wheelSeen.load(std::memory_order_relaxed) &&
         vsyncNow() - g_wheelVsync.load(std::memory_order_relaxed) <= 2;
}

void vs_title_settings_request(uint32_t forVblanks) {
  g_requestUntil.store(vsyncNow() + forVblanks, std::memory_order_relaxed);
  g_requested.store(true, std::memory_order_release);
}

bool vs_title_game_flags(bool *monoSound, bool *vibrationOn) {
  if (!g_ram || !vs_title_menu_active())
    return false;
  resolve();
  if (!A.flagsOk)
    return false;
  if (monoSound)
    *monoSound = g_ram[A.monoSound & 0x1FFFFF] != 0;
  if (vibrationOn)
    *vibrationOn = g_ram[A.vibrationOn & 0x1FFFFF] != 0;
  return true;
}

void vs_title_set_game_flags(bool monoSound, bool vibrationOn) {
  resolve();
  if (!g_ram || !A.flagsOk)
    return;
  g_ram[A.monoSound & 0x1FFFFF] = monoSound ? 1 : 0;
  g_ram[A.vibrationOn & 0x1FFFFF] = vibrationOn ? 1 : 0;
  fmt::print("[title] game flags: sound {} vibration {}\n", monoSound ? "mono" : "stereo",
             vibrationOn ? "on" : "off");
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

// Area-average downscale (PIL's BOX) of rows r0..r1 and columns x0..x1-1 to
// `nh` rows by ONE uniform factor nh / (rows): the width is the scaled width
// rounded up, the part of its last column beyond the glyph counts as empty.
Img scaledGlyph(const uint8_t *src, int x0, int x1, int r0, int r1, int nh) {
  const int h = r1 - r0 + 1, w = x1 - x0;
  const double inv = double(h) / nh; // source texels per output texel, both axes
  Img g{};
  g.h = nh;
  g.w = std::min(32, static_cast<int>(std::ceil(double(w) / inv - 1e-9)));
  for (int oy = 0; oy < nh; ++oy)
    for (int ox = 0; ox < g.w; ++ox) {
      double sum = 0, wsum = 0;
      const double sy0 = oy * inv, sy1 = (oy + 1) * inv, sx0 = ox * inv, sx1 = (ox + 1) * inv;
      for (int y = static_cast<int>(sy0); y < std::ceil(sy1); ++y) {
        const double wy = std::min<double>(y + 1, sy1) - std::max<double>(y, sy0);
        for (int x = static_cast<int>(sx0); x < std::ceil(sx1); ++x) {
          const double wx = std::min<double>(x + 1, sx1) - std::max<double>(x, sx0);
          if (y < h && x < w)
            sum += wx * wy * src[(r0 + y) * 128 + x0 + x];
          wsum += wx * wy;
        }
      }
      g.px[oy * g.w + ox] = static_cast<uint8_t>(std::floor(wsum > 0 ? sum / wsum + 0.5 : 0));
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
  // CONFIG: the big C with the small O N of CONTINUE (cut as one, they overlap
  // in the art), then F, I, G. No F or G exists at the wheel's size: F is the
  // small E without its bottom bar (the stem keeps its foot); G is the big G
  // scaled by one uniform factor to the small capitals' height.
  uint8_t tmp[128 * 32] = {};
  int x = 0;
  auto plain = [&](const uint8_t *src, int x0, int x1) {
    put(tmp, x, 0, src + x0, x1 - x0, 32, 128);
    x += x1 - x0;
  };
  plain(cont, 26, 59); // C O N
  {
    // E, columns 94..101: rows 20.. lose the bar (columns 99..101); the foot's
    // right end mirrors its left (column 98 takes column 94's texels).
    uint8_t e[8 * 32];
    for (int y = 0; y < 32; ++y)
      for (int k = 0; k < 8; ++k)
        e[y * 8 + k] = cont[y * 128 + 94 + k];
    for (int y = 20; y < 32; ++y) {
      if (y >= 21 && y <= 23)
        e[y * 8 + 4] = e[y * 8];
      for (int k = 5; k < 8; ++k)
        e[y * 8 + k] = 0;
    }
    put(tmp, x, 0, e, 8, 32, 8);
    x += 8;
  }
  plain(cont, 68, 73); // I
  x += 1;
  const Img g = scaledGlyph(newGame, 61, 74, 5, 26, 14);
  put(tmp, x, 12, g.px, g.w, g.h, g.w);
  // Centred in the 128-texel slot by its ink, like the game's labels.
  int minX = 128, maxX = -1;
  for (int i = 0; i < 128 * 32; ++i)
    if (tmp[i]) {
      minX = std::min(minX, i % 128);
      maxX = std::max(maxX, i % 128);
    }
  const int shift = (128 - (maxX - minX + 1) + 1) / 2 - minX;
  std::memset(out, 0, 128 * 32);
  for (int y = 0; y < 32; ++y)
    for (int xx = 0; xx < 128; ++xx)
      if (xx - shift >= 0 && xx - shift < 128)
        out[y * 128 + xx] = tmp[y * 128 + xx - shift];
  return true;
}

void psyq_register_title_settings() {
  psyq_register_entry_hook("vs_title_menu", &hook_title_menu);
  psyq_register_entry_hook("vs_title_wheel_vsync", &vs_title_wheel_vsync);
}
