// XA-ADPCM: the sector decoder, the 37.8 -> 44.1 kHz resampler, the CD
// controller's filter / volume matrix / mute, and the SPU's CD input mix.
//
// Known answers are worked by hand from psx-spx "CDROM XA Audio ADPCM
// Compression" (https://psx-spx.consoledev.net/cdromformat/): sample =
// (t << (12 - shift)) + (old*f0 + older*f1 + 32) / 64, pos/neg filter
// tables (0,60,115,98) / (0,0,-52,-55), block layout per 128-byte portion,
// and the zigzag Table1..Table7.

#include "runtime/cdrom/cdrom_controller.h"
#include "runtime/cdrom/xa_adpcm.h"
#include "runtime/spu/spu.h"

#include <cstring>
#include <gtest/gtest.h>
#include <vector>

using namespace ps1::cdrom;

namespace {

// One 0x900-byte sound area with every portion the same: header byte `hdr`
// for every block, and data byte `data` in every data byte.
std::vector<uint8_t> uniformSector(uint8_t hdr, uint8_t data) {
  std::vector<uint8_t> s(0x914, 0);
  for (uint32_t p = 0; p < xa::kPortions; ++p) {
    uint8_t *portion = s.data() + p * 128;
    for (int i = 0; i < 16; ++i)
      portion[i] = hdr;
    for (int i = 16; i < 128; ++i)
      portion[i] = data;
  }
  return s;
}

std::vector<int16_t> L(xa::kMaxSamplesPerChannel), R(xa::kMaxSamplesPerChannel);

} // namespace

// Mono 4-bit: blocks come out in order 0..7, block b being nibble (b & 1)
// of byte (b >> 1) of each data word; 18 * 8 * 28 = 4032 samples.
TEST(XaDecoder, Mono4BitBlockOrderAndShift) {
  // Block b holds the value expect[b] (block 7: nibble 0xF = -1).
  const int expect[8] = {1, 2, 3, 4, 5, 6, 7, -1};
  std::vector<uint8_t> s(0x914, 0);
  for (uint32_t p = 0; p < xa::kPortions; ++p) {
    uint8_t *portion = s.data() + p * 128;
    for (int b = 0; b < 8; ++b)
      portion[4 + b] = 0x0C; // shift 12: sample = t, filter 0
    for (int j = 0; j < 28; ++j)
      for (int k = 0; k < 4; ++k)
        portion[16 + k + j * 4] =
            static_cast<uint8_t>((expect[2 * k] & 0xF) | ((expect[2 * k + 1] & 0xF) << 4));
  }
  xa::DecoderState st;
  const uint32_t n = xa::decodeSector(s.data(), 0x00, st, L.data(), R.data());
  ASSERT_EQ(n, 4032u);
  for (uint32_t p = 0; p < 2; ++p)
    for (int b = 0; b < 8; ++b)
      for (int j = 0; j < 28; ++j)
        ASSERT_EQ(L[p * 224 + b * 28 + j], expect[b]) << "portion " << p << " block " << b;
}

// Stereo 4-bit: even blocks (low nibbles) left, odd blocks (high nibbles)
// right; 2016 samples a channel. Shift 0 scales by 4096.
TEST(XaDecoder, Stereo4BitSplitsNibblesLeftRight) {
  auto s = uniformSector(0x00, 0x21); // left t=1, right t=2
  xa::DecoderState st;
  const uint32_t n = xa::decodeSector(s.data(), 0x01, st, L.data(), R.data());
  ASSERT_EQ(n, 2016u);
  for (uint32_t i = 0; i < n; ++i) {
    ASSERT_EQ(L[i], 4096) << i;
    ASSERT_EQ(R[i], 8192) << i;
  }
}

// The prediction filters, worked by hand: filter 1 (f0=60) from an impulse
// of 4096: (4096*60+32)/64 = 3840, (3840*60+32)/64 = 3600. Filter 2
// (115, -52): (4096*115+32)/64 = 7360, (7360*115 - 4096*52 + 32)/64 = 9897.
TEST(XaDecoder, FiltersMatchHandWorkedValues) {
  for (int filter : {1, 2}) {
    std::vector<uint8_t> s(0x914, 0);
    s[4] = static_cast<uint8_t>(filter << 4); // block 0: shift 0
    s[16] = 0x01;                             // first sample t=1, rest 0
    xa::DecoderState st;
    xa::decodeSector(s.data(), 0x00, st, L.data(), R.data());
    if (filter == 1) {
      EXPECT_EQ(L[0], 4096);
      EXPECT_EQ(L[1], 3840);
      EXPECT_EQ(L[2], 3600);
    } else {
      EXPECT_EQ(L[0], 4096);
      EXPECT_EQ(L[1], 7360);
      EXPECT_EQ(L[2], 9897);
    }
  }
}

TEST(XaDecoder, ClampsAndTreatsShift13To15As9) {
  // Filter 2 driven by t=7 at shift 0 saturates.
  auto s = uniformSector(0x20, 0x77);
  xa::DecoderState st;
  xa::decodeSector(s.data(), 0x00, st, L.data(), R.data());
  EXPECT_EQ(L[27], 32767);
  // Shift 13 acts as 9: t=1 -> 1 << 3.
  auto s2 = uniformSector(0x0D, 0x11);
  st.reset();
  xa::decodeSector(s2.data(), 0x00, st, L.data(), R.data());
  EXPECT_EQ(L[0], 8);
  // Negative nibble: 0x8 = -8 at shift 0 -> -32768.
  auto s3 = uniformSector(0x00, 0x88);
  st.reset();
  xa::decodeSector(s3.data(), 0x00, st, L.data(), R.data());
  EXPECT_EQ(L[0], -32768);
}

// 8-bit: four blocks a portion, one byte each, expanded by << 8 then
// >> shift. Mono 2016 samples, stereo 1008 a channel.
TEST(XaDecoder, EightBitMonoAndStereo) {
  auto s = uniformSector(0x00, 0x01); // t=1, shift 0 -> 256
  xa::DecoderState st;
  EXPECT_EQ(xa::decodeSector(s.data(), 0x10, st, L.data(), R.data()), 2016u);
  EXPECT_EQ(L[0], 256);
  EXPECT_EQ(L[2015], 256);

  std::vector<uint8_t> s2(0x914, 0);
  for (uint32_t p = 0; p < xa::kPortions; ++p) {
    uint8_t *portion = s2.data() + p * 128;
    portion[4] = portion[6] = 0x00; // left blocks: shift 0
    portion[5] = portion[7] = 0x08; // right blocks: shift 8
    for (int j = 0; j < 28; ++j) {
      portion[16 + j * 4 + 0] = 0xFF; // left  -1 -> -256
      portion[16 + j * 4 + 1] = 0x80; // right -128 -> -32768 >> 8 = -128
      portion[16 + j * 4 + 2] = 0xFF;
      portion[16 + j * 4 + 3] = 0x80;
    }
  }
  st.reset();
  EXPECT_EQ(xa::decodeSector(s2.data(), 0x11, st, L.data(), R.data()), 1008u);
  EXPECT_EQ(L[0], -256);
  EXPECT_EQ(R[0], -128);
  EXPECT_EQ(L[1007], -256);
  EXPECT_EQ(R[1007], -128);
}

// The filter history carries over from one sector to the next.
TEST(XaDecoder, HistoryCarriesAcrossSectors) {
  auto loud = uniformSector(0x00, 0x11); // mono, t=1 at shift 0
  auto quiet = uniformSector(0x10, 0x00); // filter 1, t=0
  xa::DecoderState st;
  xa::decodeSector(loud.data(), 0x00, st, L.data(), R.data());
  xa::decodeSector(quiet.data(), 0x00, st, L.data(), R.data());
  EXPECT_EQ(L[0], 3840); // (4096*60 + 32) / 64
}

// Six samples in, seven out; a 16384 impulse comes out as row 6 of the
// tables halved: Table1..7[6] = -2, 3, -5, 5, 10, 26, -68 -> (x*16384)>>15.
TEST(XaResampler, SixInSevenOutAndImpulseRow) {
  xa::Resampler r;
  std::vector<int16_t> out;
  r.push(16384, 0, out);
  for (int i = 0; i < 4; ++i)
    r.push(0, 0, out);
  EXPECT_TRUE(out.empty());
  r.push(0, 0, out);
  ASSERT_EQ(out.size(), 14u);
  const int expect[7] = {-1, 1, -3, 2, 5, 13, -34};
  for (int t = 0; t < 7; ++t) {
    EXPECT_EQ(out[t * 2], expect[t]) << "table " << t + 1;
    EXPECT_EQ(out[t * 2 + 1], 0) << "right stays silent";
  }
}

TEST(XaResampler, DcGainIsTheTableSum) {
  xa::Resampler r;
  std::vector<int16_t> out;
  for (int i = 0; i < 60; ++i)
    r.push(10000, -10000, out);
  ASSERT_EQ(out.size(), 140u);
  for (int t = 0; t < 7; ++t) {
    int32_t sum = 0;
    for (int i = 0; i < 29; ++i)
      sum += xa::Resampler::kTables[t][i];
    EXPECT_EQ(out[out.size() - 14 + t * 2], (10000 * sum) >> 15) << t;
    EXPECT_EQ(out[out.size() - 13 + t * 2], (-10000 * sum) >> 15) << t;
  }
}

// CD controller: filter, delivery, volume matrix and mute.
namespace {

// LBA % 4: 0 = audio file 1 channel 1, 1 = audio file 1 channel 2, else a
// data sector. Audio is stereo 4-bit 37.8 kHz, left t=1, right t=2 at
// shift 0 (4096 / 8192 before the resampler).
class XaFs : public VirtualFs {
public:
  std::optional<Sector> readSector(uint32_t lba) override {
    Sector s{};
    s.raw[15] = 2; // Mode 2
    uint8_t *sub = s.raw + 16;
    if (lba % 4 <= 1) {
      sub[0] = 1;
      sub[1] = static_cast<uint8_t>(1 + lba % 4);
      sub[2] = 0x64; // RT + Form 2 + audio
      sub[3] = 0x01; // stereo, 37.8 kHz, 4-bit
      auto a = uniformSector(0x00, 0x21);
      std::memcpy(s.raw + 24, a.data(), a.size());
    } else {
      sub[0] = 1;
      sub[1] = 1;
      sub[2] = 0x08; // data
      s.raw[24] = 0xDA;
    }
    std::memcpy(sub + 4, sub, 4);
    return s;
  }
};

class XaControllerTest : public ::testing::Test {
protected:
  CdromController cd;
  XaFs fs;
  std::vector<int16_t> pcm;
  int int1 = 0, dataNotAudio = 0;
  void SetUp() override {
    cd.attachVirtualFs(&fs);
    cd.setInterruptCallback([this](uint8_t t) { int1 += t == INT_DATA_READY; });
    cd.setXaCallback([this](const int16_t *s, uint32_t n) { pcm.insert(pcm.end(), s, s + n); });
  }
  void send(uint8_t cmd, std::initializer_list<uint8_t> params = {}) {
    cd.writeRegister(0x1F801800, 0);
    for (uint8_t p : params)
      cd.writeRegister(0x1F801802, p);
    cd.writeRegister(0x1F801801, cmd);
    ack();
  }
  void ack() {
    cd.writeRegister(0x1F801800, 1);
    cd.writeRegister(0x1F801803, 0x1F);
  }
  // Read `sectors` sector times from LBA 0 in `mode`, taking every data
  // sector the drive announces.
  void stream(uint8_t mode, int sectors) {
    send(0x0E, {mode});
    send(0x02, {0x00, 0x02, 0x00});
    send(0x1B); // ReadS
    for (int i = 0; i < sectors + 8; ++i) {
      cd.tick(cd.getCyclesPerSector());
      if (cd.hasSectorReady()) {
        uint8_t buf[2340];
        cd.writeRegister(0x1F801800, 0);
        cd.writeRegister(0x1F801803, 0x80); // BFRD
        const uint32_t n = cd.takeSectorPayload(buf, sizeof buf);
        // 2340-byte mode: subheader at +4, submode at +6.
        if (n == 2340 && buf[6] != 0x08)
          ++dataNotAudio;
        ack();
      }
    }
  }
};

} // namespace

TEST_F(XaControllerTest, FilterPicksOneChannelAndAudioIsNeverData) {
  send(0x0D, {1, 1}); // Setfilter file 1 channel 1
  stream(0xE8, 40);   // 2x, XA, 2340 bytes, filter
  ASSERT_GT(cd.xaSectorsPlayed(), 5u);
  EXPECT_EQ(dataNotAudio, 0) << "audio sectors must not reach the data FIFO";
  EXPECT_GT(int1, 10);
  // 2016 samples a channel -> 2352 frames at 44.1 kHz per sector.
  EXPECT_EQ(pcm.size(), size_t(cd.xaSectorsPlayed()) * 2352 * 2);
  // Default matrix (80h,0,80h,0) passes the channels through; DC through
  // the resampler is ~0.906 of the input.
  ASSERT_GT(pcm.size(), 200u);
  EXPECT_NEAR(pcm[pcm.size() - 2], 4096 * 0.906, 20);
  EXPECT_NEAR(pcm[pcm.size() - 1], 8192 * 0.906, 40);
}

TEST_F(XaControllerTest, WithoutFilterEveryAudioChannelPlays) {
  stream(0xE0, 40);
  const uint32_t played = cd.xaSectorsPlayed();
  // Both channels: half of the sectors read.
  EXPECT_GE(played, 18u);
  EXPECT_EQ(dataNotAudio, 0);
}

TEST_F(XaControllerTest, XaOffDeliversAudioSectorsAsData) {
  stream(0xA0, 40);
  EXPECT_EQ(cd.xaSectorsPlayed(), 0u);
  EXPECT_TRUE(pcm.empty());
  EXPECT_GT(dataNotAudio, 10);
}

TEST_F(XaControllerTest, VolumeMatrixAppliesOnlyOnAdpctlBit5) {
  // Mono mix of both channels at half volume each: ATV0..3 = 40h.
  cd.writeRegister(0x1F801800, 2);
  cd.writeRegister(0x1F801802, 0x40); // ATV0 L->L
  cd.writeRegister(0x1F801803, 0x40); // ATV1 L->R
  cd.writeRegister(0x1F801800, 3);
  cd.writeRegister(0x1F801801, 0x40); // ATV2 R->R
  cd.writeRegister(0x1F801802, 0x40); // ATV3 R->L
  send(0x0D, {1, 1});
  stream(0xE8, 12);
  ASSERT_FALSE(pcm.empty());
  EXPECT_NEAR(pcm[pcm.size() - 2], 4096 * 0.906, 20) << "not applied yet";

  cd.writeRegister(0x1F801800, 3);
  cd.writeRegister(0x1F801803, 0x20); // ADPCTL: apply
  pcm.clear();
  stream(0xE8, 12);
  ASSERT_FALSE(pcm.empty());
  const double mono = (4096 + 8192) * 0.906 / 2;
  EXPECT_NEAR(pcm[pcm.size() - 2], mono, 40);
  EXPECT_NEAR(pcm[pcm.size() - 1], mono, 40);
}

TEST_F(XaControllerTest, MuteKeepsTimingButSilences) {
  send(0x0D, {1, 1});
  send(0x0B); // Mute
  stream(0xE8, 20);
  ASSERT_FALSE(pcm.empty()) << "muted audio still streams";
  for (int16_t v : pcm)
    ASSERT_EQ(v, 0);
  send(0x0C); // Demute
  pcm.clear();
  stream(0xE8, 20);
  ASSERT_FALSE(pcm.empty());
  EXPECT_NE(pcm.back(), 0);

  // ADPCTL bit 0 mutes ADPCM too.
  cd.writeRegister(0x1F801800, 3);
  cd.writeRegister(0x1F801803, 0x01);
  pcm.clear();
  stream(0xE8, 20);
  ASSERT_FALSE(pcm.empty());
  EXPECT_EQ(pcm.back(), 0);
}

// The game not taking sectors doesn't slow an XA stream: the head moves on
// at the disc's pace and the audio keeps coming.
TEST_F(XaControllerTest, XaStreamKeepsDiscPaceWhenTheGameStalls) {
  send(0x0D, {1, 1});
  send(0x0E, {0xE8});
  send(0x02, {0x00, 0x02, 0x00});
  send(0x1B);
  // Never acknowledge or take anything for 400 sector times.
  for (int i = 0; i < 400; ++i)
    cd.tick(cd.getCyclesPerSector());
  // 1 in 4 sectors is channel 1 audio, and it plays at the disc's time, the
  // banked sectors' too: ~397 sector times after the seek, LBAs 0..396.
  EXPECT_GE(cd.xaSectorsPlayed(), 98u);
  EXPECT_LE(cd.xaSectorsPlayed(), 100u);
  EXPECT_GT(cd.passedSectors(), 250u);
  // When the game takes sectors again, the banked audio isn't played twice.
  for (int i = 0; i < 40; ++i) {
    cd.tick(cd.getCyclesPerSector());
    cd.writeRegister(0x1F801800, 0);
    cd.writeRegister(0x1F801803, 0x80);
    uint8_t buf[2340];
    cd.takeSectorPayload(buf, sizeof buf);
    ack();
  }
  EXPECT_LE(cd.xaSectorsPlayed(), 111u);
  EXPECT_EQ(pcm.size(), size_t(cd.xaSectorsPlayed()) * 2352 * 2);
}

// CDROM bank 1 port 2 is the interrupt enable; bank 2/3 port 3 no longer
// acknowledge interrupts (they are ATV1 and ADPCTL).
TEST_F(XaControllerTest, VolumePortsDoNotAcknowledgeInterrupts) {
  cd.writeRegister(0x1F801800, 0);
  cd.writeRegister(0x1F801801, 0x01); // GetStat -> INT3
  ASSERT_EQ(cd.interruptFlag(), 3);
  cd.writeRegister(0x1F801800, 2);
  cd.writeRegister(0x1F801803, 0x1F); // ATV1
  cd.writeRegister(0x1F801800, 3);
  cd.writeRegister(0x1F801803, 0x01); // ADPCTL mute
  EXPECT_EQ(cd.interruptFlag(), 3);
  cd.writeRegister(0x1F801800, 1);
  cd.writeRegister(0x1F801802, 0x07); // interrupt enable
  cd.writeRegister(0x1F801800, 0);
  EXPECT_EQ(cd.readRegister(0x1F801803), 0xE7);
}

// SPU: CD input volume, SPUCNT bit 0, priming.
namespace {
void spuSetup(ps1::spu::SPU &spu, uint16_t spucnt) {
  spu.writeRegister(0x1F801D80, 0x3FFF);
  spu.writeRegister(0x1F801D82, 0x3FFF);
  spu.writeRegister(0x1F801DB0, 0x7FFF);
  spu.writeRegister(0x1F801DB2, 0x4000);
  spu.writeRegister(0x1F801DAA, spucnt);
}
std::vector<int16_t> frames(uint32_t n, int16_t l, int16_t r) {
  std::vector<int16_t> v;
  for (uint32_t i = 0; i < n; ++i) {
    v.push_back(l);
    v.push_back(r);
  }
  return v;
}
} // namespace

TEST(SpuCdInput, MixesTimesCdVolumeAndMainVolume) {
  ps1::spu::SPU spu;
  spuSetup(spu, 0xC001);
  EXPECT_EQ(spu.readRegister(0x1F801DB0), 0x7FFF);
  EXPECT_EQ(spu.readRegister(0x1F801DB2), 0x4000);
  auto in = frames(5000, 8000, 8000);
  spu.pushXaSamples(in.data(), static_cast<uint32_t>(in.size()));
  std::vector<int16_t> out(4096 * 2);
  spu.generateSamples(out.data(), 4096);
  // 8000 * 7FFFh >> 15 = 7999, then main volume 3FFFh (~0x7FFE) -> ~7998;
  // right 8000 * 4000h >> 15 = 4000 -> ~3999.
  EXPECT_NEAR(out[100], 7998, 2);
  EXPECT_NEAR(out[101], 3999, 2);
  EXPECT_EQ(spu.cdAudioStats().framesPlayed, 4096u);
}

TEST(SpuCdInput, Spucnt0OffSilencesButStillConsumes) {
  ps1::spu::SPU spu;
  spuSetup(spu, 0xC000);
  auto in = frames(5000, 8000, 8000);
  spu.pushXaSamples(in.data(), static_cast<uint32_t>(in.size()));
  std::vector<int16_t> out(4096 * 2);
  spu.generateSamples(out.data(), 4096);
  for (int16_t v : out)
    ASSERT_EQ(v, 0);
  EXPECT_EQ(spu.cdAudioStats().queuedFrames, 5000u - 4096u);
}

TEST(SpuCdInput, ShortStreamPlaysAfterItGoesQuiet) {
  ps1::spu::SPU spu;
  spuSetup(spu, 0xC001);
  auto in = frames(100, 8000, 8000);
  spu.pushXaSamples(in.data(), static_cast<uint32_t>(in.size()));
  std::vector<int16_t> out(1000 * 2);
  spu.generateSamples(out.data(), 1000);
  for (int16_t v : out)
    ASSERT_EQ(v, 0) << "under the prime level, waits for more";
  std::vector<int16_t> out2(2000 * 2);
  spu.generateSamples(out2.data(), 2000);
  int nonzero = 0;
  for (int16_t v : out2)
    nonzero += v != 0;
  EXPECT_EQ(nonzero, 200) << "100 frames, both channels";
}

TEST(SpuCdInput, CapDropsTheOldest) {
  ps1::spu::SPU spu;
  auto in = frames(ps1::spu::SPU::kXaMaxFrames + 1000, 1, 1);
  spu.pushXaSamples(in.data(), static_cast<uint32_t>(in.size()));
  EXPECT_EQ(spu.cdAudioStats().queuedFrames, ps1::spu::SPU::kXaMaxFrames);
  EXPECT_EQ(spu.cdAudioStats().framesDropped, 1000u);
}
