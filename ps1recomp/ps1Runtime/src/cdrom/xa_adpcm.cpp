#include "runtime/cdrom/xa_adpcm.h"

#include <algorithm>

// See xa_adpcm.h for the psx-spx sections this follows.

namespace ps1::cdrom::xa {

namespace {
// pos/neg_xa_adpcm_table; XA uses filters 0..3 only.
constexpr int32_t kFilterPos[4] = {0, 60, 115, 98};
constexpr int32_t kFilterNeg[4] = {0, 0, -52, -55};
} // namespace

uint32_t decodeSector(const uint8_t *data, uint8_t codingInfo, DecoderState &st,
                      int16_t *left, int16_t *right) {
  const bool stereo = isStereo(codingInfo);
  const bool eightBit = is8Bit(codingInfo);
  const int blocks = eightBit ? 4 : 8; // blocks a 128-byte portion
  uint32_t n[2] = {0, 0};               // samples written per channel
  for (uint32_t portion = 0; portion < kPortions; ++portion) {
    const uint8_t *src = data + portion * 128;
    for (int b = 0; b < blocks; ++b) {
      const int ch = stereo ? (b & 1) : 0;
      int16_t *dst = ch ? right : left;
      const uint8_t hdr = src[4 + b];
      int shift = hdr & 0x0F;
      if (shift > 12)
        shift = 9; // reserved values act as 9
      const int filter = (hdr >> 4) & 3;
      const int32_t f0 = kFilterPos[filter], f1 = kFilterNeg[filter];
      int32_t old = st.old[ch], older = st.older[ch];
      for (int j = 0; j < 28; ++j) {
        int32_t s;
        if (eightBit) {
          const int32_t t = static_cast<int8_t>(src[16 + b + j * 4]);
          s = (t * 256) >> shift; // 8-bit expanded by <<8, then >>shift
        } else {
          const uint8_t byte = src[16 + (b >> 1) + j * 4];
          int32_t t = (byte >> ((b & 1) * 4)) & 0x0F;
          if (t >= 8)
            t -= 16;
          s = (t * 4096) >> shift; // 4-bit expanded by <<12, then >>shift
        }
        s += (old * f0 + older * f1 + 32) >> 6; // arithmetic: rounds down
        s = std::clamp(s, -32768, 32767);
        dst[n[ch]++] = static_cast<int16_t>(s);
        older = old;
        old = s;
      }
      st.old[ch] = old;
      st.older[ch] = older;
    }
  }
  return n[0];
}

// psx-spx "25-point Zigzag Interpolation", Table1..Table7 (taps 1..29).
const int16_t Resampler::kTables[7][29] = {
    {0, 0, 0, 0, 0, -2, 10, -34, 65, -84, 52, 9, -266, 1024, -2680, 9036, 26516, -6016, 3021,
     -1571, 848, -365, 107, 10, -16, 17, -8, 3, -1},
    {0, 0, 0, -2, 0, 3, -19, 60, -75, 162, -227, 306, -67, -615, 3229, 29883, -4532, 2488, -1471,
     882, -424, 166, -27, 5, 6, -8, 3, -1, 0},
    {0, 0, -1, 3, -2, -5, 31, -74, 179, -402, 689, -926, 1272, -1446, 31033, -1446, 1272, -926,
     689, -402, 179, -74, 31, -5, -2, 3, -1, 0, 0},
    {0, -1, 3, -8, 6, 5, -27, 166, -424, 882, -1471, 2488, -4532, 29883, 3229, -615, -67, 306,
     -227, 162, -75, 60, -19, 3, 0, -2, 0, 0, 0},
    {-1, 3, -8, 17, -16, 10, 107, -365, 848, -1571, 3021, -6016, 26516, 9036, -2680, 1024, -266, 9,
     52, -84, 65, -34, 10, -1, 0, 1, 0, 0, 0},
    {2, -8, 16, -35, 43, 26, -235, 635, -1352, 2810, -5882, 21472, 15367, -4681, 2062, -839, 347,
     -68, -23, 70, -35, 17, -5, 0, 0, 0, 0, 0, 0},
    {-5, 17, -35, 70, -23, -68, 347, -839, 2062, -4681, 15367, 21472, -5882, 2810, -1352, 635,
     -235, 26, 43, -35, 16, -8, 2, 0, 0, 0, 0, 0, 0},
};

void Resampler::reset() { *this = Resampler{}; }

int16_t Resampler::interpolate(int ch, int table) const {
  // sum over i=1..29 of ring[(p-i) & 31] * Table[i], / 8000h. psx-spx divides
  // each product; one shift of the sum differs by rounding only (the page
  // notes its own formula has small rounding errors against hardware).
  int32_t sum = 0;
  for (int i = 1; i <= 29; ++i)
    sum += ring_[ch][(pos_ - i) & 31] * kTables[table][i - 1];
  return static_cast<int16_t>(std::clamp(sum >> 15, -32768, 32767));
}

void Resampler::push(int16_t l, int16_t r, std::vector<int16_t> &out) {
  ring_[0][pos_ & 31] = l;
  ring_[1][pos_ & 31] = r;
  ++pos_;
  if (--sixStep_ != 0)
    return;
  sixStep_ = 6;
  for (int t = 0; t < 7; ++t) {
    out.push_back(interpolate(0, t));
    out.push_back(interpolate(1, t));
  }
}

} // namespace ps1::cdrom::xa
