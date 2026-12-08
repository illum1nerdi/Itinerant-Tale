#pragma once

// ps1Runtime -- MDEC (Motion Decoder)
// PS1 hardware FMV decoder: RLE -> iDCT -> YCbCr -> RGB

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>
#include "runtime/state_io.h"

namespace ps1::mdec {

class MDEC {
public:
  MDEC();
  void reset();

  // Register I/O
  void writeCommand(uint32_t val); // 0x1F801820 write
  void writeControl(uint32_t val); // 0x1F801824 write
  uint32_t readData();             // 0x1F801820 read
  uint32_t readStatus() const;     // 0x1F801824 read

  // DMA interface
  void dmaIn(const uint32_t *data, uint32_t wordCount);
  bool dmaOutReady() const { return outputPos_ < outputBuffer_.size(); }
  uint32_t dmaOutRead();
  uint32_t dmaOutRemaining() const {
    return static_cast<uint32_t>(outputBuffer_.size() - outputPos_);
  }

  // Status
  bool isBusy() const { return busy_; }
  // Decode commands seen so far (a movie is playing while this advances).
  // Read by the VBlank thread (movie stats, --skipintro), so atomic.
  uint32_t decodeCount() const { return decodeCount_.load(std::memory_order_relaxed); }
  // Never full: every parameter word is taken as soon as it is written and
  // the whole command decodes once the last one arrives, so there is no
  // input FIFO to fill (psx-spx gives no size for it). Status bit 30's other
  // meaning ("or Last word received") is not modelled.
  bool dataInFull() const { return false; }
  bool dataOutEmpty() const { return outputPos_ >= outputBuffer_.size(); }

  // Zigzag scan order (public for testing)
  static const uint8_t ZIGZAG[64];
  // psx-spx standard MDEC(3) scale table (the default until one is uploaded)
  static const uint16_t STANDARD_SCALE_TABLE[64];

  // Save states (section "MDEC"): command state, tables, FIFOs. Not the
  // decode counter (a statistic).
  void saveState(state::Writer &w) const;
  void loadState(state::Reader &r);

private:
  template <class Ar> void stateIo(Ar &a);

  // Command state
  enum class State : uint8_t { Idle, ReceivingData, Decoding };
  State state_ = State::Idle;
  bool busy_ = false;

  // Current command
  uint32_t currentCommand_ = 0;
  std::atomic<uint32_t> decodeCount_{0};
  uint8_t outputDepth_ = 0;  // command bits 28-27: 0=4bit 1=8bit 2=24bit 3=15bit
  bool outputSigned_ = false; // command bit 26
  bool outputBit15_ = false;  // command bit 25: set bit 15 of 15-bit pixels
  uint32_t remainingWords_ = 0;
  uint16_t idleWords_ = 0;     // status bits 15-0 while no command takes words
  bool dmaInEnable_ = false;   // control bit 30
  bool dmaOutEnable_ = false;  // control bit 29

  // Quantization tables, in zigzag order as uploaded (MDEC(2))
  std::array<uint8_t, 64> lumaQuantTable_;
  std::array<uint8_t, 64> chromaQuantTable_;

  // IDCT matrix from MDEC(3), already reduced to its upper 13 bits
  std::array<int32_t, 64> scale_;

  // Data buffers
  std::vector<uint16_t> inputBuffer_;
  // Read from outputPos_ on; cleared once drained. Erasing each word from the
  // front made draining a 320x224 RGB24 frame (~54k words) quadratic, about
  // 60 ms a frame, and the intro movie ran at 13 fps instead of 15.
  std::vector<uint32_t> outputBuffer_;
  size_t outputPos_ = 0;

  // Internal methods
  void processCommand(uint32_t cmd);
  void decodeSlice();
  void setScaleTable(const uint16_t *table);

  // RLE decode: run/level halfwords -> dequantized 8x8 coefficients (raster)
  bool rleDecode(const uint16_t *&src, const uint16_t *end, int32_t *block,
                 const uint8_t *quantTable);

  // Inverse Discrete Cosine Transform (in place, raster order)
  void idct(int32_t *block) const;

  // Cr, Cb + Y1..Y4 -> 16x16 RGB (8 bits per channel), then packed to the
  // output FIFO at the command's depth
  void yuvToRgb(const int32_t *cr, const int32_t *cb, const int32_t *const y[4],
                uint8_t (*rgb)[3]) const;
  void emitColor(const uint8_t (*rgb)[3]);
  void emitMono(const int32_t *y);

  // Default quantization table
  static const uint8_t DEFAULT_QUANT_TABLE[64];
};

} // namespace ps1::mdec
