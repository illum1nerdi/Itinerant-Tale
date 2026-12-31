#include "runtime/metrics.h"
#include "runtime/spu/spu.h"
#include <cstring>
#include <vector>
#include <gtest/gtest.h>
#include <chrono>
#include <thread>

using namespace ps1::spu;

// ADPCM Decoding Tests
//
// Vectors are hand-worked from the psx-spx SPU-ADPCM decode formula
// (PS1Recomp-workspace/psx-spx.github.io/docs/cdromformat.md:827-838,
// coefficient tables at :843-844) applied to the SPU block layout
// (soundprocessingunitspu.md:116-125). See the derivation notes in
// .superpowers/sdd/phase-3-crash-jogavel/task-S1-report.md.

class SpuAdpcmTest : public ::testing::Test {
protected:
  SPU spu;
  void SetUp() override { spu.reset(); }
};

TEST_F(SpuAdpcmTest, DecodesFullNibbleRangeWithFilterZero) {
  // header = filter 0, raw shift 12 (=> effective shift 12-12=0). With
  // filter 0, f0=f1=0 (cdromformat.md:843-844), so per the formula
  // s = (t<<0) + (old*0+older*0+32)/64 = t + 0 (integer division truncates
  // 32/64 toward zero) -- i.e. the decoded output is exactly the
  // sign-extended nibble sequence. This isolates nibble sign-extension from
  // the prediction filter.
  uint8_t block[16] = {};
  block[0] = 0x0C; // filter=0, shift=12
  block[1] = 0x00; // flags: normal

  // Nibble sequence -8..7 repeated (28 values), covering every 4-bit
  // pattern including the ones that must sign-extend to negative (8..15).
  // Packed 2 nibbles/byte, low nibble first (soundprocessingunitspu.md:121:
  // "LSBs=1st Sample, MSBs=2nd Sample").
  const uint8_t dataBytes[14] = {0x98, 0xBA, 0xDC, 0xFE, 0x10, 0x32, 0x54,
                                 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x10, 0x32};
  std::memcpy(block + 2, dataBytes, 14);

  auto samples = spu.decodeAdpcmBlockForTest(block, /*prevSample1=*/0,
                                              /*prevSample2=*/0);

  const int16_t expected[28] = {-8, -7, -6, -5, -4, -3, -2, -1, 0, 1,
                                2,  3,  4,  5,  6,  7,  -8, -7, -6, -5,
                                -4, -3, -2, -1, 0,  1,  2,  3};
  for (int i = 0; i < 28; i++) {
    EXPECT_EQ(samples[i], expected[i]) << "sample index " << i;
  }
}

TEST_F(SpuAdpcmTest, AppliesFilterOneCoefficientsToPrediction) {
  // Same nibble data as above, but filter=1 (f0=+60, f1=0 per
  // cdromformat.md:843-844) with raw shift 12 (effective shift 0), so the
  // IIR prediction term (old*f0 + older*f1 + 32) / 64 is exercised.
  // Expected values derived by applying cdromformat.md:827-838 verbatim
  // (integer division truncating toward zero, matching C++ int division):
  //   s0 = -8 + (0*60+0*0+32)/64            = -8 + 0   = -8
  //   s1 = -7 + (-8*60+0*0+32)/64           = -7 + (-448/64=-7) = -14
  //   s2 = -6 + (-14*60+(-8)*0+32)/64       = -6 + (-808/64=-12) = -18
  //   ... (full 28-sample sequence computed with the same recurrence)
  uint8_t block[16] = {};
  block[0] = 0x1C; // filter=1, shift=12 (effective shift 0)
  block[1] = 0x00;

  const uint8_t dataBytes[14] = {0x98, 0xBA, 0xDC, 0xFE, 0x10, 0x32, 0x54,
                                 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x10, 0x32};
  std::memcpy(block + 2, dataBytes, 14);

  auto samples = spu.decodeAdpcmBlockForTest(block, /*prevSample1=*/0,
                                              /*prevSample2=*/0);

  const int16_t expected[28] = {-8,  -14, -18, -21, -23, -24, -24, -23,
                                -21, -18, -14, -9,  -3,  3,   9,   15,
                                6,   -1,  -6,  -10, -12, -13, -13, -12,
                                -10, -7,  -4,  0};
  for (int i = 0; i < 28; i++) {
    EXPECT_EQ(samples[i], expected[i]) << "sample index " << i;
  }
}

TEST_F(SpuAdpcmTest, SilentBlockPlaysSilenceAtFullVolume) {
  // Arrange: an all-zero block (end flag set), every volume at maximum.
  uint8_t *ram = spu.soundRamPtr();
  std::memset(ram, 0, 16);
  ram[1] = 0x01;
  spu.writeRegister(0x1F801C06, 0);      // start address
  spu.writeRegister(0x1F801C04, 0x1000); // pitch 1.0
  spu.writeRegister(0x1F801C00, 0x3FFF); // voice volume L
  spu.writeRegister(0x1F801C02, 0x3FFF); // voice volume R
  spu.writeRegister(0x1F801D80, 0x3FFF); // main volume L
  spu.writeRegister(0x1F801D82, 0x3FFF); // main volume R
  spu.writeRegister(0x1F801D88, 0x0001); // key on voice 0

  // Act
  int16_t buffer[128] = {};
  spu.generateSamples(buffer, 64);

  // Assert: zero ADPCM samples decode to zero whatever the envelope does.
  for (int16_t sample : buffer)
    EXPECT_EQ(sample, 0);
}

TEST_F(SpuAdpcmTest, NonSilentBlockIsAudibleOnceKeyedOn) {
  // Arrange: filter 1, shift 0, non-zero nibbles; fast attack; volumes up.
  uint8_t *ram = spu.soundRamPtr();
  ram[0] = 0x10;
  ram[1] = 0x03; // loop + end: keep playing the block
  for (int i = 2; i < 16; i++)
    ram[i] = 0x77;
  spu.writeRegister(0x1F801C06, 0);
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C08, 0x00FF); // attack rate 0 (fastest), sustain max
  spu.writeRegister(0x1F801C00, 0x3FFF);
  spu.writeRegister(0x1F801C02, 0x3FFF);
  spu.writeRegister(0x1F801D80, 0x3FFF);
  spu.writeRegister(0x1F801D82, 0x3FFF);
  spu.writeRegister(0x1F801D88, 0x0001);

  // Act
  int16_t buffer[512] = {};
  spu.generateSamples(buffer, 256);

  // Assert
  bool audible = false;
  for (int16_t sample : buffer)
    audible |= sample != 0;
  EXPECT_TRUE(audible);
}

TEST_F(SpuAdpcmTest, EndxIsSetOnlyAfterTheEndFlagBlockIsReached) {
  // Arrange: ten 28-sample blocks, end flag on the last one only (psx-spx ENDX).
  uint8_t *ram = spu.soundRamPtr();
  for (int block = 0; block < 10; block++) {
    ram[block * 16] = 0x00;
    ram[block * 16 + 1] = (block == 9) ? 0x01 : 0x00;
  }
  spu.writeRegister(0x1F801C06, 0);
  spu.writeRegister(0x1F801C04, 0x1000); // one ADPCM sample per output sample
  spu.writeRegister(0x1F801D88, 0x0001);
  int16_t buffer[2 * 400] = {};

  // Act + Assert: after 100 samples the voice is still in block 3.
  spu.generateSamples(buffer, 100);
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 1, 0);

  // Act + Assert: 300 more samples pass the 280-sample end.
  spu.generateSamples(buffer, 300);
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 1, 1);
}

// ADPCM Loop/End Flag Tests
//
// Flag bits and the Code0-3 combinations are documented at
// soundprocessingunitspu.md:128-141. Cross-checked against
// CrashBandicoot-Launcher/RecompOne.Runtime/Hardware/Spu.cs:509-525
// (DecodeBlock), which unconditionally jumps CurAddr to RepeatAddr on the
// End flag (bit 0), regardless of the Repeat bit (bit 1); bit 1 only
// decides whether the envelope is also forced to Release/zero.
//
// A single generateSamples(buf, 1) call is enough to trigger exactly one
// advanceAdpcmBlock(): Key On forces decodedIndex to ADPCM_SAMPLES_PER_BLOCK,
// and pitch=0x1000 (1.0) advances decodedIndex by exactly one per output
// sample.

class SpuAdpcmLoopFlagTest : public ::testing::Test {
protected:
  SPU spu;
  void SetUp() override { spu.reset(); }

  void writeBlockHeader(uint32_t byteAddr, uint8_t shiftFilter,
                        uint8_t flags) {
    uint8_t *ram = spu.soundRamPtr();
    ram[byteAddr] = shiftFilter;
    ram[byteAddr + 1] = flags;
    std::memset(ram + byteAddr + 2, 0, 14);
  }
};

TEST_F(SpuAdpcmLoopFlagTest, Code0NormalAdvancesToNextBlockOnly) {
  writeBlockHeader(0, 0x00, 0x00); // filter=0,shift=0, flags=Normal

  spu.writeRegister(0x1F801C06, 0);      // start addr = 0
  spu.writeRegister(0x1F801C04, 0x1000); // pitch = 1.0
  spu.writeRegister(0x1F801D88, 0x0001); // key on voice 0

  int16_t buffer[2] = {};
  spu.generateSamples(buffer, 1);

  auto state = spu.debugVoiceState(0);
  EXPECT_EQ(state.currentAddr, 16u); // advanced by one 16-byte block only
  EXPECT_FALSE(state.endFlag);
  EXPECT_FALSE(state.loopFlag);
}

TEST_F(SpuAdpcmLoopFlagTest, LoopStartBitLatchesCurrentBlockAddress) {
  // Voice starts at block address 16 (startAddr=2, in 8-byte units).
  writeBlockHeader(16, 0x00, 0x04); // flags: Loop Start

  spu.writeRegister(0x1F801C06, 2); // start addr = 2 (=> byte addr 16)
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801D88, 0x0001);

  int16_t buffer[2] = {};
  spu.generateSamples(buffer, 1);

  // soundprocessingunitspu.md:100-102: "If the hardware finds an ADPCM
  // header with Loop-Start-Bit, then it copies the current address to the
  // repeat address register" -- current block's own address (16 bytes =
  // 2 in 8-byte units), not the next block.
  EXPECT_EQ(spu.readRegister(0x1F801C0E), 2);
}

TEST_F(SpuAdpcmLoopFlagTest, Code1EndMuteJumpsToRepeatAddressAndReleases) {
  writeBlockHeader(0, 0x00, 0x01); // flags: Loop End, bit1=0 => Code 1

  spu.writeRegister(0x1F801C06, 0);      // start addr = 0
  spu.writeRegister(0x1F801C0E, 6);      // repeat addr = 6 (=> byte addr 48)
  spu.writeRegister(0x1F801C04, 0x1000); // pitch = 1.0
  spu.writeRegister(0x1F801D88, 0x0001); // key on voice 0

  // The flags apply once the block's 28 samples have played.
  int16_t buffer[2 * (ADPCM_SAMPLES_PER_BLOCK + 1)] = {};
  spu.generateSamples(buffer, ADPCM_SAMPLES_PER_BLOCK);
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 0x1, 0); // still playing the end block
  spu.generateSamples(buffer, 1);

  auto state = spu.debugVoiceState(0);
  EXPECT_EQ(state.currentAddr, 64u); // jumped to repeatAddr*8 (48), not 16: next is 64
  EXPECT_TRUE(state.endFlag);
  EXPECT_TRUE(state.loopFlag);
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 0x1, 1); // ENDX bit 0 set
}

TEST_F(SpuAdpcmLoopFlagTest, Code3EndRepeatJumpsToRepeatAddress) {
  writeBlockHeader(0, 0x00, 0x03); // flags: Loop End + Loop Repeat => Code 3

  spu.writeRegister(0x1F801C06, 0);
  spu.writeRegister(0x1F801C0E, 6); // repeat addr = 6 (=> byte addr 48)
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801D88, 0x0001);

  // The flags apply once the block's 28 samples have played.
  int16_t buffer[2 * (ADPCM_SAMPLES_PER_BLOCK + 1)] = {};
  spu.generateSamples(buffer, ADPCM_SAMPLES_PER_BLOCK);
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 0x1, 0); // still playing the end block
  spu.generateSamples(buffer, 1);

  auto state = spu.debugVoiceState(0);
  EXPECT_EQ(state.currentAddr, 64u); // playing the block at repeatAddr*8 (48)
  EXPECT_TRUE(state.endFlag);
  EXPECT_TRUE(state.loopFlag);
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 0x1, 1);
}

// ADSR Envelope Tests

class SpuAdsrTest : public ::testing::Test {
protected:
  SPU spu;
  void SetUp() override { spu.reset(); }
};

TEST_F(SpuAdsrTest, VoiceStartsInOffPhase) {
  // By default, voices are in Off phase
  int16_t buffer[128] = {};
  spu.generateSamples(buffer, 64);

  // All output should be 0 (no voices active)
  for (int i = 0; i < 128; i++) {
    EXPECT_EQ(buffer[i], 0);
  }
}

TEST_F(SpuAdsrTest, KeyOnRaisesTheEnvelopeFromZero) {
  // Arrange
  uint8_t *ram = spu.soundRamPtr();
  std::memset(ram, 0, 16);
  ram[1] = 0x03; // loop + end
  spu.writeRegister(0x1F801C06, 0);
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C08, 0x00FF); // attack rate 0: fastest
  spu.writeRegister(0x1F801C0A, 0x0000);
  ASSERT_EQ(spu.readRegister(0x1F801C0C), 0) << "envelope idle before key on";

  // Act
  spu.writeRegister(0x1F801D88, 0x0001);
  int16_t buffer[64] = {};
  spu.generateSamples(buffer, 32);

  // Assert: ADSR current volume (voice reg +0Ch) has started to rise.
  EXPECT_GT(spu.readRegister(0x1F801C0C), 0);
}

TEST_F(SpuAdsrTest, KeyOffReleasesTheEnvelope) {
  // Arrange: a keyed-on voice whose envelope has risen.
  uint8_t *ram = spu.soundRamPtr();
  std::memset(ram, 0, 16);
  ram[1] = 0x03;
  spu.writeRegister(0x1F801C06, 0);
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C08, 0x00FF);
  spu.writeRegister(0x1F801C0A, 0x0000); // release: linear, rate 0 (fastest)
  spu.writeRegister(0x1F801D88, 0x0001);
  int16_t buffer[2 * 256] = {};
  spu.generateSamples(buffer, 64);
  const uint16_t held = spu.readRegister(0x1F801C0C);
  ASSERT_GT(held, 0);

  // Act
  spu.writeRegister(0x1F801D8C, 0x0001);
  spu.generateSamples(buffer, 256);

  // Assert
  EXPECT_LT(spu.readRegister(0x1F801C0C), held);
}

// Volume Tests

class SpuVolumeTest : public ::testing::Test {
protected:
  SPU spu;
  void SetUp() override { spu.reset(); }
};

TEST_F(SpuVolumeTest, ZeroMainVolumeProducesSilence) {
  spu.writeRegister(0x1F801D80, 0); // main vol L = 0
  spu.writeRegister(0x1F801D82, 0); // main vol R = 0

  int16_t buffer[128] = {};
  spu.generateSamples(buffer, 64);

  for (int i = 0; i < 128; i++) {
    EXPECT_EQ(buffer[i], 0);
  }
}

TEST_F(SpuVolumeTest, RegisterReadback) {
  spu.writeRegister(0x1F801D80, 0x3FFF);
  EXPECT_EQ(spu.readRegister(0x1F801D80), 0x3FFF);

  spu.writeRegister(0x1F801D82, 0x1234);
  EXPECT_EQ(spu.readRegister(0x1F801D82), 0x1234);
}

// SPU Reverb Tests

class SpuReverbTest : public ::testing::Test {
protected:
  SPU spu;
  void SetUp() override { spu.reset(); }
};

TEST_F(SpuReverbTest, ReverbConfigWithoutReverbEnableKeepsOutputSilent) {
  // Arrange: every reverb register written, but no voice and no reverb enable.
  for (uint32_t i = 0; i < 32; i++)
    spu.writeRegister(0x1F801DC0 + i * 2, 0x1234);
  spu.writeRegister(0x1F801D80, 0x3FFF);
  spu.writeRegister(0x1F801D82, 0x3FFF);

  // Act
  int16_t buffer[128] = {};
  spu.generateSamples(buffer, 64);

  // Assert: reverb parameters alone produce no sound.
  for (int16_t sample : buffer)
    EXPECT_EQ(sample, 0);
}

// XA-ADPCM Tests

class XaAdpcmTest : public ::testing::Test {
protected:
  SPU spu;
  void SetUp() override { spu.reset(); }
};

TEST_F(XaAdpcmTest, XaSamplesAreMixed) {
  spu.writeRegister(0x1F801D80, 0x7FFF); // main vol L
  spu.writeRegister(0x1F801D82, 0x7FFF); // main vol R
  // CD input: SPUCNT bit 0 and the CD volume (0x1DB0/2) let it through.
  spu.writeRegister(0x1F801DB0, 0x7FFF);
  spu.writeRegister(0x1F801DB2, 0x7FFF);
  spu.writeRegister(0x1F801DAA, 0x0001);

  // Push some XA samples (stereo interleaved)
  int16_t xaSamples[64];
  for (int i = 0; i < 64; i++) {
    xaSamples[i] = 1000; // constant value
  }
  spu.pushXaSamples(xaSamples, 64);

  // A short burst plays once the stream has been quiet for kXaQuietFrames.
  std::vector<int16_t> buffer((SPU::kXaQuietFrames + 64) * 2);
  spu.generateSamples(buffer.data(), SPU::kXaQuietFrames + 64);

  // With max main volume, XA samples should appear in output
  // (output = xaSample * cdVol * mainVol / 32768^2)
  bool hasNonZero = false;
  for (size_t i = 0; i < buffer.size(); i++) {
    if (buffer[i] != 0)
      hasNonZero = true;
  }
  EXPECT_TRUE(hasNonZero);
}

TEST_F(XaAdpcmTest, CdDaSamplesAreMixed) {
  spu.writeRegister(0x1F801D80, 0x7FFF);
  spu.writeRegister(0x1F801D82, 0x7FFF);
  spu.writeRegister(0x1F801DB0, 0x7FFF);
  spu.writeRegister(0x1F801DB2, 0x7FFF);
  spu.writeRegister(0x1F801DAA, 0x0001);

  int16_t cdSamples[64];
  for (int i = 0; i < 64; i++) {
    cdSamples[i] = 2000;
  }
  spu.pushCdDaSamples(cdSamples, 64);

  int16_t buffer[64] = {};
  spu.generateSamples(buffer, 32);

  bool hasNonZero = false;
  for (int i = 0; i < 64; i++) {
    if (buffer[i] != 0)
      hasNonZero = true;
  }
  EXPECT_TRUE(hasNonZero);
}

// Sound RAM Tests

TEST(SpuSoundRam, WriteAndReadBack) {
  SPU spu;
  spu.reset();

  spu.writeSoundRam(0x100, 0xABCD);
  EXPECT_EQ(spu.readSoundRam(0x100), 0xABCD);

  spu.writeSoundRam(0x200, 0x1234);
  EXPECT_EQ(spu.readSoundRam(0x200), 0x1234);
}

TEST(SpuSoundRam, TransferViaRegister) {
  SPU spu;
  spu.reset();

  // Set transfer address (in 8-byte units, so val=1 -> byte addr 8)
  spu.writeRegister(0x1F801DA6, 1);      // addr = 8
  spu.writeRegister(0x1F801DA8, 0xDEAD); // write data

  EXPECT_EQ(spu.readSoundRam(8), 0xDEAD);
}

// Control Register Tests

TEST(SpuControl, SpuCtrlReadback) {
  SPU spu;
  spu.reset();

  spu.writeRegister(0x1F801DAA, 0xC001);
  EXPECT_EQ(spu.readRegister(0x1F801DAA), 0xC001);
}

// ps1-tests (MIT) spu/memory-transfer, testDtcRegister: passes on a console.
TEST(SpuControl, ConsoleTransferControlReadsBackAsWritten) {
  SPU spu;
  for (uint16_t v : {0x0000, 0xFFFF, 0x0000, 0x5555, 0x0000, 0xAAAA}) {
    spu.writeRegister(0x1F801DAC, v);
    EXPECT_EQ(spu.readRegister(0x1F801DAC), v);
  }
}

// ps1-tests spu/memory-transfer, testControlBitsAreCopiedToStatusRegister.
TEST(SpuControl, ConsoleControlBitsReachTheStatusRegister) {
  SPU spu;
  for (uint16_t v : {0x3F, 0x00, 0x15, 0x2A}) {
    spu.writeRegister(0x1F801DAA, v);
    EXPECT_EQ(spu.readRegister(0x1F801DAE) & 0x3F, v);
  }
}

// psx-spx "SPU Voice Flags", "SPU Reverb Registers" (R/W), "SPU Unknown
// Registers" (general-purpose RAM). libspu changes one voice's noise, reverb
// or pitch modulation bit by reading the register first.
TEST(SpuControl, GlobalRegistersReadBackAsWritten) {
  SPU spu;
  std::vector<uint32_t> regs = {0x1F801D84, 0x1F801D86, 0x1F801D88, 0x1F801D8A, 0x1F801D8C,
                                0x1F801D8E, 0x1F801D90, 0x1F801D92, 0x1F801D94, 0x1F801D96,
                                0x1F801D98, 0x1F801D9A, 0x1F801DA0, 0x1F801DA2, 0x1F801DA4,
                                0x1F801DA6, 0x1F801DB0, 0x1F801DB2, 0x1F801DB4, 0x1F801DB6,
                                0x1F801DBC, 0x1F801DBE, 0x1F801E60, 0x1F801E7E};
  for (uint32_t r = 0x1F801DC0; r < 0x1F801E00; r += 2)
    regs.push_back(r);
  for (size_t i = 0; i < regs.size(); ++i)
    spu.writeRegister(regs[i], static_cast<uint16_t>(0x1201 + i * 3));
  auto check = [&](const char *when) {
    for (size_t i = 0; i < regs.size(); ++i)
      EXPECT_EQ(spu.readRegister(regs[i]), 0x1201 + i * 3) << when << std::hex << regs[i];
  };
  check("queued ");
  int16_t out[8];
  spu.generateSamples(out, 4);
  check("mixed ");
}

TEST(SpuControl, RegistersReadBackAfterLoadingAState) {
  SPU a, b;
  const uint32_t regs[] = {0x1F801D80, 0x1F801D86, 0x1F801D92, 0x1F801D94, 0x1F801D9A, 0x1F801DA2,
                           0x1F801DA4, 0x1F801DA6, 0x1F801DAA, 0x1F801DAC, 0x1F801DB2, 0x1F801DD4};
  int16_t out[8];
  auto load = [&] {
    ps1::state::Writer w;
    a.saveState(w);
    ps1::state::Reader r(w.data().data(), w.data().size());
    b.loadState(r);
    ASSERT_TRUE(r.ok());
  };
  for (uint32_t r : regs)
    a.writeRegister(r, static_cast<uint16_t>(r & 0x7FF));
  a.generateSamples(out, 4);
  a.writeRegister(0x1F801D98, 0x4321); // still queued when saved
  load();
  for (uint32_t r : regs)
    EXPECT_EQ(b.readRegister(r), r & 0x7FF) << std::hex << r;
  EXPECT_EQ(b.readRegister(0x1F801D98), 0x4321);
}

// psx-spx STATX: bits 7-9 are the DMA request and its direction.
TEST(SpuControl, StatusShowsTheDmaRequest) {
  SPU spu;
  const std::pair<uint16_t, uint16_t> modes[] = {
      {0x00, 0x000}, {0x10, 0x010}, {0x20, 0x1A0}, {0x30, 0x2B0}};
  int16_t out[8];
  for (auto [mode, status] : modes) {
    spu.writeRegister(0x1F801DAA, mode);
    EXPECT_EQ(spu.readRegister(0x1F801DAE), status);
    spu.generateSamples(out, 4);
    EXPECT_EQ(spu.readRegister(0x1F801DAE), status) << "after mixing";
  }
}

// psx-spx "ENDX": read-only, the hardware overwrites what is written.
TEST(SpuControl, WritingEndxChangesNothing) {
  SPU spu;
  spu.soundRamPtr()[0x1001] = 0x07; // a block that loops onto itself
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, 0x1000 / 8);
  spu.writeRegister(0x1F801D88, 1);
  int16_t out[2 * 64];
  spu.generateSamples(out, 64);
  ASSERT_EQ(spu.readRegister(0x1F801D9C), 1);
  spu.writeRegister(0x1F801D9C, 0xFFFF);
  EXPECT_EQ(spu.readRegister(0x1F801D9C), 1);
}

// Sound RAM Transfer Address Tests
//
// Crash's SPU driver programs the transfer address and then polls the
// register back until the readback matches before switching SPUCNT to DMA
// transfer mode. A stubbed read made that wait spin forever, so sound RAM
// was never filled and the game was silent.

TEST(SpuTransferAddress, ReadsBackTheValueWritten) {
  SPU spu;
  spu.reset();

  spu.writeRegister(0x1F801DA6, 0x1234);
  EXPECT_EQ(spu.readRegister(0x1F801DA6), 0x1234);
}

TEST(SpuTransferAddress, DataWritesAdvanceOnlyTheInternalAddress) {
  SPU spu;
  spu.reset();

  spu.writeRegister(0x1F801DA6, 0x40); // byte address 0x200
  spu.writeTransferData(0xAAAA);
  spu.writeTransferData(0xBBBB);
  spu.writeTransferData(0xCCCC);
  spu.writeTransferData(0xDDDD);

  EXPECT_EQ(spu.readSoundRam(0x200), 0xAAAA);
  EXPECT_EQ(spu.readSoundRam(0x202), 0xBBBB);
  EXPECT_EQ(spu.readSoundRam(0x204), 0xCCCC);
  EXPECT_EQ(spu.readSoundRam(0x206), 0xDDDD);
  // psx-spx: the internal address moves on, "the 1F801DA6h value DOESN'T".
  EXPECT_EQ(spu.readRegister(0x1F801DA6), 0x40);
}

// Key On / Key Off Latch Tests

TEST(SpuKeyLatch, KeyOnThenKeyOffApplyInOrder) {
  // Writes replay in the order they were made: a key-off after the key-on
  // releases the voice -- but not before one 240 Hz driver tick (183
  // samples) has passed, since writes from consecutive ticks can reach the
  // mixer bunched together and a one-tick note must still sound.
  SPU spu;
  spu.reset();
  spu.writeRegister(0x1F801D88, 0x0001); // key on voice 0
  spu.writeRegister(0x1F801D8C, 0x0001); // key off voice 0
  static int16_t buffer[2 * 256] = {};
  spu.generateSamples(buffer, 0);
  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Attack) << "release held back";
  spu.generateSamples(buffer, 100);
  EXPECT_NE(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Release);
  spu.generateSamples(buffer, 100);
  const AdsrPhase ph = spu.debugVoiceState(0).adsrPhase; // instant release may be done
  EXPECT_TRUE(ph == AdsrPhase::Release || ph == AdsrPhase::Off) << "released a tick later";

  spu.writeRegister(0x1F801D8C, 0x0001); // and a key-on after a key-off
  spu.writeRegister(0x1F801D88, 0x0001); // restarts it
  spu.generateSamples(buffer, 0);
  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Attack);
}

TEST(SpuKeyLatch, RealtimeModeKeepsAShortNotesLength) {
  // A note keyed on and off between two mixes used to be lost (both bits
  // drained at once). In real-time mode each write lands at its share of
  // the time since the last mix, so the note sounds for part of the buffer.
  SPU spu;
  spu.reset();
  spu.setRealtimeScheduling(true);
  uint8_t *ram = spu.soundRamPtr();
  ram[0x1000] = 0x00;
  ram[0x1001] = 0x07; // loop start + end + repeat: loops on itself
  std::memset(ram + 0x1002, 0x77, 14);
  spu.writeRegister(0x1F801D80, 0x3FFF);
  spu.writeRegister(0x1F801D82, 0x3FFF);
  spu.writeRegister(0x1F801C00, 0x3FFF);
  spu.writeRegister(0x1F801C02, 0x3FFF);
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, 0x1000 / 8);
  spu.writeRegister(0x1F801C08, 0x00FF); // instant attack, no decay
  spu.writeRegister(0x1F801C0A, 0x0000); // instant release
  static int16_t out[2 * 2048];
  spu.generateSamples(out, 1); // starts the mix clock
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  spu.writeRegister(0x1F801D88, 0x0001);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  spu.writeRegister(0x1F801D8C, 0x0001);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  spu.generateSamples(out, 2048);
  int loud = 0, firstLoud = -1, lastLoud = -1;
  for (int i = 0; i < 2048; ++i)
    if (out[2 * i] != 0) {
      ++loud;
      if (firstLoud < 0)
        firstLoud = i;
      lastLoud = i;
    }
  EXPECT_GT(loud, 200);
  EXPECT_GT(firstLoud, 100) << "the key-on lands after the start of the buffer";
  EXPECT_LT(lastLoud, 2000) << "and the key-off before its end";
}

TEST(SpuKeyLatch, KeyOffAloneStillReleasesTheVoice) {
  SPU spu;
  spu.reset();

  static int16_t buffer[2 * 256] = {}; // a key-off needs a 240 Hz tick after its key-on
  spu.writeRegister(0x1F801D88, 0x0001); // key on voice 0
  spu.generateSamples(buffer, 200);
  ASSERT_LT(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Release); // still sounding

  spu.writeRegister(0x1F801D8C, 0x0001); // key off voice 0
  spu.generateSamples(buffer, 0);

  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Release);
}

TEST(SpuKeyLatch, LaterWritesInTheSameWindowDoNotCancelAKeyOn) {
  // KON/KOFF are trigger registers: a 1 bit keys the voice, a 0 bit does
  // nothing.  SpuSetKey writes both halves on every note, so when the music
  // sequencer keys voice 0 in the same audio window that a sound effect keyed
  // voice 16, its `0x18A = 0` must not erase the effect's key-on.
  SPU spu;
  spu.reset();

  spu.writeRegister(0x1F801D8A, 0x0001); // sound effect: key on voice 16
  spu.writeRegister(0x1F801D88, 0x0001); // music: key on voice 0 ...
  spu.writeRegister(0x1F801D8A, 0x0000); // ... writing the high half as 0

  int16_t buffer[2] = {};
  spu.generateSamples(buffer, 0);

  EXPECT_EQ(spu.debugVoiceState(16).adsrPhase, AdsrPhase::Attack);
  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Attack);
}

TEST(SpuKeyLatch, KeyOffBitsAccumulateAcrossWrites) {
  SPU spu;
  spu.reset();

  static int16_t buffer[2 * 256] = {}; // a key-off needs a 240 Hz tick after its key-on
  spu.writeRegister(0x1F801D88, 0x0003); // key on voices 0 and 1
  spu.generateSamples(buffer, 200);

  spu.writeRegister(0x1F801D8C, 0x0001); // key off voice 0
  spu.writeRegister(0x1F801D8C, 0x0002); // key off voice 1
  spu.generateSamples(buffer, 0);

  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Release);
  EXPECT_EQ(spu.debugVoiceState(1).adsrPhase, AdsrPhase::Release);
}

// Voice registers, envelope and modulation
//
// Contract: psx-spx "Sound Processing Unit (SPU)" (soundprocessingunitspu.md)
// -- "SPU Voice Registers", "SPU Volume and ADSR Generator", "Envelope
// Operation depending on Shift/Step/Mode/Direction", "Pitch Counter", "SPU
// Interrupt".  The envelope level is read back through 1F801C0Ch+N*10h
// (current ADSR volume), so the expected values are the per-sample steps the
// pseudocode produces.

namespace {

constexpr uint32_t kVoice0 = 0x1F801C00;
constexpr uint32_t voiceReg(uint32_t voice, uint32_t reg) {
  return kVoice0 + voice * 0x10 + reg;
}

class SpuVoiceTest : public ::testing::Test {
protected:
  SPU spu;
  int16_t out[2 * 512] = {};

  void SetUp() override {
    spu.reset();
    // These tests check the envelope sample by sample, keying off a few
    // samples after the key-on: no minimum note length.
    spu.setMinNoteSamples(0);
  }

  // A silent block that loops onto itself (flags 3 = End+Repeat), so a voice
  // keyed on it plays for as long as the test needs.
  void loopBlock(uint32_t byteAddr, uint8_t header = 0x00,
                 uint8_t data = 0x00) {
    uint8_t *ram = spu.soundRamPtr();
    ram[byteAddr] = header;
    ram[byteAddr + 1] = 0x03;
    std::memset(ram + byteAddr + 2, data, 14);
  }
  void keyOnVoice(uint32_t voice, uint16_t adsrLo, uint16_t adsrHi,
                  uint16_t start = 0) {
    spu.writeRegister(voiceReg(voice, 0x06), start);
    spu.writeRegister(voiceReg(voice, 0x0E), start);
    spu.writeRegister(voiceReg(voice, 0x04), 0x1000);
    spu.writeRegister(voiceReg(voice, 0x08), adsrLo);
    spu.writeRegister(voiceReg(voice, 0x0A), adsrHi);
    if (voice < 16)
      spu.writeRegister(0x1F801D88, static_cast<uint16_t>(1u << voice));
    else
      spu.writeRegister(0x1F801D8A, static_cast<uint16_t>(1u << (voice - 16)));
  }
  uint16_t step(uint32_t samples = 1, uint32_t voice = 0) {
    spu.generateSamples(out, samples);
    return spu.readRegister(voiceReg(voice, 0x0C));
  }
};

} // namespace

TEST_F(SpuVoiceTest, VoiceRegistersReadBackWhatWasWritten) {
  const uint16_t vals[] = {0x1234, 0x2345, 0x3456, 0x4567,
                           0x5678, 0x6789, 0x789A, 0x89AB};
  for (uint32_t r = 0; r < 8; ++r)
    spu.writeRegister(voiceReg(5, r * 2), vals[r]);
  for (uint32_t r = 0; r < 8; ++r)
    EXPECT_EQ(spu.readRegister(voiceReg(5, r * 2)), vals[r]) << "reg " << r;
  EXPECT_EQ(spu.readRegister(voiceReg(4, 0x04)), 0) << "voices are separate";
}

TEST_F(SpuVoiceTest, LinearAttackAtShiftZeroAddsSevenShl11PerSample) {
  // AdsrStep = (7-0) SHL 11 = 3800h every 44.1 kHz tick, clamped at 7FFFh.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0000, /*hi=*/0x0000);
  EXPECT_EQ(step(), 0x3800);
  EXPECT_EQ(step(), 0x7000);
  EXPECT_EQ(step(), 0x7FFF);
}

TEST_F(SpuVoiceTest, AttackStepValueSelectsTheIncrement) {
  // Attack Step 3 = "+4": 4 SHL 11 = 2000h per tick.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0300, /*hi=*/0x0000);
  EXPECT_EQ(step(), 0x2000);
  EXPECT_EQ(step(), 0x4000);
}

TEST_F(SpuVoiceTest, SlowAttackShiftBarelyMoves) {
  // Shift 1Fh: one +7 step every 2^20 ticks; 100 ticks stay near silence.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x7C00, /*hi=*/0x0000);
  EXPECT_LT(step(100), 0x100);
}

TEST_F(SpuVoiceTest, ExponentialAttackSlowsDownAboveLevel6000) {
  // "IF exponential AND increase AND AdsrLevel>6000h THEN AdsrStep /= 4".
  auto ticksToFull = [this](uint16_t lo) {
    spu.reset();
    loopBlock(0);
    keyOnVoice(0, lo, 0x0000);
    for (int t = 1; t < 200; ++t)
      if (step() == 0x7FFF)
        return t;
    return 200;
  };
  const int linear = ticksToFull(0x0800);      // shift 2: +7 SHL 9 = E00h
  const int exponential = ticksToFull(0x8800); // same rate, exponential
  EXPECT_GT(exponential, linear);
}

TEST_F(SpuVoiceTest, DecayFallsExponentiallyToTheSustainLevel) {
  // Decay shift 0: -8 SHL 11 = -4000h scaled by level/8000h, so 7FFFh drops
  // to 3FFFh, where level/800h = 7 is the sustain level: decay ends there
  // (the level isn't snapped to 4000h).
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0007, /*hi=*/0x0007);
  step(3); // attack to 7FFFh
  EXPECT_EQ(step(), 0x3FFF);
}

TEST_F(SpuVoiceTest, LinearSustainIncreaseAtShift11AddsSeven) {
  // Sustain shift 11, step 0, increase: 7 SHL 0 = +7 per tick.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0007, /*hi=*/0x0B07);
  step(4); // attack + decay to 3FFFh
  EXPECT_EQ(step(), 0x3FFF + 7);
  EXPECT_EQ(step(), 0x3FFF + 14);
}

TEST_F(SpuVoiceTest, SustainDecreaseLowersTheLevel) {
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0007, /*hi=*/0x4807); // linear decrease, shift 8
  step(4);
  const uint16_t a = step();
  EXPECT_LT(a, 0x3FFF);
  EXPECT_LT(step(), a);
}

TEST_F(SpuVoiceTest, ExponentialSustainDecreaseSlowsAsTheLevelFalls) {
  // Exponential decrease: AdsrStep*AdsrLevel/8000h -- each drop is smaller.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0007, /*hi=*/0xC007);
  const uint16_t l0 = step(4);
  const uint16_t l1 = step();
  const uint16_t l2 = step();
  ASSERT_LT(l1, l0);
  ASSERT_LT(l2, l1);
  EXPECT_LT(l1 - l2, l0 - l1);
}

TEST_F(SpuVoiceTest, LinearReleaseAtShiftZeroDropsToSilence) {
  // Release step -8 SHL 11 = -4000h per tick, then the voice turns off.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0000, /*hi=*/0x0000);
  step(3);
  spu.writeRegister(0x1F801D8C, 0x0001); // key off
  EXPECT_EQ(step(), 0x3FFF);
  EXPECT_EQ(step(), 0x0000);
  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Off);
}

TEST_F(SpuVoiceTest, ExponentialReleaseIsSlowerThanLinear) {
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0000, /*hi=*/0x0020); // release mode exponential
  step(3);
  spu.writeRegister(0x1F801D8C, 0x0001);
  step(2);
  EXPECT_GT(spu.readRegister(voiceReg(0, 0x0C)), 0)
      << "exponential release reached zero as fast as linear";
}

TEST_F(SpuVoiceTest, KeyOffHighHalfReleasesVoicesAbove15) {
  loopBlock(0);
  keyOnVoice(17, 0x0000, 0x0000);
  step(0);
  spu.writeRegister(0x1F801D8E, 0x0002); // KOFF voice 17
  step(0);
  EXPECT_EQ(spu.debugVoiceState(17).adsrPhase, AdsrPhase::Release);
}

TEST_F(SpuVoiceTest, EndxHighHalfReportsVoicesAbove15) {
  // ENDX bit N is set when voice N finishes a block with the Loop End flag.
  loopBlock(0);
  keyOnVoice(20, 0x0000, 0x0000);
  step(ADPCM_SAMPLES_PER_BLOCK + 1);
  EXPECT_EQ(spu.readRegister(0x1F801D9E), 1u << (20 - 16));
  EXPECT_EQ(spu.readRegister(0x1F801D9C), 0);
}

TEST_F(SpuVoiceTest, NoiseModeVoicePlaysNoiseInsteadOfItsSamples) {
  // Noise shift Fh: the highest noise frequency (at shift 0 it changes
  // only every 32768 samples).
  spu.writeRegister(0x1F801DAA, 0xFC00);
  // NON bit set: the voice outputs the noise generator, not its ADPCM data.
  loopBlock(0); // all-zero samples
  spu.writeRegister(0x1F801D80, 0x3FFF);
  spu.writeRegister(0x1F801D82, 0x3FFF);
  spu.writeRegister(voiceReg(0, 0x00), 0x3FFF);
  spu.writeRegister(voiceReg(0, 0x02), 0x3FFF);
  spu.writeRegister(0x1F801D94, 0x0001); // NON voice 0
  keyOnVoice(0, 0x0000, 0x0000);
  spu.generateSamples(out, 64);
  bool anyNonZero = false;
  for (int i = 0; i < 128; ++i)
    anyNonZero |= out[i] != 0;
  EXPECT_TRUE(anyNonZero);

  spu.writeRegister(0x1F801D94, 0x0000);
  spu.generateSamples(out, 64);
  for (int i = 0; i < 128; ++i)
    ASSERT_EQ(out[i], 0) << "silent samples without NON, index " << i;
}

TEST_F(SpuVoiceTest, PitchModulationByALoudVoiceSpeedsUpTheNextOne) {
  // "Factor = VxOUTX(x-1)+8000h; Step = (Step*Factor) SAR 15": a positive
  // modulator raises voice 1's effective pitch above 1000h.
  auto voice1AddrAfter = [this](uint16_t pmon) {
    spu.reset();
    loopBlock(0x1000, 0x00, 0x77); // loud: nibble 7 SHL 12 = 7000h
    // Voice 1 runs through zeroed RAM: plain blocks with no loop flags.
    keyOnVoice(0, 0x0000, 0x0000, 0x1000 / 8);
    keyOnVoice(1, 0x0000, 0x0000, 0x8000 / 8);
    spu.writeRegister(0x1F801D90, pmon);
    spu.generateSamples(out, 280);
    return spu.debugVoiceState(1).currentAddr;
  };
  EXPECT_GT(voice1AddrAfter(0x0002), voice1AddrAfter(0x0000));
}

// The factor is VxOUTX, the voice's output after its envelope ("drop the ADSR
// volume of channel 4" for a smaller sweep): a loud sample at level 0 leaves
// the next voice's pitch alone.
TEST_F(SpuVoiceTest, PitchModulationUsesTheOutputAfterTheEnvelope) {
  auto voice1AddrAfter = [this](uint16_t pmon, uint16_t attack) {
    spu.reset();
    loopBlock(0x1000, 0x00, 0x77);
    keyOnVoice(0, attack, 0x0000, 0x1000 / 8);
    keyOnVoice(1, 0x0000, 0x0000, 0x8000 / 8);
    spu.writeRegister(0x1F801D90, pmon);
    spu.generateSamples(out, 280);
    return spu.debugVoiceState(1).currentAddr;
  };
  EXPECT_EQ(voice1AddrAfter(2, 0x7F00), voice1AddrAfter(0, 0x7F00)); // never rises
  EXPECT_GT(voice1AddrAfter(2, 0x0000), voice1AddrAfter(0, 0x0000));
}

// "hardware glitch on VxPitch>7FFFh": the pitch is signed in the modulation.
TEST_F(SpuVoiceTest, PitchModulationTakesTheVoicePitchAsSigned) {
  auto voice1AddrAfter = [this](uint16_t pitch) {
    spu.reset();
    loopBlock(0x1000, 0x00, 0xCC); // -4000h: a factor of about one half
    keyOnVoice(0, 0x0000, 0x0000, 0x1000 / 8);
    keyOnVoice(1, 0x0000, 0x0000, 0x8000 / 8);
    spu.writeRegister(voiceReg(1, 0x04), pitch);
    spu.writeRegister(0x1F801D90, 2);
    spu.generateSamples(out, 512);
    return spu.debugVoiceState(1).currentAddr;
  };
  // Both clip to 4000h: 8002h is -7FFEh, which halves to C001h, not 4001h.
  // FFFEh is -2 and halves to FFFFh. A pitch of 2002h halves to 1001h.
  EXPECT_EQ(voice1AddrAfter(0xFFFE), voice1AddrAfter(0x8002));
  EXPECT_LT(voice1AddrAfter(0x2002), voice1AddrAfter(0x8002));
}

TEST_F(SpuVoiceTest, PitchModulationBitZeroIsIgnored) {
  // "IF PMON.Bit(x)=1 AND (x>0)": voice 0 has no previous voice.
  auto voice0Addr = [this](uint16_t pmon) {
    spu.reset();
    loopBlock(0x1000);
    uint8_t *ram = spu.soundRamPtr();
    for (uint32_t b = 0; b < 8; ++b) // 8 plain blocks, no loop flags
      ram[0x1000 + b * 16 + 1] = 0;
    keyOnVoice(0, 0x0000, 0x0000, 0x1000 / 8);
    spu.writeRegister(0x1F801D90, pmon);
    spu.generateSamples(out, 100);
    return spu.debugVoiceState(0).currentAddr;
  };
  EXPECT_EQ(voice0Addr(0x0001), voice0Addr(0x0000));
}

TEST_F(SpuVoiceTest, IrqFiresWhenAVoiceReadsTheIrqAddress) {
  // SPUCNT bit6 enables IRQ9 on an access to IRQ Address (1F801DA4h * 8).
  loopBlock(0x100);
  spu.writeRegister(0x1F801DA4, 0x100 / 8);
  spu.writeRegister(0x1F801DAA, 0x0040);
  keyOnVoice(0, 0x0000, 0x0000, 0x100 / 8);
  step();
  EXPECT_TRUE(spu.hasIrq());
  spu.clearIrq();
  EXPECT_FALSE(spu.hasIrq());
}

// psx-spx STATX bit 6 and ATTR bit 6 (0 = "Disabled/Acknowledge").
TEST_F(SpuVoiceTest, StatusKeepsTheIrqFlagUntilAcknowledged) {
  loopBlock(0x100);
  spu.writeRegister(0x1F801DA4, 0x100 / 8);
  spu.writeRegister(0x1F801DAA, 0xC040);
  EXPECT_EQ(spu.readRegister(0x1F801DAE) & 0x40, 0);
  keyOnVoice(0, 0x0000, 0x0000, 0x100 / 8);
  step(2);
  spu.clearIrq(); // the host has passed it on to the interrupt controller
  EXPECT_EQ(spu.readRegister(0x1F801DAE) & 0x40, 0x40);
  spu.writeRegister(0x1F801DAA, 0xC000);
  EXPECT_EQ(spu.readRegister(0x1F801DAE) & 0x40, 0);
}

TEST_F(SpuVoiceTest, IrqStaysQuietWhenDisabled) {
  loopBlock(0x100);
  spu.writeRegister(0x1F801DA4, 0x100 / 8);
  spu.writeRegister(0x1F801DAA, 0x0000);
  keyOnVoice(0, 0x0000, 0x0000, 0x100 / 8);
  step(30);
  EXPECT_FALSE(spu.hasIrq());
}

TEST_F(SpuVoiceTest, VoiceAddressWrapsAtTheEndOfSoundRam) {
  // Sound RAM is 512 KiB; the block after 7FFF0h is at 0.
  uint8_t *ram = spu.soundRamPtr();
  std::memset(ram + 0x7FFF0, 0, 16); // plain block, no flags
  keyOnVoice(0, 0x0000, 0x0000, 0x7FFF0 / 8);
  step();
  EXPECT_EQ(spu.debugVoiceState(0).currentAddr, 0u);
}

TEST(SpuTransferAddress, DirectSetterUsesEightByteUnits) {
  SPU spu;
  spu.reset();
  spu.setTransferAddr(0x10);
  spu.writeTransferData(0xBEEF);
  EXPECT_EQ(spu.readSoundRam(0x80), 0xBEEF);
}

TEST(SpuTransferAddress, ManualTransferWrapsAtTheEndOfSoundRam) {
  SPU spu;
  spu.reset();
  spu.writeRegister(0x1F801DA6, 0xFFFF); // byte address 7FFF8h
  for (uint16_t v : {0x1111, 0x2222, 0x3333, 0x4444, 0x5555})
    spu.writeRegister(0x1F801DA8, v);
  EXPECT_EQ(spu.readSoundRam(0x7FFFE), 0x4444);
  EXPECT_EQ(spu.readSoundRam(0x00000), 0x5555);
}

// ADPCM reserved shift values
//
// cdromformat.md "XA-ADPCM Header Bytes": "reserved shift values 13..15 will
// act same as shift=9" (SPU-ADPCM shares the header, soundprocessingunitspu.md
// "Sample Data").

TEST_F(SpuAdpcmTest, ReservedShiftValuesDecodeLikeShift9) {
  uint8_t block9[16] = {0x09, 0x00};
  std::memset(block9 + 2, 0x71, 14); // nibbles 1 and 7
  uint8_t block13[16];
  std::memcpy(block13, block9, sizeof block13);

  const auto ref = spu.decodeAdpcmBlockForTest(block9, 0, 0);
  for (uint8_t shift : {13, 14, 15}) {
    block13[0] = shift;
    EXPECT_EQ(spu.decodeAdpcmBlockForTest(block13, 0, 0), ref) << int(shift);
  }
  EXPECT_EQ(ref[0], 1 << 3) << "shift 9: nibble SHL (12-9)";
}

// Upper voice halves of the per-voice bit registers

TEST_F(SpuVoiceTest, PitchModulationHighHalfCoversVoicesAbove15) {
  auto voice17AddrAfter = [this](uint16_t pmonHi) {
    spu.reset();
    loopBlock(0x1000, 0x00, 0x77); // loud modulator
    keyOnVoice(16, 0x0000, 0x0000, 0x1000 / 8);
    keyOnVoice(17, 0x0000, 0x0000, 0x8000 / 8);
    spu.writeRegister(0x1F801D92, pmonHi); // PMON bits 16-23
    spu.generateSamples(out, 280);
    return spu.debugVoiceState(17).currentAddr;
  };

  const uint32_t modulated = voice17AddrAfter(0x0002); // voice 17
  const uint32_t plain = voice17AddrAfter(0x0000);

  EXPECT_GT(modulated, plain);
}

TEST_F(SpuVoiceTest, NoiseModeHighHalfCoversVoicesAbove15) {
  // Noise shift Fh: the highest noise frequency (at shift 0 it changes
  // only every 32768 samples).
  spu.writeRegister(0x1F801DAA, 0xFC00);
  loopBlock(0); // all-zero samples
  spu.writeRegister(0x1F801D80, 0x3FFF);
  spu.writeRegister(0x1F801D82, 0x3FFF);
  spu.writeRegister(voiceReg(16, 0x00), 0x3FFF);
  spu.writeRegister(voiceReg(16, 0x02), 0x3FFF);
  spu.writeRegister(0x1F801D96, 0x0001); // NON voice 16
  keyOnVoice(16, 0x0000, 0x0000);

  spu.generateSamples(out, 64);

  bool anyNonZero = false;
  for (int i = 0; i < 128; ++i)
    anyNonZero |= out[i] != 0;
  EXPECT_TRUE(anyNonZero);
}

// Envelope edge cases (soundprocessingunitspu.md "SPU Volume and ADSR")

TEST_F(SpuVoiceTest, SustainLevel15KeepsTheEnvelopeAtMaximum) {
  // Sustain level (15+1)*800h is above 7FFFh: decay has nowhere to go.
  // Level 15 in both ADSR halves, so the test holds whichever half is read.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x000F, /*hi=*/0x000F);
  step(3); // attack to 7FFFh

  EXPECT_EQ(step(), 0x7FFF);
  EXPECT_EQ(step(5), 0x7FFF);
}

TEST_F(SpuVoiceTest, ExponentialSustainIncreaseSlowsDownAboveLevel6000) {
  auto ticksToFull = [this](uint16_t hi) {
    spu.reset();
    loopBlock(0);
    keyOnVoice(0, /*lo=*/0x0007, hi);
    step(4); // attack + decay to 4000h
    for (int t = 1; t < 2000; ++t)
      if (step() == 0x7FFF)
        return t;
    return 2000;
  };

  const int linear = ticksToFull(0x0807);      // increase, shift 8, step +7
  const int exponential = ticksToFull(0x8807); // same, exponential

  EXPECT_GT(exponential, linear);
}

TEST_F(SpuVoiceTest, SlowSustainIncreaseBarelyMoves) {
  // Sustain shift 1Fh: one +7 step every 2^20 ticks.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0007, /*hi=*/0x1F07);
  const uint16_t start = step(4);

  const uint16_t later = step(100);

  EXPECT_LT(later - start, 0x100);
}

// IRQ address

TEST_F(SpuVoiceTest, IrqStaysQuietWhenNoVoiceReachesTheIrqAddress) {
  loopBlock(0x100);
  spu.writeRegister(0x1F801DA4, 0x800 / 8); // somewhere the voice never reads
  spu.writeRegister(0x1F801DAA, 0x0040);
  keyOnVoice(0, 0x0000, 0x0000, 0x100 / 8);

  step(30);

  EXPECT_FALSE(spu.hasIrq());
}

// Status and sound RAM bounds

TEST(SpuControl, SpustatIsReadOnlyAndMirrorsSpucntBits0To5) {
  SPU spu;
  spu.reset();
  spu.writeRegister(0x1F801DAA, 0x0015);

  spu.writeRegister(0x1F801DAE, 0xFFFF);

  EXPECT_EQ(spu.readRegister(0x1F801DAE) & 0x3F, 0x15);
}

TEST(SpuSoundRam, AccessesPastTheEndAreIgnored) {
  SPU spu;
  spu.reset();

  spu.writeSoundRam(0x80000, 0xBEEF);

  EXPECT_EQ(spu.readSoundRam(0x00000), 0) << "must not wrap";
  EXPECT_EQ(spu.readSoundRam(0x80000), 0);
}

TEST(SpuSoundRam, LoadReplacesTheWholeImage) {
  SPU spu;
  spu.reset();
  std::vector<uint8_t> image(SOUND_RAM_SIZE, 0x5A);

  spu.loadSoundRam(image.data());

  EXPECT_EQ(spu.readSoundRam(0x00000), 0x5A5A);
  EXPECT_EQ(spu.readSoundRam(SOUND_RAM_SIZE - 2), 0x5A5A);
}

// Metrics census

class SpuMetricsTest : public SpuVoiceTest {
protected:
  void SetUp() override {
    SpuVoiceTest::SetUp();
    ps1::metrics::reset();
    ps1::metrics::setEnabledForTesting(true);
  }
  void TearDown() override {
    ps1::metrics::setEnabledForTesting(false);
    ps1::metrics::reset();
  }
};

TEST_F(SpuMetricsTest, ProgrammingAStartAddressIsCountedPerVoice) {
  spu.writeRegister(voiceReg(3, 0x06), 0x0200);
  spu.writeRegister(voiceReg(3, 0x06), 0x0300);

  EXPECT_EQ(ps1::metrics::get("spu.voice_start.03"), 2u);
  EXPECT_EQ(ps1::metrics::get("spu.voice_start.04"), 0u);
}

TEST_F(SpuMetricsTest, KeyOnIsCountedPerVoiceWhenTheLatchIsRetired) {
  loopBlock(0);
  keyOnVoice(21, 0x0000, 0x0000);

  step();

  EXPECT_EQ(ps1::metrics::get("spu.key_on.21"), 1u);
}

// The register fields the envelope reads (psx-spx 1F801C08h/0Ah): sustain
// level in the low half's bits 0-3, release shift in the high half's 0-4.
TEST_F(SpuVoiceTest, SustainLevelComesFromTheLowHalf) {
  // lo sustain level 3 => decay stops once level/800h <= 3; hi has 0xF in
  // its low nibble, which must not be read as the sustain level. Sustain
  // shift 1Fh step 3 (hi 1FC0h) never moves, so the level stays put.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x0003, /*hi=*/0x1FCF);
  step(3); // attack to 7FFFh
  uint16_t level = 0;
  for (int i = 0; i < 20; ++i)
    level = step();
  EXPECT_LE(level >> 11, 3);
}

TEST_F(SpuVoiceTest, ReleaseShiftIsTheHighHalfsLowFiveBits) {
  // Release shift 1Fh (slowest) in hi bits 0-4, linear: after key-off the
  // level barely moves. The old decoding read bits 4-8 (= 1, fast) instead.
  loopBlock(0);
  keyOnVoice(0, /*lo=*/0x000F, /*hi=*/0x001F);
  step(3);
  spu.writeRegister(0x1F801D8C, 0x0001); // KOFF voice 0
  const uint16_t after = step(50);
  EXPECT_GT(after, 0x7F00);
}

TEST(SpuEnvelope, SlowShiftsStepOnlyWhenTheCounterOverflows) {
  // Shift 13: the counter grows by 8000h >> 2 = 2000h a tick, so +7 lands
  // every 4th tick instead of a smaller step every tick.
  int32_t level = 0;
  uint32_t counter = 0;
  for (int t = 1; t <= 8; ++t) {
    ps1::spu::SPU::envelopeTick(level, counter, 13, 0, false, false);
    EXPECT_EQ(level, (t / 4) * 7) << "tick " << t;
  }
}

TEST(SpuEnvelope, FixedVolumeIsTwiceTheRegister) {
  int32_t level = 0;
  uint32_t counter = 0;
  EXPECT_EQ(ps1::spu::SPU::volumeTick(0x3FFF, level, counter), 0x7FFE);
  EXPECT_EQ(ps1::spu::SPU::volumeTick(0x4000, level, counter), -0x8000);
}

TEST(SpuEnvelope, SweepModeRampsFromTheCurrentLevel) {
  // Sweep, linear increase, shift 0, step 0: +7 SHL 11 a tick from level 1000h.
  int32_t level = 0x1000;
  uint32_t counter = 0;
  EXPECT_EQ(ps1::spu::SPU::volumeTick(0x8000, level, counter), 0x1000 + (7 << 11));
}

// psx-spx "Envelope Operation": the negative phase steps the other way.
TEST(SpuEnvelope, NegativeSweepRunsThroughZeroToFullInvertedVolume) {
  int32_t level = 0x4000;
  uint32_t counter = 0;
  EXPECT_EQ(SPU::volumeTick(0x9000, level, counter), 0x4000 - 0x4000);
  EXPECT_EQ(SPU::volumeTick(0x9000, level, counter), -0x4000);
  EXPECT_EQ(SPU::volumeTick(0x9000, level, counter), -0x8000);
  EXPECT_EQ(SPU::volumeTick(0x9000, level, counter), -0x8000);
}

// "Wipeout 3 ... sets a positive volume with an inverted sweep, but since all
// the rate bits are set to 1, the volume never steps, and it stays positive."
TEST(SpuEnvelope, NegativeSweepAtTheStoppedRateKeepsItsVolume) {
  int32_t level = 0x3000;
  uint32_t counter = 0;
  for (int t = 0; t < 0x9000; ++t)
    ASSERT_EQ(SPU::volumeTick(0x907F, level, counter), 0x3000);
}

TEST(SpuEnvelope, DecreasingSweepsEndAtZero) {
  uint32_t counter = 0;
  int32_t level = -0x6000; // linear, negative phase: up to 0 by +7 SHL 11
  EXPECT_EQ(SPU::volumeTick(0xB000, level, counter), -0x6000 + 0x3800);
  EXPECT_EQ(SPU::volumeTick(0xB000, level, counter), 0);
  level = 0x4000; // "when decrementing, then it snaps straight to zero"
  EXPECT_EQ(SPU::volumeTick(0xB000, level, counter), 0);
  level = 0x4000; // exponential: "no effect" (psx-spx's pseudocode differs)
  EXPECT_EQ(SPU::volumeTick(0xF000, level, counter), 0x2000);
  level = -0x4000;
  EXPECT_EQ(SPU::volumeTick(0xF000, level, counter), -0x2000);
}

TEST_F(SpuVoiceTest, CurrentVolumesReadTheSweepLevel) {
  loopBlock(0);
  spu.writeRegister(0x1F801D80, 0x0800); // fixed: volume 1000h
  spu.writeRegister(0x1F801D82, 0x7000); // fixed: volume -2000h
  spu.writeRegister(voiceReg(3, 0x02), 0x0800);
  keyOnVoice(3, 0x0000, 0x0000);
  spu.generateSamples(out, 1);
  EXPECT_EQ(spu.readRegister(0x1F801DB8), 0x1000);
  EXPECT_EQ(spu.readRegister(0x1F801DBA), 0xE000);
  EXPECT_EQ(spu.readRegister(0x1F801E0E), 0x1000);
  spu.writeRegister(0x1F801D80, 0x8000); // sweep up, +7 SHL 11 a sample
  spu.writeRegister(voiceReg(3, 0x02), 0x8000);
  spu.generateSamples(out, 1);
  EXPECT_EQ(spu.readRegister(0x1F801DB8), 0x4800);
  EXPECT_EQ(spu.readRegister(0x1F801E0E), 0x4800);
  EXPECT_EQ(spu.readRegister(0x1F801D80), 0x8000) << "the register itself is as written";
}

// "all-ones ... 0x7f, or 0x1f for decay/release": the volume never steps.
TEST_F(SpuVoiceTest, TheSlowestReleaseNeverSteps) {
  loopBlock(0);
  keyOnVoice(0, 0x000F, 0x001F);
  step(3);
  spu.writeRegister(0x1F801D8C, 1);
  uint16_t level = 0;
  for (int i = 0; i < 100; ++i) // 51,200 samples: a step falls due at 32,768
    level = step(512);
  EXPECT_EQ(level, 0x7FFF);
}

// Gaussian interpolation (psx-spx "Pitch Counter").
TEST(SpuGauss, AConstantSignalPassesAtUnityGain) {
  // The four taps sum to 7F7Fh..7F81h, so a steady level comes out within a
  // couple of LSBs at every interpolation index.
  for (int i = 0; i < 256; ++i) {
    const int32_t out = ps1::spu::SPU::gaussianInterpolate(static_cast<uint8_t>(i), 10000, 10000,
                                                           10000, 10000);
    EXPECT_NEAR(out, 10000 * 0x7F80 / 0x8000, 3) << "i=" << i;
  }
}

TEST(SpuGauss, IndexZeroLeansOnTheOlderSample) {
  // i = 0: the biggest tap, gauss[1FFh] = 59B3h, weighs `older`; `new` gets
  // gauss[0] = -1. The hardware's output trails the newest sample.
  const int32_t onOlder = ps1::spu::SPU::gaussianInterpolate(0, 0, 20000, 0, 0);
  const int32_t onNew = ps1::spu::SPU::gaussianInterpolate(0, 0, 0, 0, 20000);
  EXPECT_EQ(onOlder, (0x59B3 * 20000) >> 15);
  EXPECT_LE(onNew, 0);
}

// Reverb (psx-spx "SPU Reverb Formula").
namespace {
// A minimal reverb: ESA at 7F000h, one comb tap reading what the same-side
// reflection wrote, full input/output volumes.
void simpleReverb(ps1::spu::SPU &spu, uint16_t spucnt) {
  auto reg = [&](int idx, uint16_t v) { spu.writeRegister(0x1F801DC0 + 2 * idx, v); };
  spu.writeRegister(0x1F801DA2, 0xFE00); // ESA = FE00h * 8 = 7F000h
  reg(2, 0x7FFF);  // vIIR
  reg(3, 0x7FFF);  // vCOMB1
  reg(10, 0x0010); // mLSAME
  reg(11, 0x0010); // mRSAME
  reg(12, 0x0010); // mLCOMB1 reads where mLSAME writes
  reg(13, 0x0010); // mRCOMB1
  reg(30, 0x7FFF); // vLIN
  reg(31, 0x7FFF); // vRIN
  spu.writeRegister(0x1F801D84, 0x7FFF); // EVOLL
  spu.writeRegister(0x1F801D86, 0x7FFF); // EVOLR
  spu.writeRegister(0x1F801D80, 0x3FFF); // main volume
  spu.writeRegister(0x1F801D82, 0x3FFF);
  spu.writeRegister(0x1F801DAA, spucnt);
}
} // namespace

TEST_F(SpuVoiceTest, ReverbAddsAWetSignalForReverbVoices) {
  auto run = [this](bool reverbVoice) {
    spu.reset();
    simpleReverb(spu, 0xC080); // SPU on, unmuted, reverb master enable
    loopBlock(0x1000, 0x00, 0x77);
    spu.writeRegister(voiceReg(0, 0x00), 0x3FFF);
    spu.writeRegister(voiceReg(0, 0x02), 0x3FFF);
    spu.writeRegister(0x1F801D98, reverbVoice ? 1 : 0);
    keyOnVoice(0, /*lo=*/0x00FF, /*hi=*/0x1FC0, /*start=*/0x1000 / 8);
    int64_t energy = 0;
    for (int b = 0; b < 8; ++b) {
      spu.generateSamples(out, 64);
      for (int i = 0; i < 128; ++i)
        energy += static_cast<int64_t>(out[i]) * out[i];
    }
    return energy;
  };
  const int64_t dry = run(false), wet = run(true);
  EXPECT_GT(dry, 0);
  EXPECT_NE(wet, dry) << "a reverb voice should change the output";
}

TEST_F(SpuVoiceTest, ReverbWritesNothingWithTheMasterEnableOff) {
  simpleReverb(spu, 0xC000); // bit 7 clear
  loopBlock(0x1000, 0x00, 0x77);
  spu.writeRegister(voiceReg(0, 0x00), 0x3FFF);
  spu.writeRegister(voiceReg(0, 0x02), 0x3FFF);
  spu.writeRegister(0x1F801D98, 1);
  keyOnVoice(0, 0x00FF, 0x1FC0, 0x1000 / 8);
  for (int b = 0; b < 8; ++b)
    spu.generateSamples(out, 64);
  const uint8_t *ram = spu.soundRamPtr();
  bool anyWritten = false;
  for (uint32_t a = 0x7F000; a < 0x80000; ++a)
    anyWritten |= ram[a] != 0;
  EXPECT_FALSE(anyWritten);
}

// Noise generator (psx-spx "Noise Generator").
TEST_F(SpuVoiceTest, NoiseSwingsBothWaysAndFollowsTheShift) {
  auto sweep = [this](uint16_t spucnt) {
    spu.reset();
    spu.writeRegister(0x1F801D80, 0x3FFF);
    spu.writeRegister(0x1F801D82, 0x3FFF);
    spu.writeRegister(0x1F801DAA, spucnt);
    spu.writeRegister(0x1F801D94, 0x0001); // NON: voice 0 plays noise
    spu.writeRegister(voiceReg(0, 0x00), 0x3FFF);
    spu.writeRegister(voiceReg(0, 0x02), 0x3FFF);
    loopBlock(0);
    keyOnVoice(0, /*lo=*/0x00FF, /*hi=*/0x1FC0);
    int changes = 0, neg = 0, pos = 0;
    int16_t last = 0;
    for (int b = 0; b < 8; ++b) {
      spu.generateSamples(out, 512);
      for (int i = 0; i < 1024; i += 2) {
        changes += out[i] != last;
        last = out[i];
        neg += out[i] < 0;
        pos += out[i] > 0;
      }
    }
    if (spucnt & 0x2000) { // fast enough to fill the 16-bit register
      EXPECT_GT(neg, 0) << std::hex << spucnt;
      EXPECT_GT(pos, 0) << std::hex << spucnt;
    }
    return changes;
  };
  const int fast = sweep(0xC000 | (0xF << 10)); // highest frequency
  const int slow = sweep(0xC000 | (0x6 << 10));
  EXPECT_GT(fast, slow * 4);
}

TEST(SpuKeyLatch, AKeyOnSupersedesAHeldBackKeyOff) {
  SPU spu;
  spu.reset();
  spu.writeRegister(0x1F801D88, 0x0001);
  spu.writeRegister(0x1F801D8C, 0x0001); // held back
  spu.writeRegister(0x1F801D88, 0x0001); // new note before it fires
  static int16_t buffer[2 * 512] = {};
  spu.generateSamples(buffer, 400);
  EXPECT_NE(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Release);
}

TEST(SpuKeyLatch, EndxStaysClearWhileAKeyOnIsQueued) {
  // A voice looping an old sound sets ENDX at every loop end. Once the game
  // has written KON for it, ENDX must read clear until the new sound ends,
  // even before the queued key-on is replayed.
  SPU spu;
  spu.reset();
  uint8_t *ram = spu.soundRamPtr();
  ram[0x1000] = 0x00;
  ram[0x1001] = 0x07; // loops on itself, setting ENDX each pass
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, 0x1000 / 8);
  spu.writeRegister(0x1F801C08, 0x00FF);
  spu.writeRegister(0x1F801D88, 0x0001);
  static int16_t buffer[2 * 256] = {};
  spu.generateSamples(buffer, 100);
  ASSERT_EQ(spu.readRegister(0x1F801D9C) & 1, 1) << "the old sound has looped";
  spu.writeRegister(0x1F801D88, 0x0001); // the game re-keys the voice
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 1, 0);
}

// Sample walking as SwanStation does it (GPL-3.0; psx-spx "SPU ADPCM
// Samples"): a block's flags take effect once its last sample has played, a
// repeat address the game writes while the voice plays wins over later
// Loop Start flags, and a silent voice keeps walking while IRQ9 is on.
// Vagrant Story's sound driver steers its streamed cutscene voices with
// repeat-address writes and SPU IRQs (docs/notes/sound-driver.md).

namespace {
// Four blocks at `base`: Loop Start, plain, Loop Start, End+Repeat.
void loopStartSample(SPU &spu, uint32_t base) {
  uint8_t *ram = spu.soundRamPtr();
  const uint8_t flags[4] = {0x04, 0x00, 0x04, 0x03};
  for (int b = 0; b < 4; ++b) {
    ram[base + 16 * b] = 0x00;
    ram[base + 16 * b + 1] = flags[b];
    std::memset(ram + base + 16 * b + 2, 0, 14);
  }
}
void keyOnAt(SPU &spu, uint32_t byteAddr) {
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, static_cast<uint16_t>(byteAddr / 8));
  spu.writeRegister(0x1F801C08, 0x00FF);
  spu.writeRegister(0x1F801C0A, 0x0000);
  spu.writeRegister(0x1F801D88, 0x0001);
}
} // namespace

TEST(SpuSampleWalk, RepeatAddressWrittenWhilePlayingSurvivesLoopStartFlags) {
  SPU spu;
  spu.reset();
  loopStartSample(spu, 0x1000);
  keyOnAt(spu, 0x1000);
  static int16_t buffer[2 * 256] = {};
  spu.generateSamples(buffer, ADPCM_SAMPLES_PER_BLOCK + 4); // into block 1
  spu.writeRegister(0x1F801C0E, 0x2000 / 8);
  // Blocks 2 (Loop Start) and 3 (End+Repeat) play; the jump goes to 0x2000.
  spu.generateSamples(buffer, 3 * ADPCM_SAMPLES_PER_BLOCK);
  EXPECT_EQ(spu.readRegister(0x1F801C0E), 0x2000 / 8);
  EXPECT_EQ(spu.debugVoiceState(0).currentAddr, 0x2010u); // playing 0x2000
}

TEST(SpuSampleWalk, RepeatAddressWrittenInTheFirstBlockYieldsToLoopStart) {
  SPU spu;
  spu.reset();
  loopStartSample(spu, 0x1000);
  keyOnAt(spu, 0x1000);
  static int16_t buffer[2 * 256] = {};
  spu.generateSamples(buffer, 4); // still in block 0
  spu.writeRegister(0x1F801C0E, 0x2000 / 8);
  spu.generateSamples(buffer, 3 * ADPCM_SAMPLES_PER_BLOCK + 4);
  EXPECT_EQ(spu.readRegister(0x1F801C0E), 0x1020 / 8) << "block 2's Loop Start";
}

TEST(SpuSampleWalk, KeyOnClearsTheIgnoredRepeatAddress) {
  SPU spu;
  spu.reset();
  loopStartSample(spu, 0x1000);
  keyOnAt(spu, 0x1000);
  static int16_t buffer[2 * 256] = {};
  spu.generateSamples(buffer, ADPCM_SAMPLES_PER_BLOCK + 4);
  spu.writeRegister(0x1F801C0E, 0x2000 / 8);
  spu.writeRegister(0x1F801D88, 0x0001); // a new note: Loop Start counts again
  spu.generateSamples(buffer, 2 * ADPCM_SAMPLES_PER_BLOCK + 4);
  EXPECT_EQ(spu.readRegister(0x1F801C0E), 0x1020 / 8);
}

TEST(SpuSampleWalk, EndMutePlaysItsLastBlockThenSilencesTheVoice) {
  SPU spu;
  spu.reset();
  uint8_t *ram = spu.soundRamPtr();
  ram[0x1000] = 0x00; // shift 0, filter 0: every nibble 7 -> 0x7000
  ram[0x1001] = 0x01; // End+Mute
  std::memset(ram + 0x1002, 0x77, 14);
  spu.writeRegister(0x1F801D80, 0x3FFF); // main volume
  spu.writeRegister(0x1F801D82, 0x3FFF);
  spu.writeRegister(0x1F801C00, 0x3FFF);
  spu.writeRegister(0x1F801C02, 0x3FFF);
  keyOnAt(spu, 0x1000);
  static int16_t buffer[2 * 64] = {};
  spu.generateSamples(buffer, ADPCM_SAMPLES_PER_BLOCK);
  EXPECT_NE(buffer[2 * (ADPCM_SAMPLES_PER_BLOCK - 1)], 0) << "the end block's last sample sounds";
  EXPECT_NE(spu.readRegister(0x1F801C0C), 0);
  spu.generateSamples(buffer, 1);
  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Off);
  EXPECT_EQ(spu.readRegister(0x1F801C0C), 0) << "the driver frees voices at ENVX 0";
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 1, 1);
}

TEST(SpuSampleWalk, KeyOffLeavesASilentVoiceSilent) {
  SPU spu;
  spu.reset();
  spu.setMinNoteSamples(0);
  spu.writeRegister(0x1F801D8C, 0x0001);
  static int16_t buffer[2 * 8] = {};
  spu.generateSamples(buffer, 4);
  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Off);
}

TEST(SpuSampleWalk, ASilentVoiceStillReachesTheIrqAddressWithIrq9On) {
  SPU spu;
  spu.reset();
  uint8_t *ram = spu.soundRamPtr();
  ram[0x1001] = 0x01; // End+Mute, repeat -> 0x2000
  std::memset(ram + 0x2000, 0, 32);
  spu.writeRegister(0x1F801DA4, 0x2010 / 8);
  spu.writeRegister(0x1F801DAA, 0x0040);
  keyOnAt(spu, 0x1000);
  spu.writeRegister(0x1F801C0E, 0x2000 / 8);
  static int16_t buffer[2 * 128] = {};
  spu.generateSamples(buffer, ADPCM_SAMPLES_PER_BLOCK + 1); // ends; now silent at 0x2000
  ASSERT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Off);
  EXPECT_FALSE(spu.hasIrq());
  spu.generateSamples(buffer, ADPCM_SAMPLES_PER_BLOCK + 1); // walks on to 0x2010
  EXPECT_TRUE(spu.hasIrq());
}

// Timing of the sound driver's writes (docs/notes/sound-driver.md). VS's
// driver runs on a 240 Hz root-counter event, but the runtime runs due ticks
// in bursts, often two at once. Each tick's writes carry the time it was due
// (setWriteTime), so the mixer keeps the notes one tick (183.75 samples)
// apart; stamped by when they ran, the second tick's notes landed on the
// first's and short notes vanished (tools/sfx_compare.py `timing`: 261 of
// 1313 key-on gaps in the first fight under half their length, now ~20).

namespace {
std::vector<std::pair<uint32_t, uint64_t>> g_heard; // (KON/KOFF offset, sample)
void recordHeard(char kind, uint32_t offset, uint16_t, uint64_t sample) {
  if (kind == 'K')
    g_heard.emplace_back(offset, sample);
}
int64_t nowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
} // namespace

// (Fails by design with PS1_SPU_TICK_STAMP=0 in the environment: that turns
// the stamping off.)
TEST(SpuWriteTime, TicksRunTogetherKeepTheirSpacing) {
  for (const bool stamped : {true, false}) {
    SPU spu;
    spu.reset();
    spu.setRealtimeScheduling(true);
    g_heard.clear();
    spu.setAccessTrace(&recordHeard);
    static int16_t out[2 * 8192];
    spu.generateSamples(out, 1); // starts the mix clock
    const int64_t t0 = nowNs();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    // Two ticks due 10 ms and 14.17 ms after the clock started, run late
    // and back to back.
    const int64_t tickNs = 1'000'000'000 / 240;
    setWriteTime(stamped ? t0 + 10'000'000 : 0);
    spu.writeRegister(0x1F801D88, 0x0001);
    setWriteTime(stamped ? t0 + 10'000'000 + tickNs : 0);
    spu.writeRegister(0x1F801D88, 0x0002);
    setWriteTime(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    // One mix covering the time since the last (as the audio callback does).
    const int64_t elapsed = nowNs() - t0;
    spu.generateSamples(out, static_cast<uint32_t>(elapsed * 44100 / 1'000'000'000));
    spu.setAccessTrace(nullptr);
    ASSERT_EQ(g_heard.size(), 2u);
    const double gap = static_cast<double>(g_heard[1].second - g_heard[0].second);
    if (stamped)
      EXPECT_NEAR(gap, 183.75, 40.0) << "one tick apart";
    else
      EXPECT_LT(gap, 40.0) << "unstamped writes made together land together";
  }
}

TEST(SpuWriteTime, AWriteIsNeverStampedAhead) {
  // A stamp still in the future (a clock mix-up) plays now, not later.
  SPU spu;
  spu.reset();
  spu.setRealtimeScheduling(true);
  g_heard.clear();
  spu.setAccessTrace(&recordHeard);
  static int16_t out[2 * 8192];
  spu.generateSamples(out, 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  setWriteTime(nowNs() + 1'000'000'000);
  spu.writeRegister(0x1F801D88, 0x0001);
  setWriteTime(0);
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  spu.generateSamples(out, 2000);
  spu.setAccessTrace(nullptr);
  EXPECT_EQ(g_heard.size(), 1u);
}

// ENVX as the game reads it: the driver frees a voice at ENVX 0 and reuses
// free voices first, so a level tens of milliseconds old (the mixer's) kept
// finished voices busy and made it steal sounding ones.

namespace {
void loudLoop(SPU &spu, uint32_t addr) {
  uint8_t *ram = spu.soundRamPtr();
  ram[addr] = 0x00;
  ram[addr + 1] = 0x07; // loops on itself
  std::memset(ram + addr + 2, 0x77, 14);
}
} // namespace

TEST(SpuEnvelopeReadback, AReleasedVoiceReadsZeroBeforeTheMixerGetsThere) {
  SPU spu;
  spu.reset();
  spu.setRealtimeScheduling(true);
  spu.setMinNoteSamples(0);
  loudLoop(spu, 0x1000);
  static int16_t out[2 * 4096];
  spu.generateSamples(out, 1); // starts the mix clock
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, 0x1000 / 8);
  spu.writeRegister(0x1F801C08, 0x00FF); // instant attack, sustain at max
  spu.writeRegister(0x1F801C0A, 0x0000); // linear release at the fastest rate
  spu.writeRegister(0x1F801D88, 0x0001);
  std::this_thread::sleep_for(std::chrono::milliseconds(40)); // past the replay delay
  spu.generateSamples(out, 1500);
  ASSERT_NE(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Off) << "the mixer has it sounding";
  ASSERT_GT(spu.readRegister(0x1F801C0C), 0x4000);
  spu.writeRegister(0x1F801D8C, 0x0001); // key off; queued for the mixer
  std::this_thread::sleep_for(std::chrono::milliseconds(5)); // > 0x7FFF/(7<<11)/44.1 ms
  EXPECT_EQ(spu.readRegister(0x1F801C0C), 0) << "released to silence in game time";
  EXPECT_NE(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Off) << "the mixer itself lags";
}

TEST(SpuEnvelopeReadback, AFreshKeyOnReadsAboveZeroBeforeTheMixerPlaysIt) {
  SPU spu;
  spu.reset();
  spu.setRealtimeScheduling(true);
  loudLoop(spu, 0x1000);
  static int16_t out[2 * 64];
  spu.generateSamples(out, 1);
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, 0x1000 / 8);
  spu.writeRegister(0x1F801C08, 0x00FF);
  spu.writeRegister(0x1F801D88, 0x0001);
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  EXPECT_GT(spu.readRegister(0x1F801C0C), 0) << "attacking, so the driver keeps it";
  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Off) << "not yet mixed";
}

TEST(SpuEnvelopeReadback, AVoiceWhoseSampleEndsReadsZero) {
  // End+Mute ends a one-shot effect: ENVX 0 frees the voice.
  SPU spu;
  spu.reset();
  spu.setRealtimeScheduling(true);
  uint8_t *ram = spu.soundRamPtr();
  ram[0x1001] = 0x01; // one block, End+Mute
  std::memset(ram + 0x1002, 0x77, 14);
  static int16_t out[2 * 64];
  spu.generateSamples(out, 1);
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, 0x1000 / 8);
  spu.writeRegister(0x1F801C08, 0x00FF);
  spu.writeRegister(0x1F801D88, 0x0001);
  std::this_thread::sleep_for(std::chrono::milliseconds(3)); // 28 samples is 0.6 ms
  EXPECT_EQ(spu.readRegister(0x1F801C0C), 0);
}

TEST(SpuEnvelopeReadback, OutsideRealTimeTheMixersLevelIsReported) {
  // Lockstep and tests mix at fixed points; there is no wall clock to
  // project to.
  SPU spu;
  spu.reset();
  loudLoop(spu, 0x1000);
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, 0x1000 / 8);
  spu.writeRegister(0x1F801C08, 0x00FF);
  spu.writeRegister(0x1F801D88, 0x0001);
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  EXPECT_EQ(spu.readRegister(0x1F801C0C), 0);
}

TEST(SpuEnvelopeReadback, AKeyOffRightAfterTheKeyOnWaitsAsTheMixerDoes) {
  // A key-off within one driver tick of its key-on is held to a tick's
  // length (setMinNoteSamples); the projection holds it the same way.
  SPU spu;
  spu.reset();
  spu.setRealtimeScheduling(true);
  spu.setMinNoteSamples(44100); // a second: far longer than the sleep below
  loudLoop(spu, 0x1000);
  static int16_t out[2 * 64];
  spu.generateSamples(out, 1);
  spu.writeRegister(0x1F801C04, 0x1000);
  spu.writeRegister(0x1F801C06, 0x1000 / 8);
  spu.writeRegister(0x1F801C08, 0x00FF);
  spu.writeRegister(0x1F801C0A, 0x0000); // fastest release
  spu.writeRegister(0x1F801D88, 0x0001);
  spu.writeRegister(0x1F801D8C, 0x0001);
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  EXPECT_GT(spu.readRegister(0x1F801C0C), 0);
}

TEST(SpuSampleWalk, ANoiseVoiceStillEndsWithItsSample) {
  // Noise replaces the samples, not the walk: End+Mute still ends the note.
  SPU spu;
  spu.reset();
  uint8_t *ram = spu.soundRamPtr();
  ram[0x1001] = 0x01; // End+Mute
  spu.writeRegister(0x1F801D94, 0x0001); // voice 0 plays noise
  keyOnAt(spu, 0x1000);
  static int16_t buffer[2 * 64] = {};
  spu.generateSamples(buffer, ADPCM_SAMPLES_PER_BLOCK + 1);
  EXPECT_EQ(spu.debugVoiceState(0).adsrPhase, AdsrPhase::Off);
  EXPECT_EQ(spu.readRegister(0x1F801D9C) & 1, 1);
}
