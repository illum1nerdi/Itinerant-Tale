#pragma once
// The host side of the Bestiary (runtime/ui/bestiary.h): the enemy list from
// the disc, Analyze noticed in guest RAM, and where revealed entries are kept.
//
// Analyze: the game sets vs_ActorStats.isAnalyzed (bit 1 of byte 0x956) on
// the target when the spell works (BATTLE func_80083D7C). Once per VBlank the
// game thread looks at the 16 battle actors and marks every enemy subtype
// whose actor has that bit.
//
// Kept in the game's own save: vs_main_scoredata.enemyKillFlags is 26 words
// (0x8005FF3C, USA), but the game only ever uses words 0-7 (updateEnemyKills
// sets bit `subType` for subtypes below 256; MENU9's encyclopaedia reads
// MON.BIN ranges that all end by 255). Words 8-16 hold the Bestiary's 288
// subtype bits. The whole of vs_main_scoredata is written to every save and
// read back on load (packageGameSaveData / applyLoadedSaveFile), so revealed
// entries go wherever the save goes (cards, the 50-slot list, save states),
// and a new game starts with none, as the game zeroes the score data. A save
// played on a real PS1 keeps the bits untouched.
//
// USA only (the addresses are the base release's); elsewhere the BESTIARY
// row isn't added and the second screen's Bestiary page shows no enemies.

#include "runtime/ui/bestiary.h"
#include "runtime/ui/second_screen.h"

#include <atomic>
#include <vector>

namespace ps1 {
class Memory;
namespace cdrom {
class VirtualFs;
}
} // namespace ps1

namespace ps1::host {

class Bestiary {
public:
  /// Game thread, once per VBlank: the first time a game is running, reads
  /// MON.BIN and every zone file's enemy templates; then marks the subtypes
  /// of Analyzed enemies in the save's spare score words.
  void gameTick(cdrom::VirtualFs *fs, Memory &mem);

  /// The enemy list, or null until it has been read (any thread).
  const ui::BestiaryCatalog *catalog() const {
    return ready_.load(std::memory_order_acquire) ? &cat_ : nullptr;
  }

  /// The revealed subtypes, from guest RAM.
  static ui::BestiaryBits readBits(const Memory &mem);
  /// The enemies in the current room, one per kind (main thread; plain reads).
  std::vector<ui::RoomEnemy> roomEnemies(const Memory &mem) const;

private:
  std::atomic<bool> ready_{false};
  bool tried_ = false;
  ui::BestiaryCatalog cat_;
};

} // namespace ps1::host
