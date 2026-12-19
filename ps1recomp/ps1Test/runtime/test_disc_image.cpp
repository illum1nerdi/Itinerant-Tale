// Disc-image formats and dump verification, on small synthetic discs built
// here (an ISO 9660 file system with a SYSTEM.CNF, a boot EXE and a few
// XA Form 2 sectors).  No game data.

#include "test_env.h"
#include "runtime/cdrom/cd_sector.h"
#include "runtime/cdrom/disc_image.h"
#include "runtime/cdrom/disc_verify.h"
#include "runtime/cdrom/virtual_fs.h"

#include <array>
#include <atomic>
#include <thread>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace ps1::cdrom;
namespace sec = ps1::cdrom::sector;

namespace {

using Raw = std::array<uint8_t, 2352>;

constexpr uint32_t kSectors = 40;
constexpr uint32_t kXaLba = 24; // 3 Form 2 sectors (an XA file)

void put32both(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; ++i) {
    p[i] = uint8_t(v >> (8 * i));
    p[7 - i] = uint8_t(v >> (8 * i));
  }
}

// One ISO 9660 directory record; returns its length.
size_t dirRecord(uint8_t *p, const std::string &name, uint32_t lba, uint32_t size, bool dir) {
  const size_t nameLen = name.size();
  size_t len = 33 + nameLen;
  if (len & 1)
    ++len;
  std::memset(p, 0, len);
  p[0] = uint8_t(len);
  put32both(p + 2, lba);
  put32both(p + 10, size);
  p[25] = dir ? 2 : 0;
  p[32] = uint8_t(nameLen);
  std::memcpy(p + 33, name.data(), nameLen);
  return len;
}

// A small PlayStation disc as raw 2352-byte sectors.
std::vector<Raw> makeDisc(const std::string &serialBoot = "SLUS_123.45") {
  std::vector<std::array<uint8_t, 2048>> user(kSectors);
  for (auto &u : user)
    u.fill(0);
  // PVD at 16, root directory at 18, XA directory at 19.
  auto &pvd = user[16];
  pvd[0] = 1;
  std::memcpy(&pvd[1], "CD001", 5);
  pvd[6] = 1;
  dirRecord(&pvd[156], std::string(1, '\0'), 18, 2048, true);
  user[17][0] = 0xFF;
  std::memcpy(&user[17][1], "CD001", 5);
  const std::string cnf = "BOOT = cdrom:\\" + serialBoot + ";1\r\nTCB = 4\r\n";
  {
    uint8_t *p = user[18].data();
    p += dirRecord(p, std::string(1, '\0'), 18, 2048, true);
    p += dirRecord(p, std::string(1, '\1'), 18, 2048, true);
    p += dirRecord(p, serialBoot + ";1", 21, 2 * 2048, false);
    p += dirRecord(p, "SYSTEM.CNF;1", 20, uint32_t(cnf.size()), false);
    p += dirRecord(p, "XA", 19, 2048, true);
  }
  {
    uint8_t *p = user[19].data();
    p += dirRecord(p, std::string(1, '\0'), 19, 2048, true);
    p += dirRecord(p, std::string(1, '\1'), 18, 2048, true);
    p += dirRecord(p, "MUSIC.XA;1", kXaLba, 3 * 2048, false);
  }
  std::memcpy(user[20].data(), cnf.data(), cnf.size());
  std::memcpy(user[21].data(), "PS-X EXE", 8);
  for (int i = 0; i < 2048; ++i)
    user[22][size_t(i)] = uint8_t(i * 7);
  std::vector<Raw> disc(kSectors);
  for (uint32_t lba = 0; lba < kSectors; ++lba) {
    uint8_t *s = disc[lba].data();
    if (lba >= kXaLba && lba < kXaLba + 3) {
      // XA audio: Form 2, file 1, channel 1, submode audio|form2|realtime.
      static const uint8_t sh[4] = {1, 1, 0x64, 4};
      sec::writeHeader(s, lba, 2);
      std::memcpy(s + 16, sh, 4);
      std::memcpy(s + 20, sh, 4);
      for (int i = 0; i < 2324; ++i)
        s[24 + i] = uint8_t(lba + i);
      sec::finishMode2Form2(s);
    } else {
      sec::buildMode2Form1(s, lba, user[lba].data());
    }
  }
  return disc;
}

std::string bytesOf(const std::vector<Raw> &disc, size_t stride = 2352, size_t off = 0) {
  std::string out;
  for (const auto &s : disc)
    out.append(reinterpret_cast<const char *>(s.data()) + off, stride);
  return out;
}

class DiscImageTest : public ::testing::Test {
protected:
  void SetUp() override {
    static int counter = 0;
    dir = fs::temp_directory_path() /
          ("ps1_disc_" + std::to_string(getpid()) + "_" + std::to_string(counter++));
    fs::create_directories(dir);
    disc = makeDisc();
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  fs::path write(const std::string &name, const std::string &data) {
    std::ofstream(dir / name, std::ios::binary) << data;
    return dir / name;
  }
  std::unique_ptr<DiscImage> open(const fs::path &p) {
    std::string err;
    auto img = DiscImage::open(p, &err);
    EXPECT_TRUE(img) << err;
    return img;
  }
  // Every sector reads back exactly as built.
  void expectSameSectors(DiscImage &img, uint32_t base = 0) {
    ASSERT_GE(img.getTotalSectors(), base + kSectors);
    for (uint32_t lba = 0; lba < kSectors; ++lba) {
      auto s = img.readSector(base + lba);
      ASSERT_TRUE(s) << "lba " << lba;
      ASSERT_EQ(0, std::memcmp(s->raw, disc[lba].data(), 2352)) << "lba " << lba;
    }
  }
  static std::string sha1Of(const std::vector<Raw> &d) {
    Sha1 h;
    for (const auto &s : d)
      h.update(s.data(), s.size());
    return h.hexDigest();
  }
  DumpDb dbFor(const std::vector<Raw> &d, const std::string &serial = "SLUS-12345") {
    DumpDb db;
    db.game = "Test Game";
    KnownDump k;
    k.name = "Test Game (USA)";
    k.serial = serial;
    k.sectors = uint32_t(d.size());
    uint32_t crc = 0;
    for (const auto &s : d)
      crc = crc32Update(crc, s.data(), s.size());
    k.crc32 = crc;
    k.sha1 = sha1Of(d);
    db.dumps.push_back(k);
    db.areas["XA"] = "music";
    return db;
  }

  fs::path dir;
  std::vector<Raw> disc;
};

} // namespace

// --- sector helpers -------------------------------------------------------

TEST(CdSector, Sha1AndCrc32MatchKnownVectors) {
  Sha1 h;
  const std::string abc = "abc";
  h.update(reinterpret_cast<const uint8_t *>(abc.data()), abc.size());
  EXPECT_EQ(h.hexDigest(), "a9993e364706816aba3e25717850c26c9cd0d89d");
  // Fed in odd-sized pieces, as sectors are.
  Sha1 h2;
  std::string million(1000000, 'a');
  for (size_t i = 0; i < million.size(); i += 2352)
    h2.update(reinterpret_cast<const uint8_t *>(million.data()) + i,
              std::min<size_t>(2352, million.size() - i));
  EXPECT_EQ(h2.hexDigest(), "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
  const std::string q = "123456789";
  EXPECT_EQ(crc32Update(0, reinterpret_cast<const uint8_t *>(q.data()), q.size()), 0xCBF43926u);
}

TEST(CdSector, BuiltSectorsPassTheirEdcAndDamageIsCaught) {
  uint8_t data[2048];
  for (int i = 0; i < 2048; ++i)
    data[i] = uint8_t(i);
  uint8_t s[2352];
  sec::buildMode2Form1(s, 1234, data);
  EXPECT_EQ(sec::checkEdc(s), sec::EdcCheck::Ok);
  EXPECT_EQ(s[12], 0x00); // 1234 + 150 = 00:18:34
  EXPECT_EQ(s[13], 0x18);
  EXPECT_EQ(s[14], 0x34);
  s[100] ^= 1;
  EXPECT_EQ(sec::checkEdc(s), sec::EdcCheck::Bad);
  sec::buildMode1(s, 0, data);
  EXPECT_EQ(sec::checkEdc(s), sec::EdcCheck::Ok);
  std::memset(s, 0, sizeof s); // audio / no sync
  EXPECT_EQ(sec::checkEdc(s), sec::EdcCheck::NotApplicable);
}

TEST(CdSector, EccDoesNotDependOnTheMode2Address) {
  uint8_t data[2048] = {1, 2, 3};
  uint8_t a[2352], b[2352];
  sec::buildMode2Form1(a, 10, data);
  sec::buildMode2Form1(b, 99999, data);
  EXPECT_EQ(0, std::memcmp(a + 0x818, b + 0x818, 2352 - 0x818));
}

// --- BIN/CUE --------------------------------------------------------------

TEST_F(DiscImageTest, RawBinWithoutCue) {
  auto img = open(write("game.bin", bytesOf(disc)));
  ASSERT_TRUE(img);
  EXPECT_FALSE(img->cooked());
  expectSameSectors(*img);
  EXPECT_EQ(identify(*img).serial, "SLUS-12345");
}

TEST_F(DiscImageTest, CueToleratesOtherMachinesPathsCaseAndUnquotedNames) {
  write("Game Disc.BIN", bytesOf(disc));
  auto img = open(write("game.cue", "\xEF\xBB\xBF"
                                    "REM made elsewhere\r\n"
                                    "file \"D:\\Images\\PS1\\game disc.bin\" binary\r\n"
                                    "  track 01 mode2/2352\r\n"
                                    "    index 01 00:00:00\r\n"));
  ASSERT_TRUE(img);
  expectSameSectors(*img);
  write("plain.bin", bytesOf(disc));
  auto img2 = open(write("plain.cue", "FILE plain.bin BINARY\nTRACK 01 MODE2/2352\n"
                                      "INDEX 01 00:00:00\n"));
  ASSERT_TRUE(img2);
  expectSameSectors(*img2);
}

TEST_F(DiscImageTest, CueOfARenamedImageFindsTheBinNamedLikeTheCue) {
  write("Renamed.bin", bytesOf(disc));
  auto img = open(write("Renamed.cue", "FILE \"Original Name.bin\" BINARY\n"
                                       "  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"));
  ASSERT_TRUE(img);
  expectSameSectors(*img);
  EXPECT_FALSE(img->warnings().empty());
}

TEST_F(DiscImageTest, CueNamingAMissingFileSaysWhich) {
  std::string err;
  auto img = DiscImage::open(write("x.cue", "FILE \"gone.bin\" BINARY\n  TRACK 01 MODE2/2352\n"),
                             &err);
  EXPECT_FALSE(img);
  EXPECT_NE(err.find("gone.bin"), std::string::npos) << err;
}

TEST_F(DiscImageTest, MultiBinCueLaysTracksOutOneAfterAnother) {
  write("t1.bin", bytesOf(disc));
  // Track 2: 2 s pregap stored in its file (INDEX 00), then 10 audio sectors.
  std::string audio(size_t(150 + 10) * 2352, '\0');
  for (size_t i = 150 * 2352; i < audio.size(); ++i)
    audio[i] = char(i * 13);
  write("t2.bin", audio);
  // Track 3: unstored PREGAP, then 5 audio sectors.
  write("t3.bin", std::string(5 * 2352, '\x55'));
  auto img = open(write("multi.cue", "FILE \"t1.bin\" BINARY\n"
                                     "  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"
                                     "FILE \"t2.bin\" BINARY\n"
                                     "  TRACK 02 AUDIO\n    INDEX 00 00:00:00\n"
                                     "    INDEX 01 00:02:00\n"
                                     "FILE \"t3.bin\" BINARY\n"
                                     "  TRACK 03 AUDIO\n    PREGAP 00:00:10\n"
                                     "    INDEX 01 00:00:00\n"));
  ASSERT_TRUE(img);
  ASSERT_EQ(img->tracks().size(), 3u);
  expectSameSectors(*img);
  const auto &t = img->tracks();
  EXPECT_EQ(t[0].length, kSectors);
  EXPECT_EQ(t[1].start, kSectors + 150);
  EXPECT_EQ(t[1].pregap, 150u);
  EXPECT_EQ(t[1].length, 10u);
  EXPECT_EQ(t[1].kind, TrackKind::Audio);
  EXPECT_EQ(t[2].start, kSectors + 160 + 10);
  EXPECT_EQ(t[2].pregap, 10u);
  EXPECT_EQ(img->getTotalSectors(), kSectors + 160 + 10 + 5);
  auto a = img->readSector(t[1].start + 3);
  ASSERT_TRUE(a);
  EXPECT_EQ(0, std::memcmp(a->raw, audio.data() + (150 + 3) * 2352, 2352));
  auto gap = img->readSector(t[2].start - 1); // unstored pregap reads as silence
  ASSERT_TRUE(gap);
  EXPECT_EQ(gap->raw[100], 0);
  auto t3 = img->readSector(t[2].start);
  ASSERT_TRUE(t3);
  EXPECT_EQ(t3->raw[0], 0x55);
}

// --- ISO (2048) and 2336 --------------------------------------------------

TEST_F(DiscImageTest, CookedIsoIsReadButFlaggedAsMissingXaData) {
  auto img = open(write("game.iso", bytesOf(disc, 2048, 24)));
  ASSERT_TRUE(img);
  EXPECT_TRUE(img->cooked());
  ASSERT_FALSE(img->warnings().empty());
  EXPECT_NE(img->warnings()[0].find("XA"), std::string::npos);
  // Form 1 sectors are rebuilt exactly; the XA sectors can't be.
  for (uint32_t lba = 0; lba < kSectors; ++lba) {
    auto s = img->readSector(lba);
    ASSERT_TRUE(s);
    if (lba < kXaLba || lba >= kXaLba + 3)
      EXPECT_EQ(0, std::memcmp(s->raw, disc[lba].data(), 2352)) << lba;
  }
  EXPECT_EQ(identify(*img).serial, "SLUS-12345");
  const auto r = verifyDisc(*img, dbFor(disc));
  EXPECT_EQ(r.verdict, Verdict::NotPlayable);
  EXPECT_NE(r.summary.find("2048"), std::string::npos);
}

TEST_F(DiscImageTest, Mode2_2336ImageIsDetected) {
  auto img = open(write("game.bin", bytesOf(disc, 2336, 16)));
  ASSERT_TRUE(img);
  expectSameSectors(*img);
}

// --- CloneCD ----------------------------------------------------------------

TEST_F(DiscImageTest, CloneCdWithSubchannel) {
  write("Game.img", bytesOf(disc));
  std::string sub(size_t(kSectors) * 96, '\0');
  sub[5 * 96 + 12] = 0x41; // Q of sector 5
  write("Game.sub", sub);
  write("Game.ccd", "[CloneCD]\r\nVersion=3\r\n[Disc]\r\nTocEntries=4\r\nSessions=1\r\n"
                    "[TRACK 1]\r\nMODE=2\r\nINDEX 1=0\r\n");
  auto img = open(dir / "Game.img"); // the .img finds its .ccd
  ASSERT_TRUE(img);
  EXPECT_EQ(img->format(), "CloneCD (CCD/IMG/SUB)");
  expectSameSectors(*img);
  ASSERT_TRUE(img->hasSubchannel());
  uint8_t q[96];
  ASSERT_TRUE(img->readSubchannel(5, q));
  EXPECT_EQ(q[12], 0x41);
}

// --- Alcohol MDS/MDF --------------------------------------------------------

namespace {

// A one-track Alcohol 120% v1 descriptor for "*.mdf" (the MDF beside it).
std::vector<uint8_t> makeMds() {
  std::vector<uint8_t> m(0x200, 0);
  std::memcpy(m.data(), "MEDIA DESCRIPTOR", 16);
  m[0x10] = 1;    // version 1.x
  m[0x14] = 1;    // sessions
  m[0x50] = 0x58; // session block
  uint8_t *s = &m[0x58];
  s[0] = 0x6A, s[1] = 0xFF, s[2] = 0xFF, s[3] = 0xFF; // start -150
  s[4] = kSectors;
  s[8] = 1;   // session number
  s[10] = 4;  // blocks: A0, A1, A2, track 1
  s[12] = 1;  // first track
  s[14] = 1;  // last track
  s[20] = 0x70; // track blocks at 0x70
  for (int b = 0; b < 4; ++b) {
    uint8_t *t = &m[0x70 + b * 80];
    t[4] = b == 0 ? 0xA0 : b == 1 ? 0xA1 : b == 2 ? 0xA2 : 1;
    if (b < 3)
      continue;
    t[0] = 0xAB; // Mode 2
    t[2] = 0x14;
    t[0x0C] = 0xC0; // extra block at 0x1C0
    t[0x0D] = 0x01;
    t[0x10] = 2352 & 0xFF;
    t[0x11] = 2352 >> 8;
    t[0x30] = 1;    // one file name
    t[0x34] = 0xD0; // file block at 0x1D0
    t[0x35] = 0x01;
  }
  m[0x1C0] = 150;      // pregap
  m[0x1C4] = kSectors; // length
  m[0x1D0] = 0xE0;     // name at 0x1E0
  m[0x1D1] = 0x01;
  std::memcpy(&m[0x1E0], "*.mdf", 5);
  return m;
}

void put32le(std::vector<uint8_t> &m, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    m[at + i] = uint8_t(v >> (8 * i));
}

} // namespace

TEST_F(DiscImageTest, AlcoholMdsMdf) {
  write("Game.mdf", bytesOf(disc));
  const auto m = makeMds();
  write("Game.mds", std::string(m.begin(), m.end()));
  auto img = open(dir / "Game.mds");
  ASSERT_TRUE(img);
  EXPECT_EQ(img->format(), "Alcohol (MDS/MDF)");
  ASSERT_EQ(img->tracks().size(), 1u);
  expectSameSectors(*img);
}

// Offsets near 4 GiB used to wrap in 32-bit bounds checks and read far
// outside the descriptor.
TEST_F(DiscImageTest, MdsOffsetsNearFourGigabytesAreRejected) {
  write("Game.mdf", bytesOf(disc));
  const size_t track1 = 0x70 + 3 * 80;
  struct Case {
    size_t at;
    uint32_t value;
    const char *message; // nullptr: opens, with the field ignored
  } cases[] = {
      {0x50, 0xFFFFFFF0u, "session block out of range"},
      {track1 + 0x34, 0xFFFFFFF8u, "track without a data file"},
      {track1 + 0x0C, 0xFFFFFFFCu, nullptr}, // extra block: skipped
      {track1 + 0x24, 0xFFFFFF00u, "larger than a CD"},
      {0x1C4, 0xFFFFFFF0u, "larger than a CD"}, // track length
  };
  for (const auto &c : cases) {
    auto m = makeMds();
    put32le(m, c.at, c.value);
    write("Game.mds", std::string(m.begin(), m.end()));
    std::string err;
    auto img = DiscImage::open(dir / "Game.mds", &err);
    if (c.message) {
      EXPECT_FALSE(img) << std::hex << c.at;
      EXPECT_NE(err.find(c.message), std::string::npos) << err;
    } else {
      ASSERT_TRUE(img) << err;
      EXPECT_EQ(img->getTotalSectors(), kSectors);
    }
  }
}

// --- ECM --------------------------------------------------------------------

TEST_F(DiscImageTest, EcmRoundTripsAndIsFoundForACueNamingTheBin) {
  auto bin = open(write("src.bin", bytesOf(disc)));
  ASSERT_TRUE(bin);
  {
    std::ofstream out(dir / "game.bin.ecm", std::ios::binary);
    ASSERT_TRUE(writeEcm(*bin, out));
  }
  const auto ecmSize = fs::file_size(dir / "game.bin.ecm");
  EXPECT_LT(ecmSize, uint64_t(kSectors) * 2352); // EDC/ECC/sync were dropped
  auto img = open(dir / "game.bin.ecm");
  ASSERT_TRUE(img);
  EXPECT_EQ(img->format().substr(0, 3), "ECM");
  expectSameSectors(*img);
  // A cue still naming game.bin.
  auto viaCue = open(write("game.cue", "FILE \"game.bin\" BINARY\n  TRACK 01 MODE2/2352\n"
                                       "    INDEX 01 00:00:00\n"));
  ASSERT_TRUE(viaCue);
  expectSameSectors(*viaCue);
  // A truncated ECM is reported, not read as garbage.
  fs::resize_file(dir / "game.bin.ecm", ecmSize / 2);
  // The open does not wait for the index, so the damage shows up once the
  // size is asked for.
  std::string err;
  auto cut = DiscImage::open(dir / "game.bin.ecm", &err);
  ASSERT_TRUE(cut) << err;
  EXPECT_EQ(cut->getTotalSectors(), 0u);
  EXPECT_NE(cut->error().find("game.bin.ecm"), std::string::npos) << cut->error();
}

namespace {

// A larger synthetic disc (Mode 1, Mode 2 Form 1/2, odd sectors that ECM
// must store literally) so the background indexer has real work to race.
struct SynthDisc : SectorReader {
  std::vector<Raw> raw;
  explicit SynthDisc(uint32_t n) : raw(n) {
    uint32_t seed = 12345;
    for (uint32_t lba = 0; lba < n; ++lba) {
      uint8_t user[2048];
      for (auto &b : user) {
        seed = seed * 1664525u + 1013904223u;
        b = uint8_t(seed >> 24);
      }
      uint8_t *s = raw[lba].data();
      switch (lba % 5) {
      case 0: sec::buildMode1(s, lba, user); break;
      case 3: {
        static const uint8_t sh[4] = {1, 1, 0x64, 4};
        sec::writeHeader(s, lba, 2);
        std::memcpy(s + 16, sh, 4);
        std::memcpy(s + 20, sh, 4);
        std::memcpy(s + 24, user, 2048);
        sec::finishMode2Form2(s);
        break;
      }
      case 4: // not reproducible: stored literally
        std::memcpy(s, user, 2048);
        std::memcpy(s + 2048, user, 304);
        break;
      default: sec::buildMode2Form1(s, lba, user); break;
      }
    }
  }
  std::optional<Sector> readSector(uint32_t lba) override {
    if (lba >= raw.size())
      return std::nullopt;
    Sector s;
    std::memcpy(s.raw, raw[lba].data(), 2352);
    return s;
  }
  uint32_t getTotalSectors() const override { return uint32_t(raw.size()); }
};

constexpr uint32_t kSynthSectors = 30000;

} // namespace

TEST_F(DiscImageTest, EcmReadsInAnyOrderRightAfterOpen) {
  SynthDisc synth(kSynthSectors);
  const auto path = dir / "big.bin.ecm";
  {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(writeEcm(synth, out));
  }
  std::string err;
  auto src = detail::openEcm(path, &err);
  ASSERT_TRUE(src) << err;
  // Scrambled order, starting before the indexer can have finished.
  uint32_t x = 1;
  int bad = 0;
  for (int i = 0; i < 400; ++i) {
    x = x * 1103515245u + 12345u;
    const uint32_t lba = (x >> 8) % kSynthSectors;
    uint8_t got[2352];
    if (!src->read(uint64_t(lba) * 2352, got, 2352) ||
        std::memcmp(got, synth.raw[lba].data(), 2352) != 0)
      ++bad;
  }
  EXPECT_EQ(bad, 0);
  // A read straddling two sectors, then the size and the very last byte.
  uint8_t two[4];
  ASSERT_TRUE(src->read(uint64_t(10) * 2352 + 2350, two, 4));
  EXPECT_EQ(std::memcmp(two, synth.raw[10].data() + 2350, 2), 0);
  EXPECT_EQ(std::memcmp(two + 2, synth.raw[11].data(), 2), 0);
  EXPECT_EQ(src->size(), uint64_t(kSynthSectors) * 2352);
  uint8_t last = 0;
  ASSERT_TRUE(src->read(src->size() - 1, &last, 1));
  EXPECT_EQ(last, synth.raw[kSynthSectors - 1][2351]);
  EXPECT_FALSE(src->read(src->size(), &last, 1)); // past the end
}

TEST_F(DiscImageTest, EcmReadsRaceTheIndexerAndEachOther) {
  SynthDisc synth(kSynthSectors);
  const auto path = dir / "race.bin.ecm";
  {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(writeEcm(synth, out));
  }
  for (int round = 0; round < 5; ++round) {
    std::string err;
    auto src = detail::openEcm(path, &err);
    ASSERT_TRUE(src) << err;
    std::atomic<int> bad{0};
    std::vector<std::thread> ts;
    for (uint32_t t = 0; t < 6; ++t)
      ts.emplace_back([&, t] {
        uint32_t x = 777 + t * 31;
        for (int i = 0; i < 300; ++i) {
          x = x * 1103515245u + 12345u;
          // Thread 0 walks forward from the start (just behind the indexer);
          // the rest jump around, many past what is indexed yet.
          const uint32_t lba = t == 0 ? uint32_t(i * 90) : (x >> 8) % kSynthSectors;
          uint8_t got[2352];
          if (!src->read(uint64_t(lba) * 2352, got, 2352) ||
              std::memcmp(got, synth.raw[lba].data(), 2352) != 0)
            ++bad;
          if (t == 5 && i == 150 && src->size() != uint64_t(kSynthSectors) * 2352)
            ++bad;
        }
      });
    for (auto &t : ts)
      t.join();
    EXPECT_EQ(bad, 0) << "round " << round;
  }
}

TEST_F(DiscImageTest, EcmClosedWhileStillIndexingDoesNotHang) {
  SynthDisc synth(kSynthSectors);
  const auto path = dir / "quit.bin.ecm";
  {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(writeEcm(synth, out));
  }
  for (int i = 0; i < 20; ++i) {
    std::string err;
    auto src = detail::openEcm(path, &err);
    ASSERT_TRUE(src) << err;
  } // destroyed at once; the indexer is stopped and joined
}

TEST_F(DiscImageTest, EcmDamageIsReportedAndEarlySectorsStayReadable) {
  SynthDisc synth(kSynthSectors);
  const auto path = dir / "cut.bin.ecm";
  {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(writeEcm(synth, out));
  }
  fs::resize_file(path, fs::file_size(path) / 2);
  std::string err;
  auto src = detail::openEcm(path, &err);
  ASSERT_TRUE(src) << err;
  EXPECT_EQ(src->size(), 0u); // the image as a whole is refused
  uint8_t got[2352];
  ASSERT_TRUE(src->read(0, got, 2352));
  EXPECT_EQ(std::memcmp(got, synth.raw[0].data(), 2352), 0);
  EXPECT_FALSE(src->read(uint64_t(kSynthSectors - 1) * 2352, got, 2352));
}

TEST_F(DiscImageTest, EcmOpensWithoutTheSizeAndResolvesOnDemand) {
  SynthDisc synth(kSynthSectors);
  const auto path = dir / "lazy.bin.ecm";
  {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(writeEcm(synth, out));
  }
  std::string err;
  // Raw image: sectors read, then totals resolve to the real count.
  auto raw = DiscImage::open(path, &err);
  ASSERT_TRUE(raw) << err;
  auto s0 = raw->readSector(0);
  ASSERT_TRUE(s0);
  EXPECT_EQ(std::memcmp(s0->raw, synth.raw[0].data(), 2352), 0);
  EXPECT_EQ(raw->getTotalSectors(), kSynthSectors);
  EXPECT_TRUE(raw->resolved());
  EXPECT_TRUE(raw->error().empty());
  EXPECT_TRUE(raw->warnings().empty());
  ASSERT_EQ(raw->tracks().size(), 1u);
  EXPECT_EQ(raw->tracks()[0].length, kSynthSectors);
  EXPECT_FALSE(raw->readSector(kSynthSectors));
  auto last = raw->readSector(kSynthSectors - 1);
  ASSERT_TRUE(last);
  EXPECT_EQ(std::memcmp(last->raw, synth.raw[kSynthSectors - 1].data(), 2352), 0);
  // Cue naming the ECM.
  auto cue = DiscImage::open(write("lazy.cue", "FILE \"lazy.bin.ecm\" BINARY\n  TRACK 01 MODE2/2352\n"
                                             "    INDEX 01 00:00:00\n"),
                             &err);
  ASSERT_TRUE(cue) << err;
  auto c1 = cue->readSector(kSynthSectors - 1);
  ASSERT_TRUE(c1);
  EXPECT_EQ(std::memcmp(c1->raw, synth.raw[kSynthSectors - 1].data(), 2352), 0);
  EXPECT_EQ(cue->getTotalSectors(), kSynthSectors);
  EXPECT_EQ(cue->tracks().back().length, kSynthSectors);
  EXPECT_NE(cue->format().find("ECM"), std::string::npos);
  // Images that open and are destroyed before anyone asks for the size.
  for (int i = 0; i < 5; ++i)
    ASSERT_TRUE(DiscImage::open(path, &err)) << err;
}

TEST_F(DiscImageTest, DamagedEcmStillFailsTheOpenWhereTheSizeIsNeeded) {
  SynthDisc synth(3000);
  auto makeEcm = [&](const char *name) {
    const auto path = dir / name;
    {
      std::ofstream out(path, std::ios::binary);
      EXPECT_TRUE(writeEcm(synth, out));
    }
    fs::resize_file(path, fs::file_size(path) / 2);
    return path;
  };
  std::string err;
  // CloneCD with a .sub needs the size to check the subchannel length.
  makeEcm("Cc.img");
  write("Cc.sub", std::string(size_t(3000) * 96, '\0'));
  write("Cc.ccd", "[CloneCD]\r\nVersion=3\r\n[Disc]\r\nTocEntries=4\r\nSessions=1\r\n"
                  "[TRACK 1]\r\nMODE=2\r\nINDEX 1=0\r\n");
  EXPECT_FALSE(DiscImage::open(dir / "Cc.ccd", &err));
  EXPECT_NE(err.find("damaged ECM"), std::string::npos) << err;
  // A cue whose first (non-last) file is the damaged ECM.
  makeEcm("a.bin");
  write("b.bin", std::string(size_t(100) * 2352, '\0'));
  err.clear();
  EXPECT_FALSE(DiscImage::open(
      write("two.cue", "FILE \"a.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"
                      "FILE \"b.bin\" BINARY\n  TRACK 02 AUDIO\n    INDEX 01 00:00:00\n"),
      &err));
  EXPECT_NE(err.find("damaged ECM"), std::string::npos) << err;
}

// --- CHD --------------------------------------------------------------------

namespace {

void be32(std::string &s, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    s[at + i] = char(v >> (24 - 8 * i));
}
void be64(std::string &s, size_t at, uint64_t v) {
  be32(s, at, uint32_t(v >> 32));
  be32(s, at + 4, uint32_t(v));
}

// An uncompressed CHD v5 CD image (the layout chdman writes with -c none).
// `metaOverride` replaces the track metadata (to craft bad headers).
std::string makeChd(const std::vector<Raw> &disc, const std::string &metaOverride = {}) {
  const uint32_t frame = 2448, perHunk = 8, hunkBytes = frame * perHunk;
  const uint32_t frames = uint32_t(disc.size());
  const uint32_t padded = (frames + 3) / 4 * 4;
  const uint32_t hunks = (padded + perHunk - 1) / perHunk;
  const std::string meta = !metaOverride.empty()
                               ? metaOverride
                               : "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:" +
                                     std::to_string(frames) +
                                     " PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0";
  std::string f(124, '\0');
  std::memcpy(&f[0], "MComprHD", 8);
  be32(f, 8, 124);
  be32(f, 12, 5);
  be64(f, 32, uint64_t(hunks) * hunkBytes);
  const size_t metaOff = f.size();
  std::string entry(16, '\0');
  entry[0] = 'C', entry[1] = 'H', entry[2] = 'T', entry[3] = '2';
  be32(entry, 4, 0x01000000u | uint32_t(meta.size() + 1));
  f += entry + meta + '\0';
  const size_t mapOff = f.size();
  f.resize(mapOff + size_t(hunks) * 4);
  const size_t dataOff = (f.size() + hunkBytes - 1) / hunkBytes * hunkBytes;
  for (uint32_t h = 0; h < hunks; ++h)
    be32(f, mapOff + h * 4, uint32_t(dataOff / hunkBytes) + h);
  f.resize(dataOff + size_t(hunks) * hunkBytes, '\0');
  for (uint32_t i = 0; i < frames; ++i)
    std::memcpy(&f[dataOff + size_t(i) * frame], disc[i].data(), 2352);
  be64(f, 40, mapOff);
  be64(f, 48, metaOff);
  be32(f, 56, hunkBytes);
  be32(f, 60, frame);
  return f;
}

} // namespace

TEST_F(DiscImageTest, ChdReadsTracksAndSectors) {
  auto img = open(write("game.chd", makeChd(disc)));
  ASSERT_TRUE(img);
  EXPECT_EQ(img->format(), "CHD");
  ASSERT_EQ(img->tracks().size(), 1u);
  EXPECT_EQ(img->getTotalSectors(), kSectors);
  expectSameSectors(*img);
}

// --- CHD read-ahead ---------------------------------------------------------

namespace {

// A large synthetic disc (every sector distinct), 8 frames per hunk.
std::vector<Raw> bigDisc(uint32_t n) {
  std::vector<Raw> d(n);
  uint32_t x = 12345;
  for (uint32_t i = 0; i < n; ++i)
    for (auto &b : d[i]) {
      x = x * 1664525u + 1013904223u;
      b = uint8_t(x >> 24);
    }
  return d;
}

void setCdThread(const char *v) {
  if (*v)
    setenv("PS1_CD_THREAD", v, 1);
  else
    unsetenv("PS1_CD_THREAD");
  unsetenv("PS1_CD_SLOTS");
}

} // namespace

TEST_F(DiscImageTest, ChdReadAheadHitsOnSequentialReads) {
  setCdThread("");
  const auto big = bigDisc(400); // 50 hunks
  auto img = open(write("big.chd", makeChd(big)));
  ASSERT_TRUE(img);
  for (uint32_t lba = 0; lba < 400; ++lba) {
    auto s = img->readSector(lba);
    ASSERT_TRUE(s) << lba;
    ASSERT_EQ(std::memcmp(s->raw, big[lba].data(), 2352), 0) << lba;
  }
  const auto st = img->readAheadStats();
  EXPECT_EQ(st.misses, 1u);  // hunk 0
  EXPECT_EQ(st.hits, 49u);   // every later hunk came from the prefetch
  EXPECT_EQ(st.prefetched, 49u);
}

TEST_F(DiscImageTest, ChdSeekFallsBackToSynchronousRead) {
  setCdThread("");
  const auto big = bigDisc(400);
  auto img = open(write("big.chd", makeChd(big)));
  ASSERT_TRUE(img);
  for (uint32_t lba : {0u, 8u, 300u, 16u, 17u, 399u, 3u}) {
    auto s = img->readSector(lba);
    ASSERT_TRUE(s) << lba;
    EXPECT_EQ(std::memcmp(s->raw, big[lba].data(), 2352), 0) << lba;
  }
  const auto st = img->readAheadStats();
  EXPECT_EQ(st.hits, 2u);   // hunk 1 after 0, and hunk 2 (still prefetched across the seek)
  EXPECT_EQ(st.misses, 4u); // hunk 0, three seeks (the last evicted hunk 0 from the 4 slots)
}

// The guest alternates two streams a few hunks apart; a one-hunk cache
// re-decoded on every read.  Each hunk is decoded once, from the prefetch.
TEST_F(DiscImageTest, ChdInterleavedStreamsDecodeEachHunkOnce) {
  setCdThread("");
  const auto big = bigDisc(400);
  auto img = open(write("big.chd", makeChd(big)));
  ASSERT_TRUE(img);
  for (uint32_t i = 0; i < 300; ++i)
    for (uint32_t lba : {i, i + 16}) {
      auto s = img->readSector(lba);
      ASSERT_TRUE(s) << lba;
      ASSERT_EQ(std::memcmp(s->raw, big[lba].data(), 2352), 0) << lba;
    }
  const auto st = img->readAheadStats();
  EXPECT_LE(st.misses, 4u); // the start of each stream, at most
  EXPECT_GE(st.hits, 35u);
}

TEST_F(DiscImageTest, ChdThreadedAndInlineReturnIdenticalBytes) {
  const auto big = bigDisc(400);
  const auto path = write("big.chd", makeChd(big));
  setCdThread("0");
  auto inl = open(path);
  setCdThread("");
  auto thr = open(path);
  setCdThread("");
  ASSERT_TRUE(inl);
  ASSERT_TRUE(thr);
  EXPECT_EQ(inl->readAheadStats().prefetched, 0u);
  std::vector<uint32_t> order;
  for (uint32_t i = 0; i < 400; ++i)
    order.push_back(i);
  for (int pass = 0; pass < 2; ++pass) {
    for (uint32_t lba : order) {
      auto a = inl->readSector(lba), b = thr->readSector(lba);
      ASSERT_TRUE(a && b) << lba;
      ASSERT_EQ(std::memcmp(a->raw, b->raw, 2352), 0) << "lba " << lba;
      ASSERT_EQ(std::memcmp(a->raw, big[lba].data(), 2352), 0) << "lba " << lba;
    }
    // Second pass: pseudo-random order, with runs.
    uint32_t x = 99;
    for (auto &v : order) {
      x = x * 1664525u + 1013904223u;
      v = (x >> 8) % 400;
    }
  }
  EXPECT_EQ(bool(inl->readSector(400)), bool(thr->readSector(400)));
}

TEST_F(DiscImageTest, ChdReadAheadShutsDownWithWorkInFlight) {
  setCdThread("");
  const auto big = bigDisc(400);
  const auto path = write("big.chd", makeChd(big));
  for (int i = 0; i < 100; ++i) {
    auto img = open(path);
    ASSERT_TRUE(img);
    ASSERT_TRUE(img->readSector(uint32_t(i % 49) * 8)); // posts a prefetch
    if (i % 3 == 0)
      ASSERT_TRUE(img->readSector(uint32_t(i % 49) * 8 + 8)); // consume it, post the next
    img.reset(); // joins the worker with a decode pending or just done
  }
  // And a disc swap: a second image opened over the same file while the
  // first is torn down.
  auto a = open(path);
  ASSERT_TRUE(a->readSector(0));
  auto b = open(path);
  a.reset();
  ASSERT_TRUE(b->readSector(0));
  EXPECT_EQ(std::memcmp(b->readSector(1)->raw, big[1].data(), 2352), 0);
}

// Track metadata fields used to be scanned into 64-byte buffers (a long
// TYPE overflowed the stack), and negative or huge FRAMES were accepted.
TEST_F(DiscImageTest, ChdWithCraftedTrackMetadataIsRejected) {
  const std::string tail = " PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0";
  const std::string longWord(150, 'X'); // well past the old 64 bytes
  const std::string metas[] = {
      "TRACK:1 TYPE:MODE2_RAW" + longWord + " SUBTYPE:NONE FRAMES:40" + tail,
      "TRACK:1 TYPE:MODE2_RAW SUBTYPE:" + longWord + " FRAMES:40 PREGAP:0 PGTYPE:" +
          longWord.substr(0, 20) + " PGSUB:RW POSTGAP:0",
      "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:-40" + tail,
      "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:4000000" + tail,
      "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:40 PREGAP:-150 PGTYPE:MODE1 PGSUB:RW "
      "POSTGAP:0",
      "TRACK:-1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:40" + tail,
  };
  for (const auto &meta : metas) {
    ASSERT_LT(meta.size(), 255u) << "must fit libchdr's metadata buffer";
    std::string err;
    EXPECT_FALSE(DiscImage::open(write("crafted.chd", makeChd(disc, meta)), &err)) << meta;
    EXPECT_NE(err.find("crafted.chd"), std::string::npos) << err;
  }
}

TEST_F(DiscImageTest, NotACdChdIsRejected) {
  std::string err;
  EXPECT_FALSE(DiscImage::open(write("bad.chd", "MComprHD garbage"), &err));
  EXPECT_NE(err.find("bad.chd"), std::string::npos) << err;
}

// --- PBP --------------------------------------------------------------------

namespace {

void le32(std::string &s, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    s[at + i] = char(v >> (8 * i));
}

std::string makePbp(const std::vector<Raw> &disc) {
  const uint32_t block = 16 * 2352;
  std::string f(0x28, '\0');
  std::memcpy(&f[0], "\0PBP", 4);
  le32(f, 4, 0x00010001);
  for (int i = 0; i < 8; ++i)
    le32(f, 8 + 4 * i, 0x28);
  const size_t iso = f.size();
  f.resize(iso + 0x100000, '\0');
  std::memcpy(&f[iso], "PSISOIMG0000", 12);
  std::memcpy(&f[iso + 0x400], "_SLUS_12345", 11);
  // TOC: A0 (first track 1), A1 (last track 1), A2 (lead-out), track 1.
  const uint32_t lo = uint32_t(disc.size()) + 150;
  const uint8_t toc[4][10] = {
      {0x41, 0, 0xA0, 0, 0, 0, 0, 0x01, 0x20, 0},
      {0x41, 0, 0xA1, 0, 0, 0, 0, 0x01, 0, 0},
      {0x41, 0, 0xA2, 0, 0, 0, 0, sec::toBcd(uint8_t(lo / 4500)),
       sec::toBcd(uint8_t(lo / 75 % 60)), sec::toBcd(uint8_t(lo % 75))},
      {0x41, 0, 0x01, 0, 0, 0, 0, 0x00, 0x02, 0x00},
  };
  std::memcpy(&f[iso + 0x800], toc, sizeof toc);
  std::string raw = bytesOf(disc);
  raw.resize((raw.size() + block - 1) / block * block, '\0');
  uint32_t off = 0;
  for (size_t b = 0; b * block < raw.size(); ++b) {
    std::string data = raw.substr(b * block, block);
    if (b % 2) {
      // A deflate "stored" block, so the inflate path is used.
      std::string d(5, '\0');
      d[0] = 1;
      d[1] = char(block & 0xFF), d[2] = char(block >> 8);
      d[3] = char(~block & 0xFF), d[4] = char((~block >> 8) & 0xFF);
      data = d + data;
    }
    le32(f, iso + 0x4000 + b * 32, off);
    f[iso + 0x4000 + b * 32 + 4] = char(data.size() & 0xFF);
    f[iso + 0x4000 + b * 32 + 5] = char(data.size() >> 8);
    f += data;
    off += uint32_t(data.size());
  }
  return f;
}

} // namespace

TEST_F(DiscImageTest, UnencryptedPbp) {
  auto img = open(write("EBOOT.PBP", makePbp(disc)));
  ASSERT_TRUE(img);
  EXPECT_EQ(img->format(), "PBP");
  EXPECT_EQ(img->getTotalSectors(), kSectors);
  expectSameSectors(*img);
  EXPECT_EQ(identify(*img).serial, "SLUS-12345");
}

// A block index entry claiming a 4 GiB block used to be allocated before it
// was checked against the file.
TEST_F(DiscImageTest, PbpWithCraftedBlockIndexFailsThoseSectorsOnly) {
  std::string f = makePbp(disc);
  const size_t entry0 = 0x28 + 0x4000;   // block 0 (LBAs 0-15)
  le32(f, entry0 + 4, 0xFFFFFFFFu);      // size
  le32(f, entry0 + 32, 0xFFFFFF00u);     // block 1's offset: past the file
  auto img = open(write("EBOOT.PBP", f));
  ASSERT_TRUE(img);
  EXPECT_FALSE(img->readSector(0));
  EXPECT_FALSE(img->readSector(16));
  auto s = img->readSector(32); // block 2 is intact
  ASSERT_TRUE(s);
  EXPECT_EQ(0, std::memcmp(s->raw, disc[32].data(), 2352));
  // A lead-out past 99:59:74 is refused.
  std::string g = makePbp(disc);
  const size_t a2 = 0x28 + 0x800 + 2 * 10;
  g[a2 + 7] = char(0x99), g[a2 + 8] = char(0x99), g[a2 + 9] = char(0x99);
  std::string err;
  EXPECT_FALSE(DiscImage::open(write("BIG.PBP", g), &err));
  EXPECT_NE(err.find("lead-out"), std::string::npos) << err;
}

TEST_F(DiscImageTest, FormatsForLaterSayWhatToUse) {
  std::string err;
  EXPECT_FALSE(DiscImage::open(write("game.nrg", "x"), &err));
  EXPECT_NE(err.find("Nero"), std::string::npos) << err;
  EXPECT_NE(err.find("CHD"), std::string::npos) << err;
}

// --- CSO ----------------------------------------------------------------------

namespace {

void put32(std::string &s, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    s.push_back(char(v >> (8 * i)));
}

// A tiny raw-deflate encoder (one fixed-Huffman block): literals, and
// distance-1 matches for runs, so repeated bytes shrink.  The runtime's
// miniz is built without its compressor.
struct DeflateOut {
  std::string out;
  uint32_t acc = 0;
  int n = 0;
  void bits(uint32_t v, int count) { // LSB first
    for (int i = 0; i < count; ++i) {
      acc |= ((v >> i) & 1u) << n;
      if (++n == 8)
        out.push_back(char(acc)), acc = 0, n = 0;
    }
  }
  void code(uint32_t c, int len) { // Huffman codes go MSB first
    for (int i = len - 1; i >= 0; --i)
      bits((c >> i) & 1u, 1);
  }
  void literal(uint8_t b) {
    if (b < 144)
      code(0x30 + b, 8);
    else
      code(0x190 + (b - 144), 9);
  }
};

std::string deflateRaw(const std::string &in) {
  DeflateOut d;
  d.bits(1, 1); // final
  d.bits(1, 2); // fixed Huffman
  size_t i = 0;
  while (i < in.size()) {
    d.literal(uint8_t(in[i]));
    size_t run = 1;
    while (i + run < in.size() && in[i + run] == in[i])
      ++run;
    size_t left = run - 1;
    i += 1;
    while (left >= 3) {
      const size_t len = std::min<size_t>(left, 258);
      if (len == 258) {
        d.code(0xC5, 8); // length symbol 285
      } else if (len <= 10) {
        d.code(0x00 + (len - 3 + 1), 7); // symbols 257..264
      } else {
        // Not needed by the data used here: fall back to literals.
        for (size_t k = 0; k < len; ++k)
          d.literal(uint8_t(in[i]));
        i += len, left -= len;
        continue;
      }
      d.code(0, 5); // distance 1
      i += len, left -= len;
    }
    for (; left; --left, ++i)
      d.literal(uint8_t(in[i]));
  }
  d.code(0, 7); // end of block
  if (d.n)
    d.out.push_back(char(d.acc));
  return d.out;
}

// A CSO of `data`.  Blocks that deflate smaller are compressed (raw
// deflate), the rest are stored (bit 31).  `shift` aligns block offsets.
std::string makeCso(const std::string &data, uint8_t version, uint8_t shift = 0,
                    uint32_t blockSize = 2048, bool lz4Flag = false) {
  const size_t blocks = (data.size() + blockSize - 1) / blockSize;
  std::string f = "CISO";
  put32(f, 0x18);
  put32(f, uint32_t(data.size()));
  put32(f, 0);
  put32(f, blockSize);
  f.push_back(char(version));
  f.push_back(char(shift));
  f.append(2, '\0');
  const size_t indexAt = f.size();
  f.append((blocks + 1) * 4, '\0');
  const uint32_t align = 1u << shift;
  for (size_t b = 0; b <= blocks; ++b) {
    while (f.size() % align)
      f.push_back('\0');
    uint32_t entry = uint32_t(f.size() >> shift);
    if (b < blocks) {
      std::string blk = data.substr(b * blockSize, blockSize);
      blk.resize(blockSize, '\0');
      const std::string c = deflateRaw(blk);
      if (c.size() + (version == 2 ? (1u << shift) - 1 : 0) < blk.size()) {
        f += c;
      } else {
        // v1 flags a stored block with bit 31; v2 stores it with no flag
        // (a block that is not smaller than its data).
        if (version != 2)
          entry |= 0x80000000u;
        f += blk;
      }
      if (lz4Flag && b == 0)
        entry |= 0x80000000u;
    }
    for (int i = 0; i < 4; ++i)
      f[indexAt + b * 4 + i] = char(entry >> (8 * i));
  }
  return f;
}

} // namespace

TEST_F(DiscImageTest, CsoRawSectorsRoundTripInV1AndV2) {
  const std::string raw = bytesOf(disc);
  for (auto [ver, shift] : {std::pair<int, int>{1, 0}, {2, 2}, {2, 0}}) {
    auto img = open(write("raw.cso", makeCso(raw, uint8_t(ver), uint8_t(shift))));
    ASSERT_TRUE(img) << ver << "/" << shift;
    EXPECT_EQ(img->format(), "CSO BIN (2352 bytes/sector)");
    EXPECT_FALSE(img->cooked());
    EXPECT_EQ(img->getTotalSectors(), kSectors);
    expectSameSectors(*img);
    EXPECT_EQ(identify(*img).serial, "SLUS-12345");
  }
  // Larger blocks, and the .ciso extension.
  auto img = open(write("raw.ciso", makeCso(raw, 1, 0, 16384)));
  ASSERT_TRUE(img);
  expectSameSectors(*img);
}

// v2 stored blocks carry no flag: they are told apart by their size.
TEST_F(DiscImageTest, CsoV2StoredBlocksAreCopiedAsIs) {
  std::string data;
  uint32_t x = 12345;
  for (size_t i = 0; i < 2048 * 5; ++i) { // noise: deflate can't shrink it
    x = x * 1664525u + 1013904223u;
    data.push_back(char(x >> 24));
  }
  data.resize(2048 * 5 - 100); // a short last block, stored too
  auto img = open(write("noise.cso", makeCso(data, 2, 2)));
  ASSERT_TRUE(img);
  ASSERT_EQ(img->getTotalSectors(), data.size() / 2352);
  for (uint32_t k = 0; k < img->getTotalSectors(); ++k) {
    auto s = img->readSector(k);
    ASSERT_TRUE(s) << k;
    EXPECT_EQ(0, std::memcmp(s->raw, data.data() + k * 2352, 2352)) << k;
  }
}

TEST_F(DiscImageTest, CsoV2WithLz4FlaggedBlockIsRefusedWithOneMessage) {
  std::string err;
  EXPECT_FALSE(DiscImage::open(write("lz4.cso", makeCso(bytesOf(disc), 2, 0, 2048, true)), &err));
  EXPECT_NE(err.find("LZ4"), std::string::npos) << err;
  EXPECT_NE(err.find("recompress with deflate"), std::string::npos) << err;
}

TEST_F(DiscImageTest, CsoOfACookedIsoRebuildsSectorsAndFlagsMissingXa) {
  std::string iso;
  for (const auto &s : disc)
    iso.append(reinterpret_cast<const char *>(s.data()) + 24, 2048);
  auto img = open(write("game.cso", makeCso(iso, 1)));
  ASSERT_TRUE(img);
  EXPECT_TRUE(img->cooked());
  EXPECT_FALSE(img->warnings().empty());
  EXPECT_EQ(img->getTotalSectors(), kSectors);
  // Data sectors come back whole and with a valid EDC.
  auto s = img->readSector(16);
  ASSERT_TRUE(s);
  EXPECT_EQ(0, std::memcmp(s->raw + 24, disc[16].data() + 24, 2048));
  EXPECT_EQ(identify(*img).serial, "SLUS-12345");
}

TEST_F(DiscImageTest, CsoWithCraftedHeaderOrIndexIsRejectedOrFailsReadsOnly) {
  const std::string good = makeCso(bytesOf(disc), 1);
  std::string err;
  auto bad = [&](std::string f, const char *what) {
    err.clear();
    EXPECT_FALSE(DiscImage::open(write("bad.cso", f), &err)) << what;
    EXPECT_FALSE(err.empty()) << what;
  };
  { std::string f = good; le32(f, 4, 0xFFFFFFFFu); bad(f, "header size"); }
  { std::string f = good; le32(f, 0x10, 3); bad(f, "block size not a power of two"); }
  { std::string f = good; le32(f, 0x10, 0); bad(f, "zero block size"); }
  { std::string f = good; f[0x15] = char(200); bad(f, "shift"); }
  { std::string f = good; f[0x14] = char(9); bad(f, "version"); }
  { std::string f = good; le32(f, 8, 0xFFFFFFFFu); le32(f, 12, 0xFFFFFFFFu); bad(f, "huge size"); }
  { std::string f = good; le32(f, 8, 0); le32(f, 12, 0); bad(f, "zero size"); }
  // A huge declared size must not allocate an index that isn't in the file.
  { std::string f = good; le32(f, 8, 1000000000u); bad(f, "index past EOF"); }
  bad(good.substr(0, 0x20), "truncated index");
  bad(good.substr(0, 10), "truncated header");
  bad("CISO", "just a signature");
  // Index offsets that run backwards or past the file.
  { std::string f = good; le32(f, 0x18 + 4 * 3, 0x7FFFFFF0u); bad(f, "offset past EOF"); }
  { std::string f = good; le32(f, 0x18 + 4 * 3, 0); bad(f, "offsets going backwards"); }
  // Wrong signature with the .cso extension.
  bad(std::string(64, 'x'), "no signature");
  // A block that is garbage (a stored deflate block that lies) reads as
  // failed, without a crash.
  {
    std::string f = good;
    const size_t at = f.size() - 600;
    for (size_t i = 0; i < 64; ++i)
      f[at + i] = char(0xFF);
    auto img = open(write("garbage.cso", f));
    ASSERT_TRUE(img);
    for (uint32_t lba = 0; lba < kSectors; ++lba)
      (void)img->readSector(lba);
  }
}

// --- CDI ----------------------------------------------------------------------

namespace {

struct CdiTrack {
  uint32_t mode;      // 0 audio, 1 Mode 1, 2 Mode 2
  uint32_t sizeCode;  // 0 = 2048, 1 = 2336, 2 = 2352
  uint32_t pregap;
  std::string data;   // the stored sectors, pregap included
};

uint32_t strideOf(uint32_t code) { return code == 0 ? 2048 : code == 1 ? 2336 : 2352; }

void putN(std::string &s, uint32_t v, int n) {
  for (int i = 0; i < n; ++i)
    s.push_back(char(v >> (8 * i)));
}

// version: 0x80000004, 0x80000005 or 0x80000006.
std::string makeCdi(const std::vector<CdiTrack> &tracks, uint32_t version) {
  std::string f;
  for (const auto &t : tracks)
    f += t.data;
  const size_t descAt = f.size();
  const bool v2 = version == 0x80000004;
  putN(f, 1, 2); // sessions
  putN(f, uint32_t(tracks.size()), 2);
  for (const auto &t : tracks) {
    const uint32_t total = uint32_t(t.data.size() / strideOf(t.sizeCode));
    if (!v2)
      putN(f, 0, 4);
    const uint8_t mark[10] = {0, 0, 1, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
    f.append(reinterpret_cast<const char *>(mark), 10);
    f.append(reinterpret_cast<const char *>(mark), 10);
    f.append(4, '\0');
    f.push_back(char(4));
    f += "trk";
    f.push_back('x');
    f.append(19, '\0');
    putN(f, 0, 4);
    f.append(2, '\0');
    putN(f, t.pregap, 4);
    putN(f, total - t.pregap, 4);
    f.append(6, '\0');
    putN(f, t.mode, 4);
    f.append(12, '\0');
    putN(f, 0, 4);
    putN(f, total, 4);
    f.append(16, '\0');
    putN(f, t.sizeCode, 4);
    f.append(29, '\0');
    if (!v2) {
      f.append(5, '\0');
      putN(f, 0, 4);
    }
  }
  f.append(v2 ? 12 : 13, '\0'); // session trailer
  const size_t descEnd = f.size();
  putN(f, version, 4);
  const uint32_t pos = version == 0x80000006 ? uint32_t(descEnd + 8 - descAt)
                                             : uint32_t(descAt);
  putN(f, pos, 4);
  return f;
}

} // namespace

TEST_F(DiscImageTest, CdiOneRawTrackInV2AndV3) {
  for (uint32_t ver : {0x80000004u, 0x80000005u, 0x80000006u}) {
    CdiTrack t{2, 2, 150, std::string(150 * 2352, '\0') + bytesOf(disc)};
    auto img = open(write("a.cdi", makeCdi({t}, ver)));
    ASSERT_TRUE(img) << std::hex << ver;
    EXPECT_FALSE(img->cooked());
    EXPECT_EQ(img->getTotalSectors(), kSectors);
    ASSERT_EQ(img->tracks().size(), 1u);
    EXPECT_EQ(img->tracks()[0].start, 0u);
    expectSameSectors(*img);
    EXPECT_EQ(identify(*img).serial, "SLUS-12345");
  }
}

TEST_F(DiscImageTest, CdiRawDataTrackThenA2048ByteTrackIsRebuilt) {
  std::string t2;
  for (uint32_t i = 0; i < 8; ++i)
    t2.append(reinterpret_cast<const char *>(disc[i].data()) + 24, 2048);
  CdiTrack a{2, 2, 150, std::string(150 * 2352, '\0') + bytesOf(std::vector<Raw>(disc.begin(), disc.begin() + 24))};
  CdiTrack b{2, 0, 0, t2};
  auto img = open(write("b.cdi", makeCdi({a, b}, 0x80000006)));
  ASSERT_TRUE(img);
  EXPECT_TRUE(img->cooked());
  EXPECT_EQ(img->getTotalSectors(), 24u + 8u);
  ASSERT_EQ(img->tracks().size(), 2u);
  EXPECT_EQ(img->tracks()[1].start, 24u);
  for (uint32_t i = 0; i < 24; ++i) {
    auto s = img->readSector(i);
    ASSERT_TRUE(s);
    EXPECT_EQ(0, std::memcmp(s->raw, disc[i].data(), 2352)) << i;
  }
  for (uint32_t i = 0; i < 8; ++i) {
    auto s = img->readSector(24 + i);
    ASSERT_TRUE(s);
    EXPECT_EQ(0, std::memcmp(s->raw + 24, disc[i].data() + 24, 2048)) << i;
  }
}

TEST_F(DiscImageTest, CdiWithCraftedDescriptorIsRejected) {
  CdiTrack t{2, 2, 150, std::string(150 * 2352, '\0') + bytesOf(disc)};
  for (uint32_t ver : {0x80000004u, 0x80000006u}) {
    const std::string good = makeCdi({t}, ver);
    std::string err;
    auto bad = [&](std::string f, const char *what) {
      err.clear();
      EXPECT_FALSE(DiscImage::open(write("bad.cdi", f), &err)) << what;
      EXPECT_FALSE(err.empty()) << what;
    };
    const size_t n = good.size();
    { std::string f = good; le32(f, n - 4, 0); bad(f, "no descriptor"); }
    { std::string f = good; le32(f, n - 4, 0xFFFFFFF0u); bad(f, "offset past the file"); }
    { std::string f = good; le32(f, n - 8, 0x12345678u); bad(f, "unknown version"); }
    { std::string f = good; le32(f, n - 4, uint32_t(n - 20)); bad(f, "descriptor in the middle of nothing"); }
    bad(good.substr(0, 12), "too small");
    { // sessions claims 99 with the descriptor cut short
      std::string f = good;
      f[t.data.size()] = char(99);
      bad(f, "many sessions");
      std::string g = good;
      g[t.data.size() + 2] = char(50); // 50 tracks, descriptor ends early
      bad(g, "truncated descriptor");
    }
    bad(good.substr(good.size() - 40), "descriptor without data");
    // Every single-byte truncation of the descriptor region, and a damaged
    // byte at each descriptor position, must not crash.
    // The fuzz target uses a 2-sector pregap instead of 150: the descriptor
    // parser is the same, but ~450 KB rewritten for each of ~100 positions
    // (x2 versions) dominated the run time.
    CdiTrack small{2, 2, 2, std::string(2 * 2352, '\0') + bytesOf(disc)};
    const std::string fz = makeCdi({small}, ver);
    const size_t descAt = small.data.size();
    // One file, patched in place: creating the file per position costs more
    // than parsing it.
    const auto fuzz = write("fuzz.cdi", fz);
    std::fstream io(fuzz, std::ios::in | std::ios::out | std::ios::binary);
    for (size_t at = descAt; at + 8 < fz.size(); ++at) {
      io.seekp(std::streamoff(at));
      io.put(char(fz[at] ^ 0xA5));
      io.flush();
      DiscImage::open(fuzz, &err);
      io.seekp(std::streamoff(at));
      io.put(fz[at]);
    }
  }
  // Track length and sector size lies.
  {
    std::string f = makeCdi({t}, 0x80000004);
    CdiTrack big = t;
    std::string g = makeCdi({big}, 0x80000004);
    const size_t totalAt = t.data.size() + 2 + 2 + 20 + 4 + 1 + 4 + 19 + 4 + 2 + 4 + 4 + 6 + 4 + 12 + 4;
    le32(g, totalAt, 0x00FFFFFFu);
    std::string e;
    EXPECT_FALSE(DiscImage::open(write("len.cdi", g), &e));
    EXPECT_FALSE(e.empty());
    (void)f;
  }
}
// --- verification -----------------------------------------------------------

TEST_F(DiscImageTest, VerifyGoodWrongAndDamagedDiscs) {
  const auto db = dbFor(disc);
  {
    auto img = open(write("good.bin", bytesOf(disc)));
    const auto r = verifyDisc(*img, db);
    EXPECT_EQ(r.verdict, Verdict::Good) << r.summary;
    EXPECT_EQ(r.id.serial, "SLUS-12345");
  }
  {
    const auto other = makeDisc("SLES_999.99");
    auto img = open(write("other.bin", bytesOf(other)));
    const auto r = verifyDisc(*img, db);
    EXPECT_EQ(r.verdict, Verdict::WrongDisc);
    EXPECT_NE(r.summary.find("SLES-99999"), std::string::npos) << r.summary;
    EXPECT_NE(r.summary.find("Test Game"), std::string::npos) << r.summary;
  }
  {
    auto bad = disc;
    bad[kXaLba + 1][500] ^= 0xFF; // damage the XA file
    auto img = open(write("bad.bin", bytesOf(bad)));
    const auto r = verifyDisc(*img, db);
    EXPECT_EQ(r.verdict, Verdict::BadDump);
    EXPECT_EQ(r.edcErrors, 1u);
    ASSERT_EQ(r.badFiles.size(), 1u);
    EXPECT_EQ(r.badFiles[0], "XA/MUSIC.XA");
    EXPECT_NE(r.summary.find("XA/MUSIC.XA"), std::string::npos) << r.summary;
    EXPECT_NE(r.summary.find("music"), std::string::npos) << r.summary;
  }
  {
    // Changed with valid EDC (a patched image): found via the file table.
    auto mod = disc;
    uint8_t user[2048];
    std::memcpy(user, mod[23].data() + 24, 2048);
    user[0] ^= 1;
    sec::buildMode2Form1(mod[23].data(), 23, user);
    auto good = open(write("good2.bin", bytesOf(disc)));
    VerifyOptions opt;
    opt.wantFileCrcs = true;
    auto withFiles = db;
    withFiles.files["SLUS-12345"] = verifyDisc(*good, db, opt).fileCrcs;
    auto img = open(write("mod.bin", bytesOf(mod)));
    const auto r = verifyDisc(*img, withFiles);
    EXPECT_EQ(r.verdict, Verdict::BadDump);
    EXPECT_EQ(r.edcErrors, 0u);
    ASSERT_EQ(r.badFiles.size(), 1u);
    EXPECT_EQ(r.badFiles[0], "(sectors 23-23)"); // outside every file
  }
  {
    auto truncated = disc;
    truncated.resize(kSectors - 5);
    auto img = open(write("short.bin", bytesOf(truncated)));
    const auto r = verifyDisc(*img, db);
    EXPECT_EQ(r.verdict, Verdict::BadDump);
    bool mentions = false;
    for (const auto &d : r.details)
      mentions |= d.find("truncated") != std::string::npos;
    EXPECT_TRUE(mentions);
  }
}

TEST_F(DiscImageTest, VerifyLoadsTheDumpTable) {
  auto p = write("dumps.toml", "game = \"Test Game\"\n"
                               "[[dump]]\nname = \"T\"\nserial = \"slus-12345\"\n"
                               "other_serials = [\"SLUS-54321\"]\nsectors = 40\n"
                               "crc32 = \"0000abcd\"\nsha1 = \"00\"\nlibcrypt = true\n"
                               "[areas]\nXA = \"music\"\n"
                               "[files.SLUS-12345]\n\"XA/MUSIC.XA\" = \"deadbeef\"\n");
  std::string err;
  auto db = DumpDb::load(p, &err);
  ASSERT_TRUE(db) << err;
  ASSERT_EQ(db->dumps.size(), 1u);
  EXPECT_EQ(db->dumps[0].serial, "SLUS-12345");
  EXPECT_EQ(db->dumps[0].crc32, 0xABCDu);
  EXPECT_TRUE(db->dumps[0].libcrypt);
  EXPECT_TRUE(db->knowsSerial("SLUS-54321"));
  EXPECT_EQ(db->files["SLUS-12345"]["XA/MUSIC.XA"], 0xDEADBEEFu);
  EXPECT_EQ(serialFromBootPath("cdrom:\\SLUS_010.40;1"), "SLUS-01040");
}

TEST_F(DiscImageTest, VirtualFsMountsAnyFormat) {
  write("v.bin", bytesOf(disc));
  write("v.cue", "FILE \"v.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n");
  write("v.chd", makeChd(disc));
  for (const char *name : {"v.cue", "v.chd"}) {
    VirtualFs vfs;
    ASSERT_TRUE(vfs.loadDisc(dir / name)) << name;
    EXPECT_EQ(vfs.getBootPath().value_or(""), "SLUS_123.45") << name;
    auto s = vfs.readSector(kXaLba);
    ASSERT_TRUE(s);
    EXPECT_EQ(s->raw[0x12], 0x64); // the XA subheader survives
  }
}

// --- robustness of verification ---------------------------------------------

namespace {

// An image whose header claims about 4 billion sectors (what a damaged
// descriptor could say); only the first kSectors exist.
class HugeImage : public DiscImage {
public:
  explicit HugeImage(const std::vector<Raw> &d) : disc_(d) {
    totalSectors_ = 0xFFFFFFF0u;
    DiscTrack t;
    t.number = 1;
    t.start = 0;
    t.length = 0xFFFFFFF0u;
    tracks_.push_back(t);
    files_.push_back("huge.bin");
  }
  std::optional<Sector> readSector(uint32_t lba) override {
    if (lba >= disc_.size())
      return std::nullopt;
    Sector s;
    std::memcpy(s.raw, disc_[lba].data(), 2352);
    return s;
  }

private:
  const std::vector<Raw> &disc_;
};

} // namespace

TEST_F(DiscImageTest, VerifyStopsAtTheLargestPossibleCd) {
  HugeImage img(disc);
  // The cap itself is exercised at a reduced size: hashing all 450000
  // sectors of a CD took ~4.5 s for the same code path.
  VerifyOptions opt;
  opt.maxSectors = 2000;
  const auto r = verifyDisc(img, dbFor(disc), opt);
  EXPECT_EQ(r.verdict, Verdict::BadDump);
  EXPECT_LE(r.sectors, opt.maxSectors);
  EXPECT_LE(opt.maxSectors, kMaxDiscSectors);
}

TEST_F(DiscImageTest, CueTimesPastNinetyNineMinutesAreRejected) {
  write("t.bin", bytesOf(disc));
  for (const char *msf :
       {"100:00:00", "4294967295:00:00", "99999999999:00:00", "-1:00:00", "00:60:00",
        "00:00:75"}) {
    std::string err;
    EXPECT_FALSE(DiscImage::open(write("t.cue", std::string("FILE \"t.bin\" BINARY\n"
                                                            "  TRACK 01 MODE2/2352\n"
                                                            "    INDEX 01 ") +
                                                    msf + "\n"),
                                 &err))
        << msf;
  }
}

TEST_F(DiscImageTest, VerdictCacheCoversEveryFileAndKeepsTheVerdict) {
  for (Verdict v : {Verdict::Good, Verdict::BadDump, Verdict::UnknownRelease,
                    Verdict::WrongDisc, Verdict::NotPlayable})
    EXPECT_EQ(verdictFromName(verdictName(v)), v);
  EXPECT_FALSE(verdictFromName("excellent"));

  write("k.bin", bytesOf(disc));
  const auto cue = write("k.cue", "FILE \"k.bin\" BINARY\n  TRACK 01 MODE2/2352\n"
                                  "    INDEX 01 00:00:00\n");
  auto img = open(cue);
  ASSERT_TRUE(img);
  const auto before = imageCacheKey(*img, cue);
  EXPECT_NE(before.find("k.bin"), std::string::npos) << before;
  // The cue is untouched; only the BIN changes.
  write("k.bin", bytesOf(disc) + std::string(2352, '\0'));
  EXPECT_NE(imageCacheKey(*img, cue), before);
}

TEST_F(DiscImageTest, BackgroundVerifierReportsAMissingImageWithoutThrowing) {
  BackgroundVerifier v;
  v.start(dir / "missing.cue", dbFor(disc), dir / "cache.txt");
  for (int i = 0; i < 500 && !v.done(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_TRUE(v.done());
}

// --- the bad-dump notice ------------------------------------------------------

namespace {
std::optional<BackgroundVerifier::Outcome> waitOutcome(BackgroundVerifier &v) {
  for (int i = 0; i < 1000; ++i) {
    if (auto o = v.takeOutcome())
      return o;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return std::nullopt;
}
} // namespace

TEST_F(DiscImageTest, NoticeDismissalIsRememberedPerImageKey) {
  const auto file = dir / "notice.txt";
  EXPECT_FALSE(noticeDismissed(file, "a|1|2"));
  dismissNotice(file, "a|1|2");
  dismissNotice(file, "a|1|2"); // twice: one line
  EXPECT_TRUE(noticeDismissed(file, "a|1|2"));
  EXPECT_FALSE(noticeDismissed(file, "a|1|3")); // the image changed: asks again
  dismissNotice(file, "a|1|3");
  EXPECT_TRUE(noticeDismissed(file, "a|1|2"));
  EXPECT_TRUE(noticeDismissed(file, "a|1|3"));
  std::ifstream in(file);
  int lines = 0;
  for (std::string l; std::getline(in, l);)
    ++lines;
  EXPECT_EQ(lines, 2);
}

TEST_F(DiscImageTest, OnlyABadDumpNeedsANotice) {
  EXPECT_TRUE(verdictNeedsNotice(Verdict::BadDump));
  EXPECT_FALSE(verdictNeedsNotice(Verdict::Good));
  EXPECT_FALSE(verdictNeedsNotice(Verdict::UnknownRelease));
  EXPECT_FALSE(verdictNeedsNotice(Verdict::WrongDisc));
}

// First Boot's disc check runs where the window is drawn: it may read a
// cached verdict, but never hash a whole disc (18 s of black screen on a
// handheld).
TEST_F(DiscImageTest, CachedOnlyVerificationNeverHashes) {
  auto bad = disc;
  bad[kXaLba + 1][500] ^= 0xFF;
  write("bad.bin", bytesOf(bad));
  const auto cue = write("bad.cue", "FILE \"bad.bin\" BINARY\n  TRACK 01 MODE2/2352\n"
                                    "    INDEX 01 00:00:00\n");
  const auto cache = dir / "cache3.txt";
  VerifyOptions quick;
  quick.cachedOnly = true;
  bool hashed = false;
  quick.progress = [&](uint32_t, uint32_t) { return hashed = true; };
  EXPECT_FALSE(verifyImageNow(cue, dbFor(disc), cache, quick));
  EXPECT_FALSE(hashed);
  ASSERT_TRUE(verifyImageNow(cue, dbFor(disc), cache)); // a full run caches it
  const auto r = verifyImageNow(cue, dbFor(disc), cache, quick);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->verdict, Verdict::BadDump);
  EXPECT_FALSE(hashed);
}

TEST_F(DiscImageTest, BackgroundVerifierHandsOutItsOutcomeOnce) {
  auto bad = disc;
  bad[kXaLba + 1][500] ^= 0xFF;
  write("bad.bin", bytesOf(bad));
  const auto badCue = write("bad.cue", "FILE \"bad.bin\" BINARY\n  TRACK 01 MODE2/2352\n"
                                       "    INDEX 01 00:00:00\n");
  write("good.bin", bytesOf(disc));
  const auto goodCue = write("good.cue", "FILE \"good.bin\" BINARY\n  TRACK 01 MODE2/2352\n"
                                         "    INDEX 01 00:00:00\n");
  const auto cache = dir / "cache2.txt";
  {
    BackgroundVerifier v;
    EXPECT_FALSE(v.takeOutcome()); // nothing before it starts
    v.start(badCue, dbFor(disc), cache);
    const auto o = waitOutcome(v);
    ASSERT_TRUE(o);
    EXPECT_EQ(o->verdict, Verdict::BadDump);
    EXPECT_FALSE(o->key.empty());
    EXPECT_FALSE(v.takeOutcome()); // once
  }
  {
    BackgroundVerifier v; // the second time it comes from the cache
    v.start(badCue, dbFor(disc), cache);
    const auto o = waitOutcome(v);
    ASSERT_TRUE(o);
    EXPECT_EQ(o->verdict, Verdict::BadDump);
  }
  {
    BackgroundVerifier v;
    v.start(goodCue, dbFor(disc), cache);
    const auto o = waitOutcome(v);
    ASSERT_TRUE(o);
    EXPECT_EQ(o->verdict, Verdict::Good);
  }
}
