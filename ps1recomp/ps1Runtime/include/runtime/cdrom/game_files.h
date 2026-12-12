#pragma once

// The player's game files (their disc image): where the runtime finds them,
// and the quick check that a chosen image is the right game and readable
// (ROADMAP "First Boot menu" -> "Game files first").
//
// resolveGameFiles() looks for the image before the First Boot menu, in
// this order (user decision, 2026-12-07):
//   1. PS1_DISC, then the command line's disc argument (developer use). The
//      first one given is the one used: when its file is missing the runtime
//      asks for the game files (or, in a scripted run, stops with an error)
//      rather than look further.
//   2. DISC/ in the install root (installRoot()): the first valid image.
//   3. settings.toml [disc] path (saved by the game-files page or a find).
//   4. The default: the config's [disc] image (PS1_DISC_DEFAULT for tests).
//   5. A sweep of the install root's tree (sweepForGameFiles()), bounded by
//      depth, time and entry count, skipping build, cache and VCS folders.
// Steps 2..5 only take an image that passes `valid` (checkGameFiles() in the
// runtime). A find in 2 or 5 is saved as [disc] path by the caller. When
// nothing is found, the game-files page comes next.
//
// checkGameFiles() opens the image with the runtime's own reader, reads
// SYSTEM.CNF's boot executable, compares its serial with the known dumps
// ([disc] known_dumps) and reads the image's last sector of the ISO 9660
// volume, so a wrong disc, an unsupported format and a truncated dump all
// get a message the player can act on. It doesn't hash the whole image: that
// stays on the background verifier (disc_verify.h).
//
// The end-of-volume test needs the image's size. An ECM image only knows it
// once its background index reaches the end of the file (a full scan of the
// .ecm: ~150-350 ms for a Vagrant Story-sized image, seconds from a cold
// disk), so start-up passes EndCheck::IfSized: an image still being indexed
// is accepted on its identity alone (`deferred` set), and a truncated or
// damaged ECM is reported later by the background verifier's on-screen
// notice and by VirtualFs on the first failed read. The game-files page,
// where the player has just picked a file, keeps EndCheck::Always.
//
// No SDL: unit-tested in test_game_files.cpp.

#include "runtime/cdrom/disc_verify.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ps1::cdrom {

struct GameFilesCandidates {
  std::string env;         // PS1_DISC
  std::string commandLine; // the disc argument
  std::string settings;    // settings.toml [disc] path
  std::string fallback;    // the config's [disc] image (PS1_DISC_DEFAULT for tests)
  // The install root (installRoot()): its DISC/ folder and its tree are
  // searched. Empty: neither.
  std::filesystem::path installRoot;
};

enum class GameFilesSource { None, Env, CommandLine, DiscFolder, Settings, Default, Sweep };
const char *gameFilesSourceName(GameFilesSource s);

/// The sweep's bounds.
struct SweepOptions {
  int maxDepth = 6;                       // folder levels below the root
  std::chrono::milliseconds budget{2000}; // wall time
  size_t maxEntries = 20000;              // folder entries looked at
  size_t maxChecks = 24;                  // images handed to `valid`
};

struct SweepStats {
  bool ran = false;
  size_t entries = 0;
  size_t checks = 0;
  bool timedOut = false; // stopped by the time budget
  bool capped = false;   // stopped by the entry or check cap
};

struct GameFilesResolution {
  // Where `path` came from. When nothing was found: the highest candidate
  // given (Settings, then Default), or None when there was none at all.
  GameFilesSource source = GameFilesSource::None;
  std::string path;   // the image used (not found: the one wanted)
  bool found = false; // `path` is an existing (1) or valid (2..5) image
  SweepStats sweep;
};

/// How resolveGameFiles() looks at files (injectable for tests).
struct GameFilesProbe {
  /// An existing file (default: std::filesystem::is_regular_file); for the
  /// explicit candidates (1).
  std::function<bool(const std::filesystem::path &)> exists;
  /// A usable image of the game (default: `exists`); for 2..5.
  std::function<bool(const std::filesystem::path &)> valid;
};

GameFilesResolution resolveGameFiles(const GameFilesCandidates &c,
                                     const GameFilesProbe &probe = {},
                                     const SweepOptions &sweep = {});

/// The instructions shipped in DISC/ (and tracked in the repository).
inline constexpr const char *kDiscFolderReadme = "disc image goes here.txt";

/// The install root: `override` (PS1_INSTALL_ROOT) when given, else `exeDir`
/// when it holds a DISC folder, else the first parent (up to 8 levels) whose
/// DISC folder holds kDiscFolderReadme (in a dev build: the repository root,
/// which tracks it), else `exeDir`.
std::filesystem::path installRoot(const std::filesystem::path &exeDir,
                                  const std::string &override = {});

/// The disc images directly in `dir`, in the order they're tried: the files
/// a player opens (.cue, .chd, .ccd, .mds, .pbp, ...), then the data files
/// those name (.bin, .img, .mdf), then .iso (usually cooked: no movies or
/// voices); each group by name, ignoring case.
std::vector<std::filesystem::path> discImagesIn(const std::filesystem::path &dir);

/// A folder the sweep never enters: hidden ones (.git, .claude and its
/// worktrees, .cache), build*, runs, game_assets, external, extracted,
/// generated, memcards, node_modules, worktrees, __pycache__.
bool isSweepSkippedDir(const std::string &name);

/// Breadth-first through `root` (depth 0: root's own files): each folder's
/// images in discImagesIn() order, then its subfolders by name. The first
/// image `valid` accepts wins. `skip` (DISC/, searched already) isn't entered.
std::optional<std::filesystem::path>
sweepForGameFiles(const std::filesystem::path &root,
                  const std::function<bool(const std::filesystem::path &)> &valid,
                  const SweepOptions &opt = {}, SweepStats *stats = nullptr,
                  const std::filesystem::path &skip = {});

struct GameFilesCheck {
  bool ok = false;
  std::string message; // why not (for the player), or a warning when ok
  std::string serial;  // "SLUS-01040"
  std::string format;  // "BIN/CUE", "CHD", ...
  bool deferred = false; // ok, but the end-of-volume test was skipped (ECM still indexing)
};

enum class EndCheck {
  Always, // wait for the image's size if needed (ECM: the whole index)
  IfSized, // skip the end-of-volume test while the size is still being worked out
};

/// Opens `image` and checks it's `db`'s game (any PlayStation disc without a
/// table) and readable to the end of its file system (see EndCheck).
GameFilesCheck checkGameFiles(const std::filesystem::path &image, const DumpDb *db,
                              EndCheck end = EndCheck::Always);

/// The image formats DiscImage::open reads (lower case, with the dot), for
/// a file browser's filter.
bool isDiscImageExtension(const std::string &ext);

} // namespace ps1::cdrom
