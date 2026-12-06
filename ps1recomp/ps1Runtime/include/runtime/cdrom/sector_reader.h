#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace ps1::cdrom {

// A standard CD-ROM RAW sector is 2352 bytes.
constexpr size_t SECTOR_SIZE_RAW = 2352;
// Common data payload size for Mode 2 Form 1 or Mode 1
constexpr size_t SECTOR_SIZE_DATA = 2048;

struct Sector {
  uint8_t raw[SECTOR_SIZE_RAW];

  // Helper to get the 2048 bytes of user data
  // Assuming Mode 2 Form 1 for standard PS1 data tracks
  std::span<const uint8_t> getDataMode2Form1() const {
    return {raw + 24, SECTOR_SIZE_DATA};
  }
};

// Anything that hands out raw 2352-byte sectors by disc LBA (LBA 0 is MSF
// 00:02:00, the start of track 1's data).  BinReader and every DiscImage
// format implement it, so the ISO 9660 parser and the CD-ROM controller work
// on any image format.
class SectorReader {
public:
  virtual ~SectorReader() = default;
  virtual std::optional<Sector> readSector(uint32_t lba) = 0;
  virtual uint32_t getTotalSectors() const = 0;
};

} // namespace ps1::cdrom
