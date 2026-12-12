#pragma once
// The Bestiary (user request 2026-12-12): a classic FF-style list of every
// enemy type in the game, each "????" until the player has used Analyze on
// one of that type, then its name, class, base stats and the game's own
// description.
//
// Where the data comes from (all read from the user's disc at runtime, never
// stored or shipped; layouts from rood-reverse, CC0):
//   SMALL/MON.BIN     the game's own enemy list (the Score menu's enemy
//                     encyclopaedia, MENU9): 150 records of 0x2C bytes,
//                     {zudIndex s16, classId s16, killFlagsOffset s16,
//                     killFlagsCount s16, 8 zero bytes, name[28]}, 78 in use,
//                     then a u16 offset table of descriptions (game text).
//                     One record covers the enemy subtypes
//                     [killFlagsOffset, killFlagsOffset + killFlagsCount):
//                     the same creature placed in different zones.
//   MAP/ZONEnnn.ZND   every zone's enemy templates (vs_CharInitData, 0x464
//                     bytes): subType u16 at 0, class in bits 5-7 of byte 3,
//                     name[24] at 4, HP/MP s16 at 0x1C/0x1E, STR/INT/AGL u8
//                     at 0x20/0x21/0x22. One subtype has the same stats in
//                     every zone it appears in (checked over the whole USA
//                     disc: 168 subtypes, none differ). The game adds -10..+10
//                     to each when it spawns some enemies, so the Bestiary
//                     shows these as base stats.
//
// Which entries are revealed is a 288-bit set indexed by enemy subtype
// (BestiaryBits), kept in the game's own save (see bestiary_host.h).
//
// Pure parsing, logic and drawing, no SDL or guest RAM: unit-tested in
// test_bestiary.cpp.

#include "runtime/ui/menu.h"

#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ps1::ui {

/// Enemy subtypes the reveal set covers (ZND subtypes go up to 268).
constexpr int kBestiarySubtypes = 288;
using BestiaryBits = std::bitset<kBestiarySubtypes>;

/// Game text (bytes, no terminator needed) to UTF-8.
using GameTextDecoder = std::function<std::string(const uint8_t *, size_t)>;

/// One subtype's base stats, from its zone-file template.
struct EnemyBase {
  int hp = 0, mp = 0, str = 0, intel = 0, agl = 0;
  int enemyClass = 0; // 0 human, 1 beast, 2 undead, 3 phantom, 4 dragon, 5 evil
  std::string name;
};

/// One Bestiary entry (a MON.BIN record).
struct BestiaryEntry {
  std::string name, description;
  int classId = 0;
  int firstSubtype = 0, subtypeCount = 0;
};

struct BestiaryCatalog {
  std::vector<BestiaryEntry> entries; // the game's own order: No. 1..
  std::map<int, EnemyBase> bases;     // subtype -> base stats
  bool loaded() const { return !entries.empty(); }
  /// The entry whose subtypes include `subtype`, or -1.
  int entryOf(int subtype) const;
};

/// Parses MON.BIN into `out.entries` (records with a subtype range only).
/// False when it doesn't look like one.
bool parseMonBin(const std::vector<uint8_t> &mon, const GameTextDecoder &decode,
                 BestiaryCatalog &out);
/// Adds a zone file's enemy templates to `out.bases` (the first seen wins).
/// Returns the number of templates read.
int addZndBases(const std::vector<uint8_t> &znd, const GameTextDecoder &decode,
                BestiaryCatalog &out);

/// The entry's number as the Bestiary list shows it: "07/78" (index 6 of
/// 78; three digits from 100 entries).
std::string entryNumberText(int index, int total);

/// True when any of the entry's subtypes is in `bits`.
bool entryRevealed(const BestiaryEntry &e, const BestiaryBits &bits);
/// Entries revealed.
int revealedCount(const BestiaryCatalog &cat, const BestiaryBits &bits);

/// The base stats an entry shows: over its revealed subtypes, each value's
/// lowest and highest (equal when the variants agree). `any` false when none
/// of its revealed subtypes has a template.
struct StatRange {
  int lo = 0, hi = 0;
};
struct EntryStats {
  bool any = false;
  StatRange hp, mp, str, intel, agl;
  int enemyClass = -1;
};
EntryStats entryStats(const BestiaryCatalog &cat, const BestiaryEntry &e,
                      const BestiaryBits &bits);
/// "120" or "120-150".
std::string statRangeText(const StatRange &r);

/// The tr() id of an enemy class's name ("second_screen.classes.human").
const char *enemyClassId(int enemyClass);

/// The Bestiary screen, opened from the COMMAND menu's BESTIARY row with the
/// game paused: the list on the left (No., name or ????), the highlighted
/// entry's details on the right. Up/Down move, Left/Right and L1/R1 page,
/// Back (or Confirm on nothing) closes.
class BestiaryMenu {
public:
  BestiaryMenu(const BestiaryCatalog &cat, BestiaryBits bits);
  void handle(Action a);
  bool finished() const { return finished_; }
  int cursor() const { return cursor_; }
  int top() const { return top_; }
  /// Draws the screen over `c` (whatever is there: the paused game).
  void draw(Canvas &c) const;
  static constexpr int kRows = 17;

private:
  void move(int delta);
  const BestiaryCatalog &cat_;
  BestiaryBits bits_;
  int cursor_ = 0, top_ = 0;
  bool finished_ = false;
};

} // namespace ps1::ui
