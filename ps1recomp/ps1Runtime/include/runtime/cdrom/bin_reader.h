#pragma once

#include "runtime/cdrom/sector_reader.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <vector>

namespace ps1::cdrom {

// A single raw 2352-byte-per-sector image file (the simplest SectorReader).
// DiscImage::open() handles every other format.
class BinReader : public SectorReader {
public:
  BinReader() = default;
  ~BinReader() override = default;

  // Opens a .bin file for reading. Returns true on success.
  bool open(const std::filesystem::path &binPath);

  // Closes the file so it can be deleted/replaced (Windows refuses otherwise).
  void close();

  // Reads a specific sector (0-indexed). Returns false if out of bounds.
  std::optional<Sector> readSector(uint32_t sectorAddress) override;

  // Returns the total number of sectors in the file
  uint32_t getTotalSectors() const override;

private:
  std::ifstream file_;
  uint32_t totalSectors_ = 0;
};

} // namespace ps1::cdrom
