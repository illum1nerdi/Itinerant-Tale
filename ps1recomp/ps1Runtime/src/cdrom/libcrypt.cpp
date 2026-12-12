#include "runtime/cdrom/libcrypt.h"

#include <fstream>
#include <iterator>

namespace ps1::cdrom::libcrypt {

namespace {

int fromBcd(uint8_t b) {
  if ((b & 0x0F) > 9 || (b >> 4) > 9)
    return -1;
  return (b >> 4) * 10 + (b & 0x0F);
}

// psx-spx, "CDROM Protection - LibCrypt": absolute frame numbers of the two
// copies of each key bit, bit 15 first. Minute 03 is what the protection
// code reads; minute 09 is a backup copy on the disc.
struct BitSectors {
  uint32_t normal[2];
  uint32_t backup[2];
};
constexpr BitSectors kTable[16] = {
    {{14105, 14110}, {42045, 42050}}, // bit 15
    {{14231, 14236}, {42166, 42171}}, // bit 14
    {{14485, 14490}, {42432, 42437}}, // bit 13
    {{14579, 14584}, {42580, 42585}}, // bit 12
    {{14649, 14654}, {42671, 42676}}, // bit 11
    {{14899, 14904}, {42813, 42818}}, // bit 10
    {{15056, 15061}, {43012, 43017}}, // bit 9
    {{15130, 15135}, {43177, 43182}}, // bit 8
    {{15242, 15247}, {43289, 43294}}, // bit 7
    {{15312, 15317}, {43354, 43359}}, // bit 6
    {{15378, 15383}, {43408, 43413}}, // bit 5
    {{15628, 15633}, {43634, 43639}}, // bit 4
    {{15919, 15924}, {43963, 43968}}, // bit 3
    {{16031, 16036}, {44054, 44059}}, // bit 2
    {{16101, 16106}, {44159, 44164}}, // bit 1
    {{16167, 16172}, {44312, 44317}}, // bit 0
};

} // namespace

std::optional<std::set<uint32_t>> parseSbi(const std::vector<uint8_t> &b) {
  if (b.size() < 4 || b[0] != 'S' || b[1] != 'B' || b[2] != 'I' || b[3] != 0)
    return std::nullopt;
  std::set<uint32_t> out;
  size_t i = 4;
  while (i < b.size()) {
    if (i + 4 > b.size())
      return std::nullopt;
    const int m = fromBcd(b[i]), s = fromBcd(b[i + 1]), f = fromBcd(b[i + 2]);
    const uint8_t type = b[i + 3];
    i += 4;
    size_t len;
    switch (type) {
    case 1: len = 10; break;
    case 2:
    case 3: len = 3; break;
    default: return std::nullopt;
    }
    if (m < 0 || s < 0 || f < 0 || i + len > b.size())
      return std::nullopt;
    i += len;
    const uint32_t frame = uint32_t((m * 60 + s) * 75 + f);
    if (frame >= 150)
      out.insert(frame - 150);
  }
  return out;
}

std::set<uint32_t> sectorsForKey(uint16_t key) {
  std::set<uint32_t> out;
  for (int row = 0; row < 16; ++row) {
    if (!(key & (0x8000u >> row)))
      continue;
    for (uint32_t f : kTable[row].normal)
      out.insert(f - 150);
    for (uint32_t f : kTable[row].backup)
      out.insert(f - 150);
  }
  return out;
}

std::optional<uint16_t> knownKey(const std::string &serial) {
  // Found by checking the release's own protection code: the key decrypts a
  // 2 KB sector that must hit a fixed byte sum, and exactly one of the 65,536
  // keys does (docs/notes/eu-libcrypt.md).
  if (serial == "SLES-02754") // Vagrant Story (Europe)
    return 0x1FC1;
  if (serial == "SLES-02755") // Vagrant Story (France)
    return 0x5917;
  if (serial == "SLES-02756") // Vagrant Story (Germany)
    return 0xE076;
  return std::nullopt;
}

std::set<uint32_t> sectorsFor(const std::filesystem::path &image,
                              const std::string &serial, std::string *source) {
  if (source)
    source->clear();
  std::error_code ec;
  for (const char *ext : {".sbi", ".SBI"}) {
    std::filesystem::path p = image;
    p.replace_extension(ext);
    if (!std::filesystem::is_regular_file(p, ec))
      continue;
    std::ifstream f(p, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                               std::istreambuf_iterator<char>());
    if (auto s = parseSbi(bytes)) {
      if (source)
        *source = "sbi";
      return *s;
    }
  }
  if (auto k = knownKey(serial)) {
    if (source)
      *source = "key";
    return sectorsForKey(*k);
  }
  return {};
}

} // namespace ps1::cdrom::libcrypt
