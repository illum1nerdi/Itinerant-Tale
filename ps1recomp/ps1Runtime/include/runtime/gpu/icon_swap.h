#pragma once

// ps1Runtime -- swap a game's button-prompt icons in VRAM for our own.
//
// The game uploads its icons once, into a 4-bit texture page. Each slot below
// is one icon rect in that page, with the CRC of the game's stock icon (a
// fact from the game config, not game data). When a slot holds the stock
// icon, or an icon we painted earlier, it is repainted with the icon for the
// device the player is using. Our icons are quantised to the page's own CLUT.
// The stock pixels are kept in memory (never on disk) so the original can
// come back. Anything else in the rect is left alone.
//
// A slot may carry a fixed palette of its own: Vagrant Story prints its
// inline button glyphs as text characters through the text palettes (grey
// ramps whose entries fades rewrite), not the icon CLUT, so those slots are
// quantised against a constant copy of the white ramp from the game config,
// never against live VRAM. Our grey shades then always land on the entries
// the game's own glyphs use, whatever palette they are later shown through.
//
// The page CLUT itself can be recoloured per family (`setClutColours`): an
// entry that only the stock icons use (VS: pink, for the square) can become a
// colour our icons need (Xbox Y yellow). Only a CLUT whose CRC is the stock
// one (`setClutGuard`), or the one we wrote, is ever touched. The recolour
// holds only while some page slot holds our icon and none falls back to the
// stock one (which would show the recoloured entries); otherwise, and for any
// other family, the stock entries come back. Each entry keeps its stock
// semi-transparency bit.
//
// Save states (not wired up yet): a slot is only recognised as the stock icon
// or the icon this IconSwap last painted. A state saved under one family and
// loaded under another leaves VRAM holding icons the slots don't recognise,
// so they would stay as they are. When save states land, store each slot's
// stock words and `ours` CRC, plus the stock CLUT, with the state (or reset
// the swap and re-upload the game's font page on load).
//
// Icons come from assets/icons/ (tools/make_button_icons.py): <family>.png
// atlases and icons.toml rects. The native atlases are PNGs with stored
// (uncompressed) zlib blocks, so decodeStoredPng needs no zlib.

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ps1::gpu {

class GPU;

struct Image {
  int w = 0, h = 0;
  std::vector<uint8_t> rgba; // w * h * 4
};

/// Decodes an 8-bit RGBA, non-interlaced PNG whose zlib stream uses only
/// stored blocks and whose rows all use filter 0. Checksums are not checked.
bool decodeStoredPng(std::span<const uint8_t> file, Image &out, std::string &err);

/// 4-bit texels for the w x h region of `img` at (x, y): alpha < 128 is
/// index 0 (transparent), anything else the nearest of CLUT entries 1..15.
/// Packed 4 per 16-bit word, low nibble first; `w` must be a multiple of 4.
std::vector<uint16_t> quantize4(const Image &img, int x, int y, int w, int h,
                                const std::array<uint16_t, 16> &clut);

uint32_t crc32Words(const uint16_t *words, size_t n);

struct IconSlot {
  int tx = 0, ty = 0, w = 0, h = 0; // texels within the page; w % 4 == 0
  uint16_t button = 0;              // PS1 pad button the icon shows
  bool inlineStyle = false;         // the atlas's 12x9 inline variant
  uint32_t stockCrc = 0;            // crc32Words of the game's own icon
  /// A fixed palette to quantise against instead of the page CLUT.
  std::optional<std::array<uint16_t, 16>> palette;
};

/// One `clut_colours` entry from the game config: `key` must be 1..15 and
/// `value` a 15-bit BGR colour. False (and `err`) otherwise.
bool parseClutColour(std::string_view key, int64_t value, int &entry, uint16_t &colour,
                     std::string &err);

class IconSwap {
public:
  /// Loads <family>.png for each family in `dir`/icons.toml.
  bool load(const std::string &dir, std::string &err);
  /// Loads one family from memory (tests). `shortRects`: optional 16x12
  /// variants, used for a non-inline slot whose size the native rect misses.
  void addFamily(const std::string &family, Image atlas,
                 std::map<std::string, std::array<int, 4>> native,
                 std::map<std::string, std::array<int, 4>> inl,
                 std::map<std::string, std::array<int, 4>> shortRects = {});

  void setPage(int wordX, int wordY, int clutX, int clutY);
  void addSlot(const IconSlot &slot);
  bool empty() const { return slots_.empty() || families_.empty(); }

  /// The CRC-32 (crc32Words) of the page CLUT as the game uploads it. Without
  /// it the CLUT is never written.
  void setClutGuard(uint32_t stockCrc) { clutStockCrc_ = stockCrc; }
  /// While `family` is shown, page CLUT entry k (1..15) becomes colour v
  /// (15-bit BGR) for each (k, v).
  void setClutColours(const std::string &family, std::map<int, uint16_t> entries);

  /// (family, icon name) for a PS1 button, or an empty family for the
  /// game's own icon.
  using Chooser = std::function<std::pair<std::string, std::string>(uint16_t button)>;
  /// Repaints the slots that need it; returns how many were written.
  /// `family`: the family on show, for setClutColours.
  int apply(GPU &gpu, const Chooser &choose, const std::string &family = {});
  /// Whether the last apply() wrote the page CLUT.
  bool clutWritten() const { return clutWritten_; }

private:
  struct Family {
    Image atlas;
    std::map<std::string, std::array<int, 4>> native, inl, shortRects;
  };
  struct SlotState {
    IconSlot slot;
    std::vector<uint16_t> stock; // the game's words, once seen
    uint32_t ours = 0;           // crc of what we last painted (0: nothing)
    std::string key;             // what that was
  };
  /// The page CLUT for `family`: recoloured, restored, or left alone.
  bool applyClut(GPU &gpu, const std::string &family, std::array<uint16_t, 16> &clut);

  std::map<std::string, Family> families_;
  std::vector<SlotState> slots_;
  int pageX_ = 0, pageY_ = 0, clutX_ = 0, clutY_ = 0;
  uint32_t clutStockCrc_ = 0, clutOurs_ = 0;
  std::array<uint16_t, 16> clutStock_{};
  bool haveClutStock_ = false, clutWritten_ = false;
  std::map<std::string, std::map<int, uint16_t>> clutColours_;
};

} // namespace ps1::gpu
