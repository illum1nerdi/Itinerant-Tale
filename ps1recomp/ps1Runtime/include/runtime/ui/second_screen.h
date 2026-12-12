#pragma once
// The second screen (ROADMAP "Dual-screen support"): on a dual-screen
// handheld (AYN Thor and the like) the bottom screen shows the port's own UI
// drawn from game state, so the top screen can hold only the game. On PC it
// shows as a second window (PS1_DUAL_SCREEN=window, or a second monitor), so
// the layout can be looked at without the device.
//
// What it shows (user decisions 2026-12-11/12): one page at a time, picked
// with square icon tabs along the top (finger-sized; a tap on Android, a
// click on PC). HP, MP and RISK are not repeated here: the top screen's HUD
// has them.
//       Map     the game's map screen, redrawn: the current area's visited
//               rooms (SMALL/SCENnnn.ARM) as MENU5 shows them, turning with
//               the field camera like the minimap;
//       Weapon  the equipped weapon's status: name, blade category, damage
//               type, DP/PP, STR/INT/AGL, class and affinity values;
//       Bestiary the enemies in the current room (user request 2026-12-12),
//               one at a time, < and > to step through them when there are
//               two kinds or more: name, Bestiary number and class, and the
//               enemy's HP, MP, STR, INT and AGL as they are now -- all
//               "???" until that kind has been Analyzed (runtime/ui/bestiary.h).
//
// Look (user request 2026-12-12: belong with the game's UI): the game's menu
// style redrawn by the host: a blue glow backdrop like the map screen, the
// menus' row plates (blue, teal for headings; vs_battle_uiGradientStop's
// colours and brightness ramp), the map screen's compass, and the game's own
// fonts (runtime/ui/game_font.h), which the host builds from the player's
// disc at run time; without them the host's menu font is used.
//
// Everything here is drawn by the host into a Canvas (runtime/ui/menu.h),
// never by the game's code; no game art is shipped. The game
// state comes in as plain values (SecondScreenState); reading them out of
// guest RAM is the host's job (main_host.cpp). Pure drawing and parsing, no
// SDL: unit-tested in test_second_screen.cpp.

#include "runtime/ui/game_font.h"
#include "runtime/ui/menu.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ps1::ui {

/// Where the second screen goes (settings.toml [display] dual_screen,
/// PS1_DUAL_SCREEN).
enum class DualScreenMode : int {
  Off = 0, // single screen, as the original
  Auto,    // on a second display when there is one (Android: the bottom
           // screen; PC: a second monitor, full screen); none otherwise
  Window,  // PC: always a window of its own, beside the game (Android: as Auto)
  Count
};
/// "off", "auto", "window".
const char *dualScreenModeName(DualScreenMode m);
/// Case-insensitive; "on" and "1" also mean auto, "0" off.
bool parseDualScreenMode(std::string_view name, DualScreenMode &out);

// --- The area map ------------------------------------------------------------

/// One room of a map-screen scene: its outline as the game's map screen
/// draws it (MENU5 renderRoom): vertices, filled triangles and quads (the
/// floor), and lines (the walls' edges). Coordinates are scene units; y
/// points down.
struct MapRoom {
  int zone = 0, map = 0; // map ids here are the ARM's: zoneContext.mapId + 1
  std::string name;
  std::vector<std::array<int16_t, 3>> verts;
  std::vector<std::array<uint8_t, 3>> tris;
  std::vector<std::array<uint8_t, 4>> quads; // corners in order round the edge
  std::vector<std::array<uint8_t, 2>> lines;  // the floor's outline (glowing)
  std::vector<std::array<uint8_t, 2>> edges;  // the other edges (walls, steps)
  /// Points of interest: {vertex, flags}; flags & 4 is a doorway.
  std::vector<std::array<uint8_t, 2>> marks;
};

/// One SMALL/SCENnnn.ARM file: roomCount, roomCount x {visited u32, size
/// u32, zone u16, map u16}, then each room's data (`size` bytes: u32 vertex
/// count + {x, y, z, pad} s16s, u32 triangle count + {v0, v1, v2, pad},
/// u32 quad count + {v0, v1, v2, v3}, u32 outline count + {v0, v1, ..},
/// u32 edge count + {v0, v1, ..}, u32 mark count + {vertex, id, flags, ..},
/// 4 bytes each), then the names. (MENU5 renderRoom.)
struct AreaMap {
  int scene = 0;
  std::vector<MapRoom> rooms;
};
/// Parses an ARM file; false (and `out` empty) when it doesn't look like one.
/// Bad indices are dropped, never read out of bounds.
bool parseArmScene(const std::vector<uint8_t> &arm, int scene, AreaMap &out);

// --- Game state ----------------------------------------------------------------

/// The equipped weapon (vs_UiWeapon in Ashley's vs_ActorStats).
struct WeaponInfo {
  bool valid = false;
  std::string name;     // decoded game text
  int category = 0;     // blade category: 1 dagger .. 9 crossbow
  int damageType = 0;   // 1 blunt, 2 edged, 3 piercing
  int risk = 0;         // RISK per attack
  int dp = 0, dpMax = 0, pp = 0, ppMax = 0; // DP as shown (the RAM value / 100)
  int str = 0, intel = 0, agl = 0;
  std::array<int, 6> classes{};    // human, beast, undead, phantom, dragon, evil
  std::array<int, 7> affinities{}; // physical, air, fire, earth, water, light, dark
};

/// One kind of enemy in the current room (the first of that kind found).
struct RoomEnemy {
  std::string name;   // decoded game text
  int entry = -1;     // Bestiary entry (0-based), -1 when it has none
  bool revealed = false; // that kind was Analyzed
  int enemyClass = -1;
  int hp = 0, hpMax = 0, mp = 0, mpMax = 0, str = 0, intel = 0, agl = 0;
  std::string description; // the Bestiary's text (decoded game text)
};

struct SecondScreenState {
  /// Ashley's stats were readable (in the field or in battle).
  bool inGame = false;
  int hp = 0, hpMax = 0, mp = 0, mpMax = 0, risk = 0;
  /// The current room (ARM map ids: zoneContext.mapId + 1) and its names.
  int zone = -1, map = -1;
  std::string roomName, areaName;
  /// Per room of the map's scene (same order): the player has been there
  /// (vs_main_mapStatus.roomFlags). Rooms not visited aren't drawn.
  std::vector<bool> visited;
  WeaponInfo weapon;
  /// The enemies in the room, one per kind, in actor order.
  std::vector<RoomEnemy> enemies;
  /// The field camera's yaw (0..4095 = a full turn; scratchpad
  /// camera.angles.vy): the map turns with it, as the game's map screen
  /// opens turned to it and the minimap follows it.
  int cameraYaw = 0;
  /// The GTE projection distance the game uses (vs_main_projectionDistance).
  int projection = 512;
  /// Ashley's field position and facing (her actor's entity +0x1C/+0x20,
  /// +0x26; 4096 a turn), when known.
  bool hasPos = false;
  int posX = 0, posY = 0, posZ = 0, facing = 0;
  /// The current room's tile grid (its MPD collision map, 128 units a tile):
  /// Ashley's marker is placed by it on the room's map outline (tile x runs
  /// opposite to the map's x, tile z along the map's z). 0: unknown.
  int tilesW = 0, tilesH = 0;
};

enum class SecondScreenPage : int { Map = 0, Weapon, Bestiary, Count };
/// The next page (Map, Weapon, Bestiary, Map, ...).
SecondScreenPage nextSecondScreenPage(SecondScreenPage p);

/// The canvas size the second screen is drawn at: 320 wide (the PS1 UI's
/// own scale), its height from the display's shape (`dispW` x `dispH`), at
/// least 200 and at most 320 lines, so a nearly square bottom screen (the
/// Thor's 1240x1080) gets more map instead of black bars.
std::array<int, 2> secondScreenCanvasSize(int dispW, int dispH);

/// Draws the whole second screen into `c` (any size from 320x200 up).
/// `map` may be null (no scene known yet); `fonts` too (the host's menu
/// font is used then). `enemy`: the room enemy the Bestiary page shows
/// (wrapped into range).
void drawSecondScreen(Canvas &c, const SecondScreenState &s, const AreaMap *map,
                      SecondScreenPage page, const GameFonts *fonts = nullptr,
                      int enemy = 0);

// The second screen's look, for its pages (the Bestiary page uses them too).
/// The game's menu row plate (vs_mainMenu renderScrollableRow): 12 lines,
/// each a horizontal gradient dark -> light added over what is there, its
/// brightness ramping up line by line, and a 2-line black shadow under it.
/// `tint` 0 is the menus' blue, 8 the map screen's teal (colorIndex).
void drawRowPlate(Canvas &c, int x, int y, int w, int tint = 0);
constexpr int kRowPlateH = 12, kRowPitch = 15;
enum class SsFont { Caps, Text };
/// Text in the game's font when it has every character (Caps: the small
/// capitals; Text: the menu / dialogue font), else the host's menu font.
/// `y` is the top of a 12-line row; the text is centred in it.
int ssTextWidth(const GameFonts *f, SsFont kind, std::string_view s);
int ssDrawText(Canvas &c, const GameFonts *f, SsFont kind, int x, int y, std::string_view s,
               Rgb color);

/// The page whose tab is at canvas point (x, y) in a `w` x `h` canvas, or
/// Count when the point is not on a tab.
SecondScreenPage secondScreenTabAt(int w, int h, int x, int y);
/// On the Bestiary page: -1 when (x, y) is on the < arrow, +1 on the >
/// arrow, 0 elsewhere. The arrows are generous touch targets at the page's
/// left and right edges, level with the enemy's name.
int secondScreenArrowAt(int w, int h, int x, int y);
/// `index` stepped by `delta` through `count` enemies, wrapping round.
int stepRoomEnemy(int index, int delta, int count);

} // namespace ps1::ui
