#pragma once
// Vagrant Story's own fonts for host-drawn screens (the second screen), built
// at run time from the player's disc: the glyph art is read out of the game's
// font page in VRAM (uploaded from the disc at boot) and the widths out of
// BATTLE.PRG's tables in guest RAM. Nothing here is shipped; without a disc
// (or before the field is loaded) the host's own menu font is used.
//
// Two fonts, as the game's menus use them (rood-reverse names):
//   - Caps: vs_battle_renderTextRaw's small capitals (COMMAND, MENU, MAP):
//     texture page x=768, 4-bit, CLUT (864,223); characters ' '..'Z'; glyph
//     c at u = index[c] & 0xFE, v = (index[c] & 1) * 10 + 76, 10 rows high,
//     widths 4-bit packed (D_800EB7B4), pair kerning for A-Z (D_800EB708).
//   - Text: the menu-row / dialogue font (vs_mainMenu_renderRowLabel): page
//     x=832, 4-bit, 12x12 cells, 21 per row, CLUT (896 + 16 * colour, 222);
//     game code b at u = (b % 21) * 12, v = (b / 21) * 12; it advances by
//     vs_battle_characterWidths[b] (table 0, the menus' widths); a space
//     advances 6.
//
// Pure: unit-tested in test_game_font.cpp with a synthetic VRAM.

#include "runtime/ui/menu.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace ps1::ui {

struct GameGlyph {
  int w = 0, h = 0; // advance (and art width) and art height
  int artW = 0;     // columns of art stored (>= w for the text font's cells)
  std::vector<Rgb> px; // artW x h, row-major
  std::vector<uint8_t> on; // 1 where the texel is opaque
};

struct GameFont {
  std::array<GameGlyph, 128> glyphs; // by ASCII code
  std::vector<uint8_t> kern;          // caps: 2-bit pair kerning, 26x26 A-Z
  int lineH = 10;
  int spaceW = 6;
  bool capsOnly = false; // lowercase draws as capitals
  bool empty() const;
};

struct GameFonts {
  GameFont caps, text;
};

/// The guest-RAM tables the fonts need (copied out by the host).
struct GameFontTables {
  std::array<uint8_t, 30> capsWidths{}; // D_800EB7B4: 4-bit widths from ' '
  std::array<uint8_t, 59> capsIndex{};  // D_800EB7D4: glyph index from ' '
  std::array<uint8_t, 169> capsKern{};  // D_800EB708: 2-bit pair kerning
  std::array<uint8_t, 189> textWidths{}; // vs_battle_characterWidths table 0
};

/// Plausibility check of the tables (BATTLE.PRG loaded): letters have widths.
bool gameFontTablesLookValid(const GameFontTables &t);

/// Builds both fonts from `vram` (1024 x 512 16-bit words). Null when the
/// font page or its CLUTs aren't there (no glyph art for 'A').
std::shared_ptr<const GameFonts> buildGameFonts(const uint16_t *vram, const GameFontTables &t);

/// The game's text code of an ASCII character (debug::vs::decodeText's
/// inverse): '0'-'9' 0-9, 'A'-'Z' 10-35, 'a'-'z' 36-61, punctuation from
/// 0x8F; -1 when the game has none.
int gameTextCode(char c);

/// True when every character of `s` is in `f` (accents and kana are not).
bool gameFontCovers(const GameFont &f, std::string_view s);
int gameTextWidth(const GameFont &f, std::string_view s);
/// Draws `s` with its top at y, the glyph art multiplied by `color` (white art
/// gives `color`). Returns the width.
int drawGameText(Canvas &c, const GameFont &f, int x, int y, std::string_view s, Rgb color);

} // namespace ps1::ui
