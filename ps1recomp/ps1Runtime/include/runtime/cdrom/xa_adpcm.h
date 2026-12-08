#pragma once
/**
 * @file xa_adpcm.h
 * @brief CD-ROM XA-ADPCM: sector decoding and the decoder's 37.8 -> 44.1 kHz
 *        resampler.
 *
 * Everything here follows psx-spx "CDROM XA Audio ADPCM Compression"
 * (https://psx-spx.consoledev.net/cdromformat/):
 *  - A Form 2 audio sector holds 0x900 bytes of sound data at raw +24: 18
 *    128-byte portions, each a 16-byte header (shift/filter per block at
 *    +4..+11) and 28 little-endian data words at +16.
 *  - 4-bit: 8 blocks of 28 samples a portion (mono: blocks in order; stereo:
 *    even blocks left, odd blocks right). 8-bit: 4 blocks.
 *  - Sample = (t << (12 - shift)) for 4-bit, ((t << 8) >> shift) for 8-bit,
 *    plus (old*f0 + older*f1 + 32) >> 6 (psx-spx writes /64; an arithmetic
 *    shift rounds negative values down, as the hardware does), clamped to
 *    16 bits. Shift 13..15
 *    acts as 9. XA has four filters (0..3).
 *  - The coding-info subheader byte: bits 0-1 mono/stereo, bit 2 18.9 kHz,
 *    bits 4-5 8-bit.
 *  - Resampling: every six 37.8 kHz samples give seven 44.1 kHz ones, each a
 *    29-tap sum over a 32-sample ring with one of seven tables (the
 *    "25-point zigzag interpolation"). 18.9 kHz audio is fed in twice per
 *    sample (an approximation: psx-spx says the hardware's 18.9 kHz
 *    filter is lower-pitched and spread over ~50 output samples). Emphasis
 *    (coding info bit 6) isn't applied; its formula is unknown and no known
 *    game uses it.
 */

#include <array>
#include <cstdint>
#include <vector>

namespace ps1::cdrom::xa {

constexpr uint32_t kSectorDataOffset = 24;   // raw sector: sync, header, subheader
constexpr uint32_t kPortions = 18;           // 128-byte portions a sector
constexpr uint32_t kMaxSamplesPerChannel = 4032; // 4-bit mono: 18 * 8 * 28

// Coding info (4th subheader byte).
inline bool isStereo(uint8_t ci) { return (ci & 0x03) == 1; }
inline bool isHalfRate(uint8_t ci) { return (ci & 0x04) != 0; } // 18.9 kHz
inline bool is8Bit(uint8_t ci) { return (ci & 0x30) == 0x10; }

/// The decoder's history: the last two samples of each channel. Kept across
/// sectors, as the hardware does.
struct DecoderState {
  int32_t old[2] = {0, 0};
  int32_t older[2] = {0, 0};
  void reset() { *this = DecoderState{}; }
};

/// Decode the 0x900-byte sound data of one sector (`data` = raw sector +24).
/// Mono writes `left` only; stereo writes both. Returns the samples written
/// per channel (mono 4-bit 4032, stereo 4-bit 2016, mono 8-bit 2016, stereo
/// 8-bit 1008).
uint32_t decodeSector(const uint8_t *data, uint8_t codingInfo, DecoderState &st,
                      int16_t *left, int16_t *right);

/// The drive's 37.8 kHz -> 44.1 kHz zigzag resampler, both channels.
class Resampler {
public:
  void reset();
  /// One 37.8 kHz stereo sample in; after every sixth, seven 44.1 kHz frames
  /// are appended to `out` (interleaved L, R).
  void push(int16_t l, int16_t r, std::vector<int16_t> &out);
  /// psx-spx's tables, index 0..6 = Table1..Table7, taps 1..29.
  static const int16_t kTables[7][29];
  /// Save-state fields (the ring and its position).
  template <class Ar> void stateIo(Ar &a) {
    a.io(ring_);
    a.io(pos_);
    a.io(sixStep_);
    if constexpr (Ar::kLoading) {
      // pos_ is only ever used masked (& 31): kept as is, so a state
      // re-saved after a load has the same bytes.
      if (sixStep_ > 6)
        sixStep_ = 6;
    }
  }

private:
  int16_t ring_[2][32] = {};
  uint32_t pos_ = 0;
  uint32_t sixStep_ = 6;
  int16_t interpolate(int ch, int table) const;
};

} // namespace ps1::cdrom::xa
