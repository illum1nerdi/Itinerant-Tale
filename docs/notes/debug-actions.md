# Debug actions: Fill inventory, Max level (and zone labels)

ROADMAP "Debug tools". Code: `ps1recomp/ps1Runtime/src/psyq/vs_actions.cpp`
(guest side), `src/debug/vs_items.cpp` (item records, unit-tested in
`ps1Test/runtime/test_vs_items.cpp`), the debug menu's Actions page
(`src/ui/debug_menu.cpp`). Names are rood-reverse's (CC0); addresses are
USA. Item records are read from the user's disc at runtime, never stored.

## Use

Debug mode only (`--debug` / `PS1_DEBUG=1`).

- `PS1_DEBUG_ACTIONS=fill-inventory,max-level[,report]`, or the debug menu's
  Actions page (third page: Cheats, Warp, Actions, Info; Confirm runs the
  row and closes the menu).
- An action waits until the field is idle for 30 frames (as a warp does:
  `D_800F196C` == 1, no menu, no screen transition, no ZND/MPD loading) and
  runs at BATTLE's frame swap, between two game frames.
- Log lines: `[actions] vsync=N fill-inventory: weapons 1->8, ...`, the misc
  kinds added (`keys 8/8, sigils 24/24, consumables 32/34, grimoires 0/50`),
  what was left out; `[actions] vsync=N max-level: ... Break Arts 40/40,
  abilities 28/28, spells 50/50`; `report` logs the bag's counts and the
  stats/learned totals without changing anything.

## Fill inventory

The bag (`vs_main_inventory`, 0x80060168, 0xF00 bytes) holds weapons 8,
blades 16, grips 16, shields 8, armour (and accessories) 16, gems 48, misc
64. The game has about 90 blades, 30 grips, 16 shields, 110 armour pieces
and accessories, 60 gems and 116 misc items (34 consumables, 50 grimoires,
8 keys, 24 sigils), so the bag can't take everything. What it does:

1. Weapons, whole (blade + grip + gems + name), one per blade type first,
   until the 8 weapon slots are full.
2. Loose blades (one per type first), grips, shields with their gems,
   armour and accessories (one per kind first), loose gems, each to its
   capacity. Items already in the bag are kept and not added twice.
3. Misc, while the 64 slots last: all keys and sigils (with the state flag
   the loot screen sets when one is taken: `vs_battle_setStateFlag(id +
   438, 1)`, BATTLE 0x800BEC14), then consumables as stacks of 99, then
   grimoires. From the Wine Cellar save that is 32 of 34 consumables and no
   grimoires (Max level learns every spell anyway). Those key flags stay
   in any save made afterwards, so scripted key events may be skipped (fine
   for a debug tool).

Where real records come from: each `MAP/ZONEnnn.ZND` holds its enemies'
`vs_CharInitData` (0x464 bytes each; `ZndHeader.enemiesOffset` at +8 → count,
count `vs_CdFile`, then the records). Each has the enemy's weapon
(`vs_WeaponIntermediate` at +0x34: blade, grip, gems[3] as `vs_UiEquipment`
0x30 each, material +0xF0, name[24] +0xF4), shield (`vs_ShieldIntermediate`
at +0x140: base, gems[3], material +0xC0), accessory (+0x204) and six limbs
(`LimbInit` 0x5C at +0x238, `ArmorIntermediate` at +0x20, material +0x30).
All 256 zone files give 455 enemies: 71 weapons, 71 blades, 26 grips, 11
shields, 75 armour/accessories, 39 gems (distinct ids).

The conversion is the drop path's: `vs_battle_applyWeaponStats` /
`applyArmorStats` (the intermediate's material into the UiEquipment), then
`vs_battle_copyUiBladeStats` / `copyUiGripStats` / `copyUiGemStats` /
`copyUiEquipmentStats` (BATTLE 0x8006B57C..) field for field; the slot
bookkeeping is `vs_mainMenu_copyItem` (MAINMENU 0x800FEB94) plus the loot
screen's `copyShieldToInventory` (`base.limb` = slot).

### Record layouts (`vs_Inventory`)

| category | offset | size | fields |
|---|---|---|---|
| weapons[8] | 0x000 | 32 | index, blade (slot), grip (slot), isEquipped, gems[4] (slots), name[24] |
| shields[8] | 0x100 | 48 | index, isEquipped, unk2 u16, base (armour record), gems[4] (slots) at +0x2C |
| blades[16] | 0x280 | 44 | id, subId, wepId, category, maxDp, maxPp, currentDp, currentPp, str, int, agl, cost, damageType:2/costType:3, unk11, unk12 u16, range[4], classes[8] +0x18, affinities[8] +0x20, material u16 +0x28, assembledWeaponIndex +0x2A, index +0x2B |
| grips[16] | 0x540 | 16 | id u16, subId, category, gemSlots, str, int, agl, types[4], assembledWeaponIndex u16 +0xC, index u16 +0xE |
| armor[16] | 0x640 | 40 | id, subId, wepId, category, maxDp, maxPp, currentDp, currentPp, gemSlots, str, int, agl, types[4] +0x10, classes[8] +0x14, affinities[8] +0x1C, material u16 +0x24, limb +0x26 (equipped on), index +0x27 |
| gems[48] | 0x8C0 | 28 | id u16, subId, unk3, gemEffects, str, int, agl, classes[8], affinities[8], setItemIndex u16 +0x18 (weapon slot, or shield slot \| 0x80), index s16 +0x1A |
| misc[64] | 0xE00 | 4 | id u16, count, index |

Slots and the index fields are 1-based; 0 is "none". A slot is empty when
its id is 0 (a weapon's: its blade slot; a shield's: `base.id`).

`vs_main_inventoryIndices` (0x800619D8, 0xB0 bytes) is the menus' display
order: 1-based slot numbers per category (weapons[8] +0, blades[16] +0x08,
grips[16] +0x18, shields[8] +0x28, armor[16] +0x30, gems[48] +0x40, misc[64]
+0x70). MAINMENU `setItemIndex` (0x800FE848) appends a slot at the first 0;
`vs_mainMenu_inventoryIndices` (0x801022A8) points at the seven lists, and
`vs_mainMenu_inventoryItemCapacities` (0x801022A0) holds 8, 16, 16, 8, 16,
48, 64.

Item id ranges (ITEMNAME.BIN order): blades 1-95, grips 96-126, shields
127-142, armour 143-223, accessories 224-255, gems 256-322, misc 323-511
(consumables 323-356, grimoires the named ones in 386-456, keys 458-465,
sigils 466-489).

## Max level

- `vs_ActorStats` (via `vs_battle_actors[0]`, 0x800F1928, → `stats` +0x3C):
  currentHP +0x18 / maxHP +0x1A, currentMP +0x1C / maxMP +0x1E, risk +0x20,
  strength / totalStrength +0x22 / +0x24, intelligence +0x26 / +0x28,
  agility +0x2A / +0x2C. All set to 999 (RISK 0): the cap the game's own
  code uses (MENUF `raiseMaxStrength`, the Elixirs). The save keeps them via
  `vs_main_characterSnapshot` (`vs_main_captureSaveState`).
- `vs_main_actions[256]` (0x8004B9DC, 0x34 bytes each; SLUS file offset
  0x3C1DC): `type` = byte 2 bits 1-3 (1 spell, 2 ability, 3 Break Art),
  `unlocked` = byte 13 bit 7. The save packs the `unlocked` bits into
  `vs_main_actionsLearned[32]` (0x8005FFB8, MSB first) and INITBTL unpacks
  them on load.
- Break Arts: actions 184-223 (`184 + (weaponType - 1) * 4 + n`), and
  `vs_main_artsStatus.artsLearned[10]` (0x80060040; 4 = all four of a type).
- Battle Abilities: the ids in BATTLE `vs_battle_chainAbilityOffsets[14]`
  (0x800EBDBC) and `vs_battle_defenseAbilityOffsets[14]` (0x800EBDCC), and
  `vs_main_artsStatus.kills.battleAbilitiesUnlocked` (+0x20, u16) = 22 (the
  game offers no more once it is 22).
- Spells: BATTLE `spellClassCounts[4]` (0x800EBDA8) and `spellIds[4]`
  (0x800EBDAC, pointers to the warlock/shaman/sorcerer/enchanter id lists,
  e.g. `vs_battle_warlockSpellIds` 0x800EBD70). Grimoires unlock the same
  ids (MAINMENU `vs_mainMenu_miscItemToActionMap`, misc id - 323).
- `vs_main_artsStatus` (0x80060040): artsLearned[12], kills
  {weaponCategories[10] u16 +0x0C, battleAbilitiesUnlocked +0x20, total
  +0x22}. Neighbours: `vs_main_mapStatus` 0x8005FFD8, `vs_main_settings`
  0x80060020, `vs_main_characterSnapshot` 0x80060068.

Checks before writing: the bag must look like one (each weapon's blade and
grip slots name the weapon back), and actions 184-223 must all be type 3;
otherwise nothing is written and the log says so.

## Zone labels (Warp page)

The map screen titles an area from MENU5.PRG's `mapNames` string table
(rood-reverse splat: file offset 0x5BFC; 32 u16 offsets, in u16 units from
the table's start, by scene id = the `SCENnnn.ARM` number). The Warp page
reads it from the disc once and labels each zone with its first room's
scene's area ("Zone 40  Snowfly Forest  (+25)"); a zone without one (scene
18 has no title) keeps its first named room.
