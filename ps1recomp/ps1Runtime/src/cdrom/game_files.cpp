// The player's game files: where they are, and whether they're the right
// game (runtime/cdrom/game_files.h).

#include "runtime/cdrom/game_files.h"
#include "runtime/ui/strings.h"

#include "runtime/cdrom/disc_image.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <deque>

namespace ps1::cdrom {

namespace fs = std::filesystem;

const char *gameFilesSourceName(GameFilesSource s) {
  switch (s) {
  case GameFilesSource::None: return "none";
  case GameFilesSource::Env: return "PS1_DISC";
  case GameFilesSource::CommandLine: return "the command line";
  case GameFilesSource::DiscFolder: return "the DISC folder";
  case GameFilesSource::Settings: return "settings.toml [disc] path";
  case GameFilesSource::Default: return "the default location";
  case GameFilesSource::Sweep: return "a search of the install folder";
  }
  return "?";
}

static std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return s;
}

fs::path installRoot(const fs::path &exeDir, const std::string &override) {
  if (!override.empty())
    return fs::path(override);
  std::error_code ec;
  fs::path dir = exeDir;
  for (int up = 0; up <= 8 && !dir.empty(); ++up) {
    // Above the exe's own folder only a DISC folder holding the shipped
    // instructions counts (not any stray C:\Disc).
    if (fs::is_directory(dir / "DISC", ec) &&
        (up == 0 || fs::is_regular_file(dir / "DISC" / kDiscFolderReadme, ec)))
      return dir;
    const fs::path parent = dir.parent_path();
    if (parent == dir)
      break;
    dir = parent;
  }
  return exeDir;
}

// 0: a file the player opens; 1: the data file a descriptor names; 2: an
// .iso (usually 2048-byte sectors: no movies or voices), last.
static int imageRank(const fs::path &p) {
  const std::string e = lower(p.extension().string());
  if (e == ".iso")
    return 2;
  return (e == ".bin" || e == ".img" || e == ".mdf") ? 1 : 0;
}

static void sortImages(std::vector<fs::path> &v) {
  std::sort(v.begin(), v.end(), [](const fs::path &a, const fs::path &b) {
    const int ra = imageRank(a), rb = imageRank(b);
    if (ra != rb)
      return ra < rb;
    const std::string la = lower(a.filename().string()), lb = lower(b.filename().string());
    return la != lb ? la < lb : a.filename() < b.filename();
  });
}

std::vector<fs::path> discImagesIn(const fs::path &dir) {
  std::vector<fs::path> out;
  std::error_code ec;
  fs::directory_iterator it(dir, ec), end;
  for (; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (it->is_regular_file(e2) && isDiscImageExtension(it->path().extension().string()))
      out.push_back(it->path());
  }
  sortImages(out);
  return out;
}

bool isSweepSkippedDir(const std::string &name) {
  if (name.empty() || name[0] == '.' || name[0] == '$')
    return true;
  const std::string n = lower(name);
  if (n.rfind("build", 0) == 0)
    return true;
  static const char *const kSkip[] = {"runs",     "game_assets",  "external",  "extracted",
                                      "generated", "memcards",    "node_modules", "worktrees",
                                      "__pycache__", "third_party", "bug_reports", "crashes"};
  for (const char *k : kSkip)
    if (n == k)
      return true;
  return false;
}

std::optional<fs::path> sweepForGameFiles(const fs::path &root,
                                          const std::function<bool(const fs::path &)> &valid,
                                          const SweepOptions &opt, SweepStats *stats,
                                          const fs::path &skip) {
  SweepStats local;
  SweepStats &st = stats ? *stats : local;
  st = {};
  st.ran = true;
  const auto deadline = std::chrono::steady_clock::now() + opt.budget;
  auto outOfTime = [&] {
    if (std::chrono::steady_clock::now() >= deadline) {
      st.timedOut = true;
      return true;
    }
    return false;
  };
  std::error_code ec;
  const fs::path skipNorm = skip.empty() ? fs::path() : fs::weakly_canonical(skip, ec);
  const std::string skipKey = lower(skipNorm.generic_string()); // DISC vs disc
  std::deque<std::pair<fs::path, int>> queue{{root, 0}};
  while (!queue.empty()) {
    if (outOfTime())
      return std::nullopt;
    const auto [dir, depth] = queue.front();
    queue.pop_front();
    std::vector<fs::path> images, subdirs;
    fs::directory_iterator it(dir, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
      if (++st.entries > opt.maxEntries) {
        st.capped = true;
        return std::nullopt;
      }
      std::error_code e2;
      const fs::path &p = it->path();
      if (it->is_directory(e2)) {
        if (depth < opt.maxDepth && !isSweepSkippedDir(p.filename().string()))
          subdirs.push_back(p);
      } else if (it->is_regular_file(e2) && isDiscImageExtension(p.extension().string())) {
        images.push_back(p);
      }
    }
    ec.clear();
    if (!images.empty()) {
      sortImages(images);
      for (const fs::path &img : images) {
        if (outOfTime())
          return std::nullopt;
        if (st.checks >= opt.maxChecks) {
          st.capped = true;
          return std::nullopt;
        }
        ++st.checks;
        if (valid(img))
          return img;
      }
    }
    std::sort(subdirs.begin(), subdirs.end(), [](const fs::path &a, const fs::path &b) {
      return lower(a.filename().string()) < lower(b.filename().string());
    });
    for (const fs::path &d : subdirs) {
      std::error_code e3;
      if (!skipNorm.empty() && lower(fs::weakly_canonical(d, e3).generic_string()) == skipKey)
        continue;
      queue.emplace_back(d, depth + 1);
    }
  }
  return std::nullopt;
}

GameFilesResolution resolveGameFiles(const GameFilesCandidates &c, const GameFilesProbe &probe,
                                     const SweepOptions &sweep) {
  auto exists = [&](const fs::path &p) {
    if (probe.exists)
      return probe.exists(p);
    std::error_code ec;
    return fs::is_regular_file(p, ec);
  };
  auto valid = [&](const fs::path &p) { return probe.valid ? probe.valid(p) : exists(p); };
  GameFilesResolution r;
  auto take = [&](GameFilesSource s, const fs::path &p, bool found) {
    r.source = s;
    r.path = p.string();
    r.found = found;
    return r;
  };
  // 1. Developer overrides: used as given.
  if (!c.env.empty())
    return take(GameFilesSource::Env, c.env, exists(c.env));
  if (!c.commandLine.empty())
    return take(GameFilesSource::CommandLine, c.commandLine, exists(c.commandLine));
  // 2. DISC/ beside the executable.
  const fs::path discDir = c.installRoot.empty() ? fs::path() : c.installRoot / "DISC";
  if (!discDir.empty())
    for (const fs::path &img : discImagesIn(discDir))
      if (valid(img))
        return take(GameFilesSource::DiscFolder, img, true);
  // 3. The saved path, 4. the default.
  if (!c.settings.empty() && valid(c.settings))
    return take(GameFilesSource::Settings, c.settings, true);
  if (!c.fallback.empty() && valid(c.fallback))
    return take(GameFilesSource::Default, c.fallback, true);
  // 5. The install folder's tree.
  if (!c.installRoot.empty())
    if (auto img = sweepForGameFiles(c.installRoot, valid, sweep, &r.sweep, discDir))
      return take(GameFilesSource::Sweep, *img, true);
  // Nothing: the highest candidate that was wanted, for the page's message.
  if (!c.settings.empty())
    return take(GameFilesSource::Settings, c.settings, false);
  if (!c.fallback.empty())
    return take(GameFilesSource::Default, c.fallback, false);
  if (!c.installRoot.empty())
    return take(GameFilesSource::DiscFolder, discDir, false);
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

static GameFilesCheck checkImpl(const std::filesystem::path &image, const DumpDb *db,
                                EndCheck end) {
  GameFilesCheck r;
  const std::string name = image.filename().string();
  const std::string game = db && !db->game.empty() ? db->game : ui::tr("game_files.the_game");
  std::string err;
  std::unique_ptr<DiscImage> disc;
  try {
    disc = DiscImage::open(image, &err);
  } catch (const std::exception &e) {
    err = e.what();
  }
  if (!disc) {
    r.message = ui::tr("game_files.check.cant_open",
                       {{"name", name},
                        {"error", err.empty() ? ui::tr("game_files.unknown_error") : err}});
    return r;
  }
  r.format = disc->format();
  DiscIdentity id;
  try {
    id = identify(*disc);
  } catch (const std::exception &) {
  }
  if (!id.filesystem || id.serial.empty()) {
    r.message = ui::tr("game_files.check.not_ps1_disc",
                       {{"name", name},
                        {"missing", id.filesystem ? "SYSTEM.CNF" : "ISO 9660 file system"},
                        {"game", game}});
    return r;
  }
  r.serial = id.serial;
  if (db && !db->dumps.empty() && !db->knowsSerial(id.serial)) {
    r.message = ui::tr("game_files.check.other_game",
                       {{"name", name}, {"serial", id.serial}, {"game", game}});
    return r;
  }
  // An image still sizing itself in the background (ECM): its size would
  // wait for the whole index, so start-up takes it on its identity and
  // leaves damage to the background verifier (see EndCheck).
  if (end == EndCheck::IfSized && !disc->resolved()) {
    r.ok = true;
    r.deferred = true;
    if (disc->cooked())
      r.message = ui::tr("game_files.check.cooked", {{"name", name}});
    return r;
  }
  // Readable to the end: the image holds the whole ISO 9660 volume (the
  // primary volume descriptor's size, sector 16 bytes 80..83) and its last
  // sector reads. A truncated dump fails here.
  const auto pvd = disc->readSector(16);
  if (!pvd) {
    r.message = ui::tr("game_files.check.cant_read_pvd", {{"name", name}});
    return r;
  }
  const uint8_t *d = pvd->getDataMode2Form1().data();
  const uint32_t volume = static_cast<uint32_t>(d[80]) | (static_cast<uint32_t>(d[81]) << 8) |
                          (static_cast<uint32_t>(d[82]) << 16) |
                          (static_cast<uint32_t>(d[83]) << 24);
  const uint32_t total = disc->getTotalSectors();
  if (const std::string damage = disc->error(); !damage.empty()) {
    r.message = ui::tr("game_files.check.cant_open", {{"name", name}, {"error", damage}});
    return r;
  }
  if (volume > total) {
    r.message = ui::tr("game_files.check.incomplete",
                       {{"name", name}, {"volume", volume}, {"total", total}});
    return r;
  }
  const uint32_t last = (volume ? volume : total) - 1;
  if (total == 0 || !disc->readSector(last)) {
    r.message = ui::tr("game_files.check.cant_read_end", {{"name", name}, {"sector", last}});
    return r;
  }
  r.ok = true;
  if (disc->cooked())
    r.message = ui::tr("game_files.check.cooked", {{"name", name}});
  return r;
}

GameFilesCheck checkGameFiles(const std::filesystem::path &image, const DumpDb *db,
                              EndCheck end) {
  try {
    return checkImpl(image, db, end);
  } catch (const std::exception &e) { // a reader giving up on a damaged image
    GameFilesCheck r;
    r.message = ui::tr("game_files.check.cant_read",
                       {{"name", image.filename().string()}, {"error", e.what()}});
    return r;
  }
}

} // namespace ps1::cdrom
