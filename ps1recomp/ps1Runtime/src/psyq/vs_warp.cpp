// Vagrant Story debug warp (ROADMAP "Debug tools"): jump to any zone/room.
//
// PS1_WARP=<zone>:<map>[:<x>:<z>][,...] (debug mode only: --debug /
// PS1_DEBUG=1). Once the field is up and idle (control mode 0x800F196C = 1,
// no menu, no screen transition, no zone/room file loading), the game's own
// door code path runs: BATTLE warpToZone (another zone) or warpToMap (same
// zone) with a vs_Warp record, then func_800A0ABC(0) (stop Ashley's walk) and
// func_8008B8F8(record) (the door entered),
// exactly what stepping on a door tile does (rood-reverse names, CC0).
//
// The vs_Warp comes from the disc, read at runtime and never stored: the
// first door in the zone's rooms (then in every other zone) that leads into
// the wanted room, so Ashley arrives on a real door tile. `:<x>:<z>`
// overrides the arrival tile. Each later entry of the list runs once the
// previous one has arrived. PS1_WARP=list prints every room the map screen
// knows (SMALL/SCENnnn.ARM: zone, map, name) and the exits of the rooms
// warped to. Mechanism and ids: docs/notes/warp.md.
//
// For tools/room_sweep.py: PS1_WARP_DWELL=<n> VBlanks at least in each room
// before the next warp (default 0; the 30 idle frames still apply), and
// PS1_WARP_SHOT=<dir>[:<n>] writes the displayed frame to
// <dir>/warp_<zone>_<room>.ppm n VBlanks (default 120) after each arrival.

#include "runtime/cdrom/cdrom_controller.h"
#include "runtime/cdrom/virtual_fs.h"
#include "runtime/debug/vs_rooms.h"
#include "runtime/gpu/vram_dump.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/release.h"
#include "runtime/state_io.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/psyq/vs_guest.h"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ps1::psyq {
namespace {
using namespace guest;
namespace vs = ps1::debug::vs;

// --- Game addresses: USA values, looked up per release (release::at / addr;
// [groups.warp] in configs/release_addresses.toml). A release where any did not
// port keeps the warp off (never a USA address on another disc).
struct Addrs {
  uint32_t zone, zndCdFile, map, mpdCdFile, controlMode, transition, menuState;
  uint32_t fnWarpToMap, fnWarpToZone, fnStopActor, fnSetDoorEntered;
  bool ok = false;
};
const Addrs &addrs() {
  static const Addrs a = [] {
    namespace rel = ps1::release;
    Addrs x{};
    x.zone = rel::at("BATTLE", 0x800F1880);        // zoneContext.zndId
    // zoneContext's fields sit at fixed offsets from zndId (no references of their own).
    x.zndCdFile = x.zone ? x.zone + 0x20 : 0;      // zoneContext.zndCdFile (loading)
    x.map = x.zone ? x.zone + 0x34 : 0;            // zoneContext.mapId
    x.mpdCdFile = x.zone ? x.zone + 0x58 : 0;      // zoneContext.mpdCdFile (loading)
    x.controlMode = rel::addr("vs.control_mode", 0x800F196C); // 1 = Ashley free to move
    x.transition = rel::addr("load_turbo.gate_word", 0x800F1A48); // screenTransitionStep
    x.menuState = rel::addr("vs.menu_state", 0x800F51C0); // vs_battle_menuState.currentMenu
    x.fnWarpToMap = rel::at("BATTLE", 0x8007C4E0);
    x.fnWarpToZone = rel::at("BATTLE", 0x8007C5C0);
    x.fnStopActor = rel::at("BATTLE", 0x800A0ABC); // func_800A0ABC(actor)
    x.fnSetDoorEntered = rel::at("BATTLE", 0x8008B8F8); // func_8008B8F8(vs_Warp*): door used
    x.ok = x.zone && x.zndCdFile && x.map && x.mpdCdFile && x.controlMode && x.transition &&
           x.menuState && x.fnWarpToMap && x.fnWarpToZone && x.fnStopActor && x.fnSetDoorEntered;
    if (!x.ok)
      fmt::print("[warp] some addresses did not port to {}: debug warp is off on this release\n",
                 rel::current().serial);
    return x;
  }();
  return a;
}
constexpr uint32_t kWarpRecord = 0x8000FF40;  // kernel area the HLE BIOS leaves unused
constexpr int kSettleFrames = 30;             // idle field frames before a warp
uint32_t g_dwell = 0;                         // PS1_WARP_DWELL: VBlanks per room
uint32_t g_arrivedAt = 0;
std::string g_shotDir;                        // PS1_WARP_SHOT: arrival shots
uint32_t g_shotAfter = 120;                   // ... this many VBlanks after arrival
uint32_t g_shotAt = 0;                        // when the pending shot is due
bool g_shotPending = false;
int g_shotZone = -1, g_shotMap = -1;

std::vector<vs::WarpSpec> g_queue;
// The debug menu's requests (main thread), moved to g_queue by the game thread.
std::mutex g_requestMu;
std::vector<vs::WarpSpec> g_requests;
std::atomic<bool> g_hasRequest{false};
bool g_list = false;
int g_idle = 0;
bool g_inFlight = false;
uint32_t g_startedAt = 0;

cdrom::VirtualFs *disc(recomp_context *ctx) {
  cdrom::CdromController *cd = ctx->mem->cdrom();
  return cd ? cd->virtualFs() : nullptr;
}

std::vector<uint8_t> readLba(cdrom::VirtualFs *fs, uint32_t lba, uint32_t size) {
  std::vector<uint8_t> out;
  if (size > (4u << 20)) // no MPD is near this; a bad size from the disc
    return out;
  out.reserve(size);
  for (uint32_t off = 0; off < size; off += 2048) {
    const auto s = fs->readSector(lba + off / 2048);
    if (!s)
      return {};
    const auto d = s->getDataMode2Form1();
    out.insert(out.end(), d.begin(), d.end());
  }
  out.resize(size);
  return out;
}

std::optional<std::vector<uint8_t>> readZnd(cdrom::VirtualFs *fs, int zone) {
  return fs->readFile(fmt::format("MAP/ZONE{:03}.ZND", zone));
}

// Every room's door section, per zone, read once.
std::map<int, std::vector<std::vector<vs::Door>>> g_doors;
const std::vector<std::vector<vs::Door>> &zoneDoors(cdrom::VirtualFs *fs, int zone) {
  auto it = g_doors.find(zone);
  if (it != g_doors.end())
    return it->second;
  std::vector<std::vector<vs::Door>> rooms;
  if (auto znd = readZnd(fs, zone))
    for (const auto &[lba, size] : vs::zndMpdFiles(*znd))
      rooms.push_back(size ? vs::mpdDoors(readLba(fs, lba, size)) : std::vector<vs::Door>{});
  return g_doors[zone] = std::move(rooms);
}

// Room names from the map screen's scenes, read once.
std::map<std::pair<int, int>, vs::SceneRoom> g_names;
bool g_namesRead = false;
void readNames(cdrom::VirtualFs *fs) {
  if (g_namesRead)
    return;
  g_namesRead = true;
  for (int n = 1; n < 100; ++n) {
    auto arm = fs->readFile(fmt::format("SMALL/SCEN{:03}.ARM", n));
    if (!arm)
      continue;
    for (const auto &r : vs::sceneRooms(*arm, n))
      g_names.emplace(std::make_pair(r.zone, r.map), r);
  }
}
// The map screen's area titles ("MAP" header), by scene: MENU5.PRG's
// mapNames string table (rood-reverse splat: file offset 0x5BFC, 32 u16
// offsets in u16 units from the table's start, then the strings), read from
// the disc once.
std::map<int, std::string> g_areas;
bool g_areasRead = false;
void readAreas(cdrom::VirtualFs *fs) {
  if (g_areasRead)
    return;
  g_areasRead = true;
  auto prg = fs->readFile("MENU/MENU5.PRG");
  constexpr size_t kTable = 0x5BFC, kScenes = 32;
  if (!prg || prg->size() < kTable + 2 * kScenes)
    return;
  const uint8_t *t = prg->data() + kTable;
  // The strings start right after the 32 offsets, which never go down: else
  // this isn't the table (another build of MENU5.PRG); keep the room names.
  for (size_t s = 0; s < kScenes; ++s) {
    const int o = t[2 * s] | (t[2 * s + 1] << 8);
    const int prev = s ? (t[2 * s - 2] | (t[2 * s - 1] << 8)) : 0;
    if ((s == 0 && o != static_cast<int>(kScenes)) || o < prev)
      return;
  }
  for (size_t s = 0; s < kScenes; ++s) {
    const size_t at = kTable + 2 * static_cast<size_t>(t[2 * s] | (t[2 * s + 1] << 8));
    if (at >= prg->size())
      continue;
    std::string name = vs::decodeText(prg->data() + at, std::min<size_t>(40, prg->size() - at));
    if (!name.empty())
      g_areas[static_cast<int>(s)] = std::move(name);
  }
}

// The scenes number a zone's rooms from 1 (MPD section F's ids); zoneContext,
// the ZND's MPD list and vs_Warp from 0.
std::string nameOf(int zone, int map) {
  auto it = g_names.find({zone, map + 1});
  return it == g_names.end() ? std::string("?") : it->second.name;
}

void printList(cdrom::VirtualFs *fs) {
  readNames(fs);
  fmt::print("[warp] {} named rooms (zone:room scene name; PS1_WARP=<zone>:<room>):\n",
             g_names.size());
  for (const auto &[key, r] : g_names)
    if (r.map > 0)
      fmt::print("[warp]   {}:{} scene {} {}\n", r.zone, r.map - 1, r.scene, r.name);
}

void printExits(cdrom::VirtualFs *fs, int zone, int map) {
  const auto &rooms = zoneDoors(fs, zone);
  if (map < 0 || map >= static_cast<int>(rooms.size()))
    return;
  for (const auto &d : rooms[map])
    fmt::print("[warp]   exit -> {}:{} {} tile {},{} door {} lock {}>={}\n", d.zone, d.map,
               nameOf(d.zone, d.map), d.x, d.z, d.doorId, d.unlockFlag, d.unlockValue);
}

// A door into zone:map: its own zone's rooms first, then every other zone.
std::optional<vs::Door> findEntry(cdrom::VirtualFs *fs, int zone, int map, int *fromZone,
                                  int *fromMap) {
  auto scan = [&](int z) -> std::optional<vs::Door> {
    const auto &rooms = zoneDoors(fs, z);
    for (size_t m = 0; m < rooms.size(); ++m)
      for (const auto &d : rooms[m])
        if (d.zone == zone && d.map == map) {
          *fromZone = z;
          *fromMap = static_cast<int>(m);
          return d;
        }
    return std::nullopt;
  };
  if (auto d = scan(zone))
    return d;
  // Every other zone (once; zoneDoors caches each, a missing ZND as empty).
  for (int z = 0; z < 256; ++z) {
    if (z == zone)
      continue;
    if (auto d = scan(z))
      return d;
  }
  return std::nullopt;
}

bool fieldIdle(recomp_context *ctx) {
  const Addrs &a = addrs();
  return rd32(ctx, a.controlMode) == 1 && rd8(ctx, a.menuState) == 0x3F &&
         rd8(ctx, a.transition) == 0 && rd32(ctx, a.zndCdFile) == 0 &&
         rd32(ctx, a.mpdCdFile) == 0;
}

void startWarp(recomp_context *ctx, cdrom::VirtualFs *fs, const vs::WarpSpec &w, uint32_t now) {
  readNames(fs);
  const auto &rooms = zoneDoors(fs, w.zone);
  if (w.map >= static_cast<int>(rooms.size())) {
    fmt::print("[warp] zone {} has {} rooms; no room {}: skipped\n", w.zone, rooms.size(), w.map);
    return;
  }
  int fromZone = -1, fromMap = -1;
  std::optional<vs::Door> door = findEntry(fs, w.zone, w.map, &fromZone, &fromMap);
  vs::Door d;
  if (door) {
    d = *door;
  } else if (w.x < 0) {
    fmt::print("[warp] no door leads into {}:{}; give a tile (PS1_WARP={}:{}:<x>:<z>)\n",
               w.zone, w.map, w.zone, w.map);
    return;
  } else {
    d.raw.fill(0);
    d.raw[0] = static_cast<uint8_t>(w.zone);
    d.raw[1] = static_cast<uint8_t>(w.map);
  }
  if (w.x >= 0) {
    // targetTile.x/.z (u16 at +2) and the spawn x (+4 bits 8-12), z (+6 bits 10-14).
    uint16_t tt = static_cast<uint16_t>(d.raw[2] | (d.raw[3] << 8));
    tt = static_cast<uint16_t>((tt & ~0x3FFu) | w.x | (w.z << 5));
    d.raw[2] = static_cast<uint8_t>(tt);
    d.raw[3] = static_cast<uint8_t>(tt >> 8);
    uint16_t a = static_cast<uint16_t>(d.raw[4] | (d.raw[5] << 8));
    a = static_cast<uint16_t>((a & ~(31u << 8)) | (w.x << 8));
    d.raw[4] = static_cast<uint8_t>(a);
    d.raw[5] = static_cast<uint8_t>(a >> 8);
    uint16_t b = static_cast<uint16_t>(d.raw[6] | (d.raw[7] << 8));
    b = static_cast<uint16_t>((b & ~(31u << 10)) | (w.z << 10));
    d.raw[6] = static_cast<uint8_t>(b);
    d.raw[7] = static_cast<uint8_t>(b >> 8);
    d.x = w.x;
    d.z = w.z;
  }
  for (int i = 0; i < 12; ++i)
    wr8(ctx, kWarpRecord + i, d.raw[i]);
  const int zone = static_cast<int>(rd32(ctx, addrs().zone));
  const int map = static_cast<int>(rd32(ctx, addrs().map));
  fmt::print("[warp] vsync={} from {}:{} ({}) to zone {} room {} ({}), tile {},{}{}\n", now, zone,
             map, nameOf(zone, map), w.zone, w.map, nameOf(w.zone, w.map), d.x, d.z,
             door ? fmt::format(" (the door from {}:{})", fromZone, fromMap) : std::string());
  callGuest(ctx, w.zone == zone ? addrs().fnWarpToMap : addrs().fnWarpToZone, kWarpRecord, 0, 8);
  callGuest(ctx, addrs().fnStopActor, 0);
  // func_8008B8F8 looks the record's doorId up in the *current* room's scene
  // data (getDoorId), which is right only when the record is one of this
  // room's own doors; otherwise the warp routines' own NULL call stands
  // (no door entered), so no unrelated map door is marked as used.
  if (door && fromZone == zone && fromMap == map)
    callGuest(ctx, addrs().fnSetDoorEntered, kWarpRecord);
  g_inFlight = true;
  g_startedAt = now;
}

} // namespace
} // namespace ps1::psyq

using namespace ps1::psyq;

// Per field frame (BATTLE's frame swap; called by vs_chest.cpp's hook).
void vs_warp_frame(recomp_context *ctx) {
  if (g_hasRequest.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> lock(g_requestMu);
    g_queue.insert(g_queue.end(), g_requests.begin(), g_requests.end());
    g_requests.clear();
    g_hasRequest.store(false, std::memory_order_relaxed);
  }
  if ((!g_list && g_queue.empty() && !g_inFlight && !g_shotPending) || !recomp_flag("debug"))
    return;
  if (!addrs().ok) { // not ported to this release: drop the requests
    g_queue.clear();
    g_list = false;
    return;
  }
  ps1::cdrom::VirtualFs *fs = disc(ctx);
  if (!fs)
    return;
  if (g_list) {
    g_list = false;
    printList(fs);
  }
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  if (g_shotPending && static_cast<int32_t>(now - g_shotAt) >= 0) {
    g_shotPending = false;
    const std::string path = fmt::format("{}/warp_{}_{}.ppm", g_shotDir, g_shotZone, g_shotMap);
    if (ps1::gpu::GPU *gpu = ctx->mem->getGPU())
      if (ps1::gpu::writeDisplaySnapshotPpm(*gpu, path.c_str()))
        fmt::print("[warp] vsync={} shot {}:{}\n", now, g_shotZone, g_shotMap);
  }
  if (!fieldIdle(ctx)) {
    g_idle = 0;
    return;
  }
  if (g_inFlight) {
    const int zone = static_cast<int>(rd32(ctx, addrs().zone));
    const int map = static_cast<int>(rd32(ctx, addrs().map));
    g_inFlight = false;
    fmt::print("[warp] vsync={} arrived: zone {} room {} ({}), {} VBlanks\n", now, zone, map,
               nameOf(zone, map), now - g_startedAt);
    printExits(fs, zone, map);
    if (!g_shotDir.empty()) {
      g_shotAt = now + g_shotAfter;
      g_shotPending = true;
      g_shotZone = zone;
      g_shotMap = map;
    }
    g_arrivedAt = now;
    g_idle = 0;
    return;
  }
  // A pending arrival shot holds the next warp (it names the room it is of).
  if (g_queue.empty() || ++g_idle < kSettleFrames || now - g_arrivedAt < g_dwell || g_shotPending)
    return;
  const vs::WarpSpec w = g_queue.front();
  g_queue.erase(g_queue.begin());
  g_idle = 0;
  startWarp(ctx, fs, w, now);
}

void vs_warp_request(int zone, int map) {
  vs::WarpSpec w;
  w.zone = zone;
  w.map = map;
  std::lock_guard<std::mutex> lock(g_requestMu);
  g_requests.push_back(w);
  g_hasRequest.store(true, std::memory_order_release);
  fmt::print("[warp] queued zone {} room {} (debug menu)\n", zone, map);
}

std::vector<VsWarpRoom> vs_warp_rooms(ps1::cdrom::VirtualFs *fs) {
  std::vector<VsWarpRoom> out;
  if (!fs)
    return out;
  readNames(fs);
  readAreas(fs);
  static const std::string kNone;
  for (const auto &[key, r] : g_names) { // std::map: node addresses are stable
    const auto a = g_areas.find(r.scene);
    if (r.map > 0)
      out.push_back({r.zone, r.map - 1, r.name.c_str(),
                     a == g_areas.end() ? kNone.c_str() : a->second.c_str()});
  }
  return out;
}

void psyq_register_warp() {
  if (const char *n = std::getenv("PS1_WARP_DWELL"))
    g_dwell = static_cast<uint32_t>(std::strtoul(n, nullptr, 10));
  if (const char *d = std::getenv("PS1_WARP_SHOT")) {
    g_shotDir = d;
    // <dir>[:<n>]; a drive letter's colon (C:/...) is not the separator.
    const size_t c = g_shotDir.rfind(':');
    if (c != std::string::npos && c > 1 && c + 1 < g_shotDir.size() &&
        g_shotDir.find_first_not_of("0123456789", c + 1) == std::string::npos) {
      g_shotAfter = static_cast<uint32_t>(std::strtoul(g_shotDir.c_str() + c + 1, nullptr, 10));
      g_shotDir.resize(c);
    }
  }
  const char *e = std::getenv("PS1_WARP");
  if (!e || !*e)
    return;
  std::string s = e;
  if (s.rfind("list", 0) == 0) {
    g_list = true;
    s = s.size() > 5 && s[4] == ',' ? s.substr(5) : std::string();
  }
  if (!vs::parseWarpList(s, g_queue)) {
    fmt::print(stderr, "[warp] PS1_WARP wants list or <zone>:<room>[:<x>:<z>][,...]: '{}'\n", e);
    g_queue.clear();
  }
}

// Save states: a warp in progress belonged to the game state that was
// replaced; drop it (and any queued requests).
void vs_warp_cancel() {
  using namespace ps1::psyq;
  {
    std::lock_guard<std::mutex> lk(g_requestMu);
    g_requests.clear();
    g_hasRequest.store(false, std::memory_order_release);
  }
  g_queue.clear();
  g_inFlight = false;
  g_idle = 0;
  g_shotPending = false;
}
