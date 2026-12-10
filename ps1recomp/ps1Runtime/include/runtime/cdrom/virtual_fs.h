#pragma once

#include "runtime/cdrom/bin_reader.h"
#include "runtime/cdrom/cue_parser.h"
#include "runtime/cdrom/disc_image.h"
#include "runtime/cdrom/exe_extractor.h"
#include "runtime/cdrom/iso9660.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ps1::cdrom {

class VirtualFs {
public:
  VirtualFs();
  virtual ~VirtualFs() = default;

  // Load a disc image in any format DiscImage supports (BIN/CUE, ISO,
  // CCD, MDS, ECM, CHD, PBP).  On failure lastError() says why.
  virtual bool loadDisc(const std::filesystem::path &imagePath);
  const std::string &lastError() const { return lastError_; }
  // The mounted image (nullptr when none).  Its formats keep decode caches
  // (CHD hunk, ECM sector, PBP block, file position), so reading through it
  // directly needs lockImage() held while other threads may use the disc.
  DiscImage *image() const { return image_.get(); }
  // The path loadDisc() mounted (empty when none).
  const std::filesystem::path &imagePath() const { return imagePath_; }
  std::unique_lock<std::recursive_mutex> lockImage() const {
    return std::unique_lock<std::recursive_mutex>(mutex_);
  }

  // Release the mounted disc and close its file.
  void unloadDisc();

  // Read a specific sector (raw or data)
  virtual std::optional<Sector> readSector(uint32_t lba);

  // Abstract file reading from the mounted disc
  virtual std::optional<std::vector<uint8_t>>
  readFile(const std::string &filepath);

  // The path of the file that holds sector `lba` ("MAP/ZONE009.ZND"), or ""
  // when no file does. Walks the directory tree once, on first use.
  std::string fileNameForLba(uint32_t lba);

  // Get the boot executable path from SYSTEM.CNF
  virtual std::optional<std::string> getBootPath();

  // The boot executable's bytes (SYSTEM.CNF's BOOT file) from the mounted
  // image; nullopt with no disc or no such file.
  std::optional<std::vector<uint8_t>> readBootExecutable();

  // Multi-disc support
  bool swapDisc(const std::filesystem::path &newImagePath);
  uint32_t getDiscCount() const { return discPaths_.size(); }
  uint32_t getCurrentDisc() const { return currentDiscIndex_; }

private:
  // Serialises every use of the shared image (the CD controller and the
  // host may read from different threads).
  mutable std::recursive_mutex mutex_;
  std::unique_ptr<DiscImage> image_;
  std::unique_ptr<Iso9660Parser> isoParser_;
  std::unique_ptr<ExeExtractor> exeExtractor_;
  std::vector<Track> tracks_;
  std::vector<std::filesystem::path> discPaths_;
  uint32_t currentDiscIndex_ = 0;
  std::string lastError_;
  std::filesystem::path imagePath_;
  struct FileSpan {
    uint32_t lba, sectors;
    std::string name;
  };
  std::vector<FileSpan> fileTable_; // sorted by lba
  bool fileTableBuilt_ = false;
  bool damageLogged_ = false; // the lazily found image damage was reported
};

} // namespace ps1::cdrom
