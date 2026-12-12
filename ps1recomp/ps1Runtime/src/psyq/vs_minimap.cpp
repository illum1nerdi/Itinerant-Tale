// Settings > Video > Hide minimap: with the second screen showing (it has
// the map), the field minimap in the bottom-right corner is not drawn.
//
// BATTLE func_8008AC78 draws the minimap (func_80098F8C), its frame and
// Ashley's marker only when vs_main_settings.simpleMap has bit 0. The guarded
// patch "flag:nominimap" (configs/patches.txt) makes that test read 0 while
// the runtime flag is set, without touching the game's own (saved) setting.
#include "runtime/psyq/psyq_registry.h"

#include <atomic>

namespace {
std::atomic<bool> g_hidden{false};
} // namespace

// Called on the game thread once per VBlank (main_host.cpp), the thread the
// interpreter reads the flag on.
void vs_minimap_set_hidden(bool hidden) {
  if (g_hidden.exchange(hidden, std::memory_order_relaxed) != hidden)
    recomp_set_flag("nominimap", hidden);
}
bool vs_minimap_hidden() { return g_hidden.load(std::memory_order_relaxed); }

// The flag exists from start-up, so later changes only flip its value.
void psyq_register_minimap() { recomp_set_flag("nominimap", false); }
