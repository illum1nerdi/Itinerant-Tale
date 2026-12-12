// The host side of the Bestiary: see bestiary_host.h.

#include "bestiary_host.h"

#include "runtime/cdrom/virtual_fs.h"
#include "runtime/debug/vs_rooms.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/release.h"

#include <fmt/format.h>

#include <algorithm>
#include <chrono>

namespace ps1::host {

namespace {

// --- Game addresses (USA; rood-reverse names) ---------------------------------
constexpr uint32_t kActors = 0x800F1928;    // vs_battle_actors[16]
constexpr int kActorCount = 16;
// vs_main_scoredata (0x8005FEA0, updateEnemyKills) .enemyKillFlags at +0x9C;
// the Bestiary's bits start at its word 8.
constexpr uint32_t kBestiaryBits = 0x8005FEA0 + 0x9C + 8 * 4;
// Actor: subType u16 +0x1A, role u16 +0x1C, stats +0x3C.
constexpr uint32_t kActorSubtype = 0x1A, kActorRole = 0x1C, kActorStats = 0x3C;
constexpr uint16_t kRoleEngaged = 4, kRoleDisengaged = 8;
// vs_ActorStats: name[24], HP +0x18/+0x1A, MP +0x1C/+0x1E, total STR/INT/AGL
// +0x24/+0x28/+0x2C, enemyClass bits 0-2 of +0x37, isAnalyzed bit 1 of +0x956.
constexpr uint32_t kStatsAnalyzed = 0x956;

bool isRam(uint32_t a) { return (a & 0x1FFFFFFFu) < 0x200000u && a >= 0x80000000u; }

// Game text through the active text pack (if it translates it), to UTF-8.
std::string decodeGame(const uint8_t *p, size_t n) {
  std::vector<uint8_t> tr;
  if (vs_text_translate(p, n, tr) && !tr.empty())
    return debug::vs::decodeText(tr.data(), tr.size());
  return debug::vs::decodeText(p, n);
}

// The actor in slot i and its stats, when both look real.
bool actorAt(const Memory &mem, int i, uint32_t &actor, uint32_t &stats) {
  actor = mem.read32(kActors + 4 * static_cast<uint32_t>(i));
  if (!isRam(actor) || !isRam(actor + 0x50))
    return false;
  stats = mem.read32(actor + kActorStats);
  return isRam(stats) && isRam(stats + 0x960);
}

bool inGame(const Memory &mem) {
  uint32_t a, s;
  if (!actorAt(mem, 0, a, s))
    return false;
  const int hpMax = static_cast<int16_t>(mem.read16(s + 0x1A));
  return hpMax > 0 && hpMax <= 999;
}

} // namespace

ui::BestiaryBits Bestiary::readBits(const Memory &mem) {
  ui::BestiaryBits b;
  if (!release::isBase())
    return b;
  for (int w = 0; w < ui::kBestiarySubtypes / 32; ++w) {
    const uint32_t v = mem.read32(kBestiaryBits + 4 * static_cast<uint32_t>(w));
    for (int k = 0; k < 32; ++k)
      if ((v >> k) & 1)
        b.set(static_cast<size_t>(w * 32 + k));
  }
  return b;
}

void Bestiary::gameTick(cdrom::VirtualFs *fs, Memory &mem) {
  if (!release::isBase() || !inGame(mem))
    return;
  if (!tried_ && fs) {
    tried_ = true;
    const auto t0 = std::chrono::steady_clock::now();
    if (auto mon = fs->readFile("SMALL/MON.BIN"))
      ui::parseMonBin(*mon, decodeGame, cat_);
    int zones = 0, templates = 0;
    for (int z = 0; z < 256; ++z)
      if (auto znd = fs->readFile(fmt::format("MAP/ZONE{:03}.ZND", z))) {
        templates += ui::addZndBases(*znd, decodeGame, cat_);
        ++zones;
      }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    fmt::print("[bestiary] {} entries from MON.BIN, {} subtypes from {} zone files ({} "
               "templates) in {} ms; {} revealed\n",
               cat_.entries.size(), cat_.bases.size(), zones, templates, ms,
               ui::revealedCount(cat_, readBits(mem)));
    ready_.store(true, std::memory_order_release);
  }
  // Analyzed enemies: mark their subtypes.
  for (int i = 1; i < kActorCount; ++i) {
    uint32_t actor, stats;
    if (!actorAt(mem, i, actor, stats) || !(mem.read8(stats + kStatsAnalyzed) & 2))
      continue;
    const uint16_t role = mem.read16(actor + kActorRole);
    if (role != kRoleEngaged && role != kRoleDisengaged)
      continue;
    const int subtype = mem.read16(actor + kActorSubtype);
    if (subtype >= ui::kBestiarySubtypes)
      continue;
    const uint32_t word = kBestiaryBits + 4 * static_cast<uint32_t>(subtype / 32);
    const uint32_t bit = 1u << (subtype % 32), v = mem.read32(word);
    if (v & bit)
      continue;
    mem.write32(word, v | bit);
    const int entry = cat_.entryOf(subtype);
    uint8_t name[24];
    for (uint32_t k = 0; k < 24; ++k)
      name[k] = mem.read8(stats + k);
    fmt::print("[bestiary] analyzed '{}' (subtype {}, entry {}): revealed\n",
               debug::vs::decodeText(name, sizeof name), subtype,
               entry >= 0 ? entry + 1 : -1);
  }
}

std::vector<ui::RoomEnemy> Bestiary::roomEnemies(const Memory &mem) const {
  std::vector<ui::RoomEnemy> out;
  if (!release::isBase() || !inGame(mem))
    return out;
  const ui::BestiaryCatalog *cat = catalog();
  const ui::BestiaryBits bits = readBits(mem);
  std::vector<int> seen; // entry, or 1000 + subtype when it has none
  for (int i = 1; i < kActorCount; ++i) {
    uint32_t actor, stats;
    if (!actorAt(mem, i, actor, stats))
      continue;
    const uint16_t role = mem.read16(actor + kActorRole);
    if (role != kRoleEngaged && role != kRoleDisengaged)
      continue;
    const int hp = static_cast<int16_t>(mem.read16(stats + 0x18));
    const int hpMax = static_cast<int16_t>(mem.read16(stats + 0x1A));
    if (hp <= 0 || hpMax <= 0 || hpMax > 999)
      continue; // defeated, or not filled in
    const int subtype = mem.read16(actor + kActorSubtype);
    const int entry = cat ? cat->entryOf(subtype) : -1;
    const int key = entry >= 0 ? entry : 1000 + subtype;
    if (std::find(seen.begin(), seen.end(), key) != seen.end())
      continue;
    seen.push_back(key);
    ui::RoomEnemy e;
    uint8_t name[24];
    for (uint32_t k = 0; k < 24; ++k)
      name[k] = mem.read8(stats + k);
    e.name = decodeGame(name, sizeof name);
    if (cat && entry >= 0) {
      e.entry = entry;
      if (e.name.empty())
        e.name = cat->entries[static_cast<size_t>(entry)].name;
      e.description = cat->entries[static_cast<size_t>(entry)].description;
    }
    e.revealed = (subtype < ui::kBestiarySubtypes && bits.test(static_cast<size_t>(subtype))) ||
                 (cat && entry >= 0 && ui::entryRevealed(cat->entries[static_cast<size_t>(entry)], bits)) ||
                 (mem.read8(stats + kStatsAnalyzed) & 2);
    e.enemyClass = mem.read8(stats + 0x37) & 7;
    e.hp = hp, e.hpMax = hpMax;
    e.mp = static_cast<int16_t>(mem.read16(stats + 0x1C));
    e.mpMax = static_cast<int16_t>(mem.read16(stats + 0x1E));
    e.str = mem.read16(stats + 0x24);
    e.intel = mem.read16(stats + 0x28);
    e.agl = mem.read16(stats + 0x2C);
    out.push_back(std::move(e));
  }
  return out;
}

} // namespace ps1::host
