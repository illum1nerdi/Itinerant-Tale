#include "runtime/mdec/mdec.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>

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

// Constructor / Reset

MDEC::MDEC() {
  reset();
  initCosineTable();
}

void MDEC::reset() {
  state_ = State::Idle;
  busy_ = false;
  currentCommand_ = 0;
  outputDepth24_ = false;
  outputSigned_ = false;
  remainingWords_ = 0;
  std::memcpy(lumaQuantTable_.data(), DEFAULT_QUANT_TABLE, 64);
  std::memcpy(chromaQuantTable_.data(), DEFAULT_QUANT_TABLE, 64);
  hasCustomQuantTable_ = false;
  inputBuffer_.clear();
  outputBuffer_.clear();
  outputPos_ = 0;
  std::memset(block_, 0, sizeof(block_));
}

// Cosine Table

void MDEC::initCosineTable() {
  if (cosineTableReady_)
    return;
  for (int u = 0; u < 8; u++) {
    for (int x = 0; x < 8; x++) {
      // 8-point IDCT basis c(u)/2 * cos((2x+1)u*pi/16), the values of the
      // libpress scale table (0x5A82/65536 = 0.3536 for u = 0); without the
      // 1/2 every pass doubled the amplitude.
      double cu = (u == 0) ? (1.0 / std::sqrt(2.0)) : 1.0;
      cosineTable_[u * 8 + x] = static_cast<int32_t>(std::lround(
          cu * 0.5 * std::cos((2.0 * x + 1.0) * u * M_PI / 16.0) * 4096));
    }
  }
  cosineTableReady_ = true;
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
      decodeSlice();
      state_ = State::Idle;
      busy_ = false;
    }
  }
}

void MDEC::writeControl(uint32_t val) {
  if (val & (1u << 31)) { // Reset
    reset();
  }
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
    status |= (1 << 31); // Data-out FIFO empty
  if (dataInFull())
    status |= (1 << 30); // Data-in FIFO full
  if (busy_)
    status |= (1 << 29); // Busy
  // bits 23-25: current block (0-5)
  // bit 27: data-out request (for DMA)
  if (!dataOutEmpty())
    status |= (1 << 27);
  // bit 28: data-in request (for DMA)
  if (!dataInFull())
    status |= (1 << 28);
  // bits 26-25 depth, bit 24 signed, bit 23 set-bit-15 (from the command)
  status |= static_cast<uint32_t>(outputDepth_) << 25;
  if (outputSigned_)
    status |= (1 << 24);
  if (outputBit15_)
    status |= (1 << 23);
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
  uint8_t opcode = (cmd >> 29) & 0x7;

  switch (opcode) {
  case 0: // NOP
    busy_ = false;
    break;

  case 1: // Decode macroblock(s)
    currentCommand_ = cmd;
    ++decodeCount_;
    // psx-spx: bits 28-27 output depth (0=4bit, 1=8bit, 2=24bit, 3=15bit),
    // bit 26 signed, bit 25 set bit 15. Reading bit 27 alone decoded 24-bit
    // STR frames (depth 2) as 15-bit.
    outputDepth_ = (cmd >> 27) & 3;
    outputDepth24_ = outputDepth_ == 2;
    outputSigned_ = (cmd >> 26) & 1;
    outputBit15_ = (cmd >> 25) & 1;
    if (outputDepth_ < 2) {
      static bool warned = false;
      if (!warned) {
        warned = true;
        fmt::print("[MDEC] {}-bit monochrome output not modelled; decoding as 15-bit\n",
                   outputDepth_ ? 8 : 4);
      }
    }
    remainingWords_ = cmd & 0xFFFF;
    if (remainingWords_ == 0)
      remainingWords_ = 0x10000;
    state_ = State::ReceivingData;
    busy_ = true;
    inputBuffer_.clear();
    break;

  case 2: // Set quantization table(s)
    currentCommand_ = cmd;
    remainingWords_ = (cmd & 1) ? 32 : 16; // 64 or 128 bytes
    state_ = State::ReceivingData;
    busy_ = true;
    inputBuffer_.clear();
    break;

  case 3: // Set scale table (cosine table) -- we use precomputed, just consume
    // Record the command: decodeSlice dispatches on it, and the stale quant
    // command made the scale table overwrite both quant tables.
    currentCommand_ = cmd;
    remainingWords_ = 32;
    state_ = State::ReceivingData;
    busy_ = true;
    inputBuffer_.clear();
    break;

  default:
    fmt::print("[MDEC] Unknown command opcode: {}\n", opcode);
    busy_ = false;
    break;
  }
}

// RLE Decode

bool MDEC::rleDecode(const uint16_t *&src, const uint16_t *end, int16_t *block,
                     const uint8_t *quantTable) {
  // psx-spx "MDEC Decompression" (real_rl_decode). k counts coefficients in
  // zigzag order: the quant table is uploaded in that order (qt[k]), and the
  // coefficient lands at raster position ZAGZIG[k], the inverse of ZIGZAG
  // (raster -> zigzag index). Indexing by ZIGZAG scrambled every AC term.
  static const auto ZAGZIG = [] {
    std::array<uint8_t, 64> inv{};
    for (int i = 0; i < 64; ++i)
      inv[ZIGZAG[i]] = static_cast<uint8_t>(i);
    return inv;
  }();
  auto s10 = [](uint16_t n) { return static_cast<int32_t>(static_cast<int16_t>(n << 6) >> 6); };

  std::memset(block, 0, 64 * sizeof(int16_t));

  // FE00 words between blocks are padding.
  while (src < end && *src == 0xFE00)
    ++src;
  if (src >= end)
    return false;

  // First word: [15:10] q_scale, [9:0] DC. The DC term uses qt[0] alone.
  uint16_t n = *src++;
  const int32_t qScale = (n >> 10) & 0x3F;
  int k = 0;
  int32_t val = s10(n) * quantTable[0];
  for (;;) {
    if (qScale == 0)
      val = s10(n) * 2; // q_scale 0: unquantized, raster order
    val = std::clamp(val, -0x400, 0x3FF);
    block[qScale > 0 ? ZAGZIG[k] : k] = static_cast<int16_t>(val);
    if (src >= end)
      break;
    n = *src++;
    if (n == 0xFE00)
      break; // end of block
    k += ((n >> 10) & 0x3F) + 1;
    if (k > 63)
      break;
    val = (s10(n) * quantTable[k] * qScale + 4) / 8;
  }

  return true;
}

// iDCT

void MDEC::idct(int16_t *block) {
  int32_t temp[64];

  // Row transform
  for (int y = 0; y < 8; y++) {
    for (int x = 0; x < 8; x++) {
      int32_t sum = 0;
      for (int u = 0; u < 8; u++) {
        sum += block[y * 8 + u] * cosineTable_[u * 8 + x];
      }
      temp[y * 8 + x] = (sum + 2048) >> 12;
    }
  }

  // Column transform
  for (int x = 0; x < 8; x++) {
    for (int y = 0; y < 8; y++) {
      int32_t sum = 0;
      for (int v = 0; v < 8; v++) {
        sum += temp[v * 8 + x] * cosineTable_[v * 8 + y];
      }
      block[y * 8 + x] =
          static_cast<int16_t>(std::clamp((sum + 2048) >> 12, -128, 127));
    }
  }
}

// YCbCr -> RGB

int32_t MDEC::clampS(int32_t val, int32_t lo, int32_t hi) {
  return std::clamp(val, lo, hi);
}

uint8_t MDEC::clampU8(int32_t val) {
  return static_cast<uint8_t>(std::clamp(val, 0, 255));
}

void MDEC::yuvToRgb15(const int16_t *cr, const int16_t *cb, const int16_t *y1,
                      const int16_t *y2, const int16_t *y3, const int16_t *y4) {
  // 4 Y blocks (each 8x8) -> 16x16 pixel macroblock
  // Output in scan-line order (left-to-right, top-to-bottom), 2 pixels per word
  const int16_t *yBlocks[4] = {y1, y2, y3, y4};

  for (int y = 0; y < 16; y++) {
    int by = y >> 3;
    int py = y & 7;
    for (int x = 0; x < 16; x += 2) {
      uint32_t word = 0;
      for (int i = 0; i < 2; i++) {
        int xi = x + i;
        int bx = xi >> 3;
        int px = xi & 7;
        int cx = xi >> 1; // chroma x (2:1 subsampled)
        int cy = y >> 1;  // chroma y (2:1 subsampled)

        const int16_t *yBlock = yBlocks[by * 2 + bx];
        int32_t yVal = (int32_t)yBlock[py * 8 + px] + 128;
        int32_t crVal = cr[cy * 8 + cx];
        int32_t cbVal = cb[cy * 8 + cx];

        int32_t r = yVal + ((crVal * 91881) >> 16);
        int32_t g = yVal - ((cbVal * 22554 + crVal * 46802) >> 16);
        int32_t b = yVal + ((cbVal * 116130) >> 16);

        uint16_t rgb15 = ((clampU8(r) >> 3) & 0x1F) |
                         (((clampU8(g) >> 3) & 0x1F) << 5) |
                         (((clampU8(b) >> 3) & 0x1F) << 10) |
                         (outputBit15_ ? 0x8000 : 0);
        word |= (uint32_t)rgb15 << (i * 16);
      }
      outputBuffer_.push_back(word);
    }
  }
}

void MDEC::yuvToRgb24(const int16_t *cr, const int16_t *cb, const int16_t *y1,
                      const int16_t *y2, const int16_t *y3, const int16_t *y4) {
  // 24bpp: 3 bytes per pixel packed continuously into 32-bit words (scan-line order)
  // 256 pixels x 3 bytes = 768 bytes = 192 words
  const int16_t *yBlocks[4] = {y1, y2, y3, y4};

  uint32_t accum = 0;
  int bytePos = 0;

  auto pushByte = [&](uint8_t byte) {
    accum |= (uint32_t)byte << (bytePos * 8);
    bytePos++;
    if (bytePos == 4) {
      outputBuffer_.push_back(accum);
      accum = 0;
      bytePos = 0;
    }
  };

  for (int y = 0; y < 16; y++) {
    int by = y >> 3;
    int py = y & 7;
    for (int x = 0; x < 16; x++) {
      int bx = x >> 3;
      int px = x & 7;
      int cx = x >> 1;
      int cy = y >> 1;

      const int16_t *yBlock = yBlocks[by * 2 + bx];
      int32_t yVal = (int32_t)yBlock[py * 8 + px] + 128;
      int32_t crVal = cr[cy * 8 + cx];
      int32_t cbVal = cb[cy * 8 + cx];

      int32_t r = yVal + ((crVal * 91881) >> 16);
      int32_t g = yVal - ((cbVal * 22554 + crVal * 46802) >> 16);
      int32_t b = yVal + ((cbVal * 116130) >> 16);

      pushByte(clampU8(r));
      pushByte(clampU8(g));
      pushByte(clampU8(b));
    }
  }

  if (bytePos > 0)
    outputBuffer_.push_back(accum);
}

// Decode Slice

void MDEC::decodeSlice() {
  uint8_t opcode = (currentCommand_ >> 29) & 0x7;

  // MDEC diagnostics
  // Enabled by env var PS1_MDEC_DEBUG=1. Logs macroblock counts so failures
  // in rleDecode() (invalid VLC IDs, misaligned RLE data) are visible.
  // Expected output per FMV frame: "N macroblocks decoded" where
  //   N = (frame_width/16) * (frame_height/16).  For 320x240: N = 300.
  // If N=0 -> first block fails (bad DC word or missing quant table).
  // If N>0 but << 300 -> AC RLE misaligned or early end-marker.
  static const bool kMdecDebug = (std::getenv("PS1_MDEC_DEBUG") != nullptr);

  if (opcode == 2) {
    // Upload quantization table
    for (uint32_t i = 0; i < 64 && i < inputBuffer_.size() * 2; i++) {
      uint8_t val;
      if (i % 2 == 0) {
        val = inputBuffer_[i / 2] & 0xFF;
      } else {
        val = (inputBuffer_[i / 2] >> 8) & 0xFF;
      }
      lumaQuantTable_[i] = val;
    }
    if (currentCommand_ & 1) {
      // Also upload chroma table
      for (uint32_t i = 0; i < 64; i++) {
        uint32_t srcIdx = 64 + i;
        if (srcIdx / 2 < inputBuffer_.size()) {
          uint8_t val;
          if (srcIdx % 2 == 0) {
            val = inputBuffer_[srcIdx / 2] & 0xFF;
          } else {
            val = (inputBuffer_[srcIdx / 2] >> 8) & 0xFF;
          }
          chromaQuantTable_[i] = val;
        }
      }
    }
    hasCustomQuantTable_ = true;
    if (kMdecDebug) {
      fmt::print("[MDEC] quant upload cmd {:08X} ({} words) luma:", currentCommand_,
                 inputBuffer_.size() / 2);
      for (int i = 0; i < 64; ++i)
        fmt::print(" {}", lumaQuantTable_[i]);
      fmt::print("\n[MDEC] chroma:");
      for (int i = 0; i < 64; ++i)
        fmt::print(" {}", chromaQuantTable_[i]);
      fmt::print("\n");
    }
    return;
  }

  if (opcode == 3)
    return; // Scale table -- ignore, using precomputed

  if (opcode == 1) {
    // Decode macroblocks
    const uint16_t *src = inputBuffer_.data();
    const uint16_t *end = src + inputBuffer_.size();

    if (kMdecDebug) {
      fmt::print("[MDEC] decodeSlice: {} words of input, cmd {:08X}, first:", inputBuffer_.size(),
                 currentCommand_);
      for (size_t i = 0; i < std::min<size_t>(24, inputBuffer_.size()); ++i)
        fmt::print(" {:04X}", inputBuffer_[i]);
      fmt::print("\n");
    }

    int mbCount = 0;

    while (src < end) {
      // Each macroblock = 6 blocks: Cr, Cb, Y1, Y2, Y3, Y4
      int16_t crBlock[64], cbBlock[64], y1Block[64], y2Block[64], y3Block[64],
          y4Block[64];

      if (!rleDecode(src, end, crBlock, chromaQuantTable_.data()))
        break;
      idct(crBlock);
      if (!rleDecode(src, end, cbBlock, chromaQuantTable_.data()))
        break;
      idct(cbBlock);
      if (!rleDecode(src, end, y1Block, lumaQuantTable_.data()))
        break;
      idct(y1Block);
      if (!rleDecode(src, end, y2Block, lumaQuantTable_.data()))
        break;
      idct(y2Block);
      if (!rleDecode(src, end, y3Block, lumaQuantTable_.data()))
        break;
      idct(y3Block);
      if (!rleDecode(src, end, y4Block, lumaQuantTable_.data()))
        break;
      idct(y4Block);

      if (outputDepth24_) {
        yuvToRgb24(crBlock, cbBlock, y1Block, y2Block, y3Block, y4Block);
      } else {
        yuvToRgb15(crBlock, cbBlock, y1Block, y2Block, y3Block, y4Block);
      }

      mbCount++;
      if (kMdecDebug && mbCount <= 4)
        fmt::print("[MDEC]   macroblock {} ok\n", mbCount);
    }

    if (kMdecDebug)
      fmt::print("[MDEC] decodeSlice: {} macroblocks decoded\n", mbCount);
  }
}

} // namespace ps1::mdec
