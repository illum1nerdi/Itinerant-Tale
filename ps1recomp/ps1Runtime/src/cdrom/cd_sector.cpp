#include "runtime/cdrom/cd_sector.h"

#include <array>
#include <cstring>

// Written from ECMA-130 (annex A: EDC polynomial; annex B: the RSPC P/Q
// product code over GF(2^8) with x^8+x^4+x^3+x^2+1).

namespace ps1::cdrom::sector {

const uint8_t SYNC[12] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                          0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

namespace {

struct Tables {
  std::array<uint8_t, 256> f{}; // multiply by alpha
  std::array<uint8_t, 256> b{}; // divide by (alpha + 1)
  std::array<uint32_t, 256> edc{};
  Tables() {
    for (uint32_t i = 0; i < 256; ++i) {
      const uint32_t j = (i << 1) ^ ((i & 0x80) ? 0x11D : 0);
      f[i] = uint8_t(j);
      b[i ^ j] = uint8_t(i);
      uint32_t e = i;
      for (int k = 0; k < 8; ++k)
        e = (e >> 1) ^ ((e & 1) ? 0xD8018001u : 0);
      edc[i] = e;
    }
  }
};

const Tables &tables() {
  static const Tables t;
  return t;
}

// One RSPC pass (P or Q).  `src` starts at the header (offset 12).
void eccBlock(const uint8_t *src, uint32_t majorCount, uint32_t minorCount,
              uint32_t majorMult, uint32_t minorInc, uint8_t *dest) {
  const auto &t = tables();
  const uint32_t size = majorCount * minorCount;
  for (uint32_t major = 0; major < majorCount; ++major) {
    uint32_t index = (major >> 1) * majorMult + (major & 1);
    uint8_t a = 0, b = 0;
    for (uint32_t minor = 0; minor < minorCount; ++minor) {
      const uint8_t v = src[index];
      index += minorInc;
      if (index >= size)
        index -= size;
      a ^= v;
      b ^= v;
      a = t.f[a];
    }
    a = t.b[t.f[a] ^ b];
    dest[major] = a;
    dest[major + majorCount] = a ^ b;
  }
}

void eccGenerate(uint8_t *s, bool zeroAddress) {
  uint8_t saved[4];
  if (zeroAddress) {
    std::memcpy(saved, s + 12, 4);
    std::memset(s + 12, 0, 4);
  }
  eccBlock(s + 12, 86, 24, 2, 86, s + 0x81C);
  eccBlock(s + 12, 52, 43, 86, 88, s + 0x8C8);
  if (zeroAddress)
    std::memcpy(s + 12, saved, 4);
}

void putLe32(uint8_t *p, uint32_t v) {
  p[0] = uint8_t(v);
  p[1] = uint8_t(v >> 8);
  p[2] = uint8_t(v >> 16);
  p[3] = uint8_t(v >> 24);
}

uint32_t getLe32(const uint8_t *p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 |
         uint32_t(p[3]) << 24;
}

} // namespace

uint8_t toBcd(uint8_t v) { return uint8_t(((v / 10) << 4) | (v % 10)); }
uint8_t fromBcd(uint8_t v) { return uint8_t((v >> 4) * 10 + (v & 15)); }

void lbaToMsfBcd(uint32_t lba, uint8_t out[3]) {
  const uint32_t a = lba + 150;
  out[0] = toBcd(uint8_t(a / (60 * 75)));
  out[1] = toBcd(uint8_t((a / 75) % 60));
  out[2] = toBcd(uint8_t(a % 75));
}

uint32_t edc(const uint8_t *data, size_t len, uint32_t crc) {
  const auto &t = tables();
  for (size_t i = 0; i < len; ++i)
    crc = (crc >> 8) ^ t.edc[(crc ^ data[i]) & 0xFF];
  return crc;
}

void writeHeader(uint8_t *s, uint32_t lba, uint8_t mode) {
  std::memcpy(s, SYNC, 12);
  lbaToMsfBcd(lba, s + 12);
  s[15] = mode;
}

void finishMode1(uint8_t *s) {
  putLe32(s + 0x810, edc(s, 0x810));
  std::memset(s + 0x814, 0, 8);
  eccGenerate(s, false);
}

void finishMode2Form1(uint8_t *s) {
  putLe32(s + 0x818, edc(s + 0x10, 0x808));
  eccGenerate(s, true);
}

void finishMode2Form2(uint8_t *s) {
  putLe32(s + 0x92C, edc(s + 0x10, 0x91C));
}

void finishMode2(uint8_t *s) {
  if (s[0x12] & 0x20)
    finishMode2Form2(s);
  else
    finishMode2Form1(s);
}

void buildMode1(uint8_t *s, uint32_t lba, const uint8_t *data2048) {
  writeHeader(s, lba, 1);
  std::memcpy(s + 16, data2048, 2048);
  finishMode1(s);
}

void buildMode2Form1(uint8_t *s, uint32_t lba, const uint8_t *data2048,
                     const uint8_t *subheader4) {
  static const uint8_t kData[4] = {0, 0, 0x08, 0};
  writeHeader(s, lba, 2);
  const uint8_t *sh = subheader4 ? subheader4 : kData;
  std::memcpy(s + 16, sh, 4);
  std::memcpy(s + 20, sh, 4);
  std::memcpy(s + 24, data2048, 2048);
  finishMode2Form1(s);
}

void buildFromMode2_2336(uint8_t *s, uint32_t lba, const uint8_t *data2336) {
  writeHeader(s, lba, 2);
  std::memcpy(s + 16, data2336, 2336);
}

EdcCheck checkEdc(const uint8_t *s) {
  if (std::memcmp(s, SYNC, 12) != 0)
    return EdcCheck::NotApplicable;
  if (s[15] == 1)
    return edc(s, 0x810) == getLe32(s + 0x810) ? EdcCheck::Ok : EdcCheck::Bad;
  if (s[15] != 2)
    return EdcCheck::NotApplicable;
  if (s[0x12] & 0x20) {
    const uint32_t stored = getLe32(s + 0x92C);
    if (stored == 0)
      return EdcCheck::NotApplicable; // Form 2's EDC is optional
    return edc(s + 0x10, 0x91C) == stored ? EdcCheck::Ok : EdcCheck::Bad;
  }
  return edc(s + 0x10, 0x808) == getLe32(s + 0x818) ? EdcCheck::Ok
                                                     : EdcCheck::Bad;
}

} // namespace ps1::cdrom::sector
