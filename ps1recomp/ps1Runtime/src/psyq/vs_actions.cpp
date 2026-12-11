// Vagrant Story debug actions (ROADMAP "Debug tools"): Fill inventory, Max
// level, and a report of both.
//
// PS1_DEBUG_ACTIONS=<action>[,...] (debug mode only: --debug / PS1_DEBUG=1),
// or the debug menu's Actions page. Like a warp, an action waits until the
// field is up and idle (control mode 1, no menu, no screen transition, no
// zone/room loading; vs_warp.cpp) and runs at BATTLE's frame swap (the field
// frame hook in vs_chest.cpp), between two of the game's frames.
//
//   fill-inventory  fills the bag's free slots with real item records from
//                   the disc (runtime/debug/vs_items.h): whole weapons, loose
//                   blades and grips, shields, armour and accessories, gems,
//                   then keys, sigils, consumables and grimoires while the
//                   misc slots last. Keys and sigils also get the state flag
//                   the loot screen sets when one is taken.
//   max-level       Ashley's HP and MP 999/999, STR/INT/AGL 999 (current and
//                   maximum, as an Elixir's raiseMaxStrength writes them),
//                   RISK 0; every Break Art, Battle Ability (chain and
//                   defense) and spell learned.
//   report          logs the bag's counts and the learned totals (no change).
//
// Addresses (USA) and layouts: docs/notes/debug-actions.md. Names are
// rood-reverse's (CC0).

#include "runtime/cdrom/cdrom_controller.h"
#include "runtime/cdrom/virtual_fs.h"
#include "runtime/debug/vs_items.h"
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
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ps1::psyq {
namespace {
using namespace guest;
namespace vs = ps1::debug::vs;

// --- Game addresses: USA values, looked up per release ([groups.debug_actions]
// in configs/release_addresses.toml). A release where any did not port keeps
// the actions off (never a USA address on another disc).
struct Addrs {
  uint32_t controlMode, transition, menuState, zndCdFile, mpdCdFile;
  uint32_t actors;       // vs_battle_actors[0] (Ashley)
  uint32_t inventory;    // vs_main_inventory (0xF00)
  uint32_t indices;      // vs_main_inventoryIndices (0xB0)
  uint32_t artsStatus;   // vs_main_artsStatus
  uint32_t actions;      // vs_main_actions[256], 0x34 each
  uint32_t spellCounts;  // BATTLE spellClassCounts[4]
  uint32_t spellIds;     // BATTLE spellIds[4] (u8 *)
  uint32_t chainIds;     // BATTLE vs_battle_chainAbilityOffsets[14]
  uint32_t defenseIds;   // BATTLE vs_battle_defenseAbilityOffsets[14]
  uint32_t fnSetStateFlag; // vs_battle_setStateFlag(flag, value)
  bool ok = false;
};
const Addrs &addrs() {
  static const Addrs a = [] {
    namespace rel = ps1::release;
    Addrs x{};
    x.controlMode = rel::addr("vs.control_mode", 0x800F196C);
    x.transition = rel::addr("load_turbo.gate_word", 0x800F1A48);
    x.menuState = rel::addr("vs.menu_state", 0x800F51C0);
    const uint32_t zone = rel::at("BATTLE", 0x800F1880); // zoneContext; fields at fixed offsets
    x.zndCdFile = zone ? zone + 0x20 : 0;
    x.mpdCdFile = zone ? zone + 0x58 : 0;
    x.actors = rel::at("BATTLE", 0x800F1928);
    x.inventory = rel::at("BOOT", 0x80060168);
    x.indices = rel::at("BOOT", 0x800619D8);
    x.artsStatus = rel::addr("vs.arts_learned", 0x80060040);
    x.actions = rel::at("BOOT", 0x8004B9DC);
    x.spellCounts = rel::at("BATTLE", 0x800EBDA8);
    x.spellIds = rel::at("BATTLE", 0x800EBDAC);
    x.chainIds = rel::at("BATTLE", 0x800EBDBC);
    x.defenseIds = rel::at("BATTLE", 0x800EBDCC);
    x.fnSetStateFlag = rel::at("BATTLE", 0x800BEC14);
    x.ok = x.controlMode && x.transition && x.menuState && x.zndCdFile && x.mpdCdFile &&
           x.actors && x.inventory && x.indices && x.artsStatus && x.actions && x.spellCounts &&
           x.spellIds && x.chainIds && x.defenseIds && x.fnSetStateFlag;
    if (!x.ok)
      fmt::print("[actions] some addresses did not port to {}: debug actions are off on this "
                 "release\n", rel::current().serial);
    return x;
  }();
  return a;
}
constexpr int kFirstArt = 184, kArtCount = 40;  // actions 184..223: 10 weapon types x 4
constexpr int kAbilityCount = 22;               // battleAbilitiesUnlocked's maximum
constexpr int kSettleFrames = 30;

constexpr uint32_t kActionSize = 0x34;

// vs_Action: type is byte 2 bits 1-3 (1 spell, 2 ability, 3 Break Art);
// `unlocked` is byte 13 bit 7.
int actionType(recomp_context *ctx, int id) {
  return (rd8(ctx, addrs().actions + id * kActionSize + 2) >> 1) & 7;
}
bool learned(recomp_context *ctx, int id) {
  return rd8(ctx, addrs().actions + id * kActionSize + 13) & 0x80;
}
void learn(recomp_context *ctx, int id) {
  const uint32_t a = addrs().actions + id * kActionSize + 13;
  wr8(ctx, a, rd8(ctx, a) | 0x80);
}

bool isRam(uint32_t a) { return (a & 0x1FFFFFFFu) < 0x200000u && (a >> 24) == 0x80; }

std::mutex g_requestMu;
std::vector<std::string> g_requests;
std::atomic<bool> g_hasRequest{false};
std::vector<std::string> g_queue;
int g_idle = 0;
std::optional<vs::ItemCatalog> g_catalog;

bool fieldIdle(recomp_context *ctx) {
  return rd32(ctx, addrs().controlMode) == 1 && rd8(ctx, addrs().menuState) == 0x3F &&
         rd8(ctx, addrs().transition) == 0 && rd32(ctx, addrs().zndCdFile) == 0 && rd32(ctx, addrs().mpdCdFile) == 0;
}

// The equipment of every enemy in every zone file, read once.
const vs::ItemCatalog &catalog(recomp_context *ctx) {
  if (g_catalog)
    return *g_catalog;
  g_catalog.emplace();
  cdrom::CdromController *cd = ctx->mem->cdrom();
  cdrom::VirtualFs *fs = cd ? cd->virtualFs() : nullptr;
  int files = 0;
  if (fs)
    for (int z = 0; z < 256; ++z)
      if (auto znd = fs->readFile(fmt::format("MAP/ZONE{:03}.ZND", z))) {
        vs::addZndItems(*znd, *g_catalog);
        ++files;
      }
  fmt::print("[actions] item catalogue: {} zone files, {} enemies: {} weapons, {} blades, {} grips, "
             "{} shields, {} armour/accessories, {} gems\n",
             files, g_catalog->enemies, g_catalog->weapons.size(), g_catalog->blades.size(),
             g_catalog->grips.size(), g_catalog->shields.size(), g_catalog->armor.size(),
             g_catalog->gems.size());
  return *g_catalog;
}

// The bag must look like one before anything is written: every weapon's
// blade and grip slots hold parts that name the weapon back.
// At least one weapon (Ashley always has one in the field), and the ids
// present are in their categories' ranges.
bool inventoryLooksRight(const uint8_t *inv) {
  using vs::layout;
  int weapons = 0;
  for (int i = 0; i < 16; ++i) {
    const int b = inv[layout(vs::Blade).offset + i * 44];
    if (b > 95)
      return false;
  }
  for (int i = 0; i < 64; ++i) {
    const uint8_t *m = inv + layout(vs::Misc).offset + i * 4;
    const int id = m[0] | (m[1] << 8);
    if (id != 0 && (id < 323 || id > 511))
      return false;
  }
  for (int w = 0; w < 8; ++w) {
    const uint8_t *r = inv + layout(vs::Weapon).offset + w * 32;
    if (r[1] == 0)
      continue;
    ++weapons;
    if (r[0] != w + 1 || r[1] > 16 || r[2] == 0 || r[2] > 16)
      return false;
    const uint8_t *b = inv + layout(vs::Blade).offset + (r[1] - 1) * 44;
    const uint8_t *g = inv + layout(vs::Grip).offset + (r[2] - 1) * 16;
    if (b[0] == 0 || b[42] != w + 1 || (g[0] | (g[1] << 8)) == 0 || g[12] != w + 1)
      return false;
  }
  return weapons > 0;
}

void fillInventory(recomp_context *ctx, uint32_t now) {
  std::vector<uint8_t> inv(vs::kInventorySize), idx(vs::kIndicesSize);
  for (size_t i = 0; i < inv.size(); ++i)
    inv[i] = rd8(ctx, addrs().inventory + static_cast<uint32_t>(i));
  for (size_t i = 0; i < idx.size(); ++i)
    idx[i] = rd8(ctx, addrs().indices + static_cast<uint32_t>(i));
  if (!inventoryLooksRight(inv.data())) {
    fmt::print("[actions] vsync={} fill-inventory: the bag at 0x{:08X} doesn't look like "
               "vs_main_inventory; nothing written\n",
               now, addrs().inventory);
    return;
  }
  const vs::FillReport rep = vs::fillInventory(inv.data(), idx.data(), catalog(ctx));
  for (size_t i = 0; i < inv.size(); ++i)
    wr8(ctx, addrs().inventory + static_cast<uint32_t>(i), inv[i]);
  for (size_t i = 0; i < idx.size(); ++i)
    wr8(ctx, addrs().indices + static_cast<uint32_t>(i), idx[i]);
  // The loot screen's setKeyFlag: a key or sigil taken sets state flag
  // id + 438 (doors test it).
  for (int id : rep.newKeyItems)
    callGuest(ctx, addrs().fnSetStateFlag, static_cast<uint32_t>(id + 438), 1);
  static const char *kNames[] = {"weapons", "blades", "grips", "shields", "armor", "gems", "misc"};
  std::string counts, skipped, notes;
  for (int c = 0; c < vs::CategoryCount; ++c) {
    counts += fmt::format("{}{} {}->{}", c ? ", " : "", kNames[c], rep.before[c], rep.after[c]);
    if (rep.skipped[c])
      skipped += fmt::format("{}{} {}", skipped.empty() ? "" : ", ", kNames[c], rep.skipped[c]);
  }
  for (const auto &n : rep.notes)
    notes += (notes.empty() ? "" : ", ") + n;
  fmt::print("[actions] vsync={} fill-inventory: {}\n", now, counts);
  fmt::print("[actions]   misc: {}; key flags set: {}\n", notes, rep.newKeyItems.size());
  fmt::print("[actions]   left out (bag full): {}\n", skipped.empty() ? "nothing" : skipped);
}

std::string learnedSummary(recomp_context *ctx, const std::vector<int> &spells,
                           const std::vector<int> &abilities) {
  int arts = 0, ab = 0, sp = 0;
  for (int i = 0; i < kArtCount; ++i)
    arts += learned(ctx, kFirstArt + i);
  for (int id : abilities)
    ab += learned(ctx, id);
  for (int id : spells)
    sp += learned(ctx, id);
  return fmt::format("Break Arts {}/{}, abilities {}/{}, spells {}/{}", arts, kArtCount, ab,
                     abilities.size(), sp, spells.size());
}

// BATTLE's tables of the spells (four classes) and the chain/defense
// abilities the menus list.
void actionLists(recomp_context *ctx, std::vector<int> &spells, std::vector<int> &abilities) {
  for (int c = 0; c < 4; ++c) {
    const int n = rd8(ctx, addrs().spellCounts + c);
    const uint32_t p = rd32(ctx, addrs().spellIds + 4 * c);
    if (!isRam(p) || n > 32)
      continue;
    for (int i = 0; i < n; ++i)
      if (const int id = rd8(ctx, p + i); id && actionType(ctx, id) == 1)
        spells.push_back(id);
  }
  for (uint32_t t : {addrs().chainIds, addrs().defenseIds})
    for (int i = 0; i < 14; ++i)
      if (const int id = rd8(ctx, t + i); id && actionType(ctx, id) == 2)
        abilities.push_back(id);
}

void maxLevel(recomp_context *ctx, uint32_t now) {
  const uint32_t actor = rd32(ctx, addrs().actors);
  const uint32_t stats = isRam(actor) ? rd32(ctx, actor + 0x3C) : 0;
  if (!isRam(stats)) {
    fmt::print("[actions] vsync={} max-level: Ashley's stats aren't loaded\n", now);
    return;
  }
  // The Break Arts must be where they're expected: actions 184..223 are
  // type 3. A wrong table address would write somewhere else.
  for (int i = 0; i < kArtCount; ++i)
    if (actionType(ctx, kFirstArt + i) != 3) {
      fmt::print("[actions] vsync={} max-level: action {} at 0x{:08X} isn't a Break Art; "
                 "nothing written\n",
                 now, kFirstArt + i, addrs().actions + (kFirstArt + i) * kActionSize);
      return;
    }
  // vs_ActorStats: currentHP +0x18, maxHP +0x1A, currentMP +0x1C, maxMP
  // +0x1E, risk +0x20, strength/totalStrength +0x22/+0x24,
  // intelligence/total +0x26/+0x28, agility/total +0x2A/+0x2C.
  for (uint32_t off : {0x18u, 0x1Au, 0x1Cu, 0x1Eu, 0x22u, 0x24u, 0x26u, 0x28u, 0x2Au, 0x2Cu})
    wr16(ctx, stats + off, 999);
  wr16(ctx, stats + 0x20, 0);
  // vs_main_artsStatus: artsLearned[10] (4 = all four of a weapon type's
  // arts), kills.battleAbilitiesUnlocked (+0x20, 22 = every one). With
  // both at their maximum the game offers no more unlocks.
  for (int c = 0; c < 10; ++c)
    wr8(ctx, addrs().artsStatus + c, 4);
  wr16(ctx, addrs().artsStatus + 0x20, kAbilityCount);
  std::vector<int> spells, abilities;
  actionLists(ctx, spells, abilities);
  for (int i = 0; i < kArtCount; ++i)
    learn(ctx, kFirstArt + i);
  for (int id : abilities)
    learn(ctx, id);
  for (int id : spells)
    learn(ctx, id);
  fmt::print("[actions] vsync={} max-level: HP 999/999 MP 999/999 STR/INT/AGL 999 RISK 0; {}\n",
             now, learnedSummary(ctx, spells, abilities));
}

void report(recomp_context *ctx, uint32_t now) {
  std::vector<uint8_t> inv(vs::kInventorySize);
  for (size_t i = 0; i < inv.size(); ++i)
    inv[i] = rd8(ctx, addrs().inventory + static_cast<uint32_t>(i));
  std::vector<int> spells, abilities;
  actionLists(ctx, spells, abilities);
  const uint32_t actor = rd32(ctx, addrs().actors);
  const uint32_t stats = isRam(actor) ? rd32(ctx, actor + 0x3C) : 0;
  std::string st = "stats not loaded";
  if (isRam(stats))
    st = fmt::format("HP {}/{} MP {}/{} STR {} INT {} AGL {} RISK {}", rd16(ctx, stats + 0x18),
                     rd16(ctx, stats + 0x1A), rd16(ctx, stats + 0x1C), rd16(ctx, stats + 0x1E),
                     rd16(ctx, stats + 0x24), rd16(ctx, stats + 0x28), rd16(ctx, stats + 0x2C),
                     rd16(ctx, stats + 0x20));
  fmt::print("[actions] vsync={} report: bag {}{}\n", now, vs::describeInventory(inv.data()),
             inventoryLooksRight(inv.data()) ? "" : " (inconsistent!)");
  fmt::print("[actions]   {}; {}\n", st, learnedSummary(ctx, spells, abilities));
}

bool known(const std::string &a) {
  return a == "fill-inventory" || a == "max-level" || a == "report";
}

void queueList(const std::string &list, std::vector<std::string> &out) {
  size_t p = 0;
  while (p <= list.size()) {
    const size_t q = std::min(list.find(',', p), list.size());
    const std::string a = list.substr(p, q - p);
    if (known(a))
      out.push_back(a);
    else if (!a.empty())
      fmt::print(stderr, "[actions] unknown action '{}' (fill-inventory, max-level, report)\n", a);
    p = q + 1;
  }
}

} // namespace
} // namespace ps1::psyq

using namespace ps1::psyq;

// Per field frame (BATTLE's frame swap; called by vs_chest.cpp's hook).
void vs_actions_frame(recomp_context *ctx) {
  if (g_hasRequest.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> lock(g_requestMu);
    g_queue.insert(g_queue.end(), g_requests.begin(), g_requests.end());
    g_requests.clear();
    g_hasRequest.store(false, std::memory_order_relaxed);
  }
  if (g_queue.empty() || !recomp_flag("debug"))
    return;
  if (!addrs().ok) { // not ported to this release
    g_queue.clear();
    return;
  }
  if (!fieldIdle(ctx)) {
    g_idle = 0;
    return;
  }
  if (++g_idle < kSettleFrames)
    return;
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  // All queued actions at once: they don't wait on the game in between.
  for (const std::string &a : g_queue) {
    if (a == "fill-inventory")
      fillInventory(ctx, now);
    else if (a == "max-level")
      maxLevel(ctx, now);
    else
      report(ctx, now);
  }
  g_queue.clear();
  g_idle = 0;
}

void vs_actions_request(const std::string &action) {
  std::lock_guard<std::mutex> lock(g_requestMu);
  queueList(action, g_requests);
  g_hasRequest.store(true, std::memory_order_release);
  fmt::print("[actions] queued {} (debug menu)\n", action);
}

void psyq_register_actions() {
  if (const char *e = std::getenv("PS1_DEBUG_ACTIONS"); e && *e)
    queueList(e, g_queue);
}

// Save states: queued debug actions belonged to the replaced game state.
void vs_actions_cancel() {
  using namespace ps1::psyq;
  {
    std::lock_guard<std::mutex> lk(g_requestMu);
    g_requests.clear();
    g_hasRequest.store(false, std::memory_order_release);
  }
  g_queue.clear();
  g_idle = 0;
}
