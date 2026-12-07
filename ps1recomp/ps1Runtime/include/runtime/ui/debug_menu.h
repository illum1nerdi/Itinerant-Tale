#pragma once
// The debug menu (ROADMAP "Debug tools"): only in debug mode (--debug /
// PS1_DEBUG=1), opened with a hotkey ([keyboard] debug_menu, [controller]
// debug_menu) wherever the game is, over the paused game. Built on the menu
// toolkit (runtime/ui/menu.h), like the Settings menu.
//
// Pages (L1/R1):
//   Cheats  each [[debug.cheats]] entry by name, switched on and off live
//   Warp    a zone (by its area name), then one of its rooms: Confirm
//           queues the warp (the game's own door path, src/psyq/vs_warp.cpp)
//           and closes the menu
//   Actions one-shot actions (Fill inventory, Max level; src/psyq/
//           vs_actions.cpp): Confirm queues one and closes the menu
//   Info    cheap readouts for bug triage (zone/room, VBlank, speed, ...)
//
// This is the menu's logic only: the host gives it the cheats, the rooms
// (names read from the user's disc at runtime, never stored) and the info
// lines, feeds Actions, and takes the requests. No SDL; unit-tested in
// test_menu.cpp.

#include "runtime/ui/first_boot.h"
#include "runtime/ui/menu.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ps1::ui {

class DebugMenu {
public:
  enum class Page { Cheats, Warp, Actions, Info, Count };

  struct Cheat {
    std::string name, about;
    bool on = false;
  };
  struct Room {
    int zone = 0, map = 0;
    std::string name;
    std::string area; // the area the map screen titles it with, or ""
  };
  struct ActionItem {
    std::string id, label, about; // id: what takeAction() returns
  };
  struct Warp {
    int zone = 0, map = 0;
  };

  /// Rows shown at once in the scrolling lists.
  static constexpr int kVisibleRows = 10;

  /// `cheats`: one entry per cheat name (entries sharing a name switch
  /// together). `rooms`: any order. `lastZone`: the zone the warp page starts
  /// on (-1: the first). `actions`: the Actions page's rows.
  DebugMenu(std::vector<Cheat> cheats, std::vector<Room> rooms, int lastZone,
            std::vector<ActionItem> actions = {});

  void handle(Action a);
  bool finished() const { return finished_; }

  /// A cheat switched since the last call: its name and new state.
  std::optional<std::pair<std::string, bool>> takeCheatToggle();
  /// The warp confirmed (the menu has closed with it).
  std::optional<Warp> takeWarp();
  /// The action confirmed (the menu has closed with it): its id.
  std::optional<std::string> takeAction();
  /// The zone the warp page is on (or was last on): the host remembers it.
  int currentZone() const;
  /// The warp page was shown (so currentZone() is the player's choice).
  bool visitedWarp() const { return visitedWarp_; }

  /// The Info page's lines ("Zone: 40 room 0 ..."), set by the host.
  void setInfo(std::vector<std::string> lines) { info_ = std::move(lines); }

  Page page() const { return page_; }
  bool inRooms() const { return inRooms_; }
  int cursor() const;
  const std::vector<Cheat> &cheats() const { return cheats_; }
  /// The zones the warp page lists, in order.
  const std::vector<int> &zones() const { return zones_; }

  View view(const FirstBootIcons &icons) const;

private:
  std::vector<int> roomsOf(int zone) const; // indices into rooms_
  int count() const;                        // rows of the list on show
  void openPage(Page p);

  std::vector<Cheat> cheats_;
  std::vector<Room> rooms_;
  std::vector<ActionItem> actions_;
  std::vector<int> zones_;
  std::vector<std::string> info_;
  Page page_ = Page::Cheats;
  int cheatCursor_ = 0, zoneCursor_ = 0, roomCursor_ = 0, actionCursor_ = 0;
  bool inRooms_ = false;
  bool visitedWarp_ = false;
  bool finished_ = false;
  std::optional<std::pair<std::string, bool>> toggle_;
  std::optional<Warp> warp_;
  std::optional<std::string> action_;
};

} // namespace ps1::ui
