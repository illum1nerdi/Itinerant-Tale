// Vagrant Story: the instant storage chest (ROADMAP "Instant storage chest").
//
// How the original opens a Container (MENU7 vs_menu7_saveContainerMenu,
// 0x80109778; names and layouts from rood-reverse, CC0):
//   state 0/1  "Check container?" Yes/No.
//   state 2    load the card support data (initMemcard). If the settings say
//              the container is empty, use an empty one; otherwise
//   state 3-6  find the *current save* on the cards (the file whose identity
//              matches vs_main_settings: slotState, key, cumulativeSaveCount,
//              saveFileGeneration), read and decode it. Its containerData is
//              the chest. Not found: "the container will be emptied" prompt.
//   state 7    hand inventory + container to MENUD (the transfer screen).
//   state 9    back from MENUD. Triangle: undo every transfer. Cross: "Save
//              the changes?" prompt. END TRANSFER: on to
//   state 10/11 the full SAVE screen (slot, file, overwrite). The container
//              exists only on the card, so the transfer is kept only if the
//              whole game is saved with it; leaving the save screen undoes it.
//
// Instant mode (flag "instantchest", on unless [game] storage_chest =
// "classic" or PS1_CHEST=classic) keeps that data flow and drops the screens:
//   state 0    no prompt: the hook does state 0 and the "Yes" branch itself.
//   state 3    the hook reads the current save straight from the card image
//              (no "Accessing memory card" screen). Not found: the original
//              error/prompt path runs.
//   state 9    Cross and Triangle both commit like END TRANSFER (user
//              decision: every chest close saves; no silent undo).
//   state 11   the hook saves the whole game to the current save file with the
//              game's own packageGameSaveData, written straight to the card.
//              No current save, or a failed write: the original SAVE screen.
//
// Extending the capacity later (a "Modern" doubled chest with a port-side
// sidecar): ChestStore below is where the card's 0x3C00-byte container is
// read and written; a sidecar would be loaded/saved beside it, keyed by the
// same save identity.

#include "runtime/bios/card_fs.h"
#include "runtime/cpu_context.h"
#include "runtime/gpu/gpu.h"
#include "runtime/input/input.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/state_io.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/psyq/vs_guest.h"
#include "runtime/psyq/vs_savelist.h"
#include "runtime/release.h"
#include "runtime/ui/strings.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace ps1::psyq {
namespace {
using namespace guest;

// --- Game addresses (USA). MENU7 lives at 0x80102800. -----------------------
uint32_t kSettings = 0x80060020;        // vs_main_settings (0x20 bytes)
uint32_t kDoorEntered = 0x8006169D;     // vs_main_stateFlags.doorEntered
uint32_t kMenuState = 0x800F51C0;       // vs_battle_menuState.currentMenu
uint32_t kMenuReturn = 0x800F51C1;           //   .returnState (kMenuState + 1)
uint32_t kContainerFlags = 0x800F4EA0;  // 0x400: menu 7 is the container
uint32_t kEmptyBackup = 0x80102578;     // vs_mainMenu_containerEmptyBackup
uint32_t kInvStorage = 0x8010245C;      // vs_menu_inventoryStorage (ptr)
constexpr uint32_t kInvStorageSize = 0x14730;
uint32_t kMcImageBuf = 0x8010ADF0;      // MENU7 mcImageBuf (ptr)
uint32_t kSaveSlotInfo = 0x8010AE40;    // MENU7 saveSlotInfo (ptr)
uint32_t kContainerText = 0x8010A9D8;   // MENU7 "Container" string

uint32_t fnPlaySfx10 = 0x800C02D8;
uint32_t fnAllocHeapR = 0x80043E3C;
uint32_t fnMemzero = 0x800CCC1C;
uint32_t fnPopulateBaseStats = 0x800FBD80;
uint32_t fnInitInfoTextBox = 0x800C8E04;
uint32_t fnInitMemcard = 0x801043C4;
uint32_t fnBackgroundFade = 0x800FFB68;
uint32_t fnSetMenuCommand = 0x800FFA88;
uint32_t fnSetMenuItem = 0x800C8E5C;
uint32_t fnPackageGameSaveData = 0x801037E8;
// Test aid only (PS1_DEBUG_CHEST).
uint32_t fnExamine = 0x800743E0;      // BATTLE: open the examined object
uint32_t kExamineObject = 0x800F1910; // D_800F1910.unk0
uint32_t kBattleMode = 0x800F196C;    // D_800F196C: 1 = free to move, 9 = examining
uint32_t kZndCdFile = 0x800F18A0;     // zoneContext.zndCdFile (loading)
uint32_t kMpdCdFile = 0x800F18D8;     // zoneContext.mpdCdFile (loading)
uint32_t kTransition = 0x800F1A48;    // vs_battle_screenTransitionStep
constexpr int kDebugSettleFrames = 30;          // field idle this long before a debug open
constexpr uint32_t kFakeObject = 0x8000FF00;

// --- Save file layout (vs_Savedata, 0x5C00 bytes in a 3-block card file). ---
constexpr uint32_t kSaveSize = 0x5C00;
constexpr uint32_t kSaveBlocks = kSaveSize / 0x100; // 92 checksummed 256-byte blocks
constexpr uint32_t kInfo = 0x180;                   // vs_SaveInfoFrame (0x80 bytes)
constexpr uint32_t kInfoSize = 0x80;
constexpr uint32_t kChecksums = kInfo + 0x24;
constexpr uint32_t kContainerOff = 0x1DE0;          // vs_Savedata.containerData
constexpr uint32_t kContainerSize = 0x3C00;         // vs_ContainerData
constexpr uint32_t kSaveVersion = 0x20000107;

enum : uint8_t {
  stInit = 0,
  stFindSave = 3,
  stLoadSave = 7,
  stBackFromMenu = 9,
  stSaveMenu = 11,
  stDone = 14,
};

bool g_saveTried = false;
bool g_findTried = false;   // ... and the silent card read   // this chest visit already tried the silent save
// PS1_DEBUG_CHEST=<vsync>[,<vsync>...]: open a chest at each (test aid).
std::vector<uint32_t> g_debugOpenAt;
int g_debugIdle = 0; // field frames in a row the field has been idle

// ram/rd*/wr*/callGuest: runtime/psyq/vs_guest.h.

// The save format's key stream (rood-reverse memcard.h "decode").
void decode(uint32_t key, uint8_t *p, size_t n) {
  for (; n; --n) {
    key *= 0x19660D;
    *p++ -= static_cast<uint8_t>(key >> 24);
  }
}

// Per-256-byte-block XOR checksums; block 1 (the info frame) must XOR to 0.
bool checksumsOk(const uint8_t *d, uint32_t blocks) {
  for (uint32_t i = 0; i < blocks; ++i) {
    if (i == 1)
      continue;
    uint8_t x = 0;
    for (int j = 0; j < 256; ++j)
      x ^= d[i * 256 + j];
    if (x != d[kChecksums + i])
      return false;
  }
  uint8_t x = 0;
  for (int j = 0; j < 256; ++j)
    x ^= d[0x100 + j];
  return x == 0;
}

struct Identity {
  uint32_t slotState, key, generation;
  uint16_t cumulativeSaveCount;
};

Identity settingsIdentity(recomp_context *ctx) {
  return {rd32(ctx, kSettings + 4), rd32(ctx, kSettings + 0x14), rd32(ctx, kSettings + 0x1C),
          rd16(ctx, kSettings + 0x18)};
}

// --- ChestStore: the card side. ---------------------------------------------
struct SaveRef {
  int slot = 0; // card 0/1 (with the 50-slot list: card file 0..9)
  int file = 0; // 1..5 ("<prefix>VAG<file>")
};

// The card file name's prefix, as the release's own game writes it: region
// letter + serial ("BASLUS-01040", "BESLES-02754", ...). The Japanese disc
// writes "BISLPSP02377".
std::string savePrefix() {
  const auto &rel = release::current();
  if (rel.base)
    return "BASLUS-01040";
  if (rel.id == "jp")
    return "BISLPSP02377";
  return "BE" + rel.serial;
}

std::string saveName(int file) { return fmt::format("{}VAG{}", savePrefix(), file); }

// The 50-slot save list (vs_savelist.cpp): on when the flag is on and the
// release ported its addresses; otherwise the game's own two card slots.
bool listOn() { return savelist::active(); }

input::MemoryCard *card(recomp_context *ctx, int slot) {
  input::InputController *in = ctx->mem->input();
  if (!in)
    return nullptr;
  if (listOn())
    return savelist::mount(in, slot);
  input::MemoryCard &c = in->getMemoryCard(slot);
  return c.isPresent() ? &c : nullptr;
}

bool readFile(const input::MemoryCard &c, int block, uint8_t *dst, uint32_t n) {
  constexpr uint32_t kSec = input::MemoryCard::SECTOR_SIZE;
  uint8_t buf[kSec];
  for (uint32_t off = 0; off < n; off += kSec) {
    const int s = bios::cardfs::sectorAt(c, block, off);
    if (s < 0)
      return false;
    c.readSector(static_cast<uint32_t>(s), buf);
    std::memcpy(dst + off, buf, std::min(kSec, n - off));
  }
  return true;
}

bool writeFile(input::MemoryCard &c, int block, const uint8_t *src, uint32_t n) {
  constexpr uint32_t kSec = input::MemoryCard::SECTOR_SIZE;
  static_assert(kSaveSize % kSec == 0);
  for (uint32_t off = 0; off < n; off += kSec)
    if (bios::cardfs::sectorAt(c, block, off) < 0)
      return false;
  for (uint32_t off = 0; off < n; off += kSec)
    c.writeSector(static_cast<uint32_t>(bios::cardfs::sectorAt(c, block, off)), src + off);
  return c.flush(); // false: the card file on disk wasn't updated
}

// The decoded info frame of a save file, as the game's readSaveFileInfo
// gets it; nullopt when the file is missing or fails its checks.
std::optional<std::array<uint8_t, kInfoSize>> readInfo(const input::MemoryCard &c, int file) {
  const int block = bios::cardfs::find(c, saveName(file));
  if (block < 0)
    return std::nullopt;
  uint8_t head[0x200];
  if (!readFile(c, block, head, sizeof head))
    return std::nullopt;
  uint32_t key;
  std::memcpy(&key, head + kInfo, 4);
  decode(key, head + kInfo + 4, kInfoSize - 4);
  if (!checksumsOk(head, 2))
    return std::nullopt;
  std::array<uint8_t, kInfoSize> info;
  std::memcpy(info.data(), head + kInfo, kInfoSize);
  return info;
}

bool matches(const std::array<uint8_t, kInfoSize> &info, const Identity &id) {
  uint32_t key, slotState, generation;
  uint16_t saves;
  std::memcpy(&key, &info[0], 4);
  std::memcpy(&slotState, &info[4], 4);
  std::memcpy(&generation, &info[8], 4);
  std::memcpy(&saves, &info[0x14], 2);
  return slotState >= 3 && slotState == id.slotState && key == id.key &&
         saves == id.cumulativeSaveCount && generation == id.generation;
}

// findCurrentSave: card 1, then card 2 (with the 50-slot list: every card file).
std::optional<SaveRef> findCurrentSave(recomp_context *ctx) {
  const Identity id = settingsIdentity(ctx);
  for (int slot = 0; slot < (listOn() ? savelist::kCards : 2); ++slot) {
    const input::MemoryCard *c = card(ctx, slot);
    if (!c)
      continue;
    for (int file = 1; file <= 5; ++file)
      if (auto info = readInfo(*c, file); info && matches(*info, id))
        return SaveRef{slot, file};
  }
  return std::nullopt;
}

// The container of a save file (decoded and verified like loadSaveData +
// applyLoadedSaveFile(0)).
std::optional<std::vector<uint8_t>> readContainer(recomp_context *ctx, const SaveRef &ref) {
  const input::MemoryCard *c = card(ctx, ref.slot);
  const int block = c ? bios::cardfs::find(*c, saveName(ref.file)) : -1;
  if (block < 0)
    return std::nullopt;
  std::vector<uint8_t> save(kSaveSize);
  if (!readFile(*c, block, save.data(), kSaveSize))
    return std::nullopt;
  uint32_t key, version;
  std::memcpy(&key, &save[kInfo], 4);
  decode(key, &save[kInfo + 4], kSaveSize - kInfo - 4);
  std::memcpy(&version, &save[kInfo + 0xC], 4);
  if (!checksumsOk(save.data(), kSaveBlocks) || version != kSaveVersion)
    return std::nullopt;
  return std::vector<uint8_t>(save.begin() + kContainerOff,
                              save.begin() + kContainerOff + kContainerSize);
}

// Saves the whole game to `ref` the way the SAVE screen does: the game's own
// packageGameSaveData builds and encodes the image in mcImageBuf, which goes
// straight to the card file (the BIOS rename/write/verify dance is replaced
// by one write and a read-back check). False leaves the settings as they were.
bool saveGame(recomp_context *ctx, const SaveRef &ref) {
  input::MemoryCard *c = card(ctx, ref.slot);
  const int block = c ? bios::cardfs::find(*c, saveName(ref.file)) : -1;
  const uint32_t img = rd32(ctx, kMcImageBuf);
  const uint32_t slotInfo = rd32(ctx, kSaveSlotInfo);
  if (block < 0 || (img & 0x1FFFFF) + 2 * kSaveSize > 0x200000 || slotInfo == 0)
    return false;
  // saveSlotInfo: what initSaveFileInfo would hold, for the new generation.
  for (int file = 1; file <= 5; ++file) {
    const uint32_t dst = slotInfo + (file - 1) * kInfoSize;
    const auto info = readInfo(*c, file);
    for (uint32_t i = 0; i < kInfoSize; ++i)
      wr8(ctx, dst + i, info ? (*info)[i] : 0);
  }
  uint8_t settings[0x20];
  std::memcpy(settings, ram(ctx) + (kSettings & 0x1FFFFF), sizeof settings);
  callGuest(ctx, fnPackageGameSaveData, static_cast<uint32_t>(ref.file - 1));
  const uint8_t *image = ram(ctx) + (img & 0x1FFFFF);
  std::vector<uint8_t> back(kSaveSize);
  if (!writeFile(*c, block, image, kSaveSize) || !readFile(*c, block, back.data(), kSaveSize) ||
      std::memcmp(back.data(), image, kSaveSize) != 0) {
    std::memcpy(ram(ctx) + (kSettings & 0x1FFFFF), settings, sizeof settings);
    return false;
  }
  wr8(ctx, kDoorEntered, 0); // as the SAVE screen does after a save
  return true;
}

// vs_ContainerData sections: {entry bytes, entries} (rood-reverse inventory.h).
// These are the PS1 capacities; MENU7 copyContainer and MENUD's container
// code assume the same counts.
constexpr struct {
  const char *name;
  uint32_t size, count;
} kSections[] = {{"weapons", 32, 32}, {"shields", 48, 32}, {"blades", 44, 64},
                 {"grips", 16, 64},   {"armor", 40, 64},   {"gems", 28, 192},
                 {"misc", 4, 256}};

// "weapons=1 ... misc=3": used entries per section, for the log.
std::string describe(const uint8_t *container) {
  std::string out;
  uint32_t off = 0;
  for (const auto &sec : kSections) {
    int used = 0;
    for (uint32_t i = 0; i < sec.count; ++i, off += sec.size)
      for (uint32_t j = 0; j < sec.size; ++j)
        if (container[off + j]) {
          ++used;
          break;
        }
    out += fmt::format("{}{}={}", out.empty() ? "" : " ", sec.name, used);
  }
  return out;
}

// --- Modern limits: a second chest half in a sidecar file. ------------------
// [game] storage_chest_limits = "modern" (flag "chestmodern") doubles every
// chest limit by giving the chest a second half of the same PS1 shape. The
// game's container code and vs_menu_inventoryStorage have fixed 0x3C00-byte
// layouts (and byte-sized item indices), so instead of widening them the
// transfer screen (MENUD vs_menuD_exec) swaps the half it shows: L1/R1 on its
// first screen exchanges storage->unkC430 (data + display indices) with the
// host-held other half. Closing always puts the PS1 half back first, so the
// card save only ever holds the Classic half and stays exportable.
//
// The second half (B) belongs to a save lineage: every save carries the PS1
// container forward from the current save (packageGameSaveData), and B
// follows the same way. g_b holds B for the save matching vs_main_settings;
// after any save (the settings' identity changes) it is written beside the
// card file the new save is on, as
//   <card file>.chest-<key, 8 hex digits>
//   0x00 "VSCHEST1"  0x08 u32 version 1
//   0x0C u32 slotState, key, generation; 0x18 u16 cumulativeSaveCount, u16 0
//   0x1C u32 0x3C00, 0x20 B (a vs_ContainerData), then u32 CRC-32 of all before.
// It is used only when all four identity fields match the save's, so it can't
// attach to another save. Written as .tmp, then renamed; sidecars of saves no
// longer on that card are removed after a new one is written. Classic limits
// never show B but still carry it along with every save (and say so on the
// chest screen), so switching back to Modern finds it again.
constexpr uint32_t kStorageChest = 0xC430;              // vs_InventoryStorage.unkC430
constexpr uint32_t kChestHalf = kContainerSize + 0x580; // vs_Container: data + indices
uint32_t kViewInventory = 0x80109A7A;         // MENUD D_80109A7A: list shows inventory
uint32_t kPickerState = 0x80109A70;           // MENUD func_801089BC state (3: idle)
uint32_t kButtonsPressed = 0x8005E1D0;        // vs_main_buttonsPressed.all
uint32_t kButtonsState = 0x8005E238;          // vs_main_buttonsState
uint32_t kButtonRepeat = 0x8005DFDC;          // vs_main_buttonRepeat
constexpr uint32_t PADL1 = 1 << 2, PADR1 = 1 << 3;
// MENUD func_80107490 (a REMOVE/STORE item list) and its statics.
uint32_t kListState = 0x80109A68;  // D_80109A68 (2: the list is up, 3: rebuild it)
uint32_t kListEmpty = 0x80109A69;  // D_80109A69: the category has no rows
constexpr uint32_t kToTransfer = 0xC3B0;     // vs_InventoryStorage.itemsToTransfer[64]
// MAINMENU's item list (vs_mainMenu_renderItemsList) and its statics.
uint32_t kItemsListRow = 0x801023D0; // vs_mainMenu_itemsListRow (17: taking input)
uint32_t kItemsText = 0x801023D4;    // itemsText: non-zero while a list is up
uint32_t kCursorMemories = 0x800F4EE8; // D_800F4EE8.cursorMemories[id * 2 + {0,1}]
uint32_t fnStoreCursor = 0x80100814;   // vs_mainMenu_storeCursor
uint32_t fnClearMenuExcept = 0x800FA8E0;
uint32_t fnPlayInvalidSfx = 0x800C02E0;
// MAINMENU renderMenuCommand: the "MENU" title at the top right.
uint32_t kMenuCommandNext = 0x801022E3; // menuActionNext (2: "MENU")
// The chest label goes where "MENU" was: right-aligned to x 312, y 8-18.
constexpr int kLabelRight = 312, kLabelY = 8;
uint32_t fnDefragment = 0x801037D8; // MENUD defragmentContainerItems
uint32_t fnRenderText = 0x800C6828; // BATTLE vs_battle_renderTextRaw
uint32_t fnRenderButton = 0x800FFC68;           // MAINMENU vs_mainmenu_renderButton
uint32_t fnRenderButtonBackground = 0x80100344; // MAINMENU ..._renderButtonBackground
constexpr uint32_t kButtonL1 = 4;                         // vs_mainMenu_buttonIDs
uint32_t kGlyphWidths = 0x800EB7B4; // BATTLE D_800EB7B4: 4-bit widths from ' '
// --- Per-release addresses (docs/notes/international.md). --------------------
// The variables above hold the USA values. On another release each one is
// looked up in [groups.chest] of configs/release_addresses.toml (ported to
// generated/<serial>.toml by tools/port_release.py). If any didn't port,
// every chest hook does nothing on that release: a USA address is never used
// on another disc.
struct Bind {
  uint32_t *var;
  const char *module;
};
const Bind kCoreBinds[] = {
    {&kSettings, "BOOT"},
    {&kDoorEntered, "BOOT"},
    {&kButtonsPressed, "BOOT"},
    {&kButtonsState, "BOOT"},
    {&kButtonRepeat, "BOOT"},
    {&fnAllocHeapR, "BOOT"},
    {&kMenuState, "BATTLE"},
    {&kContainerFlags, "BATTLE"},
    {&fnPlaySfx10, "BATTLE"},
    {&fnMemzero, "BATTLE"},
    {&fnInitInfoTextBox, "BATTLE"},
    {&fnSetMenuItem, "BATTLE"},
    {&fnPlayInvalidSfx, "BATTLE"},
    {&fnRenderText, "BATTLE"},
    {&kGlyphWidths, "BATTLE"},
    {&kCursorMemories, "BATTLE"},
    {&fnPopulateBaseStats, "MAINMENU"},
    {&fnBackgroundFade, "MAINMENU"},
    {&fnSetMenuCommand, "MAINMENU"},
    {&kEmptyBackup, "MAINMENU"},
    {&kInvStorage, "MAINMENU"},
    {&kItemsListRow, "MAINMENU"},
    {&kItemsText, "MAINMENU"},
    {&kMenuCommandNext, "MAINMENU"},
    {&fnStoreCursor, "MAINMENU"},
    {&fnClearMenuExcept, "MAINMENU"},
    {&fnRenderButton, "MAINMENU"},
    {&fnRenderButtonBackground, "MAINMENU"},
    {&fnInitMemcard, "MENU7"},
    {&fnPackageGameSaveData, "MENU7"},
    {&kMcImageBuf, "MENU7"},
    {&kSaveSlotInfo, "MENU7"},
    {&kContainerText, "MENU7"},
    {&kViewInventory, "MENUD"},
    {&kPickerState, "MENUD"},
    {&kListState, "MENUD"},
    {&kListEmpty, "MENUD"},
    {&fnDefragment, "MENUD"},
};
const Bind kDebugBinds[] = {
    {&fnExamine, "BATTLE"},
    {&kExamineObject, "BATTLE"},
    {&kBattleMode, "BATTLE"},
    {&kTransition, "BATTLE"},
};

template <size_t N> bool bindAll(const Bind (&binds)[N], const char *what) {
  if (release::isBase())
    return true;
  uint32_t out[N];
  for (size_t i = 0; i < N; ++i) {
    out[i] = release::at(binds[i].module, *binds[i].var);
    if (!out[i]) {
      fmt::print(stderr, "[chest] {} off on {}: {} 0x{:08X} did not port\n", what,
                 release::current().serial, binds[i].module, *binds[i].var);
      return false;
    }
  }
  for (size_t i = 0; i < N; ++i)
    *binds[i].var = out[i];
  return true;
}

// Resolved once, at the first hook call (the release is chosen before that).
bool chestReady() {
  static const bool ok = [] {
    const bool r = bindAll(kCoreBinds, "chest");
    if (r && !release::isBase())
      kMenuReturn = kMenuState + 1;
    return r;
  }();
  return ok;
}
bool debugReady() {
  static const bool ok = [] {
    if (!chestReady() || !bindAll(kDebugBinds, "chest debug aid"))
      return false;
    // zoneContext starts at vs.zone_id (USA 0x800F1880); the CD file words are in it.
    const uint32_t zone = release::addr("vs.zone_id", 0x800F1880);
    if (!zone)
      return false;
    kZndCdFile = zone + 0x20;
    kMpdCdFile = zone + 0x58;
    return true;
  }();
  return ok;
}

// Chest capacities by item category (weapon, blade, grip, shield, armour, gem,
// misc: MENUD containerItemCapacities) and their vs_ContainerData section.
constexpr uint32_t kCaps[7] = {32, 64, 64, 32, 64, 192, 256};
constexpr int kCategorySection[7] = {0, 2, 3, 1, 4, 5, 6};

// The extended half's rows (user choice, 2026-12-06: amber): the list row's
// gouraud bar with its hue set to this, lightness and saturation kept.
constexpr double kExtendedHue = 0.09;
constexpr uint32_t kRowColours[2] = {0x330500, 0x6B4100}; // GP0 0xBBGGRR, the bar's two ends
constexpr int kRowWidth = 151;

struct HalfB {
  bool known = false;
  Identity id{};
  std::vector<uint8_t> data = std::vector<uint8_t>(kContainerSize, 0);
};
HalfB g_b;              // B of the save matching vs_main_settings
bool g_pending = false; // a save was packaged: write g_b beside the new save
int g_pendingTries = 0;
Identity g_pendingFrom{};              // the save it was packaged from
uint32_t g_nextSync = 0;
bool g_session = false; // a chest's transfer screen is in use
int g_page = 0;         // 0: the PS1 half is in guest RAM, 1: the extended half
std::vector<uint8_t> g_other(kChestHalf, 0); // the half not in guest RAM
bool g_tint = false;
int g_savedCommand = -1; // the menu command (top-right title) the session hid
bool g_clampRows = false; // the list is rebuilt from the other half: clamp its cursor
int g_debugFill = 0; // PS1_DEBUG_CHEST_FILL=<n>: test aid
bool g_debugFilled = false;

bool sameSave(const Identity &a, const Identity &b) {
  return a.slotState == b.slotState && a.key == b.key && a.generation == b.generation &&
         a.cumulativeSaveCount == b.cumulativeSaveCount;
}

bool modern() { return recomp_flag("chestmodern"); }

uint32_t crc32(const uint8_t *p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k)
      c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}

// Used entries of each vs_ContainerData section.
std::array<int, 7> countBySection(const uint8_t *container) {
  std::array<int, 7> used{};
  uint32_t off = 0;
  for (int s = 0; s < 7; ++s)
    for (uint32_t i = 0; i < kSections[s].count; ++i, off += kSections[s].size)
      for (uint32_t j = 0; j < kSections[s].size; ++j)
        if (container[off + j]) {
          ++used[s];
          break;
        }
  return used;
}

int totalItems(const uint8_t *container) {
  int n = 0;
  for (int v : countBySection(container))
    n += v;
  return n;
}

std::string sidecarPath(const input::MemoryCard &c, uint32_t key) {
  return fmt::format("{}.chest-{:08X}", c.backingPath(), key);
}

std::optional<std::vector<uint8_t>> readSidecarFile(const std::string &path, const Identity &id) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return std::nullopt;
  std::vector<uint8_t> f((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (f.size() != 0x20 + kContainerSize + 4 || std::memcmp(f.data(), "VSCHEST1", 8) != 0)
    return std::nullopt;
  uint32_t v[5], crc;
  std::memcpy(v, &f[8], 16);
  std::memcpy(&v[4], &f[0x1C], 4);
  uint16_t saves, pad;
  std::memcpy(&saves, &f[0x18], 2);
  std::memcpy(&pad, &f[0x1A], 2);
  std::memcpy(&crc, &f[0x20 + kContainerSize], 4);
  if (v[0] != 1 || pad != 0 || v[4] != kContainerSize ||
      !sameSave(Identity{v[1], v[2], v[3], saves}, id) ||
      crc != crc32(f.data(), 0x20 + kContainerSize))
    return std::nullopt;
  return std::vector<uint8_t>(f.begin() + 0x20, f.begin() + 0x20 + kContainerSize);
}

// B of save `ref` (identity `id`); empty if it has none.
std::vector<uint8_t> readSidecar(recomp_context *ctx, const SaveRef &ref, const Identity &id) {
  const input::MemoryCard *c = card(ctx, ref.slot);
  if (c && !c->backingPath().empty()) {
    const std::string path = sidecarPath(*c, id.key);
    for (const std::string &p : {path, path + ".tmp"})
      if (auto d = readSidecarFile(p, id))
        return *d;
  }
  return std::vector<uint8_t>(kContainerSize, 0);
}

// Writes B for save `ref` (identity `id`; an empty B needs no file), then
// removes the sidecars of saves no longer on that card.
bool writeSidecarOn(const input::MemoryCard *c, const Identity &id,
                    const std::vector<uint8_t> &b) {
  namespace fs = std::filesystem;
  if (!c || c->backingPath().empty())
    return false;
  const std::string path = sidecarPath(*c, id.key);
  if (totalItems(b.data()) != 0) {
    std::vector<uint8_t> f(0x20 + kContainerSize + 4, 0);
    std::memcpy(f.data(), "VSCHEST1", 8);
    const uint32_t v[4] = {1, id.slotState, id.key, id.generation};
    std::memcpy(&f[8], v, sizeof v);
    std::memcpy(&f[0x18], &id.cumulativeSaveCount, 2);
    const uint32_t size = kContainerSize;
    std::memcpy(&f[0x1C], &size, 4);
    std::memcpy(&f[0x20], b.data(), kContainerSize);
    const uint32_t crc = crc32(f.data(), 0x20 + kContainerSize);
    std::memcpy(&f[0x20 + kContainerSize], &crc, 4);
    const std::string tmp = path + ".tmp";
    {
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char *>(f.data()), static_cast<std::streamsize>(f.size()));
      out.flush();
      if (!out)
        return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec); // the key is new for every save: no file to replace
    if (ec)
      return false;
  }
  std::vector<uint32_t> keys; // the saves now on this card
  for (int file = 1; file <= 5; ++file)
    if (auto info = readInfo(*c, file)) {
      uint32_t k;
      std::memcpy(&k, info->data(), 4);
      keys.push_back(k);
    }
  const fs::path cardPath(c->backingPath());
  const std::string prefix = cardPath.filename().string() + ".chest-";
  std::error_code ec;
  const fs::path dir = cardPath.has_parent_path() ? cardPath.parent_path() : fs::path(".");
  for (const auto &e : fs::directory_iterator(dir, ec)) {
    const std::string name = e.path().filename().string();
    if (name.rfind(prefix, 0) != 0 || name.size() < prefix.size() + 8)
      continue;
    const auto k = static_cast<uint32_t>(std::strtoul(name.substr(prefix.size(), 8).c_str(), nullptr, 16));
    if (k != id.key && std::find(keys.begin(), keys.end(), k) == keys.end()) {
      std::error_code rm;
      fs::remove(e.path(), rm);
    }
  }
  return true;
}

bool writeSidecar(recomp_context *ctx, const SaveRef &ref, const Identity &id,
                  const std::vector<uint8_t> &b) {
  return writeSidecarOn(card(ctx, ref.slot), id, b);
}

// The SAVE screen's card write ends by renaming the temporary "...VAGA" back
// to "...VAG<n>" (cardfs::rename). With a save pending, B goes beside it right
// then, so a crash before the next field frame can't strand it.
uint8_t *g_ram = nullptr; // guest RAM, for the rename observer
void onCardRename(const input::MemoryCard &c, const std::string &name) {
  const std::string prefix = savePrefix() + "VAG";
  if (!g_pending || !g_ram || name.size() != prefix.size() + 1 || name.rfind(prefix, 0) != 0)
    return;
  const int file = name[prefix.size()] - '0';
  if (file < 1 || file > 5)
    return;
  const uint8_t *settings = g_ram + (kSettings & 0x1FFFFF);
  Identity cur;
  std::memcpy(&cur.slotState, settings + 4, 4);
  std::memcpy(&cur.key, settings + 0x14, 4);
  std::memcpy(&cur.generation, settings + 0x1C, 4);
  std::memcpy(&cur.cumulativeSaveCount, settings + 0x18, 2);
  const auto info = readInfo(c, file);
  if (!info || !matches(*info, cur) || !writeSidecarOn(&c, cur, g_b.data))
    return; // the next field frame tries again
  g_b.id = cur;
  g_pending = false;
  fmt::print("[chest] half 2 saved beside {} file {} on its card write [{}]\n",
             c.backingPath(), file, describe(g_b.data.data()));
}

// findCurrentSave, leaving the 50-slot list's mounted card file as it was.
std::optional<SaveRef> findCurrentSaveKeepMount(recomp_context *ctx) {
  const int mounted = listOn() ? savelist::mounted() : -1;
  const auto ref = findCurrentSave(ctx);
  if (mounted >= 0 && ctx->mem->input() && savelist::mounted() != mounted)
    savelist::mount(ctx->mem->input(), mounted);
  return ref;
}

// Brings g_b in line with vs_main_settings: after a save, B goes beside the
// new save; after a load (or a new game) B is the loaded save's.
// `reload`: read B from the card's sidecar even if it is known.
void syncHalfB(recomp_context *ctx, bool reload) {
  const Identity cur = settingsIdentity(ctx);
  if (g_pending && sameSave(cur, g_pendingFrom))
    g_pending = false; // no save happened: g_b stays the live second half
  if (g_b.known && sameSave(cur, g_b.id) && !reload)
    return;
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  if (cur.slotState < 3) { // a new game, never saved
    if (!g_pending)
      g_b = HalfB{true, cur, std::vector<uint8_t>(kContainerSize, 0)};
    return;
  }
  const auto ref = findCurrentSaveKeepMount(ctx);
  // The save packaged from g_pendingFrom: same slot state, one more save.
  const bool isNewSave =
      g_pending && cur.slotState == g_pendingFrom.slotState && cur.key != g_pendingFrom.key &&
      cur.cumulativeSaveCount ==
          std::min<uint16_t>(static_cast<uint16_t>(g_pendingFrom.cumulativeSaveCount + 1), 9999);
  if (isNewSave) {
    if (!ref) {
      if (++g_pendingTries < 10)
        return;
      fmt::print(stderr, "[chest] vsync={} the new save isn't on the cards: half 2 stays in memory\n",
                 now);
    } else if (!writeSidecar(ctx, *ref, cur, g_b.data)) {
      fmt::print(stderr, "[chest] vsync={} writing half 2 beside card {} file {} FAILED\n", now,
                 ref->slot + 1, ref->file);
      return; // tried again at the next sync
    } else {
      fmt::print("[chest] vsync={} half 2 carried to card {} file {} [{}]\n", now, ref->slot + 1,
                 ref->file, describe(g_b.data.data()));
    }
    g_b.id = cur;
    g_pending = false;
    return;
  }
  g_pending = false;
  g_b = HalfB{true, cur, ref ? readSidecar(ctx, *ref, cur) : std::vector<uint8_t>(kContainerSize, 0)};
  if (ref && totalItems(g_b.data.data()))
    fmt::print("[chest] vsync={} half 2 from card {} file {} sidecar [{}]\n", now, ref->slot + 1,
               ref->file, describe(g_b.data.data()));
}

// Exchanges the half in storage->unkC430 with g_other, then rebuilds the
// display indices the way the game does after a transfer.
void swapHalves(recomp_context *ctx) {
  const uint32_t chest = rd32(ctx, kInvStorage) + kStorageChest;
  uint8_t *guestHalf = ram(ctx) + (chest & 0x1FFFFF);
  std::swap_ranges(guestHalf, guestHalf + kChestHalf, g_other.begin());
  for (uint32_t cat = 0; cat < 7; ++cat)
    callGuest(ctx, fnDefragment, cat, chest);
  g_page ^= 1;
}

// `c` (0xBBGGRR) with its hue set to `hue`; lightness and saturation kept.
uint32_t withHue(uint32_t c, double hue) {
  const double r = (c & 0xFF) / 255.0, g = ((c >> 8) & 0xFF) / 255.0, b = ((c >> 16) & 0xFF) / 255.0;
  const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), l = (mx + mn) / 2;
  const double s = mx == mn ? 0 : l <= 0.5 ? (mx - mn) / (mx + mn) : (mx - mn) / (2 - mx - mn);
  const double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
  auto channel = [&](double t) {
    t -= std::floor(t);
    const double v = t < 1.0 / 6 ? p + (q - p) * 6 * t
                     : t < 0.5   ? q
                     : t < 2.0 / 3 ? p + (q - p) * (2.0 / 3 - t) * 6
                                   : p;
    return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255));
  };
  return channel(hue + 1.0 / 3) | channel(hue) << 8 | channel(hue - 1.0 / 3) << 16;
}

void setTint(bool on) {
  if (on == g_tint)
    return;
  g_tint = on;
  const uint32_t to[2] = {withHue(kRowColours[0], kExtendedHue),
                          withHue(kRowColours[1], kExtendedHue)};
  gpu::setRowTint(on, kRowWidth, kRowColours, to, 2);
}

// The top-right "MENU" title (MAINMENU renderMenuCommand) slides out while
// the Modern chest's label takes its place, and back in when that ends.
void hideMenuTitle(recomp_context *ctx) {
  if (g_savedCommand < 0)
    g_savedCommand = rd8(ctx, kMenuCommandNext);
  wr8(ctx, kMenuCommandNext, 0);
}

void restoreMenuTitle(recomp_context *ctx) {
  if (g_savedCommand >= 0 && rd8(ctx, kMenuCommandNext) == 0)
    wr8(ctx, kMenuCommandNext, static_cast<uint8_t>(g_savedCommand));
  g_savedCommand = -1;
}

void endSession() {
  g_session = false;
  g_page = 0;
  g_clampRows = false;
  setTint(false);
  g_savedCommand = -1; // put back when the transfer screen closed (state 6)
}

// Width of one word in the game's small font (its own width table, from ' ').
int wordWidth(recomp_context *ctx, const std::string &word) {
  int width = 0;
  for (const char ch : word) {
    const uint32_t c = static_cast<uint8_t>(ch) - ' ';
    width += (rd8(ctx, kGlyphWidths + (c >> 1)) >> ((c << 2) & 4)) & 0xF;
  }
  return width;
}

// Width of a line as drawText lays it out.
int textWidth(recomp_context *ctx, const std::string &text) {
  int width = 0;
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find(' ', start);
    if (end == std::string::npos)
      end = text.size();
    width += wordWidth(ctx, text.substr(start, end - start)) + (end < text.size() ? 3 : 0);
    start = end + 1;
  }
  return width;
}

// One line of the game's small font (upper case) at x, y.
// The words go in 0x80 bytes of the guest stack below the hooked function's
// $sp (free at its entry, see callGuest), reserved by lowering $sp for the
// call: vs_battle_renderTextRaw turns them into sprite prims at once and
// keeps no pointer to them.
void drawText(recomp_context *ctx, const std::string &text, int x, int y) {
  // The font has no space glyph: one call per word, advanced by the words'
  // glyph widths (kerning ignored) and a gap.
  const uint32_t sp = ctx->r[29];
  ctx->r[29] = sp - 0x80;
  const uint32_t buf = ctx->r[29];
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find(' ', start);
    if (end == std::string::npos)
      end = text.size();
    const size_t n = std::min<size_t>(end - start, 0x7F);
    for (size_t i = 0; i < n; ++i)
      wr8(ctx, buf + static_cast<uint32_t>(i), static_cast<uint8_t>(text[start + i]));
    wr8(ctx, buf + static_cast<uint32_t>(n), 0);
    if (n)
      callGuest(ctx, fnRenderText, buf, static_cast<uint32_t>(y) << 16 | static_cast<uint32_t>(x), 0);
    x += wordWidth(ctx, text.substr(start, n)) + 3;
    start = end + 1;
  }
  ctx->r[29] = sp;
}

// "L1 SWITCH", styled like the transfer screen's own prompts (vs_menuD_exec:
// a pill, the button icon, the label). On the REMOVE/STORE picker it sits
// where the list screens show STATUS; in a chest list, beside END (as CANCEL
// sits beside STATUS).
void drawSwitchPrompt(recomp_context *ctx, int x, int y) {
  callGuest(ctx, fnRenderButtonBackground, static_cast<uint32_t>(x), static_cast<uint32_t>(y),
            0x48, 0xA);
  callGuest(ctx, fnRenderButton, kButtonL1, static_cast<uint32_t>(x - 8),
            static_cast<uint32_t>(y - 2), 0);
  drawText(ctx, ui::tr("chest.switch"), x + 0xC, y);
}

// A chest list (REMOVE) of the transfer screen, taking input.
bool chestListUp(recomp_context *ctx, uint8_t state) {
  return state == 5 && rd8(ctx, kViewInventory) == 0 && rd8(ctx, kListState) == 2 &&
         (rd8(ctx, kListEmpty) != 0 ||
          (rd32(ctx, kItemsText) != 0 && rd8(ctx, kItemsListRow) == 17));
}

// Items picked out of the shown half wait in a staging container until END;
// "cancel" puts one back into the half on screen, so the halves can't change
// under them.
bool transferPending(recomp_context *ctx) {
  return rd16(ctx, rd32(ctx, kInvStorage) + kToTransfer) != 0;
}

// L1 in a chest list (Modern): the other half, same category. There L1 (like
// Left) used to step to the previous category; that stays on Left. L1/R1 in
// the item-detail view (list state 7) keep stepping items.
void listSwitch(recomp_context *ctx, uint8_t state, uint32_t now) {
  if (state != 5 || rd8(ctx, kViewInventory) != 0)
    return;
  const uint8_t list = rd8(ctx, kListState);
  if (list != 2 && list != 3)
    return;
  if (list == 2)
    g_clampRows = false; // any rebuild is done
  const bool pressed = rd32(ctx, kButtonsPressed) & PADL1;
  for (uint32_t a : {kButtonsPressed, kButtonsState, kButtonRepeat})
    wr32(ctx, a, rd32(ctx, a) & ~PADL1);
  if (!pressed || !chestListUp(ctx, state))
    return;
  if (transferPending(ctx)) {
    callGuest(ctx, fnPlayInvalidSfx);
    return;
  }
  // What the list does when the category changes (func_80107490 case 2):
  // keep the cursor, clear the rows, rebuild (state 3, then 1).
  if (!rd8(ctx, kListEmpty)) {
    callGuest(ctx, fnStoreCursor);
    callGuest(ctx, fnClearMenuExcept, 0);
    g_clampRows = true;
  }
  swapHalves(ctx);
  wr8(ctx, kListState, 3);
  callGuest(ctx, fnPlaySfx10);
  fmt::print("[chest] vsync={} showing half {} (in the list)\n", now, g_page + 1);
}

// The hook on vs_menuD_exec (MENUD 0x80108C6C), the transfer screen.
void hook_chest_transfer(recomp_context *ctx) {
  if (!chestReady() || !recomp_flag("instantchest") || !(rd32(ctx, kContainerFlags) & 0x400))
    return;
  const uint8_t state = rd8(ctx, ctx->r[4]);
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  if (state == 0 && !g_session) {
    g_session = true;
    g_page = 0;
    std::fill(g_other.begin(), g_other.end(), 0);
    std::memcpy(g_other.data(), g_b.data.data(), kContainerSize);
    if (modern() && g_debugFill > 0 && !g_debugFilled) {
      // Test aid: fill half 2's misc section with copies of the first misc
      // entry of the PS1 half (storage->unkFB0, the chest as loaded).
      const uint32_t entry = rd32(ctx, rd32(ctx, kInvStorage) + 0xFB0 + 0x3800);
      if (entry & 0xFFFF) {
        g_debugFilled = true;
        const int n = std::min(g_debugFill, 256);
        for (int i = 0; i < n; ++i) {
          const uint32_t e = (entry & 0xFFFF) | 1u << 16; // count 1
          std::memcpy(&g_other[0x3800 + i * 4], &e, 4);
        }
        fmt::print("[chest] vsync={} debug: half 2 filled with {} misc entries\n", now, n);
      }
    }
    if (modern())
      fmt::print("[chest] vsync={} modern: half 2 [{}]\n", now, describe(g_other.data()));
  }
  if (!g_session)
    return;
  if (modern()) {
    if (state == 3 && rd8(ctx, kPickerState) == 3 &&
        (rd32(ctx, kButtonsPressed) & (PADL1 | PADR1))) {
      wr32(ctx, kButtonsPressed, rd32(ctx, kButtonsPressed) & ~(PADL1 | PADR1));
      swapHalves(ctx);
      callGuest(ctx, fnPlaySfx10);
      fmt::print("[chest] vsync={} showing half {}\n", now, g_page + 1);
    }
    listSwitch(ctx, state, now);
    if (state == 6 && g_page == 1)
      swapHalves(ctx); // the PS1 half goes back, for the card
    if (state == 6) { // the transfer is done: B is the live second half now
      std::memcpy(g_b.data.data(), g_other.data(), kContainerSize);
      restoreMenuTitle(ctx);
    }
    setTint(g_page == 1 && rd8(ctx, kViewInventory) == 0 && (state == 4 || state == 5));
    if (state >= 2 && state <= 5) {
      // Which half, in the top-right slot of the "MENU" title (hidden while
      // the chest is up); "L1 SWITCH" wherever L1 switches.
      hideMenuTitle(ctx);
      const std::string label = ui::tr(g_page ? "chest.expanded" : "chest.normal");
      drawText(ctx, label, kLabelRight - textWidth(ctx, label), kLabelY);
      if (state == 3 && rd8(ctx, kPickerState) == 3)
        drawSwitchPrompt(ctx, 0x10, 0x26);
      else if (chestListUp(ctx, state) && !transferPending(ctx))
        drawSwitchPrompt(ctx, 0x10 + 0x48, 0x36);
    }
  } else if (state >= 2 && state <= 5) {
    if (const int n = totalItems(g_b.data.data()))
      drawText(ctx, ui::trn("chest.kept", n), 16, 0xA6);
  }
}

// The hook on vs_mainmenu_setMenuRows(rowCount, rowInfo, ...) (MAINMENU
// 0x801005E0): after L1 rebuilt a chest list from the other half, the cursor
// it restores goes to the last row if the new list is shorter (the game would
// put it back on the first).
void hook_chest_rows(recomp_context *ctx) {
  if (!g_clampRows || !chestReady())
    return;
  g_clampRows = false;
  const int rows = static_cast<int>(ctx->r[4]);
  const uint32_t info = ctx->r[5];
  const uint32_t mem = kCursorMemories + (info & 0xFF) * 2;
  const int visible = 10 - static_cast<int>((info >> 8) & 0xF);
  int row = rd8(ctx, mem), page = rd8(ctx, mem + 1);
  if (rows <= 0 || row + page < rows)
    return;
  page = std::clamp(rows - visible, 0, page);
  row = rows - 1 - page;
  wr8(ctx, mem, static_cast<uint8_t>(row));
  wr8(ctx, mem + 1, static_cast<uint8_t>(page));
}

// The hook on func_80106464(capacity, xy, count) (MENUD 0x80106464), which
// draws "count/capacity": with Modern limits the chest's totals count both
// halves against the doubled limit. Changes the arguments.
void hook_chest_total(recomp_context *ctx) {
  if (!g_session || !modern() || !chestReady())
    return;
  const uint32_t cap = ctx->r[4], xy = ctx->r[5];
  const int x = static_cast<int16_t>(xy & 0xFFFF), y = static_cast<int16_t>(xy >> 16);
  int cat = -1;
  if (x == 0xF8 && y >= 0x64 && (y - 0x64) % 12 == 0) // func_80106504: the chest column
    cat = (y - 0x64) / 12;
  else if (y >= 0x58 && (y - 0x58) % 12 == 0 && rd8(ctx, kViewInventory) != 0) // into the chest
    cat = (y - 0x58) / 12;
  if (cat < 0 || cat > 6 || cap != kCaps[cat])
    return;
  ctx->r[4] = cap * 2;
  ctx->r[6] += static_cast<uint32_t>(countBySection(g_other.data())[kCategorySection[cat]]);
}

// The hook on packageGameSaveData (MENU7 0x801037E8): every save, from any
// menu. The settings still name the current save; the new one gets B.
void hook_chest_package(recomp_context *ctx) {
  vs_forest_on_save(ctx); // the forest map's record goes with the save too (off where it didn't port)
  if (!chestReady())
    return;
  g_ram = ram(ctx);
  const Identity cur = settingsIdentity(ctx);
  if (!g_b.known || !sameSave(g_b.id, cur) || cur.slotState < 3)
    return; // B of another save, or a new game: nothing to carry
  if (!g_pending)
    g_pendingFrom = cur;
  g_pending = true;
  g_pendingTries = 0;
}

// --- The hook on vs_menu7_saveContainerMenu (MENU7 0x80109778). -----------
void hook_chest_menu(recomp_context *ctx) {
  if (!chestReady() || !recomp_flag("instantchest") || !(rd32(ctx, kContainerFlags) & 0x400))
    return;
  const uint32_t statePtr = ctx->r[4];
  const uint8_t state = rd8(ctx, statePtr);
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);

  if (state == stInit) {
    // State 0 without the "Check container?" prompt, then its "Yes" branch.
    g_saveTried = false;
    g_findTried = false;
    endSession();
    syncHalfB(ctx, true); // B of the current save, from its sidecar
    callGuest(ctx, fnPlaySfx10);
    wr8(ctx, kEmptyBackup, (rd32(ctx, kSettings) >> 4) & 1);
    const uint32_t storage = callGuest(ctx, fnAllocHeapR, kInvStorageSize);
    wr32(ctx, kInvStorage, storage);
    callGuest(ctx, fnMemzero, storage, kInvStorageSize);
    callGuest(ctx, fnPopulateBaseStats, 16);
    callGuest(ctx, fnInitInfoTextBox, 1);
    callGuest(ctx, fnInitMemcard, 1);
    callGuest(ctx, fnBackgroundFade, 1);
    callGuest(ctx, fnSetMenuCommand, 2);
    const uint32_t item = callGuest(ctx, fnSetMenuItem, 0, 320, 18, 126, 8, kContainerText);
    wr8(ctx, item + 0, 2);
    wr16(ctx, item + 0x18, 180);
    wr8(ctx, item + 6, 1);
    wr8(ctx, statePtr, 2);
    fmt::print("[chest] vsync={} open (instant)\n", now);
    return;
  }

  if (state == stFindSave && !g_findTried) {
    g_findTried = true; // the original polls this state for several frames
    const uint32_t img = rd32(ctx, kMcImageBuf);
    if ((img & 0x1FFFFF) + 2 * kSaveSize > 0x200000)
      return;
    const auto ref = findCurrentSave(ctx);
    const auto box = ref ? readContainer(ctx, *ref) : std::nullopt;
    if (!box) {
      fmt::print("[chest] vsync={} no current save on the cards: original prompts\n", now);
      return;
    }
    std::memcpy(ram(ctx) + ((img + kSaveSize + kContainerOff) & 0x1FFFFF), box->data(),
                kContainerSize);
    wr8(ctx, statePtr, stLoadSave);
    fmt::print("[chest] vsync={} container from card {} file {} [{}]\n", now,
               ref->slot + 1, ref->file, describe(box->data()));
    return;
  }

  if (state == stBackFromMenu) {
    // Every way out of the transfer screen commits (user decision,
    // 2026-12-06): Cross (1) only led to "save the changes?", and Triangle
    // (0) silently undid the transfer (original state 13).
    const uint8_t ret = rd8(ctx, kMenuReturn);
    if (ret == 0 || ret == 1)
      wr8(ctx, kMenuReturn, 5);
    return;
  }

  if (state == stSaveMenu && !g_saveTried) {
    g_saveTried = true;
    const auto ref = findCurrentSave(ctx);
    if (!ref) {
      fmt::print("[chest] vsync={} no current save on the cards: SAVE screen\n", now);
      return;
    }
    if (!saveGame(ctx, *ref)) {
      fmt::print(stderr, "[chest] vsync={} saving to card {} file {} FAILED: SAVE screen\n",
                 now, ref->slot + 1, ref->file);
      return;
    }
    wr8(ctx, statePtr, stDone);
    if (g_pending) { // B beside the new save, right after it
      const Identity cur = settingsIdentity(ctx);
      if (writeSidecar(ctx, *ref, cur, g_b.data)) {
        g_b.id = cur;
        g_pending = false;
        fmt::print("[chest] vsync={} half 2 saved beside card {} file {} [{}]\n", now,
                   ref->slot + 1, ref->file, describe(g_b.data.data()));
      }
    }
    const uint32_t img = rd32(ctx, kMcImageBuf);
    fmt::print("[chest] vsync={} saved to card {} file {} [{}]\n", now, ref->slot + 1,
               ref->file,
               describe(ram(ctx) + ((img + kSaveSize + kContainerOff) & 0x1FFFFF)));
  }
}

// PS1_DEBUG_CHEST=<vsync>: once the field is idle (no menu, no load) after
// that VBlank, open a chest where Ashley stands (what a save point's chest does). Test aid.
void hook_chest_debug(recomp_context *ctx) {
  // Warp, actions and the forest map look their addresses up per release (and
  // stay off where one didn't port); widescreen holds USA addresses only.
  vs_warp_frame(ctx);    // PS1_WARP (vs_warp.cpp)
  vs_actions_frame(ctx); // PS1_DEBUG_ACTIONS (vs_actions.cpp)
  if (release::isBase()) {
    vs_widescreen_frame(ctx); // 4:3 cutscenes (vs_widescreen.cpp)
  }
  vs_forest_frame(ctx); // the Snowfly Forest map's record (vs_forestmap.cpp; checks its own addresses)
  if (!chestReady())
    return;
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  // Also the field's per-frame point for the Modern chest's second half:
  // close the transfer session, and carry B after a save / pick it up after
  // a load (card reads only when the save identity changed).
  if (rd8(ctx, kMenuState) == 0x3F) {
    if (g_session)
      endSession();
    if (now >= g_nextSync) {
      g_nextSync = now + 30;
      syncHalfB(ctx, false);
    }
  }
  if (g_debugOpenAt.empty() || !debugReady())
    return;
  // Only once the field is up and idle (as vs_warp.cpp's fieldIdle): Ashley
  // free to move, no menu, no screen transition, no zone/room file loading,
  // for kDebugSettleFrames field frames. A host slowed down (parallel test
  // runs) can still be loading the room at the given VBlank; a chest opened
  // then left the screen black and the field ignoring the pad for good.
  const bool idle = rd32(ctx, kBattleMode) == 1 && rd8(ctx, kMenuState) == 0x3F &&
                    rd8(ctx, kTransition) == 0 && rd32(ctx, kZndCdFile) == 0 &&
                    rd32(ctx, kMpdCdFile) == 0;
  g_debugIdle = idle ? g_debugIdle + 1 : 0;
  if (now < g_debugOpenAt.front() || g_debugIdle < kDebugSettleFrames)
    return;
  g_debugIdle = 0;
  g_debugOpenAt.erase(g_debugOpenAt.begin());
  fmt::print("[chest] vsync={} debug: opening a chest\n", now);
  // What examining a save point's container does: BATTLE's examine mode
  // (D_800F196C = 9) runs func_800743E0 on the object D_800F1910 points at
  // (MpdRoomSection9 + keyOrSigil 0 at +0xC, id >= 0x40 at +0x10: a
  // container, save location id - 0x40), then calls updateMenu each frame.
  // The object is a fake one in the kernel area the HLE BIOS leaves unused.
  for (uint32_t i = 0; i < 0x20; i += 4)
    wr32(ctx, kFakeObject + i, 0);
  wr16(ctx, kFakeObject + 0x10, 0x40);
  wr32(ctx, kExamineObject, kFakeObject);
  callGuest(ctx, fnExamine);
  wr32(ctx, kBattleMode, 9);
}

} // namespace

// For the 50-slot list (vs_savelist.cpp): the decoded info frame of a save.
bool savelist::readSaveInfo(const input::MemoryCard &c, int file, uint8_t out[0x80]) {
  const auto info = readInfo(c, file);
  if (info)
    std::memcpy(out, info->data(), kInfoSize);
  return info.has_value();
}

} // namespace ps1::psyq

void psyq_register_chest() {
  using namespace ps1::psyq;
  if (const char *e = std::getenv("PS1_DEBUG_CHEST")) {
    for (char *p = const_cast<char *>(e); *p;) {
      char *end = nullptr;
      const unsigned long v = std::strtoul(p, &end, 0);
      if (end == p)
        break;
      g_debugOpenAt.push_back(static_cast<uint32_t>(v));
      p = *end == ',' ? end + 1 : end;
    }
  }
  psyq_register_entry_hook("vs_chest_menu", &hook_chest_menu);
  psyq_register_entry_hook("vs_chest_debug", &hook_chest_debug);
  psyq_register_entry_hook("vs_chest_transfer", &hook_chest_transfer);
  psyq_register_arg_hook("vs_chest_total", &hook_chest_total);
  psyq_register_entry_hook("vs_chest_package", &hook_chest_package);
  psyq_register_entry_hook("vs_chest_rows", &hook_chest_rows);
  ps1::bios::cardfs::setRenameObserver(&onCardRename);
  if (const char *e = std::getenv("PS1_DEBUG_CHEST_FILL"))
    g_debugFill = std::atoi(e);
}

// Save states (runtime/save_state.h): the chest's extended half and the
// transfer screen's session follow the game state they were made with.
template <class Ar> static void chestStateIo(Ar &a) {
  using namespace ps1::psyq;
  a.begin("CHST");
  a.io(g_saveTried);
  a.io(g_findTried);
  a.io(g_b.known);
  a.io(g_b.id);
  a.io(g_b.data);
  a.io(g_pending);
  a.io(g_pendingTries);
  a.io(g_pendingFrom);
  a.io(g_nextSync);
  a.io(g_session);
  a.io(g_page);
  a.io(g_other);
  a.io(g_tint);
  a.io(g_savedCommand);
  a.io(g_clampRows);
  a.end();
}
void vs_chest_save_state(ps1::state::Writer &w) {
  // Written as loading leaves them (see below), so a re-capture right after
  // a load gives the same bytes.
  using namespace ps1::psyq;
  const bool known = g_b.known, pending = g_pending;
  const auto tries = g_pendingTries;
  g_b.known = false;
  g_pending = false;
  g_pendingTries = 0;
  chestStateIo(w);
  g_b.known = known;
  g_pending = pending;
  g_pendingTries = tries;
}
void vs_chest_load_state(ps1::state::Reader &r) {
  chestStateIo(r);
  // A state never writes a memory card: a packaged save waiting for its
  // sidecar write is dropped, and the extended half is read from the card
  // again rather than trusted from the state.
  ps1::psyq::g_pending = false;
  ps1::psyq::g_pendingTries = 0;
  ps1::psyq::g_b.known = false;
}
