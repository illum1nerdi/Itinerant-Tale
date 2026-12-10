#pragma once
// The Japanese disc's own font for the port's menus.
//
// The Japanese release (SLPS-02377) draws its text from a 12x11, 2-bit font in
// BATTLE/SYSTEM.DAT section 7, in the game's own glyph order. Which character
// each glyph is comes from configs/jp_text_codes.txt (embedded at build: codes
// and characters only). The pixels are read from the user's own disc at run
// time and never stored. Characters the table lacks keep the bundled font's
// glyph (runtime/ui/menu.h, setCjkGlyphs).
#include <cstdint>
#include <map>
#include <string_view>
#include <vector>

#include "runtime/ui/menu.h"

namespace ps1::cdrom {
class VirtualFs;
}

namespace ps1::ui {

/// The table's text form: "<code hex> <UTF-8 character>" per line, '#' comments.
std::map<uint16_t, char32_t> parseJpTextCodes(std::string_view text);

/// The embedded configs/jp_text_codes.txt, parsed.
const std::map<uint16_t, char32_t> &jpTextCodes();

/// One 12x11 glyph of SYSTEM.DAT's section 7 as 2-bit levels (0-3), row-major;
/// empty when `code` is outside the font or the file is too short.
std::vector<uint8_t> jpDiscGlyphLevels(const std::vector<uint8_t> &systemDat, uint16_t code);

/// The menu glyph for a disc glyph: levels 2-3 inked, columns 1-10 of 12.
CjkGlyph jpMenuGlyph(const std::vector<uint8_t> &levels);

/// Every character of `codes` drawn from `systemDat`.
std::map<char32_t, CjkGlyph> jpDiscGlyphs(const std::vector<uint8_t> &systemDat,
                                          const std::map<uint16_t, char32_t> &codes);

/// On a Japanese disc: the menus' kana and kanji from the disc's font (the
/// bundled font for the rest), via setCjkGlyphs(..., "disc"). False (and
/// nothing changed) when the disc has no usable font.
bool useJpDiscFont(ps1::cdrom::VirtualFs &fs);

} // namespace ps1::ui
