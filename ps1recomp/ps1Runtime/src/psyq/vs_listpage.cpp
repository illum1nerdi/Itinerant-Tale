// Vagrant Story: L2/R2 page up / page down in the menus' item lists
// ([game] list_paging, flag "listpaging"; PS1_LIST_PAGING=0/1 overrides).
//
// Every scrolling item list of the menus is MAINMENU's one list widget
// (vs_mainmenu_setMenuRows builds it, vs_mainMenu_renderItemsList runs it
// every frame; names and layout from rood-reverse, CC0): the Items screens'
// lists, the storage chest's REMOVE/STORE lists, and the other menus built
// on vs_mainmenu_setMenuRows. Up/Down move one row (and wrap at the ends);
// L2/R2 are unused there. The hook on renderItemsList moves the cursor a
// visible page (10 rows less the list's top offset) before the list reads
// the pad: the same screen row on the new page where it can, clamped to the
// first/last row at the ends, with the game's cursor sound; at the first/
// last row a press plays the game's "invalid" sound. The rows are redrawn
// the way the list's own scrolling redraws them.

#include "runtime/cpu_context.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/release.h"
#include "runtime/psyq/vs_guest.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>

namespace ps1::psyq {
namespace {
using namespace guest;

// MAINMENU (0x800F9800) list statics (USA values).
uint32_t kItemsListRow = 0x801023D0; // vs_mainMenu_itemsListRow (17: taking input)
uint32_t kItemsText = 0x801023D4;    // itemsText: non-zero while a list is up
uint32_t kSelectedRow = 0x801023D8;  // selectedRow (int): screen row of the cursor
uint32_t kRowInfo = 0x801023DD;      // subMenuRowInfo: rows hidden at the top
uint32_t kPage = 0x801023DE;         // subMenuPage: first list row on screen
uint32_t kRowX = 0x801023DF;         // menuRowYOffset (an x offset in fact)
uint32_t kRowCount = 0x801023E0;     // subMenuRowCount (u16)
uint32_t fnInitItemRow = 0x801008F0; // initItemRow(row, x): sets up one row
uint32_t fnGetMenuItem = 0x800C8E48; // BATTLE vs_battle_getMenuItem
uint32_t fnPlayChangeSfx = 0x800C02F8;
uint32_t fnPlayInvalidSfx = 0x800C02E0;
uint32_t kButtonsPressed = 0x8005E1D0; // vs_main_buttonsPressed.all
uint32_t kButtonRepeat = 0x8005DFDC;   // vs_main_buttonRepeat
constexpr uint32_t PADL2 = 1 << 0, PADR2 = 1 << 1;
// vs_MenuItem fields.
constexpr uint32_t kItemGradient = 4, kItemScrollable = 5, kItemSelected = 6;
constexpr uint8_t kScrollDown = 2;

// Per-release addresses: the variables above hold the USA values; on another
// release each comes from [groups.chest] of configs/release_addresses.toml.
// If one didn't port, the hook does nothing there (never a USA address on
// another disc).
struct Bind {
  uint32_t *var;
  const char *module;
};
const Bind kBinds[] = {
    {&kItemsListRow, "MAINMENU"},
    {&kItemsText, "MAINMENU"},
    {&kSelectedRow, "MAINMENU"},
    {&kRowInfo, "MAINMENU"},
    {&kPage, "MAINMENU"},
    {&kRowX, "MAINMENU"},
    {&kRowCount, "MAINMENU"},
    {&fnInitItemRow, "MAINMENU"},
    {&fnGetMenuItem, "BATTLE"},
    {&fnPlayChangeSfx, "BATTLE"},
    {&fnPlayInvalidSfx, "BATTLE"},
    {&kButtonsPressed, "BOOT"},
    {&kButtonRepeat, "BOOT"},
};

bool ready() {
  static const bool ok = [] {
    if (release::isBase())
      return true;
    uint32_t out[std::size(kBinds)];
    for (size_t i = 0; i < std::size(kBinds); ++i) {
      out[i] = release::at(kBinds[i].module, *kBinds[i].var);
      if (!out[i]) {
        fmt::print(stderr, "[list] paging off on {}: {} 0x{:08X} did not port\n",
                   release::current().serial, kBinds[i].module, *kBinds[i].var);
        return false;
      }
    }
    for (size_t i = 0; i < std::size(kBinds); ++i)
      *kBinds[i].var = out[i];
    return true;
  }();
  return ok;
}

// The hook on vs_mainMenu_renderItemsList (MAINMENU 0x80100A5C).
void hook_list_page(recomp_context *ctx) {
  if (!recomp_flag("listpaging") || !ready() || rd8(ctx, kItemsListRow) != 17 || rd32(ctx, kItemsText) == 0)
    return;
  const uint32_t repeat = rd32(ctx, kButtonRepeat) & (PADL2 | PADR2);
  if (repeat != PADL2 && repeat != PADR2)
    return; // neither, or both
  const int dir = repeat == PADR2 ? 1 : -1;
  const int rows = rd16(ctx, kRowCount);
  const int info = rd8(ctx, kRowInfo);
  const int visible = 10 - info;
  const int row = static_cast<int>(rd32(ctx, kSelectedRow));
  const int page = rd8(ctx, kPage);
  if (rows <= 0 || visible <= 0 || row < 0 || row >= visible)
    return;
  const int abs = row + page;
  const int target = std::clamp(abs + dir * visible, 0, rows - 1);
  if (target == abs) {
    if (rd32(ctx, kButtonsPressed) & repeat)
      callGuest(ctx, fnPlayInvalidSfx);
    return;
  }
  int newPage = 0;
  if (rows > visible) {
    const int last = rows - visible;
    newPage = std::clamp(page + dir * visible, 0, last);
    // The list's own scrolling keeps the cursor off the top row unless on the
    // first page, and off the bottom row unless on the last.
    if (target - newPage == 0 && newPage > 0)
      --newPage;
    if (target - newPage == visible - 1 && newPage < last)
      ++newPage;
  }
  const int newRow = target - newPage;

  wr8(ctx, callGuest(ctx, fnGetMenuItem, static_cast<uint32_t>(row + info * 10)) + kItemSelected,
      0);
  wr32(ctx, kSelectedRow, static_cast<uint32_t>(newRow));
  wr8(ctx, kPage, static_cast<uint8_t>(newPage));
  if (newPage != page) {
    // As renderItemsList redraws after a scroll: every row again, each keeping
    // the highlight fade of the list row it shows if that was on screen.
    const int shown = std::min(rows, visible);
    std::array<uint8_t, 10> fade{};
    for (int i = 0; i < shown; ++i)
      fade[i] = rd8(ctx, callGuest(ctx, fnGetMenuItem, static_cast<uint32_t>(i + info * 10)) +
                             kItemGradient);
    const uint32_t x = static_cast<uint32_t>(194 - rd8(ctx, kRowX));
    for (int i = 0; i < shown; ++i) {
      const uint32_t item = callGuest(ctx, fnInitItemRow, static_cast<uint32_t>(i), x);
      const int was = newPage + i - page; // its screen row before, if on screen
      wr8(ctx, item + kItemGradient, was >= 0 && was < shown ? fade[was] : 0);
      if (i == visible - 1 && newPage + visible < rows)
        wr8(ctx, item + kItemScrollable, kScrollDown);
    }
  }
  callGuest(ctx, fnPlayChangeSfx);
  fmt::print("[list] page {} to row {} of {}\n", dir > 0 ? "down" : "up", target + 1, rows);
}

} // namespace
} // namespace ps1::psyq

void psyq_register_listpage() {
  using namespace ps1::psyq;
  psyq_register_entry_hook("vs_list_page", &hook_list_page);
}
