// The player's game files: the resolver, the quick check (on small synthetic
// discs built here; no game data) and the First Boot game-files page
// (runtime/cdrom/game_files.h, runtime/ui/game_files_page.h).

#include "runtime/cdrom/cd_sector.h"
#include "runtime/cdrom/disc_image.h"
#include "runtime/cdrom/game_files.h"
#include "runtime/ui/game_files_page.h"

#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace ps1::cdrom;
using ps1::ui::Action;
using ps1::ui::GameFilesPage;

namespace {

fs::path scratchDir(const char *name) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  auto d = fs::temp_directory_path() / ("ps1_gamefiles_" + std::string(name) + "_" +
                                        std::to_string(stamp));
  fs::create_directories(d);
  return d;
}

void touch(const fs::path &p, const std::string &data = "x") {
  std::ofstream(p, std::ios::binary) << data;
}

void put32both(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; ++i) {
    p[i] = uint8_t(v >> (8 * i));
    p[7 - i] = uint8_t(v >> (8 * i));
  }
}

size_t dirRecord(uint8_t *p, const std::string &name, uint32_t lba, uint32_t size, bool dir) {
  size_t len = 33 + name.size();
  if (len & 1)
    ++len;
  std::memset(p, 0, len);
  p[0] = uint8_t(len);
  put32both(p + 2, lba);
  put32both(p + 10, size);
  p[25] = dir ? 2 : 0;
  p[32] = uint8_t(name.size());
  std::memcpy(p + 33, name.data(), name.size());
  return len;
}

// A tiny PlayStation disc (raw 2352-byte sectors): a PVD whose volume is
// `volume` sectors, a root directory and a SYSTEM.CNF booting `boot`. The
// image holds `sectors` sectors.
std::string makeDisc(const std::string &boot, uint32_t sectors, uint32_t volume) {
  std::vector<std::array<uint8_t, 2048>> user(sectors);
  for (auto &u : user)
    u.fill(0);
  auto &pvd = user[16];
  pvd[0] = 1;
  std::memcpy(&pvd[1], "CD001", 5);
  pvd[6] = 1;
  put32both(&pvd[80], volume);
  dirRecord(&pvd[156], std::string(1, '\0'), 18, 2048, true);
  user[17][0] = 0xFF;
  std::memcpy(&user[17][1], "CD001", 5);
  const std::string cnf = "BOOT = cdrom:\\" + boot + ";1\r\nTCB = 4\r\n";
  uint8_t *p = user[18].data();
  p += dirRecord(p, std::string(1, '\0'), 18, 2048, true);
  p += dirRecord(p, std::string(1, '\1'), 18, 2048, true);
  p += dirRecord(p, boot + ";1", 21, 2048, false);
  p += dirRecord(p, "SYSTEM.CNF;1", 20, uint32_t(cnf.size()), false);
  std::memcpy(user[20].data(), cnf.data(), cnf.size());
  std::memcpy(user[21].data(), "PS-X EXE", 8);
  std::string out;
  for (uint32_t lba = 0; lba < sectors; ++lba) {
    std::array<uint8_t, 2352> s{};
    ps1::cdrom::sector::buildMode2Form1(s.data(), lba, user[lba].data());
    out.append(reinterpret_cast<const char *>(s.data()), s.size());
  }
  return out;
}

DumpDb vsDb() {
  DumpDb db;
  db.game = "Vagrant Story";
  KnownDump d;
  d.serial = "SLUS-01040";
  db.dumps.push_back(d);
  return db;
}

} // namespace

// --- resolveGameFiles ------------------------------------------------------

namespace {
GameFilesProbe probeAll(bool ok) {
  GameFilesProbe p;
  p.exists = [ok](const fs::path &) { return ok; };
  p.valid = [ok](const fs::path &) { return ok; };
  return p;
}
GameFilesProbe probeOnly(std::function<bool(const fs::path &)> valid) {
  GameFilesProbe p;
  p.valid = std::move(valid);
  return p;
}
} // namespace

TEST(GameFilesResolve, OverridesComeFirst) {
  GameFilesCandidates c{"env.cue", "cli.cue", "saved.cue", "default.cue"};
  auto r = resolveGameFiles(c, probeAll(true));
  EXPECT_EQ(r.source, GameFilesSource::Env);
  EXPECT_EQ(r.path, "env.cue");
  c.env.clear();
  EXPECT_EQ(resolveGameFiles(c, probeAll(true)).source, GameFilesSource::CommandLine);
  c.commandLine.clear();
  EXPECT_EQ(resolveGameFiles(c, probeAll(true)).source, GameFilesSource::Settings);
  c.settings.clear();
  r = resolveGameFiles(c, probeAll(true));
  EXPECT_EQ(r.source, GameFilesSource::Default);
  EXPECT_EQ(r.path, "default.cue");
  EXPECT_TRUE(r.found);
}

TEST(GameFilesResolve, ExplicitMissingStopsTheLookup) {
  // A developer's PS1_DISC / command-line disc is used as given, even missing.
  GameFilesCandidates c{"", "gone.cue", "saved.cue", "default.cue"};
  auto r = resolveGameFiles(c, probeOnly([](const fs::path &) { return true; }));
  EXPECT_EQ(r.source, GameFilesSource::CommandLine);
  EXPECT_FALSE(r.found);
}

TEST(GameFilesResolve, SavedPathMissingFallsToTheDefault) {
  GameFilesCandidates c{"", "", "gone.cue", "default.cue"};
  auto r = resolveGameFiles(c, probeOnly([](const fs::path &p) { return p == "default.cue"; }));
  EXPECT_EQ(r.source, GameFilesSource::Default);
  EXPECT_EQ(r.path, "default.cue");
  EXPECT_TRUE(r.found);
  // Nothing usable: the saved path is the one reported missing.
  r = resolveGameFiles(c, probeAll(false));
  EXPECT_EQ(r.source, GameFilesSource::Settings);
  EXPECT_EQ(r.path, "gone.cue");
  EXPECT_FALSE(r.found);
}

TEST(GameFilesResolve, DiscFolderBeforeSavedPathThenSweep) {
  const auto root = scratchDir("order");
  fs::create_directories(root / "DISC");
  fs::create_directories(root / "games" / "ps1");
  touch(root / "DISC" / "vs.cue");
  touch(root / "games" / "ps1" / "found.chd");
  touch(root / "saved.cue");
  GameFilesCandidates c;
  c.installRoot = root;
  c.settings = (root / "saved.cue").string();
  c.fallback = (root / "default.cue").string(); // missing
  auto r = resolveGameFiles(c);
  EXPECT_EQ(r.source, GameFilesSource::DiscFolder);
  EXPECT_EQ(fs::path(r.path).filename(), "vs.cue");
  EXPECT_FALSE(r.sweep.ran);
  // DISC/ holds only another game: the saved path.
  auto notVs = [](const fs::path &p) {
    std::error_code ec;
    return p.filename() != "vs.cue" && fs::is_regular_file(p, ec);
  };
  r = resolveGameFiles(c, probeOnly(notVs));
  EXPECT_EQ(r.source, GameFilesSource::Settings);
  // No saved path: the sweep finds the image deeper in the tree.
  c.settings.clear();
  fs::remove(root / "saved.cue");
  r = resolveGameFiles(c, probeOnly(notVs));
  EXPECT_EQ(r.source, GameFilesSource::Sweep);
  EXPECT_EQ(fs::path(r.path).filename(), "found.chd");
  EXPECT_TRUE(r.sweep.ran);
  // Nothing anywhere: the default is the one reported missing.
  fs::remove(root / "games" / "ps1" / "found.chd");
  r = resolveGameFiles(c, probeOnly(notVs));
  EXPECT_FALSE(r.found);
  EXPECT_EQ(r.source, GameFilesSource::Default);
  // Nothing at all given but the install root: DISC/ is where to look.
  c.fallback.clear();
  r = resolveGameFiles(c, probeOnly(notVs));
  EXPECT_FALSE(r.found);
  EXPECT_EQ(r.source, GameFilesSource::DiscFolder);
  EXPECT_EQ(fs::path(r.path), root / "DISC");
  fs::remove_all(root);
}

TEST(GameFilesResolve, DiscFolderPrefersDescriptorsInNameOrder) {
  const auto dir = scratchDir("discdir");
  for (const char *n : {"b.bin", "A.bin", "z.cue", "m.chd", "notes.txt", "x.img", "c.iso"})
    touch(dir / n);
  const auto list = discImagesIn(dir);
  std::vector<std::string> names;
  for (const auto &p : list)
    names.push_back(p.filename().string());
  EXPECT_EQ(names, (std::vector<std::string>{"m.chd", "z.cue", "A.bin", "b.bin", "x.img", "c.iso"}));
  fs::remove_all(dir);
}

TEST(GameFilesSweep, SkipRules) {
  for (const char *n : {".git", ".claude", "build", "build_tests", "Build-x64", "runs",
                        "game_assets", "external", "extracted", "node_modules", "worktrees",
                        "__pycache__", "memcards", "generated"})
    EXPECT_TRUE(isSweepSkippedDir(n)) << n;
  for (const char *n : {"ISO", "DISC", "games", "Vagrant Story", "rebuild"})
    EXPECT_FALSE(isSweepSkippedDir(n)) << n;
}

TEST(GameFilesSweep, SkipsCacheFoldersAndTheSkipFolder) {
  const auto root = scratchDir("sweepskip");
  for (const char *d : {"build/game", ".git/x", "runs/r1", "node_modules/a", "DISC", "keep"})
    fs::create_directories(root / d);
  for (const char *f : {"build/game/a.cue", ".git/x/b.cue", "runs/r1/c.cue", "node_modules/a/d.cue",
                        "DISC/e.cue"})
    touch(root / f);
  std::vector<std::string> tried;
  auto none = [&](const fs::path &p) {
    tried.push_back(p.filename().string());
    return false;
  };
  SweepStats st;
  EXPECT_FALSE(sweepForGameFiles(root, none, {}, &st, root / "DISC"));
  EXPECT_TRUE(tried.empty());
  touch(root / "keep" / "f.cue");
  EXPECT_FALSE(sweepForGameFiles(root, none, {}, &st, root / "DISC"));
  EXPECT_EQ(tried, std::vector<std::string>{"f.cue"});
  fs::remove_all(root);
}

TEST(GameFilesSweep, BreadthFirstAndBounded) {
  const auto root = scratchDir("sweepbounds");
  fs::create_directories(root / "a" / "b" / "c");
  touch(root / "a" / "b" / "c" / "deep.cue");
  touch(root / "a" / "b" / "c" / "deep.bin");
  fs::create_directories(root / "z");
  touch(root / "z" / "shallow.cue");
  auto any = [](const fs::path &) { return true; };
  // Shallower first, though "a" sorts before "z".
  auto hit = sweepForGameFiles(root, any);
  ASSERT_TRUE(hit);
  EXPECT_EQ(hit->filename(), "shallow.cue");
  fs::remove(root / "z" / "shallow.cue");
  hit = sweepForGameFiles(root, any);
  ASSERT_TRUE(hit);
  EXPECT_EQ(hit->filename(), "deep.cue"); // the .cue before its .bin
  // Depth limit: c is 3 levels down.
  SweepOptions o;
  o.maxDepth = 2;
  SweepStats st;
  EXPECT_FALSE(sweepForGameFiles(root, any, o, &st));
  EXPECT_FALSE(st.capped);
  // Entry cap.
  o = {};
  o.maxEntries = 2;
  EXPECT_FALSE(sweepForGameFiles(root, any, o, &st));
  EXPECT_TRUE(st.capped);
  // Check cap: every image rejected, at most maxChecks tried.
  o = {};
  o.maxChecks = 1;
  size_t calls = 0;
  EXPECT_FALSE(sweepForGameFiles(root, [&](const fs::path &) { return ++calls, false; }, o, &st));
  EXPECT_EQ(calls, 1u);
  EXPECT_TRUE(st.capped);
  // Time budget: none left, nothing looked at.
  o = {};
  o.budget = std::chrono::milliseconds(0);
  EXPECT_FALSE(sweepForGameFiles(root, any, o, &st));
  EXPECT_TRUE(st.timedOut);
  EXPECT_EQ(st.checks, 0u);
  fs::remove_all(root);
}

TEST(GameFilesInstallRoot, NearestFolderWithDisc) {
  const auto root = scratchDir("root");
  fs::create_directories(root / "DISC");
  fs::create_directories(root / "build" / "game" / "bin");
  // A parent's DISC counts only with the shipped instructions in it.
  EXPECT_EQ(installRoot(root / "build" / "game" / "bin"), root / "build" / "game" / "bin");
  touch(root / "DISC" / kDiscFolderReadme);
  EXPECT_EQ(installRoot(root / "build" / "game" / "bin"), root);
  EXPECT_EQ(installRoot(root), root);
  // The exe's own DISC folder counts even without them.
  fs::create_directories(root / "build" / "game" / "bin" / "DISC");
  EXPECT_EQ(installRoot(root / "build" / "game" / "bin"), root / "build" / "game" / "bin");
  fs::remove_all(root / "build" / "game" / "bin" / "DISC");
  EXPECT_EQ(installRoot(root / "build", "/elsewhere"), fs::path("/elsewhere"));
  fs::remove_all(root / "DISC");
  // No DISC anywhere up (assuming none above the temp folder): the exe folder.
  EXPECT_EQ(installRoot(root / "build" / "game"), root / "build" / "game");
  fs::remove_all(root);
}

TEST(GameFilesResolve, NothingGivenWantsNoDisc) {
  auto r = resolveGameFiles({});
  EXPECT_EQ(r.source, GameFilesSource::None);
  EXPECT_FALSE(r.found);
}

TEST(GameFilesResolve, RealFileSystemByDefault) {
  const auto dir = scratchDir("resolve");
  touch(dir / "a.bin");
  GameFilesCandidates c;
  c.fallback = (dir / "a.bin").string();
  EXPECT_TRUE(resolveGameFiles(c).found);
  c.fallback = dir.string(); // a folder is not an image
  EXPECT_FALSE(resolveGameFiles(c).found);
  fs::remove_all(dir);
}

// --- checkGameFiles -------------------------------------------------------

TEST(GameFilesCheck, RightGameIsAccepted) {
  const auto dir = scratchDir("good");
  touch(dir / "vs.bin", makeDisc("SLUS_010.40", 30, 30));
  const DumpDb db = vsDb();
  const auto r = checkGameFiles(dir / "vs.bin", &db);
  EXPECT_TRUE(r.ok) << r.message;
  EXPECT_EQ(r.serial, "SLUS-01040");
  EXPECT_TRUE(r.message.empty()) << r.message;
  fs::remove_all(dir);
}

TEST(GameFilesCheck, AnotherGameIsRejected) {
  const auto dir = scratchDir("wrong");
  touch(dir / "other.bin", makeDisc("SCUS_949.00", 30, 30));
  const DumpDb db = vsDb();
  const auto r = checkGameFiles(dir / "other.bin", &db);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.message.find("another game (SCUS-94900), not Vagrant Story"), std::string::npos)
      << r.message;
  // Without a table any PlayStation disc passes.
  EXPECT_TRUE(checkGameFiles(dir / "other.bin", nullptr).ok);
  fs::remove_all(dir);
}

TEST(GameFilesCheck, TruncatedDumpIsRejected) {
  const auto dir = scratchDir("short");
  touch(dir / "vs.bin", makeDisc("SLUS_010.40", 30, 500));
  const DumpDb db = vsDb();
  const auto r = checkGameFiles(dir / "vs.bin", &db);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.message.find("incomplete"), std::string::npos) << r.message;
  fs::remove_all(dir);
}

// Start-up's check (EndCheck::IfSized) still runs the end-of-volume test on
// images that know their size at open.
TEST(GameFilesCheck, IfSizedStillChecksTheEndOfASizedImage) {
  const auto dir = scratchDir("short_ifsized");
  touch(dir / "vs.bin", makeDisc("SLUS_010.40", 30, 500));
  const DumpDb db = vsDb();
  const auto r = checkGameFiles(dir / "vs.bin", &db, EndCheck::IfSized);
  EXPECT_FALSE(r.ok);
  EXPECT_FALSE(r.deferred);
  EXPECT_NE(r.message.find("incomplete"), std::string::npos) << r.message;
  fs::remove_all(dir);
}

namespace {
// `bin` (raw sectors) written as dir/name (ECM).
fs::path writeEcmOf(const fs::path &dir, const std::string &bin, const std::string &name) {
  touch(dir / "plain.bin", bin);
  std::string err;
  auto img = DiscImage::open(dir / "plain.bin", &err);
  EXPECT_TRUE(img) << err;
  {
    std::ofstream out(dir / name, std::ios::binary);
    EXPECT_TRUE(writeEcm(*img, out));
  }
  img.reset();
  fs::remove(dir / "plain.bin");
  return dir / name;
}
} // namespace

// ECM sizes itself on a background thread: EndCheck::Always waits for it,
// IfSized (start-up) takes the image without waiting when the index isn't
// done yet, and otherwise gives the full answer.
TEST(GameFilesCheck, EcmEndCheckWaitsOnlyWhenAskedTo) {
  const auto dir = scratchDir("ecm");
  const DumpDb db = vsDb();
  const auto good = writeEcmOf(dir, makeDisc("SLUS_010.40", 2000, 2000), "vs.bin.ecm");
  for (int i = 0; i < 5; ++i) {
    auto r = checkGameFiles(good, &db);
    EXPECT_TRUE(r.ok) << r.message;
    EXPECT_FALSE(r.deferred);
    r = checkGameFiles(good, &db, EndCheck::IfSized);
    EXPECT_TRUE(r.ok) << r.message;
    EXPECT_EQ(r.serial, "SLUS-01040");
  }
  // A volume longer than the image: rejected when waited for; at start-up
  // either deferred (accepted, end unchecked) or rejected the same way.
  const auto shortVol = writeEcmOf(dir, makeDisc("SLUS_010.40", 2000, 5000), "short.bin.ecm");
  // A file cut short: the index fails at the cut.
  const auto cut = writeEcmOf(dir, makeDisc("SLUS_010.40", 2000, 2000), "cut.bin.ecm");
  fs::resize_file(cut, fs::file_size(cut) / 2);
  for (const auto &p : {shortVol, cut}) {
    for (int i = 0; i < 5; ++i) {
      auto r = checkGameFiles(p, &db);
      EXPECT_FALSE(r.ok) << p.filename();
      EXPECT_FALSE(r.message.empty());
      r = checkGameFiles(p, &db, EndCheck::IfSized);
      if (r.ok)
        EXPECT_TRUE(r.deferred) << p.filename();
      else
        EXPECT_FALSE(r.message.empty());
    }
  }
  fs::remove_all(dir);
}

TEST(GameFilesCheck, NotADiscIsRejected) {
  const auto dir = scratchDir("junk");
  touch(dir / "junk.bin", std::string(2352 * 20, '\x5a'));
  const DumpDb db = vsDb();
  const auto r = checkGameFiles(dir / "junk.bin", &db);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.message.find("not a PlayStation game disc"), std::string::npos) << r.message;
  fs::remove_all(dir);
}

TEST(GameFilesCheck, UnsupportedFormatAndMissingFile) {
  const auto dir = scratchDir("fmt");
  touch(dir / "game.zip", "PK");
  auto r = checkGameFiles(dir / "game.zip", nullptr);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.message.find("Can't open game.zip"), std::string::npos) << r.message;
  EXPECT_NE(r.message.find("supported"), std::string::npos) << r.message;
  r = checkGameFiles(dir / "nothing.cue", nullptr);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.message.find("no such file"), std::string::npos) << r.message;
  fs::remove_all(dir);
}

TEST(GameFilesCheck, ImageExtensions) {
  EXPECT_TRUE(isDiscImageExtension(".CUE"));
  EXPECT_TRUE(isDiscImageExtension(".chd"));
  EXPECT_TRUE(isDiscImageExtension(".ecm"));
  EXPECT_FALSE(isDiscImageExtension(".txt"));
  EXPECT_FALSE(isDiscImageExtension(".zip"));
}

// --- GameFilesPage ----------------------------------------------------------

namespace {
GameFilesPage::Hooks fakeHooks(bool dialog = false) {
  GameFilesPage::Hooks h;
  h.check = [](const fs::path &p) {
    GameFilesCheck r;
    r.ok = p.filename() == "good.cue";
    if (!r.ok)
      r.message = p.filename().string() + " is another game";
    return r;
  };
  h.dialog = dialog;
  h.game = "Vagrant Story";
  return h;
}
std::vector<std::string> labels(const GameFilesPage &p) {
  std::vector<std::string> out;
  for (const auto &e : p.entries())
    out.push_back(e.label);
  return out;
}
void select(GameFilesPage &p, const std::string &label) {
  for (int i = 0; i < 100 && p.entries()[size_t(p.cursor())].label != label; ++i)
    p.handle(Action::Down);
  ASSERT_EQ(p.entries()[size_t(p.cursor())].label, label);
}
} // namespace

TEST(GameFilesPage, ListsFoldersThenImagesOnly) {
  const auto dir = scratchDir("list");
  fs::create_directories(dir / "Zeta");
  fs::create_directories(dir / "alpha");
  touch(dir / "notes.txt");
  touch(dir / "good.cue");
  touch(dir / "Bad.BIN");
  GameFilesPage page(fakeHooks(true), dir, "Not found: x");
  EXPECT_EQ(labels(page), (std::vector<std::string>{"Open file dialog...", "../  (up one folder)",
                                                    "alpha/", "Zeta/", "Bad.BIN", "good.cue",
                                                    "Quit"}));
  // The cursor starts on the first image.
  EXPECT_EQ(page.entries()[size_t(page.cursor())].label, "Bad.BIN");
  EXPECT_EQ(page.message(), "Not found: x");
  fs::remove_all(dir);
}

TEST(GameFilesPage, WrongFileStaysWithMessageRightFileIsAccepted) {
  const auto dir = scratchDir("pick");
  touch(dir / "bad.bin");
  touch(dir / "good.cue");
  GameFilesPage page(fakeHooks(), dir, "");
  select(page, "bad.bin");
  page.handle(Action::Confirm);
  EXPECT_FALSE(page.accepted());
  EXPECT_EQ(page.message(), "bad.bin is another game");
  select(page, "good.cue");
  page.handle(Action::Confirm);
  EXPECT_TRUE(page.accepted());
  EXPECT_EQ(fs::path(page.acceptedPath()), fs::absolute(dir / "good.cue"));
  fs::remove_all(dir);
}

TEST(GameFilesPage, FoldersOpenAndBackGoesUp) {
  const auto dir = scratchDir("nav");
  fs::create_directories(dir / "sub");
  touch(dir / "sub" / "good.cue");
  GameFilesPage page(fakeHooks(), dir, "");
  select(page, "sub/");
  page.handle(Action::Confirm);
  EXPECT_EQ(page.dir(), dir / "sub");
  page.handle(Action::Back);
  EXPECT_EQ(page.dir(), dir);
  // The cursor is back on the folder just left.
  EXPECT_EQ(page.entries()[size_t(page.cursor())].label, "sub/");
  select(page, "../  (up one folder)");
  page.handle(Action::Confirm);
  EXPECT_EQ(page.dir(), dir.parent_path());
  fs::remove_all(dir);
}

TEST(GameFilesPage, StartsAtTheNearestExistingFolder) {
  const auto dir = scratchDir("start");
  GameFilesPage page(fakeHooks(), dir / "gone" / "deeper" / "x.cue", "");
  EXPECT_EQ(page.dir(), dir);
  fs::remove_all(dir);
}

TEST(GameFilesPage, DriveListAboveTheRoot) {
  auto hooks = fakeHooks();
  hooks.drives = [] { return std::vector<std::string>{"X:/", "Y:/"}; };
  const fs::path root = fs::temp_directory_path().root_path();
  GameFilesPage page(hooks, root, "");
  ASSERT_EQ(page.dir(), root);
  page.handle(Action::Back);
  EXPECT_TRUE(page.dir().empty());
  EXPECT_EQ(labels(page), (std::vector<std::string>{"X:/", "Y:/", "Quit"}));
  page.handle(Action::Back); // the top: stays
  EXPECT_TRUE(page.dir().empty());
}

TEST(GameFilesPage, QuitIsTheOnlyWayOutAndDialogIsRequested) {
  const auto dir = scratchDir("quit");
  GameFilesPage page(fakeHooks(true), dir, "");
  // No skip / continue rows: just the dialog, up and Quit.
  for (const auto &e : page.entries())
    EXPECT_TRUE(e.kind == GameFilesPage::Entry::Kind::Dialog ||
                e.kind == GameFilesPage::Entry::Kind::Up ||
                e.kind == GameFilesPage::Entry::Kind::Quit)
        << e.label;
  select(page, "Open file dialog...");
  page.handle(Action::Confirm);
  EXPECT_TRUE(page.takeDialogRequest());
  EXPECT_FALSE(page.takeDialogRequest());
  page.choose(dir / "good.cue"); // what the dialog returned
  EXPECT_TRUE(page.accepted());
  GameFilesPage page2(fakeHooks(), dir, "");
  select(page2, "Quit");
  page2.handle(Action::Confirm);
  EXPECT_TRUE(page2.quit());
  EXPECT_FALSE(page2.accepted());
  fs::remove_all(dir);
}

TEST(GameFilesPage, AWarningShowsFirstAndTheSecondChoiceGoesOn) {
  const auto dir = scratchDir("warn");
  auto hooks = fakeHooks();
  hooks.check = [](const fs::path &p) {
    GameFilesCheck r;
    r.ok = true;
    r.message = "bad dump: " + p.filename().string();
    return r;
  };
  GameFilesPage page(std::move(hooks), dir, "");
  page.choose(dir / "a.cue");
  EXPECT_FALSE(page.accepted());
  EXPECT_NE(page.message().find("bad dump: a.cue"), std::string::npos);
  EXPECT_NE(page.message().find("again"), std::string::npos); // the hint
  page.choose(dir / "b.cue"); // another file: its own warning first
  EXPECT_FALSE(page.accepted());
  page.choose(dir / "b.cue");
  EXPECT_TRUE(page.accepted());
  EXPECT_NE(page.acceptedPath().find("b.cue"), std::string::npos);
  fs::remove_all(dir);
}

TEST(GameFilesPage, LongListsScrollAndTheViewShowsAWindow) {
  const auto dir = scratchDir("scroll");
  for (int i = 0; i < 30; ++i)
    touch(dir / ("disc" + std::to_string(100 + i) + ".bin"));
  GameFilesPage page(fakeHooks(), dir, "");
  const int vis = page.visibleRows();
  EXPECT_GE(vis, 5);
  page.handle(Action::NextPage);
  page.handle(Action::NextPage);
  ps1::ui::FirstBootIcons icons;
  const auto v = page.view(icons);
  EXPECT_EQ(int(v.rows.size()), vis);
  ASSERT_GE(v.cursor, 0);
  ASSERT_LT(v.cursor, vis);
  EXPECT_EQ(v.rows[size_t(v.cursor)].label, page.entries()[size_t(page.cursor())].label);
  EXPECT_EQ(v.pageInfo, std::to_string(page.cursor() + 1) + "/" +
                            std::to_string(page.entries().size()));
  fs::remove_all(dir);
}
