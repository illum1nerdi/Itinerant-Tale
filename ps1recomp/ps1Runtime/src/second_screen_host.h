#pragma once
// The host side of the second screen (runtime/ui/second_screen.h): where it
// is shown and what game state it gets.
//
//   PC       a window of its own (DualScreenMode::Window, the debug flag
//            PS1_DUAL_SCREEN=window), or full screen on a second monitor
//            (Auto, only when there is one). Drawn through the window's own
//            software surface (SDL_GetWindowSurface), so it never touches
//            the presenter's Vulkan or GL context. A click on a tab swaps the
//            page; closing the window hides it until the next start.
//   Android  a Presentation on the second display (SecondScreen.java via
//            runtime/platform/android.h); a tap on a tab swaps the page.
//
// Game state is read from guest RAM on the main thread, as the debug menu
// does (plain reads; a torn value shows for one frame at worst). The area
// map comes from the disc's map-screen scenes (SMALL/SCENnnn.ARM), which are
// read on the game thread (the only thread that reads the disc): gameTick()
// reads them all once, the first time the second screen is on.

#include "runtime/ui/second_screen.h"

#include <SDL2/SDL.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace ps1 {
class Memory;
namespace cdrom {
class VirtualFs;
}
} // namespace ps1

namespace ps1::host {

class Bestiary;

/// Reads Ashley's stats, the equipped weapon, the current room and (against
/// `map`) which rooms were visited, out of guest RAM (USA addresses).
ui::SecondScreenState readSecondScreenState(const Memory &mem, const ui::AreaMap *map);

class SecondScreen {
public:
  /// Opens, moves or closes the second screen for `mode`. `mainWindow` is the
  /// game's window (the second one goes on another display than it).
  void setMode(ui::DualScreenMode mode, SDL_Window *mainWindow);
  ui::DualScreenMode mode() const { return mode_; }
  /// True while the second screen is on and actually showing (a second
  /// window or display is there). Any thread; updated by update().
  bool showing() const { return showing_.load(std::memory_order_relaxed); }

  /// An SDL event: true when it was the second window's (a click on a tab,
  /// its close button, a resize), which the caller then ignores. Display
  /// hot-plug re-checks where the second screen goes.
  bool handleEvent(const SDL_Event &e);

  /// Draws and shows the second screen, at most 30 times a second
  /// (`nowMs`: SDL ticks). Main thread.
  void update(const Memory &mem, uint64_t nowMs);

  /// Game thread, once per VBlank: loads the map scenes the first time the
  /// second screen is on, and builds the game's fonts out of `vram` (the
  /// GPU's 1024 x 512 words) and guest RAM once the field is up.
  void gameTick(cdrom::VirtualFs *fs, const Memory &mem, const uint16_t *vram);

  /// Where the Bestiary page gets the room's enemies from.
  void setBestiary(const Bestiary *b) { bestiary_ = b; }

  void shutdown();

private:
  void openWindow();
  void closeWindow();
  std::shared_ptr<const ui::AreaMap> mapFor(int zone, int armMap);
  void buildFonts(const Memory &mem, const uint16_t *vram);
  void readTiles(cdrom::VirtualFs *fs, int zone, int armMap);

  ui::DualScreenMode mode_ = ui::DualScreenMode::Off;
  SDL_Window *main_ = nullptr;
  SDL_Window *window_ = nullptr; // PC
  bool userClosed_ = false;      // the player closed the window: stays shut
  bool androidShown_ = false;
  std::atomic<bool> showing_{false};
  ui::SecondScreenPage page_ = ui::SecondScreenPage::Map;
  int enemy_ = 0;                  // the room enemy the Bestiary page shows
  int enemyCount_ = 0;             // how many there were at the last draw
  std::pair<int, int> enemyRoom_{-1, -1}; // the room they were in
  const Bestiary *bestiary_ = nullptr;
  /// A tap / click at canvas point (cx, cy): a tab, or a Bestiary arrow.
  void tap(int cx, int cy);
  ui::Canvas canvas_;
  uint64_t lastDrawMs_ = 0;

  // The scenes (game thread writes once, main thread reads after `ready_`).
  std::atomic<bool> wanted_{false}, ready_{false};
  // The game's fonts (game thread builds, main thread draws).
  std::mutex fontsMutex_;
  std::shared_ptr<const ui::GameFonts> fonts_;
  bool fontsTried_ = false; // built (game thread only)
  uint32_t fontTicks_ = 0;
  // Each room's tile grid, read from its MPD on the disc when first entered.
  std::mutex tilesMutex_;
  std::map<std::pair<int, int>, std::pair<int, int>> tiles_; // (zone, ARM map)
  std::pair<int, int> lastRoom_{-1, -1}; // game thread
  std::map<int, std::shared_ptr<const ui::AreaMap>> scenes_;
  std::map<std::pair<int, int>, int> sceneOf_; // (zone, ARM map) -> scene
  std::map<std::pair<int, int>, std::pair<std::string, std::string>> names_; // -> room, area
};

} // namespace ps1::host
