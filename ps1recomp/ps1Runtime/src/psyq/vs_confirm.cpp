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

#include <fmt/format.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace {

constexpr uint32_t kBattleExecReturn = 0x80079924; // vs_battle_exec+0x78 jal + 8
constexpr uint32_t kMenuState = 0x800F51C0;
constexpr uint32_t kControlMode = 0x800F196C;

std::atomic<bool> g_seen{false}; // the hook ran: this is Vagrant Story
std::atomic<bool> g_inBattle{false};

void hook_pad_read(recomp_context *ctx) {
  g_inBattle.store(ctx->r[31] == kBattleExecReturn, std::memory_order_relaxed);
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
  if ((ram[kMenuState & 0x1FFFFF] & 0x3F) != 0x3F)
    return true;
  uint32_t mode;
  std::memcpy(&mode, ram + (kControlMode & 0x1FFFFF), 4);
  return mode == 3 || mode == 5;
}

void psyq_register_confirm_swap() {
  psyq_register_entry_hook("vs_pad_read", &hook_pad_read);
  psyq_register_entry_hook("vs_manual_sprite", &hook_manual_sprite);
}
