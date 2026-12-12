// Widescreen: 4:3 cutscenes with a hard cut (docs/notes/hardware-renderer.md,
// increment 9; user decision 2026-12-07). Cutscenes whose camera the script
// drives are shown pillarboxed 4:3; the field, and scripted moments at the
// player's camera, stay wide.
//
// Runs from BATTLE's frame swap (0x8007629C, the field frame hook in
// vs_chest.cpp): every projection of the frame just built is done, none of
// the next one's has started, so the GTE squeeze switches between two frames
// and no frame mixes squeezed and 4:3 projections.

#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/memory.h"
#include "runtime/release.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/state_io.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/psyq/vs_guest.h"

#include <fmt/format.h>

#include <atomic>
#include <cstdlib>

using namespace ps1::psyq::guest;

namespace {

// docs/notes/hardware-renderer.md, '"4:3 cutscenes" detection'. Measured on
// the opening fixture's scenes (2026-12-07): the event state and play mode
// also mark the in-fight events at the player's camera, with the HUD up
// (eventState 4, playMode 3, cameraMode 2: the wyvern's and the dragon's
// lines); the scene byte (VSP's port map: the byte the camera may not turn
// under, set by the setter at 0x800CB654) is 1 only in the cinematics, where
// scriptSkipMode (0x800F4C2C) is also 1. Unlike scriptSkipMode it stays 1
// while the next scene of a cinematic loads (eventState 2-3).
uint32_t kEventState = 0x800F4C34; // u8: 0 idle .. 4 running
uint32_t kPlayMode = 0x800F196C;   // u32: 3 = event
uint32_t kCameraMode = 0x800F18F0; // u32: 2 = the script drives the camera
uint32_t kSceneByte = 0x800EB9AF;  // u8: 1 in a cinematic (or a full-screen menu)
uint32_t kSkipMode = 0x800F4C2C;   // u8: scriptSkipMode (trace only)
uint32_t kMenuState = 0x800F51C0; // vs_battle_menuState.currentMenu

std::atomic<bool> g_cutscene{false};

// This release's addresses, once (the release is chosen before the first
// frame). Where one didn't port, 4:3 cutscenes stay off on that disc.
bool widescreenReady() {
  static const bool ok = [] {
    uint32_t *const vars[] = {&kEventState, &kPlayMode, &kCameraMode,
                              &kSceneByte,  &kSkipMode, &kMenuState};
    uint32_t out[6];
    for (int i = 0; i < 6; ++i) {
      out[i] = ps1::release::at("BATTLE", *vars[i]);
      if (!out[i]) {
        fmt::print(stderr, "[display] 4:3 cutscenes off on {}: BATTLE 0x{:08X} did not port\n",
                   ps1::release::current().serial, *vars[i]);
        return false;
      }
    }
    for (int i = 0; i < 6; ++i)
      *vars[i] = out[i];
    return true;
  }();
  return ok;
}

} // namespace

// Whether one of Vagrant Story's full-screen menus is up (widescreen shows
// them pillarboxed 4:3, user decision 2026-12-07). vs_battle_menuState.
// currentMenu (0x800F51C0, rood-reverse battleUi.h): 0x3F closed, 0x1F
// closing, 0 the COMMAND menu (a popup over the field: stays wide), else the
// submenu number (| 0x40 when opened from COMMAND; vs_mainMenu_exec): 1-3
// the battle lists (magic, break arts, abilities: popups over the field),
// 4 Items, 5 Status, 6 Map (also the map button), 7 Data, 8 Options,
// 9 Score, 10 Quick Manual: full-screen.
bool vs_fullscreen_menu(uint8_t m) {
  const int sub = m & 0x3F;
  return m != 0x3F && m != 0x1F && m != 0x7F && sub >= 4 && sub <= 10;
}

bool vs_cutscene_43(bool battleResident) {
  // Forgotten once BATTLE is gone (the title, the ending): the next field
  // starts wide.
  if (!battleResident)
    g_cutscene.store(false, std::memory_order_relaxed);
  return g_cutscene.load(std::memory_order_relaxed) &&
         ps1::gpu::filterSettings().cutscene43.load(std::memory_order_relaxed);
}

void vs_widescreen_frame(recomp_context *ctx) {
  if (!widescreenReady())
    return;
  const uint32_t now = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  const uint8_t ev = rd8(ctx, kEventState);
  const uint32_t play = rd32(ctx, kPlayMode), cam = rd32(ctx, kCameraMode);
  const uint8_t scene = rd8(ctx, kSceneByte);
  static const bool trace = std::getenv("PS1_CUTSCENE_TRACE") != nullptr;
  if (trace) { // the signals, on change
    static uint32_t last = ~0u;
    const uint8_t skip = rd8(ctx, kSkipMode);
    const uint32_t key =
        ev | (play & 0xFF) << 8 | (cam & 0xFF) << 16 | (scene & 0xF) << 24 | (skip & 0xF) << 28;
    if (key != last)
      fmt::print(stderr,
                 "[cutscene] vsync={} eventState={} playMode={} cameraMode={} scene={} skip={}\n",
                 now, ev, play, cam, scene, skip);
    last = key;
  }
  ps1::gpu::GPU *gpu = ctx->mem->getGPU();
  if (!gpu || gpu->wideWidth() <= 320)
    return;
  // In a cinematic: an event runs (or loads its next scene) with the scene
  // byte set. Hysteresis in frames: the cut comes on the first such frame
  // (the scene byte is set once, as the cinematic starts) and leaves only
  // after a few, so a one-frame gap never flips the picture.
  const bool raw = ev >= 2 && play == 3 && scene == 1;
  static int held = 0;
  bool cur = g_cutscene.load(std::memory_order_relaxed);
  held = raw != cur ? held + 1 : 0;
  constexpr int kEnter = 1, kLeave = 3;
  if (held >= (cur ? kLeave : kEnter)) {
    held = 0;
    cur = !cur;
    g_cutscene.store(cur, std::memory_order_relaxed);
    fmt::print(stderr, "[display] vsync={} cutscene {}: {}\n", now, cur ? "started" : "ended",
               cur ? "4:3" : "wide");
  }
  gpu->setCutscene(cur);
  // Every frame: the VBlank's menu poll may have set it in between.
  // The detection above keeps running with the setting off, so switching it
  // on mid-cutscene cuts to 4:3 at once.
  gpu->setPillarbox((cur && ps1::gpu::filterSettings().cutscene43.load(std::memory_order_relaxed)) ||
                    vs_fullscreen_menu(rd8(ctx, kMenuState)));
}

// Save states (runtime/save_state.h): whether a cinematic is on (4:3).
void vs_widescreen_save_state(ps1::state::Writer &w) {
  w.begin("WIDE");
  w.io(g_cutscene);
  w.end();
}
void vs_widescreen_load_state(ps1::state::Reader &r) {
  r.begin("WIDE");
  r.io(g_cutscene);
  r.end();
  // The detector only logs a change: say where a loaded state stands.
  if (g_cutscene.load(std::memory_order_relaxed))
    fmt::print(stderr, "[display] cutscene started: 4:3 (from a save state)\n");
}
