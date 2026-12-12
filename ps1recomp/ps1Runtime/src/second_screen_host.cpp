// The host side of the second screen: see second_screen_host.h.

#include "second_screen_host.h"

#include "bestiary_host.h"

#include "runtime/cdrom/virtual_fs.h"
#include "runtime/debug/bug_report.h"
#include "runtime/debug/vs_rooms.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#if defined(__ANDROID__)
#include "runtime/platform/android.h"
#endif

#include <fmt/format.h>

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <fstream>
#include <tuple>
#include <vector>

namespace ps1::host {

namespace {

// --- Game addresses (USA; rood-reverse names) ---------------------------------
constexpr uint32_t kZone = 0x800F1880;      // zoneContext.zndId
constexpr uint32_t kMap = 0x800F18B4;       // zoneContext.mapId
constexpr uint32_t kAshley = 0x800F1928;    // vs_battle_actors[0]
constexpr uint32_t kRoomFlags = 0x8005FFD8; // vs_main_mapStatus.roomFlags[16]
// vs_main_locationZoneMapIds: 512 {zone u8, map u8} pairs; a room's index is
// its location id, its bit in roomFlags (BATTLE getLocationId, 0x8007C81C,
// loads it as lui 0x8005 / addiu -0xF34).
constexpr uint32_t kLocationIds = 0x8004F0CC;
// vs_ActorStats: HP +0x18, max +0x1A, MP +0x1C, max +0x1E, RISK +0x20; the
// equipped weapon (vs_UiWeapon) at +0x3C.
constexpr uint32_t kStatsWeapon = 0x3C;
// The field camera's yaw: scratchpad vs_Scratch.camera.angles.vy (0x34 +
// 0x20 + 4); the map screen opens turned to 2048 minus it.
constexpr uint32_t kCameraYaw = 0x1F800058;
constexpr uint32_t kProjection = 0x8005E248; // vs_main_projectionDistance

// Where a cw x ch picture goes in a w x h window: a whole multiple when one
// fits (sharp pixels), else the largest fit; centred.
SDL_Rect fitRect(int w, int h, int cw, int ch) {
  SDL_Rect r{0, 0, 0, 0};
  if (cw <= 0 || ch <= 0)
    return r;
  const int k = std::min(w / cw, h / ch);
  if (k >= 1) {
    r.w = cw * k, r.h = ch * k;
  } else {
    const double f = std::min(w / double(cw), h / double(ch));
    r.w = static_cast<int>(cw * f), r.h = static_cast<int>(ch * f);
  }
  r.x = (w - r.w) / 2, r.y = (h - r.h) / 2;
  return r;
}

bool isRam(uint32_t a) { return (a & 0x1FFFFFFFu) < 0x200000u; }

int s16(const Memory &m, uint32_t a) { return static_cast<int16_t>(m.read16(a)); }

ui::WeaponInfo readWeapon(const Memory &mem, uint32_t w) {
  ui::WeaponInfo out;
  if (!isRam(w) || !isRam(w + 0x198))
    return out;
  // vs_UiWeapon: name[24]; blade (vs_UiEquipment) at +0x18: id u16,
  // category +4; damageType +0x10E, risk +0x10A; PP +0x110/+0x112, DP
  // +0x114/+0x116; STR/INT/AGL (current) +0x118/+0x11C/+0x120;
  // classAffinityCurrent +0x128: class[2][8] then affinity[2][8], s16.
  if (mem.read16(w + 0x18) == 0)
    return out; // no blade: nothing equipped
  uint8_t name[24];
  for (int i = 0; i < 24; ++i)
    name[i] = mem.read8(w + i);
  out.name = debug::vs::decodeText(name, sizeof name);
  out.category = mem.read8(w + 0x18 + 4);
  out.damageType = mem.read8(w + 0x10E);
  out.risk = mem.read8(w + 0x10A);
  out.pp = mem.read16(w + 0x110), out.ppMax = mem.read16(w + 0x112);
  // DP is kept in hundredths and shown rounded up, as the game's own menus
  // do (MAINMENU vs_mainMenu_setDpPp); PP is shown as kept.
  out.dp = (mem.read16(w + 0x114) + 99) / 100, out.dpMax = (mem.read16(w + 0x116) + 99) / 100;
  out.str = s16(mem, w + 0x118), out.intel = s16(mem, w + 0x11C), out.agl = s16(mem, w + 0x120);
  for (int i = 0; i < 6; ++i)
    out.classes[i] = s16(mem, w + 0x128 + 2 * i);
  for (int i = 0; i < 7; ++i)
    out.affinities[i] = s16(mem, w + 0x148 + 2 * i);
  out.valid = !out.name.empty() || out.dpMax > 0;
  return out;
}

} // namespace

ui::SecondScreenState readSecondScreenState(const Memory &mem, const ui::AreaMap *map) {
  ui::SecondScreenState s;
  const uint32_t actor = mem.read32(kAshley);
  const uint32_t stats = isRam(actor) ? mem.read32(actor + 0x3C) : 0;
  if (!isRam(stats) || !isRam(stats + 0x200))
    return s;
  s.hp = s16(mem, stats + 0x18), s.hpMax = s16(mem, stats + 0x1A);
  s.mp = s16(mem, stats + 0x1C), s.mpMax = s16(mem, stats + 0x1E);
  s.risk = mem.read16(stats + 0x20);
  // Stale or not yet filled: the title screen and the first load.
  if (s.hpMax <= 0 || s.hpMax > 999 || s.mpMax < 0 || s.mpMax > 999 || s.risk > 100)
    return {};
  s.inGame = true;
  s.cameraYaw = static_cast<int>(mem.read32(kCameraYaw) & 0xFFF);
  if (const int h = static_cast<int>(mem.read32(kProjection)); h >= 128 && h <= 2048)
    s.projection = h;
  s.weapon = readWeapon(mem, stats + kStatsWeapon);
  if (const uint32_t ent = mem.read32(actor + 0x44); isRam(ent) && isRam(ent + 0x28)) {
    s.hasPos = true;
    s.posX = s16(mem, ent + 0x1C), s.posY = s16(mem, ent + 0x1E), s.posZ = s16(mem, ent + 0x20);
    s.facing = s16(mem, ent + 0x26) & 0xFFF;
  }
  s.zone = static_cast<int>(mem.read32(kZone) & 0xFFFF);
  s.map = static_cast<int>(mem.read32(kMap) & 0xFF) + 1; // the ARM's numbering
  if (map) {
    s.visited.assign(map->rooms.size(), false);
    for (size_t i = 0; i < map->rooms.size(); ++i) {
      const auto &r = map->rooms[i];
      for (uint32_t id = 1; id < 512; ++id) // id 0 is "none" (getLocationId)
        if (mem.read8(kLocationIds + 2 * id) == r.zone &&
            mem.read8(kLocationIds + 2 * id + 1) == r.map - 1) {
          s.visited[i] = (mem.read32(kRoomFlags + 4 * (id >> 5)) >> (id & 31)) & 1;
          break;
        }
    }
  }
  return s;
}

// --- Where it shows -------------------------------------------------------------

void SecondScreen::setMode(ui::DualScreenMode mode, SDL_Window *mainWindow) {
  main_ = mainWindow;
  if (mode == mode_ && (mode == ui::DualScreenMode::Off || window_ || androidShown_ ||
                        userClosed_))
    return;
  mode_ = mode;
  userClosed_ = false;
  wanted_.store(mode != ui::DualScreenMode::Off, std::memory_order_release);
#if defined(__ANDROID__)
  if (mode == ui::DualScreenMode::Off && androidShown_) {
    platform::secondScreenHide();
    androidShown_ = false;
  }
#else
  closeWindow();
  if (mode != ui::DualScreenMode::Off)
    openWindow();
#endif
  // PS1_SECOND_SCREEN_PAGE=weapon|bestiary: start on that page (smoke runs).
  if (const char *p = std::getenv("PS1_SECOND_SCREEN_PAGE"); p && std::string(p) == "weapon")
    page_ = ui::SecondScreenPage::Weapon;
  else if (p && std::string(p) == "bestiary")
    page_ = ui::SecondScreenPage::Bestiary;
  fmt::print("[second-screen] mode {}\n", ui::dualScreenModeName(mode));
}

void SecondScreen::openWindow() {
#if !defined(__ANDROID__)
  const int displays = SDL_GetNumVideoDisplays();
  const int mainDisplay = main_ ? std::max(0, SDL_GetWindowDisplayIndex(main_)) : 0;
  int other = -1;
  for (int i = 0; i < displays; ++i)
    if (i != mainDisplay) {
      other = i;
      break;
    }
  if (mode_ == ui::DualScreenMode::Auto && other < 0)
    return; // one display: nowhere to put it
  // The window surface is a plain framebuffer, never a GPU renderer: the
  // game's own window keeps the only Vulkan / GL context.
  SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
  Uint32 flags = SDL_WINDOW_RESIZABLE;
  int x, y, w, h;
  if (mode_ == ui::DualScreenMode::Auto) {
    SDL_Rect b{};
    SDL_GetDisplayBounds(other, &b);
    x = b.x, y = b.y, w = b.w, h = b.h;
    flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
  } else {
    // A handheld bottom screen's shape (1240x1080 on the AYN Thor) at 2x the
    // 320-wide picture: 640 x 558, beside the game's window when it fits.
    w = 640, h = 558;
    const int d = other >= 0 ? other : mainDisplay;
    SDL_Rect usable{};
    SDL_GetDisplayUsableBounds(d, &usable);
    x = SDL_WINDOWPOS_CENTERED_DISPLAY(d), y = SDL_WINDOWPOS_CENTERED_DISPLAY(d);
    if (other < 0 && main_) {
      int mx, my, mw, mh;
      SDL_GetWindowPosition(main_, &mx, &my);
      SDL_GetWindowSize(main_, &mw, &mh);
      if (mx + mw + 8 + w <= usable.x + usable.w)
        x = mx + mw + 8, y = std::max(usable.y, my);
    }
  }
  window_ = SDL_CreateWindow("Itinerant Tale - second screen", x, y, w, h, flags);
  if (!window_) {
    fmt::print(stderr, "[second-screen] can't open its window: {}\n", SDL_GetError());
    return;
  }
  fmt::print("[second-screen] window {}x{} on display {}\n", w, h,
             mode_ == ui::DualScreenMode::Auto ? other : (other >= 0 ? other : mainDisplay));
  // Keep the game's window the one with focus (its keys and pads).
  if (main_)
    SDL_RaiseWindow(main_);
#endif
}

void SecondScreen::closeWindow() {
  if (window_) {
    SDL_DestroyWindow(window_);
    window_ = nullptr;
  }
}

bool SecondScreen::handleEvent(const SDL_Event &e) {
  if (e.type == SDL_DISPLAYEVENT) {
    // A monitor came or went: Auto re-checks where it goes.
    if (mode_ == ui::DualScreenMode::Auto && !userClosed_) {
      closeWindow();
      openWindow();
    }
    return false;
  }
  if (!window_)
    return false;
  const Uint32 id = SDL_GetWindowID(window_);
  if (e.type == SDL_WINDOWEVENT && e.window.windowID == id) {
    if (e.window.event == SDL_WINDOWEVENT_CLOSE) {
      closeWindow();
      userClosed_ = true;
      fmt::print("[second-screen] window closed\n");
    }
    lastDrawMs_ = 0; // redraw at the new size
    return true;
  }
  if (e.type == SDL_MOUSEBUTTONDOWN && e.button.windowID == id) {
    int ww, wh;
    SDL_GetWindowSize(window_, &ww, &wh);
    const SDL_Rect r = fitRect(ww, wh, canvas_.w, canvas_.h); // as drawn
    if (r.w <= 0 || r.h <= 0)
      return true;
    tap((e.button.x - r.x) * canvas_.w / r.w, (e.button.y - r.y) * canvas_.h / r.h);
    return true;
  }
  if ((e.type == SDL_MOUSEBUTTONUP && e.button.windowID == id) ||
      (e.type == SDL_MOUSEMOTION && e.motion.windowID == id) ||
      (e.type == SDL_MOUSEWHEEL && e.wheel.windowID == id))
    return true;
  return false;
}

void SecondScreen::tap(int cx, int cy) {
  const auto p = ui::secondScreenTabAt(canvas_.w, canvas_.h, cx, cy);
  if (p != ui::SecondScreenPage::Count) {
    if (p != page_) {
      page_ = p;
      lastDrawMs_ = 0;
    }
    return;
  }
  if (page_ != ui::SecondScreenPage::Bestiary || enemyCount_ < 2)
    return;
  if (const int d = ui::secondScreenArrowAt(canvas_.w, canvas_.h, cx, cy)) {
    enemy_ = ui::stepRoomEnemy(enemy_, d, enemyCount_);
    lastDrawMs_ = 0;
  }
}

// --- The map scenes (game thread) ------------------------------------------------

// The game's fonts (runtime/ui/game_font.h): the art from the font page in
// VRAM, the widths from BATTLE.PRG's tables (USA addresses; another
// release's tables fail the check and the host's font stays).
void SecondScreen::buildFonts(const Memory &mem, const uint16_t *vram) {
  constexpr uint32_t kCapsKern = 0x800EB708;   // D_800EB708
  constexpr uint32_t kCapsWidths = 0x800EB7B4; // D_800EB7B4
  constexpr uint32_t kCapsIndex = 0x800EB7D4;  // D_800EB7D4
  constexpr uint32_t kTextWidths = 0x800EB810; // vs_battle_characterWidths
  ui::GameFontTables t;
  const auto copy = [&](auto &dst, uint32_t at) {
    for (size_t i = 0; i < dst.size(); ++i)
      dst[i] = mem.read8(at + static_cast<uint32_t>(i));
  };
  copy(t.capsKern, kCapsKern);
  copy(t.capsWidths, kCapsWidths);
  copy(t.capsIndex, kCapsIndex);
  copy(t.textWidths, kTextWidths);
  if (auto f = ui::buildGameFonts(vram, t)) {
    std::lock_guard<std::mutex> lock(fontsMutex_);
    fonts_ = std::move(f);
    fmt::print("[second-screen] the game's fonts built from VRAM\n");
  }
}

// The room's tile grid size: the head of its MPD (up to the collision map's
// header) from the disc, once per room.
void SecondScreen::readTiles(cdrom::VirtualFs *fs, int zone, int armMap) {
  std::pair<int, int> wh{0, 0};
  if (const auto znd = fs->readFile(fmt::format("MAP/ZONE{:03}.ZND", zone))) {
    const auto files = debug::vs::zndMpdFiles(*znd);
    if (armMap >= 1 && armMap <= static_cast<int>(files.size())) {
      const auto [lba, size] = files[armMap - 1];
      std::vector<uint8_t> mpd;
      size_t want = 2048;
      for (uint32_t s = 0; mpd.size() < want && mpd.size() < size && s < 2048; ++s) {
        const auto sec = fs->readSector(lba + s);
        if (!sec)
          break;
        const auto d = sec->getDataMode2Form1();
        mpd.insert(mpd.end(), d.begin(), d.end());
        if (mpd.size() >= 0x68 && want == 2048) { // the room section, its geometry length
          const uint32_t room = mpd[0] | mpd[1] << 8 | mpd[2] << 16 | uint32_t(mpd[3]) << 24;
          if (room + 0x68 <= mpd.size()) {
            const uint32_t geom = mpd[room] | mpd[room + 1] << 8 | mpd[room + 2] << 16 |
                                  uint32_t(mpd[room + 3]) << 24;
            want = std::min<size_t>(size, size_t(room) + 0x60 + geom + 8);
          }
        }
      }
      wh = debug::vs::mpdTileSize(mpd);
    }
  }
  std::lock_guard<std::mutex> lock(tilesMutex_);
  tiles_[{zone, armMap}] = wh;
}

void SecondScreen::gameTick(cdrom::VirtualFs *fs, const Memory &mem, const uint16_t *vram) {
  if (!wanted_.load(std::memory_order_acquire))
    return;
  if (fs) { // a new room: its tile grid (for Ashley's marker)
    const std::pair<int, int> room{static_cast<int>(mem.read32(kZone) & 0xFFFF),
                                   static_cast<int>(mem.read32(kMap) & 0xFF) + 1};
    if (room != lastRoom_ && room.first > 0 && room.first < 512) {
      lastRoom_ = room;
      bool known;
      {
        std::lock_guard<std::mutex> lock(tilesMutex_);
        known = tiles_.count(room) != 0;
      }
      if (!known)
        readTiles(fs, room.first, room.second);
    }
  }
  // In the field (BATTLE.PRG loaded), every 2 s until it works.
  if (vram && !fontsTried_ && ++fontTicks_ % 120 == 0) {
    buildFonts(mem, vram);
    std::lock_guard<std::mutex> lock(fontsMutex_);
    fontsTried_ = fonts_ != nullptr;
  }
  if (!fs || ready_.load(std::memory_order_acquire))
    return;
  int scenes = 0;
  for (int n = 1; n < 100; ++n) {
    auto arm = fs->readFile(fmt::format("SMALL/SCEN{:03}.ARM", n));
    if (!arm)
      continue;
    auto m = std::make_shared<ui::AreaMap>();
    if (!ui::parseArmScene(*arm, n, *m))
      continue;
    for (const auto &r : m->rooms)
      sceneOf_.emplace(std::make_pair(r.zone, r.map), n);
    scenes_[n] = std::move(m);
    ++scenes;
  }
  for (const auto &r : vs_warp_rooms(fs))
    names_[{r.zone, r.map + 1}] = {r.name ? r.name : "", r.area ? r.area : ""};
  fmt::print("[second-screen] {} map scenes, {} rooms\n", scenes, sceneOf_.size());
  ready_.store(true, std::memory_order_release);
}

std::shared_ptr<const ui::AreaMap> SecondScreen::mapFor(int zone, int armMap) {
  if (!ready_.load(std::memory_order_acquire))
    return nullptr;
  const auto it = sceneOf_.find({zone, armMap});
  if (it == sceneOf_.end())
    return nullptr;
  return scenes_[it->second];
}

// --- Drawing ---------------------------------------------------------------------

void SecondScreen::update(const Memory &mem, uint64_t nowMs) {
  // showing(): what the player can see after this call.
  struct Showing {
    SecondScreen &self;
    ~Showing() {
      const bool on = self.mode_ != ui::DualScreenMode::Off && !self.userClosed_ &&
                      (self.window_ != nullptr || self.androidShown_);
      self.showing_.store(on, std::memory_order_relaxed);
    }
  } showing{*this};
  if (mode_ == ui::DualScreenMode::Off || userClosed_)
    return;
  if (lastDrawMs_ && nowMs - lastDrawMs_ < 33)
    return;
  lastDrawMs_ = nowMs ? nowMs : 1;
  int dw = 0, dh = 0;
#if defined(__ANDROID__)
  float tx, ty;
  while (platform::secondScreenTakeTap(tx, ty))
    tap(static_cast<int>(tx * canvas_.w), static_cast<int>(ty * canvas_.h));
  if (!platform::secondScreenDisplay(dw, dh)) {
    androidShown_ = false; // gone (hot-plug): reopened when it comes back
    return;
  }
#else
  if (!window_)
    return;
  SDL_GetWindowSize(window_, &dw, &dh);
#endif
  const auto size = ui::secondScreenCanvasSize(dw, dh);
  if (canvas_.w != size[0] || canvas_.h != size[1]) {
    canvas_.w = size[0], canvas_.h = size[1];
    canvas_.rgb.assign(static_cast<size_t>(canvas_.w) * canvas_.h * 3, 0);
  }
  // The current room's scene, then the state against it.
  auto probe = readSecondScreenState(mem, nullptr);
  const auto map = probe.inGame ? mapFor(probe.zone, probe.map) : nullptr;
  auto s = map ? readSecondScreenState(mem, map.get()) : std::move(probe);
  {
    std::lock_guard<std::mutex> lock(tilesMutex_);
    if (const auto t = tiles_.find({s.zone, s.map}); t != tiles_.end())
      std::tie(s.tilesW, s.tilesH) = t->second;
  }
  if (s.inGame && ready_.load(std::memory_order_acquire)) {
    const auto n = names_.find({s.zone, s.map});
    if (n != names_.end())
      s.roomName = n->second.first, s.areaName = n->second.second;
  }
  if (bestiary_ && s.inGame)
    s.enemies = bestiary_->roomEnemies(mem);
  if (std::make_pair(s.zone, s.map) != enemyRoom_) {
    enemyRoom_ = {s.zone, s.map}; // a new room: start from its first enemy
    enemy_ = 0;
  }
  enemyCount_ = static_cast<int>(s.enemies.size());
  enemy_ = ui::stepRoomEnemy(enemy_, 0, enemyCount_);
  std::shared_ptr<const ui::GameFonts> fonts;
  {
    std::lock_guard<std::mutex> lock(fontsMutex_);
    fonts = fonts_;
  }
  ui::drawSecondScreen(canvas_, s, map.get(), page_, fonts.get(), enemy_);
  // PS1_SECOND_SCREEN_DUMP=<file.png>: the picture written every 5 s
  // (PS1_SECOND_SCREEN_DUMP_MS), for smoke runs and bug reports (what the
  // second screen showed).
  static const char *dump = std::getenv("PS1_SECOND_SCREEN_DUMP");
  static const uint64_t dumpEvery = [] {
    const char *e = std::getenv("PS1_SECOND_SCREEN_DUMP_MS");
    const long v = e ? std::strtol(e, nullptr, 10) : 0;
    return static_cast<uint64_t>(v >= 100 ? v : 5000);
  }();
  static uint64_t nextDumpMs = 0;
  if (dump && *dump && nowMs >= nextDumpMs) {
    nextDumpMs = nowMs + dumpEvery;
    const auto png = debug::encodePng(canvas_.rgb.data(), canvas_.w, canvas_.h);
    std::ofstream(dump, std::ios::binary)
        .write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
    std::string enemies;
    for (const auto &e : s.enemies)
      enemies += fmt::format("{}'{}'{}", enemies.empty() ? "" : ",", e.name,
                             e.revealed ? "+" : "?");
    fmt::print("[second-screen] t={} ms page {} in_game {} zone {} map {} scene {} hp {}/{} "
               "weapon '{}' category {} damage {} enemies [{}] showing {}\n",
               nowMs,
               page_ == ui::SecondScreenPage::Map      ? "map"
               : page_ == ui::SecondScreenPage::Weapon ? "weapon"
                                                       : "bestiary",
               s.inGame, s.zone, s.map, map ? map->scene : -1, s.hp, s.hpMax, s.weapon.name,
               s.weapon.category, s.weapon.damageType, enemies, enemy_);
    // Ashley against the current room's ARM box (lining her marker up).
    if (map && s.hasPos)
      for (const auto &r : map->rooms)
        if (r.zone == s.zone && r.map == s.map && !r.verts.empty()) {
          int x0 = INT_MAX, x1 = INT_MIN, y0 = INT_MAX, y1 = INT_MIN, z0 = INT_MAX, z1 = INT_MIN;
          for (const auto &v : r.verts) {
            x0 = std::min(x0, int(v[0])), x1 = std::max(x1, int(v[0]));
            y0 = std::min(y0, int(v[1])), y1 = std::max(y1, int(v[1]));
            z0 = std::min(z0, int(v[2])), z1 = std::max(z1, int(v[2]));
          }
          fmt::print("[second-screen] ashley x {} y {} z {} facing {} yaw {}; room box x {}..{} "
                     "y {}..{} z {}..{}, tiles {}x{}\n",
                     s.posX, s.posY, s.posZ, s.facing, s.cameraYaw, x0, x1, y0, y1, z0, z1,
                     s.tilesW, s.tilesH);
        }
  }
#if defined(__ANDROID__)
  platform::secondScreenShow(canvas_.rgb.data(), canvas_.w, canvas_.h);
  androidShown_ = true;
#else
  SDL_Surface *dst = SDL_GetWindowSurface(window_);
  if (!dst)
    return;
  SDL_Surface *src = SDL_CreateRGBSurfaceWithFormatFrom(canvas_.rgb.data(), canvas_.w, canvas_.h,
                                                        24, canvas_.w * 3, SDL_PIXELFORMAT_RGB24);
  if (!src)
    return;
  SDL_FillRect(dst, nullptr, SDL_MapRGB(dst->format, 0, 0, 0));
  SDL_Rect r = fitRect(dst->w, dst->h, canvas_.w, canvas_.h);
  SDL_BlitScaled(src, nullptr, dst, &r);
  SDL_FreeSurface(src);
  SDL_UpdateWindowSurface(window_);
#endif
}

void SecondScreen::shutdown() {
  showing_.store(false, std::memory_order_relaxed);
  closeWindow();
#if defined(__ANDROID__)
  if (androidShown_)
    platform::secondScreenHide();
  androidShown_ = false;
#endif
  mode_ = ui::DualScreenMode::Off;
  wanted_.store(false, std::memory_order_release);
}

} // namespace ps1::host
