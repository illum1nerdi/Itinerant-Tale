#pragma once
// Vagrant Story items for the debug "Fill inventory" action (ROADMAP "Debug
// tools"; guest side in src/psyq/vs_actions.cpp, notes in
// docs/notes/debug-actions.md). Layouts from rood-reverse (CC0) names; the
// item records themselves are read from the user's disc at runtime, never
// stored.
//
// Where real item records come from: every zone file (MAP/ZONEnnn.ZND) holds
// its enemies' vs_CharInitData (ZndHeader.enemiesOffset at +8: count, count
// vs_CdFile, then count records of 0x464 bytes). Each carries the enemy's
// weapon (blade, grip, three gems, material, name), shield (+ three gems),
// accessory and six limbs' armour, as vs_UiEquipment (0x30 bytes). An enemy
// drop turns those into inventory records with BATTLE's
// vs_battle_copyUi{Blade,Grip,Gem}Stats / copyUiEquipmentStats, and the loot
// screen copies them into the bag with MAINMENU vs_mainMenu_copyItem. The
// functions here do the same field for field.
//
// vs_Inventory (vs_main_inventory, 0xF00 bytes): weapons[8] (32 B) at 0,
// shields[8] (48 B) at 0x100, blades[16] (44 B) at 0x280, grips[16] (16 B)
// at 0x540, armor[16] (40 B) at 0x640, gems[48] (28 B) at 0x8C0, misc[64]
// (4 B) at 0xE00. vs_InventoryIndices (vs_main_inventoryIndices, 0xB0 bytes):
// the menus' display order, 1-based slot numbers per category: weapons[8],
// blades[16], grips[16], shields[8], armor[16], gems[48], misc[64].

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ps1::debug::vs {

constexpr size_t kInventorySize = 0xF00;
constexpr size_t kIndicesSize = 0xB0;

/// Item categories, in vs_itemCategories order (also the indices' order).
enum ItemCategory { Weapon, Blade, Grip, Shield, Armor, Gem, Misc, CategoryCount };

struct CategoryLayout {
  uint32_t offset;  // in vs_Inventory
  uint32_t size;    // one record
  int capacity;     // the bag's slots
  uint32_t indices; // offset in vs_InventoryIndices
};
const CategoryLayout &layout(ItemCategory c);

/// An item's id as getItemId reads it (0: the slot is empty). A weapon's is
/// its blade slot; a shield's its base id.
int slotItemId(ItemCategory c, const uint8_t *record);

/// Real item records found on the disc, one per item id (the first seen).
struct ItemCatalog {
  std::vector<std::array<uint8_t, 0x10C>> weapons; // vs_WeaponIntermediate
  std::vector<std::array<uint8_t, 0xC4>> shields;  // vs_ShieldIntermediate
  // vs_UiEquipment; for blades and armour the material byte (+0x13) holds
  // the intermediate's material, as applyWeaponStats / applyArmorStats set it.
  std::vector<std::array<uint8_t, 0x30>> armor, blades, grips, gems;
  int enemies = 0; // records read
};

/// Adds a ZND file's enemy equipment to the catalogue.
void addZndItems(const std::vector<uint8_t> &znd, ItemCatalog &cat);

/// vs_UiEquipment -> inventory record, as the game's copy functions do
/// (material: the UiEquipment's own +0x13).
std::array<uint8_t, 44> bladeFromUi(const uint8_t *ui);
std::array<uint8_t, 16> gripFromUi(const uint8_t *ui);
std::array<uint8_t, 28> gemFromUi(const uint8_t *ui);
std::array<uint8_t, 40> armorFromUi(const uint8_t *ui);

/// Misc item ids, by kind (USA): consumables 323-356, grimoires (the named
/// ones in 386-456), keys 458-465, sigils 466-489. Ids above 457 are the ones
/// the loot screen also records as a state flag (id + 438) when taken.
std::vector<int> miscIds(const std::string &kind);

/// What fillInventory did.
struct FillReport {
  int before[CategoryCount] = {}, after[CategoryCount] = {};
  int catalogue[CategoryCount] = {};       // distinct ids available
  int skipped[CategoryCount] = {};         // distinct ids left out (bag full)
  std::vector<int> newKeyItems;            // misc ids > 457 added (flags to set)
  std::vector<std::string> notes;          // e.g. "grimoires: 0 of 50 (bag full)"
};

/// Fills the bag's free slots from the catalogue: weapons (whole, with their
/// blade, grip and gems; one per blade type first), then loose blades,
/// grips, shields (with gems), armour and accessories (one per kind first),
/// gems; then misc: keys, sigils, consumables (99 each), grimoires, as long
/// as slots last. Items already in the bag are kept and not added twice.
/// `inv` is a vs_Inventory image, `idx` a vs_InventoryIndices image.
FillReport fillInventory(uint8_t *inv, uint8_t *idx, const ItemCatalog &cat);

/// One line per category: "weapons 8/8 blades 16/16 ...".
std::string describeInventory(const uint8_t *inv);

} // namespace ps1::debug::vs
