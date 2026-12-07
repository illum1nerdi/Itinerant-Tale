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
#include "runtime/input/input.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/psyq/psyq_state.h"

#include <fmt/format.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

extern void recomp_dispatch(uint8_t *rdram, recomp_context *ctx, uint32_t addr);

namespace ps1::psyq {
namespace {

// --- Game addresses (USA). MENU7 lives at 0x80102800. -----------------------
constexpr uint32_t kSettings = 0x80060020;        // vs_main_settings (0x20 bytes)
constexpr uint32_t kDoorEntered = 0x8006169D;     // vs_main_stateFlags.doorEntered
constexpr uint32_t kMenuState = 0x800F51C0;       // vs_battle_menuState.currentMenu
constexpr uint32_t kMenuReturn = 0x800F51C1;      //   .returnState
constexpr uint32_t kContainerFlags = 0x800F4EA0;  // 0x400: menu 7 is the container
constexpr uint32_t kEmptyBackup = 0x80102578;     // vs_mainMenu_containerEmptyBackup
constexpr uint32_t kInvStorage = 0x8010245C;      // vs_menu_inventoryStorage (ptr)
constexpr uint32_t kInvStorageSize = 0x14730;
constexpr uint32_t kMcImageBuf = 0x8010ADF0;      // MENU7 mcImageBuf (ptr)
constexpr uint32_t kSaveSlotInfo = 0x8010AE40;    // MENU7 saveSlotInfo (ptr)
constexpr uint32_t kContainerText = 0x8010A9D8;   // MENU7 "Container" string

constexpr uint32_t fnPlaySfx10 = 0x800C02D8;
constexpr uint32_t fnAllocHeapR = 0x80043E3C;
constexpr uint32_t fnMemzero = 0x800CCC1C;
constexpr uint32_t fnPopulateBaseStats = 0x800FBD80;
constexpr uint32_t fnInitInfoTextBox = 0x800C8E04;
constexpr uint32_t fnInitMemcard = 0x801043C4;
constexpr uint32_t fnBackgroundFade = 0x800FFB68;
constexpr uint32_t fnSetMenuCommand = 0x800FFA88;
constexpr uint32_t fnSetMenuItem = 0x800C8E5C;
constexpr uint32_t fnPackageGameSaveData = 0x801037E8;
// Test aid only (PS1_DEBUG_CHEST).
constexpr uint32_t fnExamine = 0x800743E0;      // BATTLE: open the examined object
constexpr uint32_t kExamineObject = 0x800F1910; // D_800F1910.unk0
constexpr uint32_t kBattleMode = 0x800F196C;    // D_800F196C: 9 = examining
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

uint8_t *ram(recomp_context *ctx) { return ctx->mem->ramPtr(); }
uint32_t rd32(recomp_context *ctx, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, ram(ctx) + (a & 0x1FFFFF), 4);
  return v;
}
uint16_t rd16(recomp_context *ctx, uint32_t a) {
  uint16_t v;
  std::memcpy(&v, ram(ctx) + (a & 0x1FFFFF), 2);
  return v;
}
uint8_t rd8(recomp_context *ctx, uint32_t a) { return ram(ctx)[a & 0x1FFFFF]; }
void wr8(recomp_context *ctx, uint32_t a, uint8_t v) { ram(ctx)[a & 0x1FFFFF] = v; }
void wr16(recomp_context *ctx, uint32_t a, uint16_t v) {
  std::memcpy(ram(ctx) + (a & 0x1FFFFF), &v, 2);
}
void wr32(recomp_context *ctx, uint32_t a, uint32_t v) {
  std::memcpy(ram(ctx) + (a & 0x1FFFFF), &v, 4);
}

// Calls a guest function; up to six arguments (the last two on the stack).
// At the hooked function's entry its frame isn't built yet, so the stack
// below $sp is free. Every register is put back; returns v0.
uint32_t callGuest(recomp_context *ctx, uint32_t fn, uint32_t a0 = 0, uint32_t a1 = 0,
                   uint32_t a2 = 0, uint32_t a3 = 0, uint32_t s4 = 0, uint32_t s5 = 0) {
  const ps1::CPUContext saved = static_cast<const ps1::CPUContext &>(*ctx);
  ctx->r[29] -= 0x40;
  wr32(ctx, ctx->r[29] + 16, s4);
  wr32(ctx, ctx->r[29] + 20, s5);
  ctx->r[4] = a0;
  ctx->r[5] = a1;
  ctx->r[6] = a2;
  ctx->r[7] = a3;
  recomp_dispatch(ram(ctx), ctx, fn);
  const uint32_t v0 = ctx->r[2];
  static_cast<ps1::CPUContext &>(*ctx) = saved;
  return v0;
}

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
  int slot = 0; // card 0/1
  int file = 0; // 1..5 ("BASLUS-01040VAG<file>")
};

std::string saveName(int file) { return fmt::format("BASLUS-01040VAG{}", file); }

input::MemoryCard *card(recomp_context *ctx, int slot) {
  input::InputController *in = ctx->mem->input();
  if (!in)
    return nullptr;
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

// findCurrentSave: card 1, then card 2.
std::optional<SaveRef> findCurrentSave(recomp_context *ctx) {
  const Identity id = settingsIdentity(ctx);
  for (int slot = 0; slot < 2; ++slot) {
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

// --- The hook on vs_menu7_saveContainerMenu (MENU7 0x80109778). -----------
void hook_chest_menu(recomp_context *ctx) {
  if (!recomp_flag("instantchest") || !(rd32(ctx, kContainerFlags) & 0x400))
    return;
  const uint32_t statePtr = ctx->r[4];
  const uint8_t state = rd8(ctx, statePtr);
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);

  if (state == stInit) {
    // State 0 without the "Check container?" prompt, then its "Yes" branch.
    g_saveTried = false;
    g_findTried = false;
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
    const uint32_t img = rd32(ctx, kMcImageBuf);
    fmt::print("[chest] vsync={} saved to card {} file {} [{}]\n", now, ref->slot + 1,
               ref->file,
               describe(ram(ctx) + ((img + kSaveSize + kContainerOff) & 0x1FFFFF)));
  }
}

// PS1_DEBUG_CHEST=<vsync>: once the field menu is closed after that VBlank,
// open a chest where Ashley stands (what a save point's chest does). Test aid.
void hook_chest_debug(recomp_context *ctx) {
  if (g_debugOpenAt.empty())
    return;
  const uint32_t now = psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  if (now < g_debugOpenAt.front() || rd8(ctx, kMenuState) != 0x3F)
    return;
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
}
