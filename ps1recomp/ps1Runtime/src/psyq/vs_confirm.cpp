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
#include "runtime/psyq/psyq_registry.h"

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

} // namespace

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
}
