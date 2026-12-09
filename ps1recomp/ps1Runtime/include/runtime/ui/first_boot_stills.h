#pragma once
// The First Boot menu's preview stills: real pictures of the game, made on
// the player's machine from the player's own disc before the guest starts.
//
// Ashley and the Dragon are posed from their models (OBJ/00.SHP with the
// first pose of OBJ/00_COM.SEQ; the Dragon's MAP/Z017U00.ZUD) in front of
// the save screen's backdrop (TITLE.PRG), lit per vertex and drawn through
// the runtime's own software GPU, so the PS1's 4x4 dither, texture
// modulation and 15-bit colour are the console's. The title screen is the
// TITLE.PRG picture. A Wine Cellar room (MAP/ZONE009.ZND + MAPnnn.MPD) is
// drawn from its baked vertex lighting, the scene with the most dither.
//
// The stills are game data: they are cached only in game_assets/ (ignored by
// git, never shipped). Without a disc the menu falls back to its original
// procedural scene (drawPreviewScene).

#include "runtime/ui/menu.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ps1::ui {

/// A still's size in PS1 pixels (4:3). Previews show it 1:1, cropped to the
/// box they have.
constexpr int kStillW = 160, kStillH = 120;

/// The ways a still can be shown. Only the console's own look is rendered:
/// the Dithering setting offers Original and High-res dither, which are the
/// same picture at the stills' 1x size, so there is nothing to compare.
enum class StillLook : int {
  Original = 0, // as the console draws it: 15-bit colour, its 4x4 dither
  Count
};

struct Still {
  std::string name; // shown in the prompt bar: "Ashley", "Dragon", ...
  int w = 0, h = 0;
  std::vector<uint8_t> rgb[static_cast<int>(StillLook::Count)]; // w*h*3 each
  const std::vector<uint8_t> &look(StillLook l) const {
    const auto &v = rgb[static_cast<int>(l)];
    return v.empty() ? rgb[0] : v;
  }
};

/// Reads a file from the disc's file system ("OBJ/00.SHP"); nullopt if absent.
using DiscFileReader = std::function<std::optional<std::vector<uint8_t>>(const std::string &)>;

/// Renders every still it can from the disc (those whose files are missing or
/// don't parse are left out, with a line in `log`). `roomOverride`: a
/// "ZONEnnn:MAPnnn" pair in place of the default room (measuring).
std::vector<Still> renderFirstBootStills(const DiscFileReader &read, std::string &log,
                                         const std::string &roomOverride = {});

/// The cache (game_assets/first_boot/stills.bin): `key` names the disc and
/// the renderer's version; a load with another key fails.
bool saveStills(const std::filesystem::path &file, uint64_t key, const std::vector<Still> &stills);
bool loadStills(const std::filesystem::path &file, uint64_t key, std::vector<Still> &stills);
/// The renderer's version, part of the cache key: bump it when the stills
/// would look different.
constexpr uint32_t kStillsVersion = 4; // 4: triangle UVs paired as the game does (vertex k, pair k+1); 3: the SHP texture read at its true offset (Ashley's face); 2: only Original

/// Draws `s` 1:1 into a window frame at (x, y), w x h, cropped about its
/// centre to fit.
void drawStill(Canvas &c, int x, int y, int w, int h, const Still &s,
               StillLook look = StillLook::Original);

} // namespace ps1::ui
