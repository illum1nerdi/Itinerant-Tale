#include "runtime/mdec/mdec.h"
#include "runtime/profile.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>

// The decoder follows psx-spx "Macroblock Decoder (MDEC)":
// rl_decode_block, real_idct_core (with the MDEC(3) scale table), yuv_to_rgb
// and y_to_mono. Where psx-spx leaves the fixed-point details open, the choice
// is noted in place.

namespace ps1::mdec {

// Zigzag Scan Order
const uint8_t MDEC::ZIGZAG[64] = {
    0,  1,  5,  6,  14, 15, 27, 28, 2,  4,  7,  13, 16, 26, 29, 42,
    3,  8,  12, 17, 25, 30, 41, 43, 9,  11, 18, 24, 31, 40, 44, 53,
    10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38, 46, 51, 55, 60,
    21, 34, 37, 47, 50, 56, 59, 61, 35, 36, 48, 49, 57, 58, 62, 63};

// Default Quantization Table
const uint8_t MDEC::DEFAULT_QUANT_TABLE[64] = {
    2,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};

// psx-spx "set_scale_table": the matrix every known game uploads with
// MDEC(3), s0..s7 = scalefactor * sqrt(2) with a 14-bit fraction. Used until
// the game uploads its own.
const uint16_t MDEC::STANDARD_SCALE_TABLE[64] = {
    0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x5A82, 0x5A82,
    0x7D8A, 0x6A6D, 0x471C, 0x18F8, 0xE707, 0xB8E3, 0x9592, 0x8275,
    0x7641, 0x30FB, 0xCF04, 0x89BE, 0x89BE, 0xCF04, 0x30FB, 0x7641,
    0x6A6D, 0xE707, 0x8275, 0xB8E3, 0x471C, 0x7D8A, 0x18F8, 0x9592,
    0x5A82, 0xA57D, 0xA57D, 0x5A82, 0x5A82, 0xA57D, 0xA57D, 0x5A82,
    0x471C, 0x8275, 0x18F8, 0x6A6D, 0x9592, 0xE707, 0x7D8A, 0xB8E3,
    0x30FB, 0x89BE, 0x7641, 0xCF04, 0xCF04, 0x7641, 0x89BE, 0x30FB,
    0x18F8, 0xB8E3, 0x6A6D, 0x8275, 0x7D8A, 0x9592, 0x471C, 0xE707};

namespace {

// zagzig[zigzag[i]] = i (psx-spx): zigzag index -> raster position.
const auto ZAGZIG = [] {
  std::array<uint8_t, 64> inv{};
  for (int i = 0; i < 64; ++i)
    inv[MDEC::ZIGZAG[i]] = static_cast<uint8_t>(i);
  return inv;
}();

inline int32_t signed10(uint16_t n) {
  return static_cast<int32_t>(static_cast<int16_t>(n << 6) >> 6);
}

// psx-spx y_to_mono: "clip to signed 9bit range" (AND 1FFh, i.e. wrap), then
// saturate to signed 8 bits. Used for the colour path's IDCT outputs too, so
// both paths treat an out-of-range IDCT result the same way.
inline int32_t wrap9sat8(int32_t v) {
  const int32_t v9 = static_cast<int32_t>(static_cast<uint32_t>(v) << 23) >> 23;
  return std::clamp(v9, -128, 127);
}

} // namespace

// Constructor / Reset

MDEC::MDEC() {
  setScaleTable(STANDARD_SCALE_TABLE);
  reset();
}

void MDEC::reset() {
  // psx-spx: reset aborts any command and sets status = 80040000h (output
  // empty, current block 4, depth/signed/bit15 clear, no words remaining).
  // The scale table is hardware state, not part of a command: it survives.
  state_ = State::Idle;
  busy_ = false;
  currentCommand_ = 0;
  outputDepth_ = 0;
  outputSigned_ = false;
  outputBit15_ = false;
  remainingWords_ = 0;
  idleWords_ = 0;
  std::memcpy(lumaQuantTable_.data(), DEFAULT_QUANT_TABLE, 64);
  std::memcpy(chromaQuantTable_.data(), DEFAULT_QUANT_TABLE, 64);
  inputBuffer_.clear();
  outputBuffer_.clear();
  outputPos_ = 0;
}

template <class Ar> void MDEC::stateIo(Ar &a) {
  a.io(state_);
  a.io(busy_);
  a.io(currentCommand_);
  a.io(outputDepth_);
  a.io(outputSigned_);
  a.io(outputBit15_);
  a.io(remainingWords_);
  a.io(idleWords_);
  a.io(dmaInEnable_);
  a.io(dmaOutEnable_);
  a.io(lumaQuantTable_);
  a.io(chromaQuantTable_);
  a.io(scale_);
  a.io(inputBuffer_);
  a.io(outputBuffer_);
  uint64_t pos = outputPos_;
  a.io(pos);
  outputPos_ = static_cast<size_t>(pos);
}

void MDEC::saveState(state::Writer &w) const {
  w.begin("MDEC");
  const_cast<MDEC *>(this)->stateIo(w);
  w.end();
}

void MDEC::loadState(state::Reader &r) {
  r.begin("MDEC");
  if (!r.ok())
    return;
  stateIo(r);
  if (r.ok() && (outputPos_ > outputBuffer_.size() || static_cast<uint8_t>(state_) > 2))
    r.fail("MDEC state out of range");
  r.end();
  if (!r.ok())
    reset();
}

void MDEC::setScaleTable(const uint16_t *table) {
  // psx-spx: "the hardware does actually use only the upper 13bit of those
  // 16bit values" (real_idct_core multiplies by scaletable/8).
  for (int i = 0; i < 64; ++i)
    scale_[i] = static_cast<int16_t>(table[i]) >> 3;
}

// Register I/O

void MDEC::writeCommand(uint32_t val) {
  if (state_ == State::Idle) {
    processCommand(val);
  } else if (state_ == State::ReceivingData) {
    inputBuffer_.push_back(val & 0xFFFF);
    inputBuffer_.push_back((val >> 16) & 0xFFFF);
    remainingWords_--;
    if (remainingWords_ == 0) {
      {
        ps1::prof::Scope prof_(ps1::prof::Mdec);
        decodeSlice();
      }
      state_ = State::Idle;
      busy_ = false;
      idleWords_ = 0xFFFF;
    }
  }
}

void MDEC::writeControl(uint32_t val) {
  if (val & (1u << 31)) // Reset
    reset();
  dmaInEnable_ = (val >> 30) & 1;
  dmaOutEnable_ = (val >> 29) & 1;
}

uint32_t MDEC::readData() {
  if (outputPos_ < outputBuffer_.size()) {
    const uint32_t val = outputBuffer_[outputPos_++];
    if (outputPos_ == outputBuffer_.size()) {
      outputBuffer_.clear();
      outputPos_ = 0;
    }
    return val;
  }
  return 0;
}

uint32_t MDEC::readStatus() const {
  uint32_t status = 0;
  if (dataOutEmpty())
    status |= (1u << 31); // Data-out FIFO empty
  if (dataInFull())
    status |= (1 << 30); // Data-in FIFO full
  if (busy_)
    status |= (1 << 29); // Busy
  // bits 28/27: data-in / data-out request, only with the DMA enables from
  // the control register (bits 30/29)
  if (dmaInEnable_ && !dataInFull())
    status |= (1 << 28);
  if (dmaOutEnable_ && !dataOutEmpty())
    status |= (1 << 27);
  // bits 26-25 depth, bit 24 signed, bit 23 set-bit-15 (from the command)
  status |= static_cast<uint32_t>(outputDepth_) << 25;
  if (outputSigned_)
    status |= (1 << 24);
  if (outputBit15_)
    status |= (1 << 23);
  // bits 18-16 current block: decoding happens all at once when the last
  // parameter arrives, so a waiting command is at its first block (Cr = 4,
  // or Y = 4 for mono) and a filled output FIFO starts at Y1 (0).
  if (dataOutEmpty() || outputDepth_ < 2)
    status |= 4u << 16;
  // bits 15-0: parameter words remaining minus 1 (FFFFh = none once a
  // command has taken its last one; 0 after a reset, status 80040000h).
  status |= state_ == State::ReceivingData ? (remainingWords_ - 1) & 0xFFFF : idleWords_;
  return status;
}

// DMA Interface

void MDEC::dmaIn(const uint32_t *data, uint32_t wordCount) {
  for (uint32_t i = 0; i < wordCount; i++) {
    writeCommand(data[i]);
  }
}

uint32_t MDEC::dmaOutRead() { return readData(); }

// Command Processing

void MDEC::processCommand(uint32_t cmd) {
  ps1::prof::Scope prof_(ps1::prof::Mdec);
  uint8_t opcode = (cmd >> 29) & 0x7;
  currentCommand_ = cmd;
  // psx-spx: every command copies its bits 28-25 to status bits 26-23
  // (depth 0=4bit 1=8bit 2=24bit 3=15bit, signed, set bit 15).
  outputDepth_ = (cmd >> 27) & 3;
  outputSigned_ = (cmd >> 26) & 1;
  outputBit15_ = (cmd >> 25) & 1;
  inputBuffer_.clear();

  switch (opcode) {
  case 1: // Decode macroblock(s)
    ++decodeCount_;
    remainingWords_ = cmd & 0xFFFF;
    if (remainingWords_ == 0)
      remainingWords_ = 0x10000;
    state_ = State::ReceivingData;
    busy_ = true;
    break;

  case 2: // Set quantization table(s)
    remainingWords_ = (cmd & 1) ? 32 : 16; // 64 or 128 bytes
    state_ = State::ReceivingData;
    busy_ = true;
    break;

  case 3: // Set scale table: 64 signed halfwords
    remainingWords_ = 32;
    state_ = State::ReceivingData;
    busy_ = true;
    break;

  default: // 0 and 4..7: no function, no parameters; bits 15-0 go to status
    remainingWords_ = 0;
    idleWords_ = cmd & 0xFFFF;
    busy_ = false;
    break;
  }
}

// RLE Decode

bool MDEC::rleDecode(const uint16_t *&src, const uint16_t *end, int32_t *block,
                     const uint8_t *quantTable) {
  // psx-spx rl_decode_block. k counts coefficients in zigzag order: the quant
  // table is uploaded in that order (qt[k]) and the coefficient lands at
  // raster position zagzig[k].
  std::memset(block, 0, 64 * sizeof(int32_t));

  // FE00 halfwords before a block are padding.
  while (src < end && *src == 0xFE00)
    ++src;
  if (src >= end)
    return false;

  // First halfword: [15:10] q_scale, [9:0] DC. The DC term uses qt[0] alone.
  uint16_t n = *src++;
  const int32_t qScale = (n >> 10) & 0x3F;
  int k = 0;
  int32_t val = signed10(n) * quantTable[0];
  for (;;) {
    if (qScale == 0)
      val = signed10(n) * 2; // q_scale 0: unquantized, raster order
    val = std::clamp(val, -0x400, 0x3FF);
    block[qScale > 0 ? ZAGZIG[k] : k] = val;
    if (k == 63)
      break; // full: no end code needed (one that follows reads as padding)
    if (src >= end)
      return false; // cut off before its end code: no block
    n = *src++;
    k += ((n >> 10) & 0x3F) + 1; // FE00h (run 63) ends the block
    if (k > 63)
      break;
    // psx-spx writes "(level*qt[k]*q_scale+4)/8" with a "(?)". Against
    // DuckStation's output for the intro movie a plain arithmetic shift
    // matches best: 76% of bytes exact against 70% with +4, 66% with a C
    // division (tools: a DuckStation capture of one frame's MDEC input and
    // output, decoded offline).
    val = (signed10(n) * quantTable[k] * qScale) >> 3;
  }

  return true;
}

// iDCT

void MDEC::idct(int32_t *block) const {
  // psx-spx real_idct_core: two passes of dst[x+y*8] = sum_z src[y+z*8] *
  // scale[x+z*8] (scale = table/8), transposing each time, so the result is
  // S^T * block * S in raster order. psx-spx rounds each pass with
  // (sum+0FFFh)/2000h and notes the hardware "isn't perfectly matched" by
  // that; keeping the first pass exact and rounding once at the end matches
  // DuckStation better (76% of bytes exact against 68%).
  int32_t temp[64];
  for (int x = 0; x < 8; ++x) {
    for (int y = 0; y < 8; ++y) {
      int32_t sum = 0; // |coef| <= 400h, |scale| < 1000h: fits
      for (int z = 0; z < 8; ++z)
        sum += block[y + z * 8] * scale_[x + z * 8];
      temp[x + y * 8] = sum;
    }
  }
  for (int x = 0; x < 8; ++x) {
    for (int y = 0; y < 8; ++y) {
      int64_t sum = 0;
      for (int z = 0; z < 8; ++z)
        sum += static_cast<int64_t>(temp[y + z * 8]) * scale_[x + z * 8];
      block[x + y * 8] = static_cast<int32_t>((sum + (1 << 25)) >> 26);
    }
  }
}

// YCbCr -> RGB

void MDEC::yuvToRgb(const int32_t *cr, const int32_t *cb, const int32_t *const y[4],
                    uint8_t (*rgb)[3]) const {
  // psx-spx yuv_to_rgb: chroma is 8x8 for the whole 16x16 macroblock;
  //   G = -0.3437*Cb - 0.7143*Cr, R = 1.402*Cr, B = 1.772*Cb,
  //   each channel = MinMax(-128, 127, Y + chroma term),
  //   unsigned output = channel xor 80h.
  // psx-spx calls the exact fixed point unknown; 16-bit fractions here,
  // rounded to nearest (truncating left every channel ~0.4 low against
  // DuckStation).
  const uint8_t flip = outputSigned_ ? 0x00 : 0x80;
  for (int py = 0; py < 16; ++py) {
    for (int px = 0; px < 16; ++px) {
      const int32_t *yb = y[(py >> 3) * 2 + (px >> 3)];
      const int32_t yv = yb[(py & 7) * 8 + (px & 7)];
      const int c = (py >> 1) * 8 + (px >> 1);
      const int32_t r = (cr[c] * 91881 + 0x8000) >> 16;                   // 1.402
      const int32_t g = (cb[c] * -22525 + cr[c] * -46812 + 0x8000) >> 16; // -0.3437, -0.7143
      const int32_t b = (cb[c] * 116130 + 0x8000) >> 16;                  // 1.772
      uint8_t *o = rgb[py * 16 + px];
      o[0] = static_cast<uint8_t>(std::clamp(yv + r, -128, 127)) ^ flip;
      o[1] = static_cast<uint8_t>(std::clamp(yv + g, -128, 127)) ^ flip;
      o[2] = static_cast<uint8_t>(std::clamp(yv + b, -128, 127)) ^ flip;
    }
  }
}

void MDEC::emitColor(const uint8_t (*rgb)[3]) {
  // Scan-line order over the 16x16 macroblock: the order the DMA1 channel
  // reassembles the hardware's 8x8 output blocks into.
  if (outputDepth_ == 2) {
    // 24bpp: R,G,B bytes packed continuously (256 px * 3 = 192 words).
    const uint8_t *bytes = rgb[0];
    for (int i = 0; i < 256 * 3; i += 4)
      outputBuffer_.push_back(bytes[i] | bytes[i + 1] << 8 | bytes[i + 2] << 16 |
                              static_cast<uint32_t>(bytes[i + 3]) << 24);
    return;
  }
  // 15bpp: 5 bits per channel, the 8-bit value rounded to nearest and
  // saturated at 31, 2 px/word.
  const uint32_t stp = outputBit15_ ? 0x8000 : 0;
  auto to5 = [](uint8_t c) { return std::min<uint32_t>((c + 4u) >> 3, 31u); };
  auto pix15 = [&](const uint8_t *p) {
    return to5(p[0]) | to5(p[1]) << 5 | to5(p[2]) << 10 | stp;
  };
  for (int i = 0; i < 256; i += 2)
    outputBuffer_.push_back(pix15(rgb[i]) | pix15(rgb[i + 1]) << 16);
}

void MDEC::emitMono(const int32_t *y) {
  // psx-spx y_to_mono: clip to signed 9 bits, saturate to signed 8 bits,
  // unsigned output = xor 80h. 8bpp: 4 px/word; 4bpp: the top nibble,
  // 8 px/word, first pixel in the low nibble.
  uint8_t px[64];
  const uint8_t flip = outputSigned_ ? 0x00 : 0x80;
  for (int i = 0; i < 64; ++i)
    px[i] = static_cast<uint8_t>(wrap9sat8(y[i])) ^ flip;
  if (outputDepth_ == 1) {
    for (int i = 0; i < 64; i += 4)
      outputBuffer_.push_back(px[i] | px[i + 1] << 8 | px[i + 2] << 16 |
                              static_cast<uint32_t>(px[i + 3]) << 24);
  } else {
    for (int i = 0; i < 64; i += 8) {
      uint32_t w = 0;
      for (int j = 0; j < 8; ++j)
        w |= static_cast<uint32_t>(px[i + j] >> 4) << (4 * j);
      outputBuffer_.push_back(w);
    }
  }
}

// Decode Slice

void MDEC::decodeSlice() {
  uint8_t opcode = (currentCommand_ >> 29) & 0x7;

  // MDEC diagnostics
  // Enabled by env var PS1_MDEC_DEBUG=1. Logs macroblock counts so failures
  // in rleDecode() (misaligned RLE data, early end) are visible.
  // Expected output per FMV frame: "N macroblocks decoded" where
  //   N = (frame_width/16) * (frame_height/16).  For 320x224: N = 280.
  static const bool kMdecDebug = (std::getenv("PS1_MDEC_DEBUG") != nullptr);

  auto paramByte = [&](size_t i) -> uint8_t {
    const uint16_t hw = inputBuffer_[i / 2];
    return (i & 1) ? static_cast<uint8_t>(hw >> 8) : static_cast<uint8_t>(hw & 0xFF);
  };

  if (opcode == 2) {
    // Quant tables: 64 luma bytes, then (bit 0) 64 color bytes.
    for (size_t i = 0; i < 64; i++)
      lumaQuantTable_[i] = paramByte(i);
    if (currentCommand_ & 1)
      for (size_t i = 0; i < 64; i++)
        chromaQuantTable_[i] = paramByte(64 + i);
    if (kMdecDebug) {
      fmt::print("[MDEC] quant upload cmd {:08X} luma:", currentCommand_);
      for (int i = 0; i < 64; ++i)
        fmt::print(" {}", lumaQuantTable_[i]);
      fmt::print("\n[MDEC] chroma:");
      for (int i = 0; i < 64; ++i)
        fmt::print(" {}", chromaQuantTable_[i]);
      fmt::print("\n");
    }
    return;
  }

  if (opcode == 3) {
    setScaleTable(inputBuffer_.data());
    if (kMdecDebug) {
      bool standard = std::equal(inputBuffer_.begin(), inputBuffer_.begin() + 64,
                                 STANDARD_SCALE_TABLE);
      fmt::print("[MDEC] scale table upload ({})\n", standard ? "standard" : "CUSTOM");
    }
    return;
  }

  if (opcode != 1)
    return;

  const uint16_t *src = inputBuffer_.data();
  const uint16_t *end = src + inputBuffer_.size();

  if (kMdecDebug) {
    fmt::print("[MDEC] decodeSlice: {} halfwords of input, cmd {:08X}, first:",
               inputBuffer_.size(), currentCommand_);
    for (size_t i = 0; i < std::min<size_t>(24, inputBuffer_.size()); ++i)
      fmt::print(" {:04X}", inputBuffer_[i]);
    fmt::print("\n");
  }

  int mbCount = 0;
  int32_t blocks[6][64];

  if (outputDepth_ < 2) {
    // Monochrome: one 8x8 Y block per macroblock, luma quant table.
    while (rleDecode(src, end, blocks[0], lumaQuantTable_.data())) {
      idct(blocks[0]);
      emitMono(blocks[0]);
      mbCount++;
    }
  } else {
    // Colored: Cr, Cb, Y1..Y4 (psx-spx decode_colored_macroblock). A
    // macroblock cut short by the end of the data (a missing block, or a
    // block without its end code) produces no pixels.
    uint8_t rgb[256][3];
    for (;;) {
      bool ok = true;
      for (int b = 0; b < 6 && ok; ++b) {
        ok = rleDecode(src, end, blocks[b],
                       b < 2 ? chromaQuantTable_.data() : lumaQuantTable_.data());
        if (!ok)
          break;
        idct(blocks[b]);
        // Wrap to 9 bits and saturate to signed 8 bits before the colour
        // conversion, as y_to_mono does. psx-spx only clamps the Y + chroma
        // sums, but saturating the IDCT outputs first (chroma too) removes
        // the largest differences against DuckStation (max error 8 -> 4).
        // The wrap never fires in the intro movie: 0 of 50M IDCT outputs
        // fall outside 9 bits.
        for (int32_t &v : blocks[b])
          v = wrap9sat8(v);
      }
      if (!ok)
        break;
      const int32_t *const y[4] = {blocks[2], blocks[3], blocks[4], blocks[5]};
      yuvToRgb(blocks[0], blocks[1], y, rgb);
      emitColor(rgb);
      mbCount++;
    }
  }

  if (kMdecDebug)
    fmt::print("[MDEC] decodeSlice: {} macroblocks decoded\n", mbCount);
}

} // namespace ps1::mdec
