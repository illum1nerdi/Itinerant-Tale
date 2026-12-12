// Vagrant Story: one save list of 50 slots (ROADMAP "One save list of 50
// slots"; flag "savelist", on unless [game] save_list = "classic" or
// PS1_SAVE_LIST=classic).
//
// The game knows two card ports with 5 VS saves each. The list keeps the
// game's own file screens and puts 10 card files behind port 1:
//   slot N (1..50) = file ((N-1) % 5) + 1 on card<ceil(N/5)>.mcd.
// Port 2 is left empty. Hooks (names and layouts from rood-reverse, CC0;
// each overlay, MENU7 and TITLE, has its own copy of these functions):
//   showSaveMenu / loadFileMenu  the "Memory Card Slot 1/2" picker is skipped:
//       once its elements are set up, the hook mounts the card holding the
//       newest save and starts the slot-1 file screen itself. Leaving that
//       screen leaves the SAVE/LOAD menu instead of returning to the picker.
//   showSaveFilesMenu / showLoadFilesMenu  in the file list, L1/R1 (or Up on
//       the first row, Down on the last) mount the previous/next card and
//       re-read it with the game's own initSaveFileInfo, so the 5 rows page
//       through all 50 slots. Saving and loading then go through port 1 as
//       usual, to whichever card is mounted.
//   drawInteger  the row's file number becomes the global slot, NO.01..NO.50.
//       The header names the card: "MEMORY CARD <n>".
//   saveFileExists (TITLE)  CONTINUE is offered for a save on any card file.
// Card files that don't exist are formatted cards in memory; the file is
// written with the first save on it (MemoryCard::remount).

#include "runtime/psyq/vs_savelist.h"

#include "runtime/psyq/psyq_registry.h"
#include "runtime/release.h"
#include "runtime/state_io.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/psyq/vs_guest.h"

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace ps1::psyq {
namespace {
using namespace guest;

constexpr uint32_t PADL1 = 1 << 2, PADR1 = 1 << 3, PADRdown = 1 << 6;
constexpr uint32_t PADLup = 1 << 12, PADLdown = 1 << 14;
constexpr uint32_t kElemSize = 0x34; // vs_FileMenuElements
constexpr uint32_t kInfoSize = 0x80; // vs_SaveInfoFrame

// One overlay's addresses (USA values; resolved per release, see resolve()).
struct Overlay {
  uint32_t selectSave, selectLoad, initSaveFileInfo; // code
  uint32_t saveSlotInfo, elements, cursorXy;         // data
  uint32_t saveMenuState, loadMenuState;
  uint32_t saveFilesState, saveFilesPage, saveFilesSlot;
  uint32_t loadFilesState, loadFilesPage, loadFilesSlot;
  bool ok = false; // every address ported on this release
};
constexpr Overlay kMenu7Usa{0x80106E70, 0x80107E98, 0x80103134, 0x8010AE40, 0x8010AE50,
                            0x8010B0A0, 0x8010AAEB, 0x8010AB00, 0x8010AAE4, 0x8010AAE6,
                            0x8010AAE7, 0x8010AAF8, 0x8010AAFA, 0x8010AAFB};
constexpr Overlay kTitleUsa{0x8006DC14, 0x8006C778, 0x800691D4, 0x800DEB08, 0x800DEB18,
                            0x800DED68, 0x800DC923, 0x800DC8E0, 0x800DC91C, 0x800DC91E,
                            0x800DC91F, 0x800DC8D8, 0x800DC8DA, 0x800DC8DB};

// The overlay's addresses on the running release (configs/release_addresses.toml
// [groups.savelist]); ok is false, and every hook then does nothing, when any
// of them didn't port. On the base release they are the USA values.
Overlay resolve(const char *module, Overlay o) {
  uint32_t *f = &o.selectSave;
  const int n = static_cast<int>(offsetof(Overlay, ok) / sizeof(uint32_t));
  bool ok = true;
  for (int i = 0; i < n; ++i) {
    f[i] = ps1::release::at(module, f[i]);
    ok = ok && f[i] != 0;
  }
  o.ok = ok;
  return o;
}

struct Shared {
  uint32_t buttonsPressed, buttonRepeat;
  bool ok;
};
const Shared &shared() {
  static const Shared s = [] {
    Shared r{ps1::release::at("BOOT", 0x8005E1D0), // vs_main_buttonsPressed.all
             ps1::release::at("BOOT", 0x8005DFDC), // vs_main_buttonRepeat
             false};
    r.ok = r.buttonsPressed && r.buttonRepeat;
    return r;
  }();
  return s;
}
const Overlay &menu7() {
  static const Overlay o = resolve("MENU7", kMenu7Usa);
  return o;
}
const Overlay &title() {
  static const Overlay o = resolve("TITLE", kTitleUsa);
  return o;
}
#define kButtonsPressed (shared().buttonsPressed)
#define kButtonRepeat (shared().buttonRepeat)

std::string g_cardDir = "memcards";
int g_mounted = 0;
bool g_inList = false; // a file screen started by the hook is up
uint32_t g_lastPoll = 0; // VBlank of the last SAVE/LOAD menu poll

uint32_t now();
// The list is on screen: g_inList alone can outlive the menu (a load goes
// straight into the game), so the SAVE/LOAD menu must also still be polled.
bool listActive() { return g_inList && now() - g_lastPoll <= 2; }

uint32_t now() { return psyq_state().vsyncCounter.load(std::memory_order_relaxed); }

// The card holding the newest save, else card 1. "Newest" is the highest
// cumulativeSaveCount (the game-wide save counter), then generation: the
// generation counter is per card (packageGameSaveData), so it can't compare
// saves on different cards.
int newestCard(recomp_context *ctx) {
  input::InputController *in = ctx->mem->input();
  int best = 0;
  uint64_t bestKey = 0;
  for (int k = 0; k < savelist::kCards; ++k) {
    std::error_code ec;
    if (!std::filesystem::exists(
            std::filesystem::path(g_cardDir) / fmt::format("card{}.mcd", k + 1), ec))
      continue;
    const input::MemoryCard *c = savelist::mount(in, k);
    if (!c)
      continue;
    for (int f = 1; f <= 5; ++f) {
      uint8_t info[kInfoSize];
      uint32_t state, gen;
      uint16_t saves;
      if (!savelist::readSaveInfo(*c, f, info))
        continue;
      std::memcpy(&state, info + 4, 4);
      std::memcpy(&gen, info + 8, 4);
      std::memcpy(&saves, info + 0x14, 2);
      const uint64_t key = (uint64_t{saves} << 32 | gen) + 1;
      if (state >= 3 && key > bestKey) {
        bestKey = key;
        best = k;
      }
    }
  }
  return best;
}

// The header (file menu element 1) holds the game's "MEMORY CARD slot 1"
// as glyph codes (initFileMenuElement copies the text; 0xFF ends it). Its
// trailing " slot 1" becomes " <card>": "MEMORY CARD 2". The glyphs before
// it are the game's own; digits are glyphs 0..9.
void renameHeader(recomp_context *ctx, const Overlay &ov) {
  const uint32_t text = ov.elements + kElemSize + 0x14;
  int end = 0;
  while (end < 32 && rd8(ctx, text + end) != 0xFF)
    ++end;
  // The number after the last space ("1", or a previous "<card>").
  int cut = end;
  while (cut > 0 && rd8(ctx, text + cut - 1) != 0x8F)
    --cut;
  if (cut == 0) {
    // The Japanese disc's header ends "<digit> 00" ("slot N" in its own
    // glyphs, no 0x8F space): swap the trailing number for the card's, a
    // digit then a zero byte per place.
    if (ps1::release::current().id != "jp" || end < 4 || end > 28 || rd8(ctx, text + end - 1) != 0 ||
        rd8(ctx, text + end - 2) > 9)
      return;
    int at = end;
    while (at >= 4 && rd8(ctx, text + at - 1) == 0 && rd8(ctx, text + at - 2) <= 9)
      at -= 2;
    const int card = g_mounted + 1;
    int i = at;
    if (card >= 10) {
      wr8(ctx, text + i++, card / 10);
      wr8(ctx, text + i++, 0);
    }
    wr8(ctx, text + i++, card % 10);
    wr8(ctx, text + i++, 0);
    wr8(ctx, text + i, 0xFF);
    return;
  }
  // Drop "slot " (glyphs s l o t) once; a renamed header has none.
  static constexpr uint8_t kSlot[] = {0x36, 0x2F, 0x32, 0x37, 0x8F};
  if (cut >= 5) {
    bool isSlot = true;
    for (int i = 0; i < 5; ++i)
      isSlot = isSlot && rd8(ctx, text + cut - 5 + i) == kSlot[i];
    if (isSlot)
      cut -= 5;
  }
  const int card = g_mounted + 1;
  int i = cut;
  if (card >= 10 && i < 31)
    wr8(ctx, text + i++, card / 10);
  if (i < 31)
    wr8(ctx, text + i++, card % 10);
  wr8(ctx, text + i, 0xFF);
}

void openList(recomp_context *ctx, const Overlay &ov, bool save) {
  const int k = newestCard(ctx);
  savelist::mount(ctx->mem->input(), k);
  callGuest(ctx, save ? ov.selectSave : ov.selectLoad, 1);
  wr32(ctx, ov.cursorXy, 0);
  renameHeader(ctx, ov);
  g_inList = true;
  fmt::print("[savelist] vsync={} {} list on card {}\n", now(), save ? "save" : "load", k + 1);
}

// Leave the SAVE/LOAD menu the way its own cancel does: run its input state
// with the cancel button pressed this frame.
void leaveMenu(recomp_context *ctx, uint32_t statePtr, uint8_t inputState) {
  g_inList = false;
  wr8(ctx, statePtr, inputState);
  wr32(ctx, kButtonsPressed, rd32(ctx, kButtonsPressed) | PADRdown);
}

// showSaveMenu: 3 initSlot1, 5 waitForSlotAnimation, 6 handleInput, 7 selectCard.
void saveMenu(recomp_context *ctx, const Overlay &ov) {
  if (!ov.ok || !shared().ok || !savelist::on())
    return;
  if (ctx->r[4] != 0) {
    g_inList = false;
    return;
  }
  g_lastPoll = now();
  const uint8_t st = rd8(ctx, ov.saveMenuState);
  if (st == 5) {
    openList(ctx, ov, true);
    wr8(ctx, ov.saveMenuState, 7);
  } else if (st == 3 && g_inList) {
    leaveMenu(ctx, ov.saveMenuState, 6);
  }
}

// loadFileMenu: 1 displaySlot1, 3 waitForSlotAnimation, 4 handleInput, 5 slotSelected.
void loadMenu(recomp_context *ctx, const Overlay &ov) {
  if (!ov.ok || !shared().ok || !savelist::on())
    return;
  if (ctx->r[4] != 0) {
    g_inList = false;
    return;
  }
  g_lastPoll = now();
  const uint8_t st = rd8(ctx, ov.loadMenuState);
  if (st == 3) {
    openList(ctx, ov, false);
    wr8(ctx, ov.loadMenuState, 5);
  } else if (st == 1 && g_inList) {
    leaveMenu(ctx, ov.loadMenuState, 4);
  }
}

// The file list's input state (1 in both): page to the previous/next card.
void filesMenu(recomp_context *ctx, const Overlay &ov, bool save) {
  if (!ov.ok || !shared().ok || !savelist::on() || !listActive() || ctx->r[4] != 0)
    return;
  const uint32_t stPtr = save ? ov.saveFilesState : ov.loadFilesState;
  const uint32_t pagePtr = save ? ov.saveFilesPage : ov.loadFilesPage;
  const uint32_t slotPtr = save ? ov.saveFilesSlot : ov.loadFilesSlot;
  if (rd8(ctx, stPtr) != 1)
    return;
  const uint32_t pressed = rd32(ctx, kButtonsPressed);
  const uint32_t repeat = rd32(ctx, kButtonRepeat);
  const uint8_t page = rd8(ctx, pagePtr), slot = rd8(ctx, slotPtr);
  int dir = 0;
  int row = -1; // the row the cursor goes to; -1 keeps it
  if (pressed & PADL1)
    dir = -1;
  else if (pressed & PADR1)
    dir = 1;
  else if ((repeat & PADLup) && page == 0 && slot == 0)
    dir = -1, row = 4;
  else if ((repeat & PADLdown) && page + slot == 4)
    dir = 1, row = 0;
  if (!dir)
    return;
  const int prev = g_mounted;
  const int k = (prev + dir + savelist::kCards) % savelist::kCards;
  if (!savelist::mount(ctx->mem->input(), k)) {
    fmt::print(stderr, "[savelist] card{}.mcd is unusable\n", k + 1);
    return;
  }
  // initSaveFileInfo reads the directory and info frames with the BIOS file
  // calls, which complete at once here (card_fs.cpp).
  if (callGuest(ctx, ov.initSaveFileInfo, 1) != 0) {
    fmt::print(stderr, "[savelist] reading card{}.mcd failed; staying on card {}\n", k + 1,
               prev + 1);
    savelist::mount(ctx->mem->input(), prev);
    callGuest(ctx, ov.initSaveFileInfo, 1);
    return;
  }
  const uint32_t info = rd32(ctx, ov.saveSlotInfo);
  for (int i = 0; i < 5; ++i) {
    const uint32_t state = rd32(ctx, info + i * kInfoSize + 4);
    const uint32_t e = ov.elements + (i + 5) * kElemSize;
    wr8(ctx, e + 5, save ? state == 0 : state < 3);   // slotUnavailable
    wr8(ctx, e + 6, rd8(ctx, info + i * kInfoSize + 0x1C)); // saveLocation
  }
  if (row >= 0) {
    // Rows sit at page + slot, slot 0..2, page 0..2 (the game's own paging).
    wr8(ctx, pagePtr, row == 0 ? 0 : 2);
    wr8(ctx, slotPtr, row == 0 ? 0 : 2);
  }
  renameHeader(ctx, ov);
  wr32(ctx, kButtonRepeat, repeat & ~(PADLup | PADLdown));
  wr32(ctx, kButtonsPressed, pressed & ~(PADL1 | PADR1));
  fmt::print("[savelist] vsync={} card {} (slots {}-{})\n", now(), k + 1, k * 5 + 1, k * 5 + 5);
}

// drawInteger(xy, value, placeDivisor): the file number of a list row is
// drawn at x 55 with divisor 10 (drawFileMenuElement). a1 becomes the global slot number
// (card-1)*5 + n: rows read NO.01..NO.50 in the game's own digits.
void drawInteger(recomp_context *ctx, const Overlay &ov) {
  if (!ov.ok || !shared().ok || !savelist::on() || !listActive())
    return;
  const uint32_t xy = ctx->r[4], value = ctx->r[5];
  if (ctx->r[6] != 10 || (xy & 0xFFFF) != 55 || value < 1 || value > 5)
    return;
  const int card = g_mounted + 1;
  psyq_entry_hook_set_arg(1, static_cast<uint32_t>(card - 1) * 5 + value);
}

// TITLE saveFileExists decides whether CONTINUE is offered by looking at
// both ports. Mount the card with the newest save on port 1 first, so a save
// on any of the 10 card files counts.
void hook_exists_ti(recomp_context *c) {
  if (title().ok && savelist::on())
    savelist::mount(c->mem->input(), newestCard(c));
}

void hook_save_m7(recomp_context *c) { saveMenu(c, menu7()); }
void hook_save_ti(recomp_context *c) { saveMenu(c, title()); }
void hook_load_m7(recomp_context *c) { loadMenu(c, menu7()); }
void hook_load_ti(recomp_context *c) { loadMenu(c, title()); }
void hook_sfiles_m7(recomp_context *c) { filesMenu(c, menu7(), true); }
void hook_sfiles_ti(recomp_context *c) { filesMenu(c, title(), true); }
void hook_lfiles_m7(recomp_context *c) { filesMenu(c, menu7(), false); }
void hook_lfiles_ti(recomp_context *c) { filesMenu(c, title(), false); }
void hook_int_m7(recomp_context *c) { drawInteger(c, menu7()); }
void hook_int_ti(recomp_context *c) { drawInteger(c, title()); }

} // namespace

bool savelist::on() { return recomp_flag("savelist"); }

int savelist::mounted() { return g_mounted; }

bool savelist::active() { return on() && menu7().ok && title().ok && shared().ok; }

input::MemoryCard *savelist::mount(input::InputController *in, int index) {
  if (!in || index < 0 || index >= kCards)
    return nullptr;
  input::MemoryCard &c = in->getMemoryCard(0);
  const auto path =
      (std::filesystem::path(g_cardDir) / fmt::format("card{}.mcd", index + 1)).string();
  if (!c.remount(path))
    return nullptr;
  g_mounted = index;
  return &c;
}

} // namespace ps1::psyq

void psyq_savelist_set_card_dir(const std::string &dir) { ps1::psyq::g_cardDir = dir; }

void psyq_register_savelist() {
  using namespace ps1::psyq;
  psyq_register_entry_hook("vs_savelist_save_m7", &hook_save_m7);
  psyq_register_entry_hook("vs_savelist_save_ti", &hook_save_ti);
  psyq_register_entry_hook("vs_savelist_load_m7", &hook_load_m7);
  psyq_register_entry_hook("vs_savelist_load_ti", &hook_load_ti);
  psyq_register_entry_hook("vs_savelist_sfiles_m7", &hook_sfiles_m7);
  psyq_register_entry_hook("vs_savelist_sfiles_ti", &hook_sfiles_ti);
  psyq_register_entry_hook("vs_savelist_lfiles_m7", &hook_lfiles_m7);
  psyq_register_entry_hook("vs_savelist_lfiles_ti", &hook_lfiles_ti);
  psyq_register_entry_hook("vs_savelist_int_m7", &hook_int_m7);
  psyq_register_entry_hook("vs_savelist_int_ti", &hook_int_ti);
  psyq_register_entry_hook("vs_savelist_exists_ti", &hook_exists_ti);
}

// Save states (runtime/save_state.h).
template <class Ar> static void savelistStateIo(Ar &a) {
  using namespace ps1::psyq;
  a.begin("SLST");
  a.io(g_mounted);
  a.io(g_inList);
  a.io(g_lastPoll);
  a.end();
}
void vs_savelist_save_state(ps1::state::Writer &w) { savelistStateIo(w); }
void vs_savelist_load_state(ps1::state::Reader &r) { savelistStateIo(r); }
