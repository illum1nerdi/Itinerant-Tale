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
// Icons come from assets/icons/ (tools/make_button_icons.py): <family>.png
// atlases and icons.toml rects. The native atlases are PNGs with stored
// (uncompressed) zlib blocks, so decodeStoredPng needs no zlib.

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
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
};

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

  /// (family, icon name) for a PS1 button, or an empty family for the
  /// game's own icon.
  using Chooser = std::function<std::pair<std::string, std::string>(uint16_t button)>;
  /// Repaints the slots that need it; returns how many were written.
  int apply(GPU &gpu, const Chooser &choose);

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
  std::map<std::string, Family> families_;
  std::vector<SlotState> slots_;
  int pageX_ = 0, pageY_ = 0, clutX_ = 0, clutY_ = 0;
};

} // namespace ps1::gpu
