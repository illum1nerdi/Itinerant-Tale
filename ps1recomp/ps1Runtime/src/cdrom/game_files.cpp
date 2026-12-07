// The player's game files: where they are, and whether they're the right
// game (runtime/cdrom/game_files.h).

#include "runtime/cdrom/game_files.h"

#include "runtime/cdrom/disc_image.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>

namespace ps1::cdrom {

const char *gameFilesSourceName(GameFilesSource s) {
  switch (s) {
  case GameFilesSource::None: return "none";
  case GameFilesSource::Env: return "PS1_DISC";
  case GameFilesSource::CommandLine: return "the command line";
  case GameFilesSource::Settings: return "settings.toml [disc] path";
  case GameFilesSource::Default: return "the default location";
  }
  return "?";
}

GameFilesResolution resolveGameFiles(const GameFilesCandidates &c,
                                     const std::function<bool(const std::string &)> &exists) {
  GameFilesResolution r;
  const std::pair<const std::string *, GameFilesSource> order[] = {
      {&c.env, GameFilesSource::Env},
      {&c.commandLine, GameFilesSource::CommandLine},
      {&c.settings, GameFilesSource::Settings},
      {&c.fallback, GameFilesSource::Default},
  };
  for (const auto &[path, source] : order) {
    if (path->empty())
      continue;
    r.source = source;
    r.path = *path;
    if (exists) {
      r.found = exists(*path);
    } else {
      std::error_code ec;
      r.found = std::filesystem::is_regular_file(*path, ec);
    }
    return r;
  }
  return r;
}

bool isDiscImageExtension(const std::string &ext) {
  std::string e = ext;
  std::transform(e.begin(), e.end(), e.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  static const char *const kExts[] = {".cue", ".bin", ".iso", ".img", ".ccd", ".mds", ".mdf",
                                      ".chd", ".ecm", ".pbp", ".cso", ".ciso", ".cdi"};
  for (const char *k : kExts)
    if (e == k)
      return true;
  return false;
}

static GameFilesCheck checkImpl(const std::filesystem::path &image, const DumpDb *db) {
  GameFilesCheck r;
  const std::string name = image.filename().string();
  const std::string game = db && !db->game.empty() ? db->game : "the game";
  std::string err;
  std::unique_ptr<DiscImage> disc;
  try {
    disc = DiscImage::open(image, &err);
  } catch (const std::exception &e) {
    err = e.what();
  }
  if (!disc) {
    r.message = fmt::format("Can't open {}: {}", name, err.empty() ? "unknown error" : err);
    return r;
  }
  r.format = disc->format();
  DiscIdentity id;
  try {
    id = identify(*disc);
  } catch (const std::exception &) {
  }
  if (!id.filesystem || id.serial.empty()) {
    r.message = fmt::format("{} is not a PlayStation game disc ({} not found). Choose your "
                            "{} disc image.",
                            name, id.filesystem ? "SYSTEM.CNF" : "ISO 9660 file system", game);
    return r;
  }
  r.serial = id.serial;
  if (db && !db->dumps.empty() && !db->knowsSerial(id.serial)) {
    r.message = fmt::format("{} is another game ({}), not {}.", name, id.serial, game);
    return r;
  }
  // Readable to the end: the image holds the whole ISO 9660 volume (the
  // primary volume descriptor's size, sector 16 bytes 80..83) and its last
  // sector reads. A truncated dump fails here.
  const auto pvd = disc->readSector(16);
  if (!pvd) {
    r.message = fmt::format("{} can't be read (sector 16). The dump may be damaged.", name);
    return r;
  }
  const uint8_t *d = pvd->getDataMode2Form1().data();
  const uint32_t volume = static_cast<uint32_t>(d[80]) | (static_cast<uint32_t>(d[81]) << 8) |
                          (static_cast<uint32_t>(d[82]) << 16) |
                          (static_cast<uint32_t>(d[83]) << 24);
  const uint32_t total = disc->getTotalSectors();
  if (volume > total) {
    r.message = fmt::format("{} is incomplete: the disc has {} sectors, the image only {}. "
                            "Dump the disc again.",
                            name, volume, total);
    return r;
  }
  const uint32_t last = (volume ? volume : total) - 1;
  if (total == 0 || !disc->readSector(last)) {
    r.message =
        fmt::format("{} can't be read to the end (sector {}). The dump may be damaged.", name, last);
    return r;
  }
  r.ok = true;
  if (disc->cooked())
    r.message = fmt::format("{} has 2048-byte sectors: movies and voices will be missing. A raw "
                            "BIN/CUE or a CHD made from one has them.",
                            name);
  return r;
}

GameFilesCheck checkGameFiles(const std::filesystem::path &image, const DumpDb *db) {
  try {
    return checkImpl(image, db);
  } catch (const std::exception &e) { // a reader giving up on a damaged image
    GameFilesCheck r;
    r.message = fmt::format("{} can't be read: {}", image.filename().string(), e.what());
    return r;
  }
}

} // namespace ps1::cdrom
