#pragma once

// The player's game files (their disc image): where the runtime finds them,
// and the quick check that a chosen image is the right game and readable
// (ROADMAP "First Boot menu" -> "Game files first").
//
// resolveGameFiles() picks the image from, highest first: PS1_DISC, the
// command line's disc argument, settings.toml [disc] path (what the First
// Boot menu's game-files page saved), and the default (the game config's
// [disc] image, or the image beside a .boot.exe). The first one given is the
// one used: when its file is missing the runtime asks for the game files
// again (or, in a scripted run, stops with an error) rather than quietly
// falling back to a lower one.
//
// checkGameFiles() opens the image with the runtime's own reader, reads
// SYSTEM.CNF's boot executable, compares its serial with the known dumps
// ([disc] known_dumps) and reads the image's last sector of the ISO 9660
// volume, so a wrong disc, an unsupported format and a truncated dump all
// get a message the player can act on. It doesn't hash the whole image: that
// stays on the background verifier (disc_verify.h).
//
// No SDL: unit-tested in test_game_files.cpp.

#include "runtime/cdrom/disc_verify.h"

#include <filesystem>
#include <functional>
#include <string>

namespace ps1::cdrom {

struct GameFilesCandidates {
  std::string env;         // PS1_DISC
  std::string commandLine; // the disc argument
  std::string settings;    // settings.toml [disc] path
  std::string fallback;    // the config's [disc] image (PS1_DISC_DEFAULT for tests)
};

enum class GameFilesSource { None, Env, CommandLine, Settings, Default };
const char *gameFilesSourceName(GameFilesSource s);

struct GameFilesResolution {
  GameFilesSource source = GameFilesSource::None; // None: no disc wanted at all
  std::string path;   // the candidate used (empty with None)
  bool found = false; // `path` is an existing file
};

/// The first non-empty candidate, and whether its file exists (`exists`
/// defaults to std::filesystem::is_regular_file).
GameFilesResolution
resolveGameFiles(const GameFilesCandidates &c,
                 const std::function<bool(const std::string &)> &exists = {});

struct GameFilesCheck {
  bool ok = false;
  std::string message; // why not (for the player), or a warning when ok
  std::string serial;  // "SLUS-01040"
  std::string format;  // "BIN/CUE", "CHD", ...
};

/// Opens `image` and checks it's `db`'s game (any PlayStation disc without a
/// table) and readable to the end of its file system.
GameFilesCheck checkGameFiles(const std::filesystem::path &image, const DumpDb *db);

/// The image formats DiscImage::open reads (lower case, with the dot), for
/// a file browser's filter.
bool isDiscImageExtension(const std::string &ext);

} // namespace ps1::cdrom
