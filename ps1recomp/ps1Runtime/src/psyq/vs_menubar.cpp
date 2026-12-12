// Vagrant Story: a "Settings" bar on the in-game COMMAND menu (ROADMAP
// "Settings as a real title-menu entry and an in-game main-menu bar").
//
// The COMMAND list (Items / Status / Map / Data / Options / Score / Quick
// Manual, plus the ability groups later in the game) is func_800C930C
// (BATTLE 0x800C930C, rood-reverse 5BF94.c). It owns ten rows of
// vs_battle_menuItems (item i at base + 64*i, set by vs_battle_setMenuItem),
// one per bit 0-9 of vs_main_settings.menuFlags, stacked 16 pixels apart from
// y = 18, and slides them in from the right (vs_battle_rowAnimationSteps). All
// ten bits can be in use, so the new bar is an eleventh row, item 10, which
// the game's other code already treats like any item (the submenus' fly-out
// clears items 0-31; vs_battle_menuItems has 40 of them). It is drawn by the
// game's own setMenuItem and font with the game's own slide-in, bar gradient,
// highlight and cursor; the label "SETTINGS" (capitals, as the other COMMAND labels) is encoded in the game's text
// codes and copied into the item by setMenuItem. Nothing is read from disc,
// painted or shipped.
//
// The game's loop knows ten rows, so this hook (entry of func_800C930C, mode 0
// = the per-frame update) does the eleventh's part, then lets the game run:
//   - slide-in: the item steps down its own animationStep exactly as the
//     others do, starting at 9 + (rows), so it lands with the last of them;
//   - Down on the last row / Up on the first row move the cursor to the bar
//     instead of wrapping (the d-pad bits are taken from the game's
//     vs_main_buttonRepeat for that frame, so it doesn't also move);
//   - with the bar selected, Up/Down go back to the last/first row, Circle
//     (the game's own PADRright, whatever the confirm layout) opens the port's
//     Settings menu with the game paused, and Triangle/Cross close the COMMAND
//     menu as always;
//   - the cursor sprite (vs_battle_drawCursor, called from func_800C930C) is
//     drawn on the bar's row, and the row the game thinks is selected is
//     un-highlighted for that frame.
// The selection lives in the item itself (item 10's `selected` byte, zeroed
// whenever the game rebuilds the list), so there is no host state to lose on a
// save state load.
// Only the base release (USA); elsewhere there's no bar.
//
// The Bestiary row (user request 2026-12-12) is a twelfth row, item 11, drawn
// the same way just above SETTINGS: the cursor goes rows -> BESTIARY ->
// SETTINGS -> rows. Circle on it opens the port's Bestiary screen with the
// game paused (main_host.cpp), as SETTINGS opens Settings. Its label is the
// port's own text, bestiary.command in assets/lang, written in the game's
// font (capitals; "BESTIARY" when a translation uses letters the font lacks).

#include "runtime/cpu_context.h"
#include "runtime/psyq/psyq_registry.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/psyq/vs_guest.h"
#include "runtime/psyq/vs_text_codec.h"
#include "runtime/release.h"

#include <fmt/format.h>

#include "runtime/ui/strings.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace ps1::psyq::guest;

constexpr uint32_t kFnUpdate = 0x800C930C;       // func_800C930C: the COMMAND list
constexpr uint32_t kFnUpdateEnd = kFnUpdate + 0x600;
constexpr uint32_t kFnSelectSfx = 0x800C02F0;    // vs_battle_playMenuSelectSfx
constexpr uint32_t kFnChangeSfx = 0x800C02F8;    // vs_battle_playMenuChangeSfx
constexpr uint32_t kSettings = 0x80060020;       // vs_main_settings; menuFlags at +2
constexpr uint32_t kMenuItems = 0x800EB9C0;      // vs_battle_menuItems (pointer)
constexpr uint32_t kRowSteps = 0x800EBBC8;       // vs_battle_rowAnimationSteps (signed char)
constexpr uint32_t kSelection = 0x800F4E70;      // vs_battle_submenuStates[0]
constexpr uint32_t kAnim = 0x800F4CC0;           // D_800F4CC0: < 0 while the rows slide in
constexpr uint32_t kButtonRepeat = 0x8005DFDC;   // vs_main_buttonRepeat
constexpr uint32_t kButtonsPressed = 0x8005E1D0; // vs_main_buttonsPressed.all

constexpr uint32_t kMenuLoading = 0x800F51C3;    // vs_battle_menuState.loading
constexpr uint32_t kItemSize = 64;
enum ItemField { kState = 0, kBgWidth = 2, kAnimStep = 3, kSelected = 6, kUnselectable = 7,
                 kX = 20, kY = 22, kText = 28 };

// The extra rows, top to bottom: BESTIARY (item 11), then SETTINGS (item 10,
// the first one added, kept as it was).
constexpr int kBars = 2;
constexpr int kBarItems[kBars] = {11, 10};
constexpr int kBestiaryBar = 0, kSettingsBar = 1;
constexpr uint32_t kUp = 1u << 12, kDown = 1u << 14; // PADLup, PADLdown
constexpr uint32_t kCancelTri = 1u << 4, kCircle = 1u << 5, kCancelCross = 1u << 6;

void (*g_pauseHandler)() = nullptr;
void (*g_bestiaryHandler)() = nullptr;
void (*g_openHandler)() = nullptr;

uint32_t itemAddr(uint32_t base, int i) { return base + kItemSize * i; }

int rowsOn(uint16_t flags) {
  int n = 0;
  for (int i = 0; i < 10; ++i)
    n += (flags >> i) & 1;
  return n;
}

// vs_battle_setMenuItem(10, x, y, 126, 0, "SETTINGS"), written straight into
// the item (the game's function: state 1, width, background width, zeroed
// 0x3C bytes from gradientState, x, y, the text copied up to its terminator).
// Done here rather than by a guest call because this runs while MAINMENU may
// still be loading under the interpreter's feet.
void placeBar(recomp_context *ctx, uint32_t item, int row, int step,
              const std::vector<uint8_t> &label) {
  const int x = 194 + rd8(ctx, kRowSteps + step); // the steps are unsigned bytes
  wr8(ctx, item + kState, 1);
  wr8(ctx, item + 1, 126);
  wr8(ctx, item + kBgWidth, 0);
  for (uint32_t i = 4; i < 4 + 0x3C; ++i)
    wr8(ctx, item + i, 0);
  wr16(ctx, item + kX, static_cast<uint16_t>(x));
  wr16(ctx, item + kY, static_cast<uint16_t>(row * 16 + 18));
  for (size_t i = 0; i < label.size(); ++i)
    wr8(ctx, item + kText + static_cast<uint32_t>(i), label[i]);
}

const std::vector<uint8_t> &barLabel(int bar) {
  static const std::vector<uint8_t> settings = vs_menubar_label(); // packs load before the game runs
  static std::vector<uint8_t> bestiary;
  if (bar == kSettingsBar)
    return settings;
  bestiary = vs_bestiary_label(); // the language can change in Settings
  return bestiary;
}

bool menuLoading(recomp_context *ctx) {
  // vs_battle_menuState.loading: MAINMENU is still being read. The game then
  // renders only items 0-9, so the bar isn't on screen yet.
  return rd8(ctx, kMenuLoading) != 0;
}

bool itemsValid(uint32_t base) { return base >= 0x80000000u && base < 0x80200000u; }

// The COMMAND list's per-frame update (mode 0), before the game's own.
void hook_menubar(recomp_context *ctx) {
  if (!ps1::release::isBase())
    return;
  // Mode 2 is the opening from the field / battle (the game's menu-open call,
  // BATTLE 5BF94.c ~3165, right after it sets menuFlags); mode 1 is MAINMENU
  // coming back from a submenu. At mode 2 the displayed picture is the last
  // frame without the COMMAND menu: the host keeps a copy for the live preview.
  if (ctx->r[4] == 2 && g_openHandler)
    g_openHandler();
  if (ctx->r[4] != 0)
    return;
  const uint32_t base = rd32(ctx, kMenuItems);
  if (!itemsValid(base))
    return;
  const uint16_t flags = rd16(ctx, kSettings + 2);
  const int rows = rowsOn(flags);
  if (!rows)
    return;
  uint32_t bars[kBars];
  for (int b = 0; b < kBars; ++b)
    bars[b] = itemAddr(base, kBarItems[b]);
  const int anim = static_cast<int32_t>(rd32(ctx, kAnim));

  if (anim < 0) {
    // Sliding in. The list was just rebuilt (all items zero): start each
    // bar's own animation so that they land after the last row, in turn.
    for (int b = 0; b < kBars; ++b) {
      const uint32_t bar = bars[b];
      if (rd8(ctx, bar + kState) == 0 && rd8(ctx, bar + kAnimStep) == 0)
        wr8(ctx, bar + kAnimStep, static_cast<uint8_t>(9 + rows + b));
      int step = rd8(ctx, bar + kAnimStep);
      if (step != 0)
        wr8(ctx, bar + kAnimStep, static_cast<uint8_t>(--step));
      placeBar(ctx, bar, rows + b, step, barLabel(b));
    }
    return;
  }
  for (int b = 0; b < kBars; ++b) {
    const uint32_t bar = bars[b];
    if (rd8(ctx, bar + kState) == 0) { // no slide-in seen (a state loaded mid-way): in place
      placeBar(ctx, bar, rows + b, 0, barLabel(b));
    } else if (int step = rd8(ctx, bar + kAnimStep); step != 0) {
      // The game's slide-in is over but this bar started later than the last
      // row (SETTINGS one step after BESTIARY): finish it, or it stays a step
      // short, its bar and label a few pixels right of the others (seen in
      // widescreen, where the bar's end isn't cut off by the screen edge).
      wr8(ctx, bar + kAnimStep, static_cast<uint8_t>(--step));
      wr16(ctx, bar + kX, static_cast<uint16_t>(194 + rd8(ctx, kRowSteps + step)));
    }
  }

  if (menuLoading(ctx)) {
    // Invisible for now: no selecting them, no wrapping onto them.
    for (int b = 0; b < kBars; ++b)
      wr8(ctx, bars[b] + kSelected, 0);
    return;
  }

  BarIn in;
  in.flags = flags;
  in.bars = kBars;
  for (int b = 0; b < kBars; ++b)
    if (rd8(ctx, bars[b] + kSelected) != 0) {
      in.onBar = true;
      in.bar = b;
      break;
    }
  in.sel = rd8(ctx, kSelection);
  const uint32_t pressed = rd32(ctx, kButtonsPressed), repeat = rd32(ctx, kButtonRepeat);
  in.up = (repeat & kUp) != 0;
  in.down = (repeat & kDown) != 0;
  in.confirm = (pressed & kCircle) != 0;
  in.cancel = (pressed & (kCancelTri | kCancelCross)) != 0;
  const BarStep out = vs_menubar_step(in);

  if (out.takeDirections)
    wr32(ctx, kButtonRepeat, repeat & ~(kUp | kDown));
  if (out.takeConfirm)
    wr32(ctx, kButtonsPressed, pressed & ~kCircle);
  if (out.change)
    callGuest(ctx, kFnChangeSfx);
  if (out.select)
    callGuest(ctx, kFnSelectSfx);
  if (out.onBar != in.onBar || (out.onBar && out.bar != in.bar))
    fmt::print("[menubar] {} bar {}\n", out.bar == kBestiaryBar ? "Bestiary" : "Settings",
               out.onBar ? "selected" : "left");
  for (int b = 0; b < kBars; ++b) // closing: not lit
    wr8(ctx, bars[b] + kSelected, (out.onBar && !in.cancel && out.bar == b) ? 1 : 0);
  if (out.onBar) {
    // The game's cursor logic works on a real row: park it on one that is
    // selectable (it shows no "can't use that now" box for it).
    int park = in.sel;
    for (int s = 9; s >= 0; --s)
      if (((flags >> s) & 1) && rd8(ctx, itemAddr(base, s) + kUnselectable) == 0) {
        park = s;
        break;
      }
    wr8(ctx, kSelection, static_cast<uint8_t>(park));
  } else if (out.sel != in.sel) {
    wr8(ctx, kSelection, static_cast<uint8_t>(out.sel));
  }
  if (out.open && out.bar == kBestiaryBar) {
    fmt::print("[menubar] Bestiary opened from the COMMAND menu\n");
    if (g_bestiaryHandler)
      g_bestiaryHandler();
  } else if (out.open) {
    fmt::print("[menubar] Settings opened from the COMMAND menu\n");
    if (g_pauseHandler)
      g_pauseHandler();
    // (No selection flash: a row's flash ends in a submenu; here the menu stays.)
  }
}

// vs_battle_drawCursor(animStep, row), as the COMMAND list calls it: with the
// bar selected the cursor goes to the bar's row, and the row the game thinks
// is selected isn't lit.
void hook_cursor(recomp_context *ctx) {
  const uint32_t ra = ctx->r[31];
  if (ra < kFnUpdate || ra >= kFnUpdateEnd || !ps1::release::isBase())
    return;
  const uint32_t base = rd32(ctx, kMenuItems);
  if (!itemsValid(base))
    return;
  int on = -1;
  for (int b = 0; b < kBars; ++b)
    if (rd8(ctx, itemAddr(base, kBarItems[b]) + kSelected) != 0) {
      on = b;
      break;
    }
  if (on < 0)
    return;
  const int rows = rowsOn(rd16(ctx, kSettings + 2));
  const int sel = rd8(ctx, kSelection);
  if (sel < 10)
    wr8(ctx, itemAddr(base, sel) + kSelected, 0);
  psyq_entry_hook_set_arg(1, static_cast<uint32_t>(rows + on));
}

} // namespace

// ---- the pure part (unit-tested, test_vs_menubar.cpp) -----------------------

BarStep vs_menubar_step(const BarIn &in) {
  BarStep out;
  const int bars = std::max(1, in.bars);
  out.onBar = in.onBar;
  out.bar = std::clamp(in.bar, 0, bars - 1);
  out.sel = in.sel;
  const uint16_t rows = in.flags & 0x3FF;
  if (!rows)
    return out;
  int first = 0, last = 9;
  while (!((rows >> first) & 1))
    ++first;
  while (!((rows >> last) & 1))
    --last;
  if (!in.onBar) {
    if (in.confirm || in.cancel)
      return out; // the game's own: open the row / close the menu
    if ((in.down && in.sel == last) || (in.up && in.sel == first)) {
      out.onBar = true;
      out.bar = in.down && in.sel == last ? 0 : bars - 1; // down: the top bar
      out.takeDirections = out.change = true;
    }
    return out;
  }
  // On the bar the game must see no confirm and no direction.
  if (in.cancel) {
    // Closes the COMMAND menu, as ever. A confirm in the same frame must not
    // reach the game, which checks confirm first and would open the parked row.
    out.takeConfirm = true;
    return out;
  }
  out.takeDirections = true;
  if (in.confirm) {
    out.takeConfirm = out.select = out.open = true;
  } else if (in.up) {
    if (out.bar > 0) {
      --out.bar;
    } else {
      out.onBar = false;
      out.sel = last;
    }
    out.change = true;
  } else if (in.down) {
    if (out.bar < bars - 1) {
      ++out.bar;
    } else {
      out.onBar = false;
      out.sel = first;
    }
    out.change = true;
  }
  return out;
}

std::vector<uint8_t> vs_menubar_label() {
  std::vector<uint8_t> v;
  vs_text::encode("SETTINGS", 0, v); // capitals, as every COMMAND label
  std::vector<uint8_t> tr;
  if (vs_text_translate(v.data(), v.size(), tr) && !tr.empty()) {
    if (tr.size() > 30)
      tr.resize(30);
    v = std::move(tr);
  }
  v.push_back(0xFF); // vs_char_terminator
  return v;
}

void psyq_register_menubar() {
  psyq_register_entry_hook("vs_menubar", &hook_menubar);
  psyq_register_arg_hook("vs_menubar_cursor", &hook_cursor);
}

std::vector<uint8_t> vs_bestiary_label() {
  std::vector<uint8_t> v;
  std::string text = ps1::ui::tr("bestiary.command");
  for (char &ch : text)
    if (ch >= 'a' && ch <= 'z')
      ch = static_cast<char>(ch - 'a' + 'A');
  if (text.empty() || !vs_text::encode(text, 0, v) || v.size() > 30) {
    v.clear();
    vs_text::encode("BESTIARY", 0, v); // the font can't write the translation
  }
  v.push_back(0xFF); // vs_char_terminator
  return v;
}

void vs_menubar_set_pause_handler(void (*handler)()) { g_pauseHandler = handler; }
void vs_menubar_set_bestiary_handler(void (*handler)()) { g_bestiaryHandler = handler; }
void vs_menubar_set_open_handler(void (*handler)()) { g_openHandler = handler; }
