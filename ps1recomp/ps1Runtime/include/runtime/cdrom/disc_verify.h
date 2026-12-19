#pragma once

// Disc identification and dump verification.
//
// identify() reads SYSTEM.CNF's boot executable (the serial, e.g.
// SLUS_010.40 -> SLUS-01040).  verifyDisc() hashes the data track
// (redump-style CRC-32 and SHA-1 over the raw 2352-byte sectors), checks
// every data sector's EDC, and compares against a table of known-good dumps
// (a TOML file of hashes and file names only, no game data):
//
//   game = "Vagrant Story"
//   [[dump]]
//   name = "Vagrant Story (USA)"   serial = "SLUS-01040"
//   sectors = 319151  crc32 = "eb695a2e"  sha1 = "38c6..."  libcrypt = false
//   [areas]            # top-level directory -> what it holds, for messages
//   MOV = "movies"
//   [files.SLUS-01040] # optional per-file CRC-32 of each file's raw sectors
//   "BATTLE/BATTLE.PRG" = "1234abcd"

#include "runtime/cdrom/disc_image.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace ps1::cdrom {

uint32_t crc32Update(uint32_t crc, const uint8_t *data, size_t len);

class Sha1 {
public:
  Sha1();
  void update(const uint8_t *data, size_t len);
  std::string hexDigest(); // finalises
private:
  void block(const uint8_t *p);
  uint32_t h_[5];
  uint8_t buf_[64];
  size_t bufLen_ = 0;
  uint64_t total_ = 0;
};

struct KnownDump {
  std::string name;
  std::string serial;
  std::vector<std::string> otherSerials;
  uint32_t sectors = 0;
  uint32_t crc32 = 0;
  std::string sha1;
  bool libcrypt = false;
};

struct DumpDb {
  std::string game;
  std::vector<KnownDump> dumps;
  std::map<std::string, std::string> areas;
  // serial -> file path -> CRC-32 of its raw sectors
  std::map<std::string, std::map<std::string, uint32_t>> files;

  static std::optional<DumpDb> load(const std::filesystem::path &path, std::string *error);
  bool knowsSerial(const std::string &serial) const;
  std::string serialList() const;
};

struct DiscIdentity {
  bool filesystem = false; // ISO 9660 found
  std::string bootPath;    // "SLUS_010.40"
  std::string serial;      // "SLUS-01040"
};

// "SLUS_010.40" -> "SLUS-01040".
std::string serialFromBootPath(const std::string &boot);
DiscIdentity identify(SectorReader &disc);

// One file of the ISO 9660 tree.
struct DiscFile {
  std::string path; // "BATTLE/BATTLE.PRG"
  uint32_t lba = 0;
  uint32_t sectors = 0;
};
std::vector<DiscFile> listFiles(SectorReader &disc);

enum class Verdict {
  Good,           // matches a known-good dump
  BadDump,        // the right game, but damaged or modified
  UnknownRelease, // the right game, no errors found, hash not in the table
  WrongDisc,      // another game, or not a PlayStation disc
  NotPlayable,    // can't hold what the game needs (2048-byte ISO)
};
const char *verdictName(Verdict v);
// The inverse of verdictName(); nullopt for anything else.
std::optional<Verdict> verdictFromName(const std::string &name);
// A key that changes when any file of the image changes: every file's
// absolute path, size and modification time.
std::string imageCacheKey(const DiscImage &disc, const std::filesystem::path &image);

struct VerifyReport {
  Verdict verdict = Verdict::UnknownRelease;
  std::string summary;              // one line for the log/user
  std::vector<std::string> details; // further lines
  DiscIdentity id;
  const KnownDump *match = nullptr; // the dump it was compared against
  uint32_t sectors = 0;
  uint32_t crc32 = 0;
  std::string sha1;
  uint32_t edcErrors = 0;
  uint32_t unreadable = 0;
  std::vector<std::string> badFiles;
  std::map<std::string, uint32_t> fileCrcs; // filled when wanted
};

struct VerifyOptions {
  bool wantFileCrcs = false;
  // Called now and then with (sectors done, total); return false to stop.
  std::function<bool(uint32_t, uint32_t)> progress;
  // Subchannel data for LibCrypt exists beside the image (.sbi/.sub).
  // Only mentioned in the report: LibCrypt isn't emulated yet.
  bool sidecarSubchannel = false;
  // Most sectors verified (a CD's worth); tests lower it to keep runs short.
  uint32_t maxSectors = kMaxDiscSectors;
  // verifyImageNow: answer from the cache only, never hash (nullopt when the
  // image has no cached verdict). For callers that may not block.
  bool cachedOnly = false;
};

VerifyReport verifyDisc(DiscImage &disc, const DumpDb &db, const VerifyOptions &opt = {});

// Looks for LibCrypt subchannel files beside an image (x.sbi, x.sub).
bool hasSubchannelSidecar(const std::filesystem::path &image);

// Verifies an image now (the cached verdict for these exact files, else a
// full hash that is then cached in `cacheFile`).  nullopt: the image can't
// be opened or verification threw.
std::optional<VerifyReport> verifyImageNow(const std::filesystem::path &image, const DumpDb &db,
                                           const std::filesystem::path &cacheFile,
                                           const VerifyOptions &options = {});

// Verifies an image on a background thread with its own file handles,
// remembering verdicts per (path, size, mtime) in `cacheFile` so each image
// is hashed once.  Prints the result; the destructor waits for it.
// What the player is told about a verdict: only a bad dump gets a notice, and
// only until it has been dismissed for this exact image (one line in
// `noticeFile` per dismissed image key, so a changed image asks again).
bool noticeDismissed(const std::filesystem::path &noticeFile, const std::string &key);
void dismissNotice(const std::filesystem::path &noticeFile, const std::string &key);
// True when `v` warrants a notice (a bad dump; a good or unknown one doesn't).
inline bool verdictNeedsNotice(Verdict v) { return v == Verdict::BadDump; }

class BackgroundVerifier {
public:
  /// The verdict, once it is known (a cached one or the finished hash).
  struct Outcome {
    Verdict verdict = Verdict::UnknownRelease;
    std::string summary;
    std::string key; // imageCacheKey of the image, for dismissing
  };
  ~BackgroundVerifier();
  /// Hands out the outcome once (nullopt until it arrives, and afterwards).
  std::optional<Outcome> takeOutcome();
  void start(const std::filesystem::path &image, DumpDb db,
             const std::filesystem::path &cacheFile);
  bool done() const { return done_.load(); }

private:
  void run(const std::filesystem::path &image, const DumpDb &db,
           const std::filesystem::path &cacheFile);
  std::thread thread_;
  std::mutex outMu_;
  std::optional<Outcome> outcome_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> done_{false};
};

} // namespace ps1::cdrom
