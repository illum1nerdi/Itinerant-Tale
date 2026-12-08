// Vagrant Story: the Settings menu from the title screen (ROADMAP "Settings
// menu on the title screen"; runtime/ui/settings_menu.h).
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

#include "runtime/cpu_context.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/psyq/psyq_state.h"

#include "runtime/release.h"

#include <atomic>
#include <cstdint>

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

} // namespace

bool vs_title_menu_active() {
  return g_wheelSeen.load(std::memory_order_relaxed) &&
         vsyncNow() - g_wheelVsync.load(std::memory_order_relaxed) <= 2;
}

void vs_title_settings_request(uint32_t forVblanks) {
  g_requestUntil.store(vsyncNow() + forVblanks, std::memory_order_relaxed);
  g_requested.store(true, std::memory_order_release);
}

void vs_title_set_pause_handler(void (*handler)()) { g_pauseHandler = handler; }

void psyq_register_title_settings() {
  psyq_register_entry_hook("vs_title_menu", &hook_title_menu);
}
