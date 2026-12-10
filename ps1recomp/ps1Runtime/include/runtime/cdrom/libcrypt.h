#pragma once
// LibCrypt: the copy protection on many PAL discs (Vagrant Story's three PAL
// releases among them). A pressed disc carries 32 sectors whose subchannel Q
// was altered (wrong MSF, wrong CRC). The drive drops a Q frame with a bad
// CRC, so GetlocP keeps reporting the previous sector's position there; the
// protection code reads Q at those places and builds a 16-bit key from which
// ones are "modified" (psx-spx, "CDROM Protection - LibCrypt").
//
// A plain BIN/ISO dump keeps no subchannel, so every sector looks unmodified
// and the key comes out 0. The set of modified sectors comes from:
//   1. an .sbi file beside the image (redump's format), or
//   2. the release's known 16-bit key (a number, no game data), mapped
//      through psx-spx's fixed sector table.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ps1::cdrom::libcrypt {

/// The LBAs (absolute frame - 150) recorded in an .sbi file's bytes.
/// Accepts the "SBI\0" header and record types 1 (10 bytes of Q),
/// 2 and 3 (3 bytes). Returns nullopt on a malformed file.
std::optional<std::set<uint32_t>> parseSbi(const std::vector<uint8_t> &bytes);

/// The modified sectors that encode `key`: for each 1 bit, both copies on
/// minute 03 and both on minute 09 (psx-spx's table, bit 15 first).
std::set<uint32_t> sectorsForKey(uint16_t key);

/// The known key of a LibCrypt release (by SYSTEM.CNF serial), if any.
std::optional<uint16_t> knownKey(const std::string &serial);

/// The modified-sector set for a mounted image: `<image>.sbi` beside it when
/// present, else the serial's known key, else empty. `source` says which
/// ("sbi", "key", "").
std::set<uint32_t> sectorsFor(const std::filesystem::path &image,
                              const std::string &serial, std::string *source);

} // namespace ps1::cdrom::libcrypt
