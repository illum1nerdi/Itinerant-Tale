#pragma once

// One reader for every disc-image format.  Each format hands out raw
// 2352-byte sectors by disc LBA (LBA 0 = MSF 00:02:00) and, where the format
// stores it, the 96-byte subchannel.  Formats that drop parts of a sector
// (2048-byte ISO, ECM, PBP, CHD's cooked track types) rebuild sync, header,
// EDC and ECC, so the CD-ROM controller always sees a whole sector.
//
// Supported: BIN/CUE (single or multi-track, multi-BIN), raw BIN/IMG/ISO
// without a cue (2352, 2336 or 2048 bytes per sector, detected), CloneCD
// (CCD/IMG/SUB), Alcohol (MDS/MDF), ECM (.bin.ecm), CHD (libchdr) and PSP
// PBP (unencrypted, popstation-style; first disc of a multi-disc PBP), CSO/CISO
// (v1 and v2 deflate/stored blocks; cooked or raw) and DiscJuggler CDI
// (v2, v3, v3.5/v4).

#include "runtime/cdrom/sector_reader.h"

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ps1::cdrom {

enum class TrackKind { Audio, Mode1, Mode2 };

// The most sectors a CD can hold (100 minutes; Vagrant Story has 319151).
// Image headers claiming more are rejected, and verification stops there.
constexpr uint32_t kMaxDiscSectors = 450000;

struct DiscTrack {
  uint8_t number = 0;
  TrackKind kind = TrackKind::Mode2;
  uint32_t start = 0;  // LBA of INDEX 01
  uint32_t pregap = 0; // sectors before INDEX 01 that belong to the track
  uint32_t length = 0; // sectors from INDEX 01 up to the next track's pregap
  std::string file;    // the file its data lives in (for messages)
};

// Random access to a (possibly virtual) file: a plain file, or a decoded
// ECM stream.  Shared by the formats that point into files.
class ByteSource {
public:
  virtual ~ByteSource() = default;
  virtual bool read(uint64_t offset, void *dst, size_t len) = 0;
  virtual uint64_t size() const = 0;
  // The name used in messages (file name without directory).
  virtual std::string name() const = 0;
  // Damage found after open (ECM indexes in the background, so a truncated
  // file shows up once size() has returned); "" when fine.
  virtual std::string error() const { return {}; }
  // True when size() may block until the whole file has been scanned (ECM),
  // so openers should not call it unless they need it.
  virtual bool lazySize() const { return false; }
};

// Opens `path` as a plain file or, when it is an ECM file (by content), as
// the decoded stream.  nullptr and a message in `error` on failure.
std::unique_ptr<ByteSource> openByteSource(const std::filesystem::path &path,
                                           std::string *error);

class DiscImage : public SectorReader {
public:
  ~DiscImage() override = default;

  // Opens any supported format.  On failure returns nullptr and puts a
  // message naming the file at fault in `error`.
  static std::unique_ptr<DiscImage> open(const std::filesystem::path &path,
                                         std::string *error);

  std::optional<Sector> readSector(uint32_t lba) override = 0;
  // Waits for the size of a lazily indexed image (ECM) when it is not known
  // yet; 0 if the file turned out to be damaged (see error()).
  uint32_t getTotalSectors() const override {
    resolve();
    return totalSectors_;
  }

  // Short name of the format ("BIN/CUE", "CHD", ...).
  const std::string &format() const { return format_; }
  // (The last track's length needs the size, so this waits like
  // getTotalSectors() when the image is still being indexed.)
  const std::vector<DiscTrack> &tracks() const {
    resolve();
    return tracks_;
  }
  // Non-fatal problems found while opening (missing XA data, odd cue paths
  // that had to be resolved, partial trailing sectors, ...).
  const std::vector<std::string> &warnings() const {
    resolve();
    return warnings_;
  }
  // False while the image size is still being worked out in the background
  // (ECM): readSector() already works, getTotalSectors()/tracks()/warnings()
  // would wait.
  virtual bool resolved() const { return true; }
  // Damage found after open ("" when fine, or not known yet).  Check it
  // after getTotalSectors().
  virtual std::string error() const { return {}; }
  // The files the image was read from, for messages.
  const std::vector<std::string> &files() const { return files_; }
  // True when the data was stored as 2048-byte user data only: sector
  // headers and XA subheaders were rebuilt as plain data, and Form 2
  // (XA audio / STR) sectors are missing or wrong.
  bool cooked() const { return cooked_; }

  // Read-ahead counters (CHD with its worker thread; zeros elsewhere).
  struct ReadAheadStats {
    uint64_t hits = 0;       // hunks taken from the prefetch
    uint64_t misses = 0;     // hunks decoded synchronously
    uint64_t prefetched = 0; // prefetches requested
  };
  virtual ReadAheadStats readAheadStats() const { return {}; }

  virtual bool hasSubchannel() const { return false; }
  // 96 bytes, CloneCD order (P, Q, R..W, 12 bytes each, deinterleaved).
  virtual bool readSubchannel(uint32_t /*lba*/, uint8_t * /*out96*/) {
    return false;
  }

protected:
  // Fills in totalSectors_, track lengths and size-dependent warnings for
  // images whose size is found lazily; a no-op otherwise.
  virtual void resolve() const {}

  std::string format_;
  std::vector<DiscTrack> tracks_;
  std::vector<std::string> warnings_;
  std::vector<std::string> files_;
  uint32_t totalSectors_ = 0;
  bool cooked_ = false;
};

// Writes `disc` as an ECM stream (the inverse of the ECM reader).
bool writeEcm(SectorReader &disc, std::ostream &out, uint32_t *unreadable = nullptr);

namespace detail {
// Format openers (disc_image_*.cpp); the dispatcher is DiscImage::open.
std::unique_ptr<DiscImage> openChd(const std::filesystem::path &path,
                                   std::string *error);
std::unique_ptr<DiscImage> openPbp(const std::filesystem::path &path,
                                   std::string *error);
std::unique_ptr<ByteSource> openEcm(const std::filesystem::path &path,
                                    std::string *error);
std::unique_ptr<ByteSource> openCso(const std::filesystem::path &path,
                                    std::string *error);
std::unique_ptr<ByteSource> openFile(const std::filesystem::path &path,
                                     std::string *error);
// Finds `name` (as written in a cue/ccd/mds) next to `dir`, tolerating
// backslashes, other machines' directories, letter case, and a missing
// file that exists as `name`.ecm.
std::optional<std::filesystem::path> resolveFile(const std::filesystem::path &dir,
                                                 const std::string &name);
std::string lower(std::string s);
// A path from UTF-8 text (cue sheets, command lines).
inline std::filesystem::path utf8Path(const std::string &s) {
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
}
} // namespace detail

} // namespace ps1::cdrom
