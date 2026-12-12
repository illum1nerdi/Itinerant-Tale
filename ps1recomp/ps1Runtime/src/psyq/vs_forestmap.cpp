// Vagrant Story: the Snowfly Forest map (ROADMAP "Snowfly Forest map").
//
// The original map screen (MENU5 renderMap) already draws every room the
// player has entered: a room is drawn when its bit is set in
// vs_main_mapStatus.roomFlags (0x8005FFD8, 512 bits by location id, part of
// the save; set by BATTLE setRoomSeen on each room entered). The forest is no
// exception. What the maze lacks is which exit leads where: its rooms look
// alike and its links aren't where the map's layout puts the rooms.
//
// Modern ([game] forest_map = "modern", flag "forestmap"; the default):
//   - every exit of a visited forest room (zones 40 and 41) gets a label in
//     the game's small font at its place on the room's outline: a letter once
//     the player has gone through it (the same letter marks the entrance it
//     leads to: A<->A, B<->B, ... in the order they were found), "?" until
//     then (no spoilers: an exit's destination shows only once taken);
//   - the map screen spreads the forest's rooms apart (each keeps its shape),
//     so the labels of linked rooms, which sit edge to edge, don't collide;
//   - the same labels go on the current room in the field minimap.
// Classic: nothing is drawn; the record below is still kept, so switching to
// Modern later shows what was already explored.
//
// Where exits are: the room's MPD door records (vs_Warp, read from the disc
// at runtime, src/debug/vs_rooms.cpp) carry each exit's own tile; a forest
// exit is two tiles wide, so the pair says which edge of the room it is on
// and where along it. The map's room outlines (ARM / MPD section F scene
// data, already in guest RAM) give the edge's place on screen, projected
// with the GTE state the game set up for its own outline.
//
// The taken exits are the port's own record (the game keeps none): one line
// per save in <card 1's folder>/forest_map.txt, keyed by the save identity in
// vs_main_settings (slotState, key, generation, cumulative save count; key
// changes on every save). A save (packageGameSaveData, seen through the
// chest's hook) carries the live record to the new identity; any other
// identity change (a load, a new game) replaces it with that save's line.
// Known limit: reloading the very save already in play (same identity, e.g.
// after a Game Over) keeps the exits taken since it in memory; the game's own
// room flags roll back. They are only written with the next save.

#include "runtime/cdrom/cdrom_controller.h"
#include "runtime/cdrom/virtual_fs.h"
#include "runtime/cpu_context.h"
#include "runtime/debug/vs_rooms.h"
#include "runtime/input/input.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/state_io.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/release.h"
#include "runtime/psyq/vs_guest.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace ps1::psyq {
namespace {
using namespace guest;
namespace vs = ps1::debug::vs;

// --- Game addresses. ----------------------------------------------------------
// USA values until resolveAddrs() maps them to the running release
// (configs/release_addresses.toml [groups.forest_map]); on a release where one
// didn't port, g_addrsOk stays false and every hook does nothing.
uint32_t kZone = 0x800F1880;        // zoneContext.zndId
uint32_t kZndCdFile = 0x800F18A0;   // zoneContext.zndCdFile (loading)
uint32_t kMap = 0x800F18B4;         // zoneContext.mapId
uint32_t kMpdCdFile = 0x800F18D8;   // zoneContext.mpdCdFile (loading)
uint32_t kControlMode = 0x800F196C; // D_800F196C: 1 = Ashley free to move
uint32_t kTransition = 0x800F1A48;  // vs_battle_screenTransitionStep
uint32_t kMenuState = 0x800F51C0;   // vs_battle_menuState.currentMenu
uint32_t kSettings = 0x80060020;    // vs_main_settings
uint32_t fnRenderText = 0x800C6828; // BATTLE vs_battle_renderTextRaw
uint32_t kGlyphWidths = 0x800EB7B4; // BATTLE D_800EB7B4: 4-bit widths from ' '
uint32_t kMapHideUi = 0x80108D94;   // MENU5 hideUi: Select hid the map's panels
bool g_addrsOk = true;
bool g_addrsResolved = false;

// True when the feature may run on this release. The labels are drawn with
// ASCII codes, which the Japanese disc's font doesn't use, so they stay off
// there.
bool addrsReady() {
  if (g_addrsResolved)
    return g_addrsOk;
  g_addrsResolved = true;
  namespace rel = ps1::release;
  if (rel::isBase())
    return g_addrsOk;
  g_addrsOk = false;
  if (rel::current().language == "ja") {
    fmt::print("[forest] map labels are off on the Japanese release (text codes differ)\n");
    return false;
  }
  if (!rel::allPorted("BATTLE", {0x800F1880, 0x800F18A8, 0x800F18B0, 0x800F18E0, 0x800F196C,
                                 0x800F1A48, 0x800F51C0, 0x800EB7B4, 0x80060020, 0x80060028,
                                 0x800C6828}) ||
      !rel::allPorted("MENU5", {0x80108D94})) {
    fmt::print("[forest] some addresses didn't port to {}: map labels off\n",
               rel::current().serial);
    return false;
  }
  const uint32_t z = rel::at("BATTLE", 0x800F1880), s = rel::at("BATTLE", 0x80060020);
  // The members stand in for ones the code never names: the struct must keep its shape.
  if (rel::at("BATTLE", 0x800F18A8) - z != 0x28 || rel::at("BATTLE", 0x800F18B0) - z != 0x30 ||
      rel::at("BATTLE", 0x800F18E0) - z != 0x60 || rel::at("BATTLE", 0x80060028) - s != 8) {
    fmt::print("[forest] zone/settings structs moved apart on {}: map labels off\n",
               rel::current().serial);
    return false;
  }
  kZone = z;
  kZndCdFile = z + 0x20;
  kMap = z + 0x34;
  kMpdCdFile = z + 0x58;
  kControlMode = rel::at("BATTLE", 0x800F196C);
  kTransition = rel::at("BATTLE", 0x800F1A48);
  kMenuState = rel::at("BATTLE", 0x800F51C0);
  kSettings = s;
  fnRenderText = rel::at("BATTLE", 0x800C6828);
  kGlyphWidths = rel::at("BATTLE", 0x800EB7B4);
  kMapHideUi = rel::at("MENU5", 0x80108D94);
  g_addrsOk = true;
  return true;
}

constexpr int kZoneWest = 40, kZoneEast = 41; // Snowfly Forest, Snowfly Forest East
bool forestZone(int zone) { return zone == kZoneWest || zone == kZoneEast; }

struct RoomId {
  int zone = -1, map = -1; // map: 0-based (zoneContext.mapId, vs_Warp)
  bool operator<(const RoomId &o) const { return zone != o.zone ? zone < o.zone : map < o.map; }
  bool operator==(const RoomId &o) const = default;
  bool valid() const { return zone >= 0; }
};

// --- Disc data: each forest room's doorways and tile grid. -----------------
struct RoomExits {
  int w = 0, h = 0;
  std::vector<vs::Doorway> ways;
};
std::map<RoomId, RoomExits> g_rooms;
bool g_discRead = false;

void readDisc(recomp_context *ctx) {
  if (g_discRead)
    return;
  cdrom::CdromController *cd = ctx->mem->cdrom();
  cdrom::VirtualFs *fs = cd ? cd->virtualFs() : nullptr;
  if (!fs)
    return;
  g_discRead = true;
  for (int zone : {kZoneWest, kZoneEast}) {
    const auto znd = fs->readFile(fmt::format("MAP/ZONE{:03}.ZND", zone));
    if (!znd)
      continue;
    int map = 0;
    for (const auto &[lba, size] : vs::zndMpdFiles(*znd)) {
      std::vector<uint8_t> mpd;
      if (size && size < (4u << 20)) {
        for (uint32_t off = 0; off < size; off += 2048) {
          const auto s = fs->readSector(lba + off / 2048);
          if (!s) {
            mpd.clear();
            break;
          }
          const auto d = s->getDataMode2Form1();
          mpd.insert(mpd.end(), d.begin(), d.end());
        }
        mpd.resize(std::min<size_t>(mpd.size(), size));
      }
      RoomExits r;
      std::tie(r.w, r.h) = vs::mpdTileSize(mpd);
      r.ways = vs::doorways(vs::mpdDoors(mpd), r.w, r.h);
      g_rooms[{zone, map++}] = std::move(r);
    }
  }
  fmt::print("[forest] {} forest rooms read from the disc\n", g_rooms.size());
}

const RoomExits *exitsOf(RoomId r) {
  auto it = g_rooms.find(r);
  return it == g_rooms.end() ? nullptr : &it->second;
}

// --- The record: exits taken, in the order they were found. ----------------
struct Taken {
  RoomId from, to;
};
std::vector<Taken> g_taken;

// The letter of the link between a and b ("" if never taken): links are
// lettered A, B, ... Z, AA, AB, ... in the order first taken (either way).
std::string letterOf(RoomId a, RoomId b) {
  std::vector<std::pair<RoomId, RoomId>> seen;
  for (const Taken &t : g_taken) {
    const auto key = t.from < t.to ? std::make_pair(t.from, t.to) : std::make_pair(t.to, t.from);
    if (std::find(seen.begin(), seen.end(), key) == seen.end())
      seen.push_back(key);
  }
  const auto want = a < b ? std::make_pair(a, b) : std::make_pair(b, a);
  const auto it = std::find(seen.begin(), seen.end(), want);
  if (it == seen.end())
    return "";
  const size_t n = static_cast<size_t>(it - seen.begin());
  if (n < 26)
    return std::string(1, static_cast<char>('A' + n));
  return std::string{static_cast<char>('A' + (n / 26 - 1) % 26), static_cast<char>('A' + n % 26)};
}

bool taken(RoomId from, RoomId to) {
  return std::any_of(g_taken.begin(), g_taken.end(),
                     [&](const Taken &t) { return t.from == from && t.to == to; });
}

// --- Persistence (forest_map.txt beside the cards). -------------------------
struct Identity {
  uint32_t slotState = 0, key = 0, generation = 0;
  uint16_t saves = 0;
  bool operator==(const Identity &) const = default;
};
Identity readIdentity(recomp_context *ctx) {
  return {rd32(ctx, kSettings + 4), rd32(ctx, kSettings + 0x14), rd32(ctx, kSettings + 0x1C),
          rd16(ctx, kSettings + 0x18)};
}
std::string idText(const Identity &id) {
  return fmt::format("{}:{:08X}:{:08X}:{}", id.slotState, id.key, id.generation, id.saves);
}

std::string recordPath(recomp_context *ctx) {
  input::InputController *in = ctx->mem->input();
  if (!in)
    return "";
  const std::string card = in->getMemoryCard(0).backingPath();
  if (card.empty())
    return "";
  const std::filesystem::path p(card);
  return ((p.has_parent_path() ? p.parent_path() : std::filesystem::path(".")) / "forest_map.txt")
      .string();
}

// The file's lines: "<identity> <zone>.<map>><zone>.<map> ...".
std::vector<std::pair<std::string, std::string>> readRecordFile(const std::string &path) {
  std::vector<std::pair<std::string, std::string>> out;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#')
      continue;
    const size_t sp = line.find(' ');
    out.emplace_back(line.substr(0, sp), sp == std::string::npos ? "" : line.substr(sp + 1));
  }
  return out;
}

std::vector<Taken> parseTaken(const std::string &text) {
  std::vector<Taken> out;
  std::istringstream in(text);
  std::string item;
  while (in >> item) {
    int z1, m1, z2, m2;
    if (std::sscanf(item.c_str(), "%d.%d>%d.%d", &z1, &m1, &z2, &m2) == 4 && forestZone(z1) &&
        forestZone(z2) && m1 >= 0 && m1 < 64 && m2 >= 0 && m2 < 64)
      out.push_back({{z1, m1}, {z2, m2}});
  }
  return out;
}

std::string formatTaken(const std::vector<Taken> &t) {
  std::string s;
  for (const Taken &x : t)
    s += fmt::format("{}{}.{}>{}.{}", s.empty() ? "" : " ", x.from.zone, x.from.map, x.to.zone,
                     x.to.map);
  return s;
}

constexpr size_t kMaxLines = 400; // oldest lines (long-overwritten saves) go first

bool writeRecord(recomp_context *ctx, const Identity &id) {
  const std::string path = recordPath(ctx);
  if (path.empty())
    return false;
  auto lines = readRecordFile(path);
  const std::string key = idText(id);
  lines.erase(std::remove_if(lines.begin(), lines.end(),
                             [&](const auto &l) { return l.first == key; }),
              lines.end());
  lines.emplace_back(key, formatTaken(g_taken));
  if (lines.size() > kMaxLines)
    lines.erase(lines.begin(), lines.end() - kMaxLines);
  const std::string tmp = path + ".tmp";
  {
    std::ofstream out(tmp, std::ios::trunc);
    out << "# Snowfly Forest exits taken, per save (Itinerant Tale; [game] forest_map)\n";
    for (const auto &[k, v] : lines)
      out << k << ' ' << v << '\n';
    out.flush();
    if (!out)
      return false;
  }
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec) { // a filesystem that won't rename over a file: remove, then retry
    std::error_code rm;
    std::filesystem::remove(path, rm);
    ec.clear();
    std::filesystem::rename(tmp, path, ec);
  }
  if (ec) {
    std::error_code rm;
    std::filesystem::remove(tmp, rm);
  }
  return !ec;
}

std::vector<Taken> loadRecord(recomp_context *ctx, const Identity &id) {
  const std::string path = recordPath(ctx);
  if (path.empty() || id.slotState < 3) // a new game, never saved
    return {};
  const std::string key = idText(id);
  for (const auto &[k, v] : readRecordFile(path))
    if (k == key)
      return parseTaken(v);
  return {};
}

// --- Field tracking. ---------------------------------------------------------
Identity g_id;          // the save the record belongs to
bool g_idKnown = false;
bool g_pending = false; // a save was packaged from g_pendingFrom
Identity g_pendingFrom;
RoomId g_room;          // the room Ashley was last seen in, idle
uint32_t g_roomSeenAt = 0;
constexpr uint32_t kDoorWindow = 600; // VBlanks a door transition may take
bool g_mapLogged = false;
RoomId g_minimapLogged;

bool fieldIdle(recomp_context *ctx) {
  return rd32(ctx, kControlMode) == 1 && rd8(ctx, kMenuState) == 0x3F &&
         rd8(ctx, kTransition) == 0 && rd32(ctx, kZndCdFile) == 0 && rd32(ctx, kMpdCdFile) == 0;
}

void syncIdentity(recomp_context *ctx, uint32_t now) {
  const Identity cur = readIdentity(ctx);
  if (g_idKnown && cur == g_id)
    return;
  // The save packaged from g_pendingFrom: a new key, one more save (or the
  // first save of a new game).
  const bool isNewSave =
      g_pending && g_idKnown && cur.slotState >= 3 && cur.key != g_pendingFrom.key &&
      (g_pendingFrom.slotState < 3 ||
       cur.saves == std::min<uint16_t>(static_cast<uint16_t>(g_pendingFrom.saves + 1), 9999));
  if (isNewSave) {
    const bool ok = writeRecord(ctx, cur);
    fmt::print("[forest] vsync={} saved: {} exit{} taken{}\n", now, g_taken.size(),
               g_taken.size() == 1 ? "" : "s", ok ? "" : " (writing forest_map.txt FAILED)");
  } else {
    g_taken = loadRecord(ctx, cur);
    g_room = RoomId{}; // a load: no door was walked through
    if (g_idKnown || !g_taken.empty())
      fmt::print("[forest] vsync={} save {}: {} exit{} taken{}\n", now, idText(cur), g_taken.size(),
                 g_taken.size() == 1 ? "" : "s",
                 g_pending ? " (not the save packaged from " + idText(g_pendingFrom) + ")" : "");
  }
  g_pending = false;
  g_id = cur;
  g_idKnown = true;
}

// --- Drawing. -----------------------------------------------------------------
int textWidth(recomp_context *ctx, const std::string &s) {
  int w = 0;
  for (const char ch : s) {
    const uint32_t c = static_cast<uint8_t>(ch) - ' ';
    w += (rd8(ctx, kGlyphWidths + (c >> 1)) >> ((c << 2) & 4)) & 0xF;
  }
  return w;
}

// One word of the small font, centred on (x, y). The text goes on the guest
// stack below $sp (free at the hooked function's entry, as in vs_chest.cpp).
void drawLabel(recomp_context *ctx, const std::string &s, int x, int y) {
  const uint32_t sp = ctx->r[29];
  ctx->r[29] = sp - 0x20;
  const uint32_t buf = ctx->r[29];
  for (size_t i = 0; i < s.size(); ++i)
    wr8(ctx, buf + static_cast<uint32_t>(i), static_cast<uint8_t>(s[i]));
  wr8(ctx, buf + static_cast<uint32_t>(s.size()), 0);
  x -= textWidth(ctx, s) / 2;
  y -= 5;
  callGuest(ctx, fnRenderText, buf,
            static_cast<uint32_t>(y & 0xFFFF) << 16 | static_cast<uint32_t>(x & 0xFFFF), 0);
  ctx->r[29] = sp;
}

// RotTransPers on the GTE state the game left (rotation, translation, screen
// offset and distance), done on the host. `trans` overrides the translation.
bool project(recomp_context *ctx, int vx, int vy, int vz, int &sx, int &sy,
             const int32_t *trans = nullptr) {
  const uint32_t *c = ctx->cop2c;
  const int16_t rt[9] = {static_cast<int16_t>(c[0]),       static_cast<int16_t>(c[0] >> 16),
                         static_cast<int16_t>(c[1]),       static_cast<int16_t>(c[1] >> 16),
                         static_cast<int16_t>(c[2]),       static_cast<int16_t>(c[2] >> 16),
                         static_cast<int16_t>(c[3]),       static_cast<int16_t>(c[3] >> 16),
                         static_cast<int16_t>(c[4])};
  const int64_t tr[3] = {trans ? trans[0] : static_cast<int32_t>(c[5]),
                         trans ? trans[1] : static_cast<int32_t>(c[6]),
                         trans ? trans[2] : static_cast<int32_t>(c[7])};
  const int64_t v[3] = {vx, vy, vz};
  int64_t m[3];
  for (int i = 0; i < 3; ++i)
    m[i] = ((tr[i] << 12) + rt[3 * i] * v[0] + rt[3 * i + 1] * v[1] + rt[3 * i + 2] * v[2]) >> 12;
  if (m[2] <= 0 || std::abs(m[0]) > (1 << 20) || std::abs(m[1]) > (1 << 20))
    return false;
  const int64_t h = c[26] & 0xFFFF;
  const int64_t ofx = static_cast<int32_t>(c[24]), ofy = static_cast<int32_t>(c[25]);
  sx = static_cast<int>((ofx + h * m[0] * 65536 / m[2]) >> 16);
  sy = static_cast<int>((ofy + h * m[1] * 65536 / m[2]) >> 16);
  return true;
}

struct Box {
  int x0 = 0, x1 = 0, z0 = 0, z1 = 0, y = 0;
};
// The x/z bounds of a room's outline vertices (vs_RoomVertices) and its floor
// height (the largest y: y points down).
bool roomBox(recomp_context *ctx, uint32_t vertices, Box &b) {
  if ((vertices >> 21) != (0x80000000u >> 21) || (vertices & 3) != 0)
    return false; // not a KSEG0 pointer into the 2 MB of RAM
  const uint32_t n = rd32(ctx, vertices);
  if (n == 0 || n > 256 || (vertices & 0x1FFFFF) + 4 + 8 * n > 0x200000)
    return false;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t v = vertices + 4 + 8 * i;
    const int x = static_cast<int16_t>(rd16(ctx, v)), y = static_cast<int16_t>(rd16(ctx, v + 2)),
              z = static_cast<int16_t>(rd16(ctx, v + 4));
    if (i == 0)
      b = {x, x, z, z, y};
    b.x0 = std::min(b.x0, x), b.x1 = std::max(b.x1, x);
    b.z0 = std::min(b.z0, z), b.z1 = std::max(b.z1, z);
    b.y = std::max(b.y, y);
  }
  return true;
}

// Where on box `b` a doorway on `edge` at tiles (tx, tz) of a w x h room is
// (scene coordinates; the tile grid runs opposite to them).
void edgePoint(const Box &b, vs::Edge edge, double tx, double tz, int w, int h, int &x, int &z) {
  const double fx = w > 0 ? std::clamp((tx + 0.5) / w, 0.0, 1.0) : 0.5;
  const double fz = h > 0 ? std::clamp((tz + 0.5) / h, 0.0, 1.0) : 0.5;
  const int ax = static_cast<int>(b.x1 - fx * (b.x1 - b.x0) + 0.5);
  const int az = static_cast<int>(b.z1 - fz * (b.z1 - b.z0) + 0.5);
  switch (edge) {
  case vs::Edge::PlusX: x = b.x1, z = az; break;
  case vs::Edge::MinusX: x = b.x0, z = az; break;
  case vs::Edge::PlusZ: x = ax, z = b.z1; break;
  case vs::Edge::MinusZ: x = ax, z = b.z0; break;
  }
}

struct Label {
  std::string text;
  int x, z; // scene coordinates
};

// The labels of room `r` drawn with outline box `b`: each doorway into the
// forest ("?" or its letter), and the entrances one-way exits taken arrive at.
std::vector<Label> roomLabels(RoomId r, const Box &b, int *letters, int *unknown) {
  std::vector<Label> out;
  const RoomExits *ex = exitsOf(r);
  if (!ex)
    return out;
  for (const vs::Doorway &d : ex->ways) {
    const RoomId to{d.zone, d.map};
    if (!forestZone(d.zone))
      continue; // leaves the forest: the game's own door marks stay
    const std::string letter = letterOf(r, to);
    Label l{letter.empty() ? "?" : letter, 0, 0};
    edgePoint(b, d.edge, d.tx, d.tz, ex->w, ex->h, l.x, l.z);
    out.push_back(l);
    ++*(letter.empty() ? unknown : letters);
  }
  // One-way: taken exits into r with no doorway of r leading back.
  for (const Taken &t : g_taken) {
    if (!(t.to == r))
      continue;
    const bool back = std::any_of(ex->ways.begin(), ex->ways.end(), [&](const vs::Doorway &d) {
      return RoomId{d.zone, d.map} == t.from;
    });
    const RoomExits *src = exitsOf(t.from);
    if (back || !src)
      continue;
    for (const vs::Doorway &d : src->ways)
      if (RoomId{d.zone, d.map} == r) {
        Label l{letterOf(t.from, r), 0, 0};
        const vs::Edge e = vs::tileEdge(d.arrive[0], d.arrive[1], d.arrive[2], d.arrive[3], ex->w, ex->h);
        edgePoint(b, e, (d.arrive[0] + d.arrive[2]) / 2.0, (d.arrive[1] + d.arrive[3]) / 2.0,
                  ex->w, ex->h, l.x, l.z);
        out.push_back(l);
        ++*letters;
        break;
      }
  }
  return out;
}

// vs_Scene: roomCount, then 12-byte vs_Room { visited, dataAddress, zoneId,
// mapId (1-based) }.
struct SceneRoomRef {
  RoomId id;
  bool visited;
  uint32_t data;
};
SceneRoomRef sceneRoom(recomp_context *ctx, uint32_t scene, uint32_t i) {
  const uint32_t r = scene + 4 + 12 * i;
  return {{static_cast<int16_t>(rd16(ctx, r + 8)), static_cast<int16_t>(rd16(ctx, r + 10)) - 1},
          rd32(ctx, r) != 0,
          rd32(ctx, r + 4)};
}

// Draws a room's labels (box `b`), each pushed `push` pixels outwards from
// the room's centre on screen so the outline stays visible.
void drawLabels(recomp_context *ctx, const std::vector<Label> &labels, const Box &b, int push,
                const int32_t *trans, bool clip) {
  const bool hideUi = clip && rd32(ctx, kMapHideUi) != 0;
  int cx, cy;
  if (!project(ctx, (b.x0 + b.x1) / 2, b.y, (b.z0 + b.z1) / 2, cx, cy, trans))
    return;
  for (const Label &l : labels) {
    int sx, sy;
    if (!project(ctx, l.x, b.y, l.z, sx, sy, trans))
      continue;
    const double dx = sx - cx, dy = sy - cy, len = std::sqrt(dx * dx + dy * dy);
    if (len > 0.5) {
      sx += static_cast<int>(std::lround(dx / len * push));
      sy += static_cast<int>(std::lround(dy / len * push));
    }
    // The map screen's own panels (the button list top left, MAP and the
    // area's name top right) cover the rooms: they cover the labels too,
    // unless Select has hidden them. (Known limit: the rectangles don't
    // follow the panels while they slide in or out.)
    const auto under = [&](int x0, int y0, int x1, int y1) {
      return !hideUi && sx + 6 > x0 && sx - 6 < x1 && sy + 6 > y0 && sy - 6 < y1;
    };
    if (!clip || (sx > -32 && sx < 352 && sy > -32 && sy < 272 && !under(0, 0, 116, 92) &&
                  !under(176, 0, 320, 56)))
      drawLabel(ctx, l.text, sx, sy);
  }
}

// --- Spreading the rooms apart on the map screen (Modern). -------------------
// The forest's rooms sit edge to edge at their real places, so the labels of
// two linked rooms land on one spot. MENU5 loads the scene fresh each time the
// map screen opens, scales it (scaleRoomVertices) and from then on moves the
// rooms only all together (snapMapToRoom, smoothMapToCenterpoint), so moving
// each room once, there, spreads the whole screen: outlines, icons, the
// Ashley marker (a point of the room's own data), the camera's centring and
// the labels above all follow; rotation and zoom are the camera's.
//
// Each room keeps its shape and size; the centres are scaled out from the
// group's centre just enough that every pair is kSpreadGap apart on one axis
// (then pairs still too close, past the cap, are nudged apart). Scene units
// before the game's x4: a forest room is ~12 across, ~2.7 px each on screen
// at the default zoom; a label sits 4 px out from its edge and is ~8x10 px.
constexpr double kSpreadGap = 10;   // ~27 px at the default zoom: room for two facing labels
constexpr double kSpreadMaxK = 3.0; // centre scale cap

struct SpreadRoom {
  uint32_t data;
  Box b;
  double cx, cz, dx = 0, dz = 0;
};

// How far apart a's and b's centres must be on x (axis 0) or z (axis 1).
double spreadNeed(const SpreadRoom &a, const SpreadRoom &b, int axis) {
  return axis == 0 ? (a.b.x1 - a.b.x0 + b.b.x1 - b.b.x0) / 2.0 + kSpreadGap
                   : (a.b.z1 - a.b.z0 + b.b.z1 - b.b.z0) / 2.0 + kSpreadGap;
}

// Moves the rooms of a forest scene apart and scales the scene by `factor`
// itself (finer than whole unscaled units); false: nothing done.
bool spreadScene(recomp_context *ctx, uint32_t scene, int factor) {
  const uint32_t count = rd32(ctx, scene);
  if (count < 2 || count > 256 || !forestZone(sceneRoom(ctx, scene, 0).id.zone))
    return false;
  std::vector<SpreadRoom> rooms;
  for (uint32_t i = 0; i < count; ++i) {
    SpreadRoom r{sceneRoom(ctx, scene, i).data, {}, 0, 0};
    if (std::any_of(rooms.begin(), rooms.end(), [&](const SpreadRoom &o) { return o.data == r.data; }) ||
        !roomBox(ctx, r.data, r.b))
      return false; // shared or unreadable data: leave the scene to the game
    r.cx = (r.b.x0 + r.b.x1) / 2.0, r.cz = (r.b.z0 + r.b.z1) / 2.0;
    rooms.push_back(r);
  }
  double gx = 0, gz = 0;
  for (const SpreadRoom &r : rooms)
    gx += r.cx, gz += r.cz;
  gx /= rooms.size(), gz /= rooms.size();
  // The least k at which every pair is apart on its better axis.
  double k = 1;
  for (size_t i = 0; i < rooms.size(); ++i)
    for (size_t j = i + 1; j < rooms.size(); ++j) {
      const SpreadRoom &a = rooms[i], &b = rooms[j];
      const double have[2] = {std::abs(a.cx - b.cx), std::abs(a.cz - b.cz)};
      double pair = 1e9;
      for (int ax = 0; ax < 2; ++ax)
        if (have[ax] >= 0.5)
          pair = std::min(pair, spreadNeed(a, b, ax) / have[ax]);
      k = std::max(k, pair);
    }
  k = std::min(k, kSpreadMaxK);
  for (SpreadRoom &r : rooms)
    r.dx = (r.cx - gx) * (k - 1), r.dz = (r.cz - gz) * (k - 1);
  // Nudge: pairs the cap left too close go apart, along the axis that needs
  // the smaller move.
  int nudges = 0;
  for (int pass = 0; pass < 64; ++pass) {
    bool moved = false;
    for (size_t i = 0; i < rooms.size(); ++i)
      for (size_t j = i + 1; j < rooms.size(); ++j) {
        SpreadRoom &a = rooms[i], &b = rooms[j];
        const double pa[2] = {a.cx + a.dx, a.cz + a.dz}, pb[2] = {b.cx + b.dx, b.cz + b.dz};
        const double short0 = spreadNeed(a, b, 0) - std::abs(pa[0] - pb[0]);
        const double short1 = spreadNeed(a, b, 1) - std::abs(pa[1] - pb[1]);
        if (short0 <= 0.01 || short1 <= 0.01)
          continue;
        const int ax = short0 <= short1 ? 0 : 1;
        const double half = (ax == 0 ? short0 : short1) / 2 + 0.01;
        const double sign = pa[ax] < pb[ax] || (pa[ax] == pb[ax] && i < j) ? -1 : 1;
        (ax == 0 ? a.dx : a.dz) += sign * half;
        (ax == 0 ? b.dx : b.dz) -= sign * half;
        moved = true;
        ++nudges;
      }
    if (!moved)
      break;
  }
  // Vertices are int16s (y, not moved, scales as the game would scale it).
  for (const SpreadRoom &r : rooms) {
    const double lo = std::min(r.b.x0 + r.dx, r.b.z0 + r.dz);
    const double hi = std::max(r.b.x1 + r.dx, r.b.z1 + r.dz);
    if (lo * factor < -16000 || hi * factor > 16000) // snapMapToRoom subtracts a centre
      return false;
  }
  for (const SpreadRoom &r : rooms) {
    const int dx = static_cast<int>(std::lround(r.dx * factor));
    const int dz = static_cast<int>(std::lround(r.dz * factor));
    const uint32_t n = rd32(ctx, r.data);
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t v = r.data + 4 + 8 * i;
      const auto at = [&](uint32_t o) { return static_cast<int16_t>(rd16(ctx, v + o)) * factor; };
      wr16(ctx, v, static_cast<uint16_t>(at(0) + dx));
      wr16(ctx, v + 2, static_cast<uint16_t>(at(2)));
      wr16(ctx, v + 4, static_cast<uint16_t>(at(4) + dz));
    }
  }
  fmt::print("[forest] map spread: {} rooms, centres x{:.2f}, {} nudge{}\n", rooms.size(), k, nudges,
             nudges == 1 ? "" : "s");
  return true;
}

// MENU5 scaleRoomVertices(scene, factor) entry: the map screen's scene was
// just loaded. A forest scene is spread and scaled here; the game's own
// scaling then runs with factor 1.
void hook_map_spread(recomp_context *ctx) {
  if (!addrsReady())
    return;
  const int factor = static_cast<int>(ctx->r[5]);
  if (recomp_flag("forestmap") && (ctx->r[4] & 0x1FFFFF) != 0 && factor >= 1 && factor <= 16 &&
      spreadScene(ctx, ctx->r[4], factor))
    psyq_entry_hook_set_arg(1, 1); // a1: the factor, already applied
}

uint32_t g_mapScene = 0; // renderMap's scene this frame

// MENU5 renderMap(scene) entry: remember the scene drawn.
void hook_map_scene(recomp_context *ctx) {
  if (addrsReady())
    g_mapScene = ctx->r[4];
}

// MENU5 renderMapLabels entry: renderMap has drawn the visited rooms with the
// GTE state still set for them; label their exits.
void hook_map_labels(recomp_context *ctx) {
  const uint32_t scene = g_mapScene;
  g_mapScene = 0;
  if (!addrsReady() || !recomp_flag("forestmap") || (scene & 0x1FFFFF) == 0)
    return;
  const uint32_t count = rd32(ctx, scene);
  if (count == 0 || count > 256 || !forestZone(sceneRoom(ctx, scene, 0).id.zone))
    return;
  readDisc(ctx);
  int rooms = 0, letters = 0, unknown = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const SceneRoomRef r = sceneRoom(ctx, scene, i);
    Box b;
    if (!r.visited || !forestZone(r.id.zone) || !roomBox(ctx, r.data, b))
      continue;
    ++rooms;
    drawLabels(ctx, roomLabels(r.id, b, &letters, &unknown), b, 4, nullptr, true);
  }
  if (!g_mapLogged) {
    g_mapLogged = true;
    fmt::print("[forest] map: {} visited room{}, {} exit label{} with letters, {} \"?\"\n", rooms,
               rooms == 1 ? "" : "s", letters, letters == 1 ? "" : "s", unknown);
  }
}

// BATTLE func_80098F8C(scene) entry: the field minimap draws MPD section F's
// scene (rooms[0] is the current room) with this rotation, translation
// (0, 0, 256) and screen offset. Label the current room's exits.
void hook_minimap(recomp_context *ctx) {
  if (!addrsReady() || !recomp_flag("forestmap"))
    return;
  const uint32_t scene = ctx->r[4];
  if ((scene & 0x1FFFFF) == 0 || rd32(ctx, scene) == 0)
    return;
  const SceneRoomRef r = sceneRoom(ctx, scene, 0);
  Box b;
  if (!forestZone(r.id.zone) || !roomBox(ctx, r.data, b))
    return;
  readDisc(ctx);
  int letters = 0, unknown = 0;
  static const int32_t kTrans[3] = {0, 0, 256};
  drawLabels(ctx, roomLabels(r.id, b, &letters, &unknown), b, 6, kTrans, false);
  if (!(g_minimapLogged == r.id)) {
    g_minimapLogged = r.id;
    fmt::print("[forest] minimap {}:{}: {} letter{}, {} \"?\"\n", r.id.zone, r.id.map, letters,
               letters == 1 ? "" : "s", unknown);
  }
}

} // namespace
} // namespace ps1::psyq

using namespace ps1::psyq;

// Per field frame (BATTLE's frame swap; called by vs_chest.cpp's hook).
void vs_forest_frame(recomp_context *ctx) {
  if (!addrsReady())
    return;
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  syncIdentity(ctx, now);
  if (rd8(ctx, kMenuState) == 0x3F)
    g_mapLogged = false;
  if (!fieldIdle(ctx))
    return;
  if (g_pending && readIdentity(ctx) == g_pendingFrom)
    g_pending = false; // back in the field unsaved (cancelled, failed): nothing to carry
  const RoomId here{static_cast<int>(rd32(ctx, kZone)), static_cast<int>(rd32(ctx, kMap))};
  if (!forestZone(here.zone)) {
    g_room = RoomId{};
    return;
  }
  if (!(here == g_room)) {
    readDisc(ctx);
    const RoomExits *prev = g_room.valid() ? exitsOf(g_room) : nullptr;
    const bool door =
        prev && now - g_roomSeenAt < kDoorWindow &&
        std::any_of(prev->ways.begin(), prev->ways.end(),
                    [&](const vs::Doorway &d) { return RoomId{d.zone, d.map} == here; });
    if (door && !taken(g_room, here)) {
      g_taken.push_back({g_room, here});
      fmt::print("[forest] vsync={} exit taken {}:{} -> {}:{} (link {})\n", now, g_room.zone,
                 g_room.map, here.zone, here.map, letterOf(g_room, here));
    }
    g_room = here;
  }
  g_roomSeenAt = now;
}

// packageGameSaveData (MENU7) is building a save: the next identity change
// is that save, which carries the record.
void vs_forest_on_save(recomp_context *ctx) {
  if (!addrsReady())
    return;
  const Identity cur = readIdentity(ctx);
  if (!g_pending)
    g_pendingFrom = cur;
  g_pending = true;
}

void psyq_register_forestmap() {
  psyq_register_entry_hook("vs_forest_map_scene", &hook_map_scene);
  psyq_register_entry_hook("vs_forest_map_spread", &hook_map_spread);
  psyq_register_entry_hook("vs_forest_map_labels", &hook_map_labels);
  psyq_register_entry_hook("vs_forest_minimap", &hook_minimap);
}

// Save states (runtime/save_state.h): the exits taken and where Ashley was.
template <class Ar> static void forestStateIo(Ar &a) {
  using namespace ps1::psyq;
  a.begin("FRST");
  a.io(g_taken);
  a.io(g_id);
  a.io(g_idKnown);
  a.io(g_pending);
  a.io(g_pendingFrom);
  a.io(g_room);
  a.io(g_roomSeenAt);
  a.end();
}
void vs_forest_save_state(ps1::state::Writer &w) { forestStateIo(w); }
void vs_forest_load_state(ps1::state::Reader &r) {
  forestStateIo(r);
  ps1::psyq::g_mapLogged = false;
}
