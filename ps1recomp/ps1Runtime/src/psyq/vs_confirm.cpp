// Vagrant Story: when a menu owns the pad, for the confirm/cancel swap
// (runtime/input/confirm_swap.h; ROADMAP "Swap confirm/cancel").
//
// The game reads the pad once per frame in BOOT func_80043940. Its callers
// are TITLE's loops (title screen, NEW GAME/CONTINUE, the LOAD card screens),
// ENDING, and BATTLE's vs_battle_exec+0x78 (every in-game frame). An entry
// hook notes which one called it (its return address); TITLE and BATTLE share
// 0x80068800, but only BATTLE has a call returning to 0x80079924.
//
// In BATTLE (rood-reverse names, CC0), a menu owns input when
//   vs_battle_menuState.currentMenu (u8 0x800F51C0) & 0x3F != 0x3F
//     (0x3F: closed; the ring menu, its MENU*.PRG screens -- save/load card
//     screens included -- and the L2 shortcut menus set it), or
//   the player control mode (u32 0x800F196C) is 3 (event: dialogue boxes and
//     their prompts) or 5 (the menu is opening).
// Field mode 1, targeting 2 (attacks, chain/defense ability timing) and the
// transitions are not menus: Circle attacks/draws the weapon and Cross jumps
// or sheathes there, as on the original.
// Outside BATTLE (TITLE, ENDING) every input is menu input.

#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/state_io.h"

#include <fmt/format.h>

#include "runtime/release.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>

namespace {

// USA addresses; another release's come from its table (runtime/release.h),
// and 0 means "not ported": the check then answers the safe way.
uint32_t battleExecReturn() { // vs_battle_exec+0x78 jal + 8
  return ps1::release::addr("vs.battle_exec_return", 0x80079924);
}
uint32_t menuStateAddr() { return ps1::release::addr("vs.menu_state", 0x800F51C0); }
uint32_t controlModeAddr() { return ps1::release::addr("vs.control_mode", 0x800F196C); }

std::atomic<bool> g_seen{false}; // the hook ran: this is Vagrant Story
std::atomic<bool> g_inBattle{false};

std::atomic<uint32_t> g_padReads{0}; // the game's pad reads: one per game frame

void hook_pad_read(recomp_context *ctx) {
  g_padReads.fetch_add(1, std::memory_order_relaxed);
  const uint32_t ret = battleExecReturn();
  g_inBattle.store(ret != 0 && ctx->r[31] == ret, std::memory_order_relaxed);
  g_seen.store(true, std::memory_order_relaxed);
}

// --- Quick Manual icons (ROADMAP "Quick Manual icons", user decision
// 2026-12-06): each icon shows the button that really does what its line
// describes. The page icons aren't the font-page cells the prompt repaint
// swaps: each HELPnn.HF0 carries sprite records drawn by MENUE drawSprite
// 0x80103E6C (rood-reverse names) from that manual's own sheet. So in modern
// mode the records on lines about menu confirm/cancel get the other button's
// picture; field and battle lines (not swapped) keep theirs, and "original"
// keeps them all. A record is 16-bit words: [0..7] animation, [8] x, [9] y
// (13 px per text line), [10] w, [11] h, [12] tile count (drawSprite skips
// it), [13] colours, [14] CLUT, [15..] tile ids.

constexpr uint32_t kManualState = 0x800F1BC8; // vs_battle_manualDisplayState.currentManual (u16)
constexpr uint16_t kSwappedMark = 0x8000;      // set in word [12] once a record shows the other button

struct ManualIcon { // one 16x16 face-button picture in a manual's sheet
  int16_t clut, tile0, tile1;
};

struct ManualIcons {
  uint16_t manual; // currentManual: 0 = HELP01 ... 13 = HELP14
  ManualIcon circle, cross;
  int lines[8];    // text lines whose ○/✕ icon means menu confirm/cancel; -1 ends
};

// Left native on purpose: HELP01's Normal/Battle Mode "Execute command" and
// "Cancel" (lines 38, 44, 89, 92: field and battle actions such as drawing
// the weapon, opening doors, cancelling a target), and the Chain/Defense
// Ability pages (HELP07/08: battle timing, and "○, △ or ✕" lists, which read
// the same either way). The only inline-glyph line, HELP01 190 "Using △, ○,
// ✕ and □", is a list too (and its glyphs follow the font-page repaint).
constexpr ManualIcons kManualIcons[] = {
    // HELP01 Controls: Menu Mode "Execute command" (136) and "Cancel" (137);
    // the L2 Shortcuts to Magic diamond (194 right ○, 195 bottom ✕), since
    // the shortcut menu is a menu and its own panel shows swapped icons.
    {0, {32, 4, 5}, {16, 2, 3}, {136, 137, 194, 195, -1}},
    // HELP13 Area Map, a menu screen: "○ lists the areas visited" (23),
    // "...and press the ○ button" (26), "✕ Cancel" (28).
    {12, {0, 0, 1}, {176, 50, 51}, {23, 26, 28, -1}},
};

std::atomic<bool> g_modern{false}; // [menus] confirm = modern

bool shows(const uint8_t *rec, const ManualIcon &icon) {
  int16_t w[3];
  std::memcpy(w, rec + 28, 6);
  return w[0] == icon.clut && w[1] == icon.tile0 && w[2] == icon.tile1;
}

void hook_manual_sprite(recomp_context *ctx) {
  uint8_t *ram = ctx->mem->ramPtr();
  const uint32_t a = ctx->r[4] & 0x1FFFFF;
  if (a > 0x200000 - 34)
    return;
  uint8_t *rec = ram + a;
  uint16_t manual;
  std::memcpy(&manual, ram + (kManualState & 0x1FFFFF), 2);
  int16_t y, w, h;
  std::memcpy(&y, rec + 18, 2);
  std::memcpy(&w, rec + 20, 2);
  std::memcpy(&h, rec + 22, 2);
  if (w != 16 || h != 16 || y < 0 || y % 13 != 0)
    return;
  for (const ManualIcons &m : kManualIcons) {
    if (m.manual != manual)
      continue;
    const bool circle = shows(rec, m.circle);
    if (!circle && !shows(rec, m.cross))
      return; // △, □, a shoulder button...
    for (int line : m.lines) {
      if (line < 0)
        return;
      if (line != y / 13)
        continue;
      // Idempotent: the mark says whether the record shows the other button.
      uint16_t count;
      std::memcpy(&count, rec + 24, 2);
      if (((count & kSwappedMark) != 0) == g_modern.load(std::memory_order_relaxed))
        return;
      const ManualIcon &to = circle ? m.cross : m.circle;
      std::memcpy(rec + 28, &to, 6);
      count ^= kSwappedMark;
      std::memcpy(rec + 24, &count, 2);
      fmt::print("[manual] HELP{:02} line {}: {} icon shows {}\n", manual + 1, line,
                 circle ? "circle" : "cross", circle ? "cross" : "circle");
      return;
    }
  }
}

} // namespace

void vs_confirm_set_modern(bool modern) { g_modern.store(modern, std::memory_order_relaxed); }

bool vs_menu_owns_pad(const uint8_t *ram) {
  if (!g_seen.load(std::memory_order_relaxed))
    return false; // another game, or before the first pad read
  if (!g_inBattle.load(std::memory_order_relaxed))
    return true;
  const uint32_t menuState = menuStateAddr(), controlMode = controlModeAddr();
  if (!menuState || !controlMode)
    return false; // not ported: leave the buttons as the game has them
  if ((ram[menuState & 0x1FFFFF] & 0x3F) != 0x3F)
    return true;
  uint32_t mode;
  std::memcpy(&mode, ram + (controlMode & 0x1FFFFF), 4);
  return mode == 3 || mode == 5;
}

// --- Map shortcut (ROADMAP "Map shortcut", user decision 2026-12-06): hold
// Triangle in the field (runtime/input/menu_hold.h), or the touchpad / M, and
// the map screen opens instead of the ring menu. The host still sends the
// game its Triangle press, so the field's own checks (vs_battle_exec: control
// mode 1, no action delay, status, L2 not held) decide whether a menu opens
// at all; when they let it, the field calls openMenu(0, 0) (BATTLE 0x800CACD0,
// rood-reverse) and this entry hook turns that into openMenu(6, 0) -- menu 6,
// the map, opened directly the way the L2 shortcut menus open theirs, so
// closing it returns to the field.

namespace {
constexpr uint32_t kMapMenu = 6;
// A request the field didn't take within a few game frames (it refused the
// press: action delay, status...) expires, so a later tap is still the menu.
constexpr uint32_t kRequestFrames = 4;
// USA addresses; another release's come from [groups.map_shortcut] (the
// settings base, whose menuFlags is +2, and the scene pointer).
constexpr uint32_t kSettings = 0x80060020;  // vs_main_settings
constexpr uint32_t kScenePtr = 0x800F1C84;  // read by vs_battle_getCurrentSceneId
std::atomic<uint32_t> g_mapRequestAt{0}; // g_padReads + 1 at the request; 0: none

void hook_open_menu(recomp_context *ctx) {
  if (ctx->r[4] != 0 || ctx->r[5] != 0)
    return; // only the field's own Triangle opening
  const uint32_t at = g_mapRequestAt.exchange(0, std::memory_order_relaxed);
  if (at == 0 || g_padReads.load(std::memory_order_relaxed) + 1 - at > kRequestFrames)
    return;
  // The ring menu's own gates for MAP (func_800C930C): the entry is shown
  // (vs_main_settings.menuFlags bit 5, u16 0x80060022) and selectable
  // (vs_battle_getCurrentSceneId() != 0: s16 at +0x50 of the scene pointer
  // 0x800F1C84). Where the map isn't available the ring menu opens as usual.
  const uint32_t settings = ps1::release::at("BOOT", kSettings);
  const uint32_t scenePtr = ps1::release::at("BATTLE", kScenePtr);
  if (!settings || !scenePtr)
    return; // not ported to this release: the ring menu, as the game does
  const uint8_t *ram = ctx->mem->ramPtr();
  uint16_t flags;
  std::memcpy(&flags, ram + ((settings + 2) & 0x1FFFFF), 2); // menuFlags
  uint32_t scene;
  std::memcpy(&scene, ram + (scenePtr & 0x1FFFFF), 4);
  int16_t sceneId = 0;
  if ((scene & 0x1FFFFF) < 0x200000 - 0x52 && (scene >> 24) == 0x80)
    std::memcpy(&sceneId, ram + ((scene + 0x50) & 0x1FFFFF), 2);
  if (!(flags & (1u << 5)) || sceneId == 0) {
    fmt::print("[map] map not available here (menu flags {:#x}, scene {}): menu\n", flags,
               sceneId);
    return;
  }
  psyq_entry_hook_set_arg(0, kMapMenu);
  fmt::print("[map] menu button: map screen\n");
}
} // namespace

uint32_t vs_pad_reads() { return g_padReads.load(std::memory_order_relaxed); }

void vs_map_request() {
  g_mapRequestAt.store(g_padReads.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

bool vs_field_menu_allowed(const uint8_t *ram) {
  if (!g_seen.load(std::memory_order_relaxed) || !g_inBattle.load(std::memory_order_relaxed))
    return false;
  const uint32_t menuState = menuStateAddr(), controlMode = controlModeAddr();
  if (!menuState || !controlMode)
    return false;
  if (ram[menuState & 0x1FFFFF] != 0x3F)
    return false;
  uint32_t mode;
  std::memcpy(&mode, ram + (controlMode & 0x1FFFFF), 4);
  return mode == 1;
}

void psyq_register_confirm_swap() {
  psyq_register_entry_hook("vs_pad_read", &hook_pad_read);
  psyq_register_entry_hook("vs_open_menu", &hook_open_menu);
  psyq_register_entry_hook("vs_manual_sprite", &hook_manual_sprite);
}

// Save states (runtime/save_state.h): battle mode as the hook last saw it;
// a pending map request belongs to the session, not the state.
void vs_confirm_save_state(ps1::state::Writer &w) {
  w.begin("CONF");
  w.io(g_inBattle);
  w.end();
}
void vs_confirm_load_state(ps1::state::Reader &r) {
  r.begin("CONF");
  r.io(g_inBattle);
  r.end();
  g_mapRequestAt.store(0, std::memory_order_relaxed);
}
