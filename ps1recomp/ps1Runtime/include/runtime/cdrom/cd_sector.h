#pragma once

// CD-ROM sector layout helpers (ECMA-130 / "Yellow Book" / CD-ROM XA):
// sync pattern, MSF headers, EDC (the sector CRC) and the Reed-Solomon P/Q
// ECC.  Image formats that drop the redundant parts of a sector (cooked
// 2048-byte ISOs, ECM, PBP, CHD "MODE1" tracks) rebuild them with these, and
// dump verification checks them.

#include <cstddef>
#include <cstdint>

namespace ps1::cdrom::sector {

constexpr size_t RAW = 2352;
constexpr size_t SUBCHANNEL = 96;
extern const uint8_t SYNC[12];

// LBA 0 is MSF 00:02:00.
void lbaToMsfBcd(uint32_t lba, uint8_t out[3]);
uint8_t toBcd(uint8_t v);
uint8_t fromBcd(uint8_t v);

// CD-ROM EDC: CRC-32 with the reversed polynomial 0xD8018001, init 0.
uint32_t edc(const uint8_t *data, size_t len, uint32_t crc = 0);

// Fill in the sync pattern and header (mode byte) for `lba`.
void writeHeader(uint8_t *s, uint32_t lba, uint8_t mode);

// Regenerate EDC (and ECC where the format has it) for a sector whose sync,
// header, subheader and user data are already in place.
//   Mode 1:        EDC over 0..0x80F, 8 zero bytes, P/Q ECC.
//   Mode 2 Form 1: EDC over 0x10..0x817, P/Q ECC with the header zeroed.
//   Mode 2 Form 2: EDC over 0x10..0x92B (no ECC).
void finishMode1(uint8_t *s);
void finishMode2Form1(uint8_t *s);
void finishMode2Form2(uint8_t *s);
// Mode 2: picks Form 1 or 2 from the subheader's submode bit 5.
void finishMode2(uint8_t *s);

// Build a whole raw sector from cooked data.
void buildMode1(uint8_t *s, uint32_t lba, const uint8_t *data2048);
// Form 1 data with a plain data subheader (file 0, channel 0, submode 0x08).
void buildMode2Form1(uint8_t *s, uint32_t lba, const uint8_t *data2048,
                     const uint8_t *subheader4 = nullptr);
// 2336 bytes (subheader x2 + user data + EDC/ECC) as in MODE2/2336 images.
void buildFromMode2_2336(uint8_t *s, uint32_t lba, const uint8_t *data2336);

enum class EdcCheck { Ok, Bad, NotApplicable };
// Checks a data sector's EDC (Mode 1, Mode 2 Form 1, and Form 2 when its
// optional EDC is non-zero).  Audio or unrecognised sectors are
// NotApplicable.
EdcCheck checkEdc(const uint8_t *s);

} // namespace ps1::cdrom::sector
