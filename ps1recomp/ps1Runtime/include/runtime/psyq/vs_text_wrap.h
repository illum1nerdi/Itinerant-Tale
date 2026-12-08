#pragma once
// Line-width measuring and automatic wrapping of Vagrant Story strings (the
// encoded bytes, 0xE7 terminator not included). Pure functions; the glyph
// width table is passed in because it is game data (BATTLE.PRG's
// vs_battle_characterWidths, read from guest RAM at run time, never shipped).
//
// Model (rood-reverse printVariableWidthFont): a glyph advances x by
// widths[glyph + 0xBD * fontTable]; 0x8F (space) advances 6; {space:N} (0xFA)
// advances N (N >= 240 is N - 256); {font:5}/{font:6} select table 1/0; the
// operand codes F8/F9/FB(other)/FC and the Japanese pages add nothing;
// {br} (0xE8) and {page} (0xE5) start a new line at the box indent. A balloon
// holds charsPerLine * 12 pixels per line.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vs_text {

constexpr int kGlyphsPerFont = 0xBD;
constexpr int kWidthTableSize = 2 * kGlyphsPerFont; // bytes in the width table
constexpr int kPixelsPerBoxChar = 12;

/// Pixel width of each line (split at {br}/{page}). `font` is the starting
/// font table (1 = proportional dialogue font).
std::vector<int> lineWidths(const uint8_t *data, size_t n, const uint8_t *widths, int font = 1);

/// Widest line in pixels.
int maxLineWidth(const uint8_t *data, size_t n, const uint8_t *widths, int font = 1);

/// `data` with {br} inserted at word boundaries so no line is wider than
/// `maxPx` where that is possible (a single word wider than the box is left
/// alone). Break points are plain spaces (0x8F) and, when `wordSpace` != 0,
/// {space:wordSpace}. A continuation line repeats the line's leading
/// {space:N} indent. Existing {br}s are kept. `*lines` gets the number of
/// lines of the longest page (lines between {page}s).
std::vector<uint8_t> wrap(const uint8_t *data, size_t n, const uint8_t *widths, int maxPx,
                          int wordSpace, int font = 1, int *lines = nullptr);

} // namespace vs_text
