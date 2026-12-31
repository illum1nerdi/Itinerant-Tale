// Tests: CD-ROM controller commands.
//
// Contract: psx-spx "CDROM Drive" (cdromdrive.md) -- the register banks
// (HSTS, RESULT, HINTMSK/HINTSTS, HCLRCTL), the command summary table
// (INT3 first response, INT2 second response) and "CDROM Controller Status
// Byte" (bit1 motor, bit5 read, bit6 seek, bit7 play).
#include "runtime/cdrom/cdrom_controller.h"
#include <cstring>
#include <gtest/gtest.h>
#include <initializer_list>
#include <optional>
#include <vector>

using namespace ps1::cdrom;

namespace {

constexpr uint32_t kAddr = 0x1F801800;
constexpr uint32_t kCmd = 0x1F801801;
constexpr uint32_t kParam = 0x1F801802;
constexpr uint32_t kFlag = 0x1F801803;

// Status byte bits (psx-spx "CDROM Controller Status Byte").
constexpr uint8_t kStatMotor = 1u << 1;
constexpr uint8_t kStatRead = 1u << 5;
constexpr uint8_t kStatSeek = 1u << 6;
constexpr uint8_t kStatPlay = 1u << 7;

class FilledFs : public VirtualFs {
public:
  std::optional<Sector> readSector(uint32_t lba) override {
    Sector s{};
    std::memset(s.raw, static_cast<int>(lba & 0xFF), SECTOR_SIZE_RAW);
    lastLba = lba;
    return s;
  }
  uint32_t lastLba = 0xFFFFFFFF;
};

// Sectors with a real Mode 2 header: position in BCD, mode, subheader.
class HeaderFs : public VirtualFs {
public:
  std::optional<Sector> readSector(uint32_t lba) override {
    Sector s{};
    uint8_t m, sec, f;
    CdromController::lbaToMsf(lba + 150, m, sec, f);
    const uint8_t header[8] = {CdromController::toBcd(m), CdromController::toBcd(sec),
                               CdromController::toBcd(f), 2, 1, 7, 0x08, 0x3F};
    std::memcpy(s.raw + 12, header, 8);
    return s;
  }
};

class CdromCommandTest : public ::testing::Test {
protected:
  CdromController cd;
  std::vector<uint8_t> irqs; // every interrupt type raised, in order

  void SetUp() override {
    cd.reset();
    cd.setInterruptCallback([this](uint8_t t) { irqs.push_back(t); });
  }

  void send(uint8_t cmd, std::initializer_list<uint8_t> params = {}) {
    cd.writeRegister(kAddr, 0);
    for (uint8_t p : params)
      cd.writeRegister(kParam, p);
    cd.writeRegister(kCmd, cmd);
  }
  // HINTSTS bits 0-2, read through bank 1.
  uint8_t intType() {
    cd.writeRegister(kAddr, 1);
    const uint8_t v = cd.readRegister(kFlag);
    cd.writeRegister(kAddr, 0);
    return v & 7;
  }
  // Drain RESULT while HSTS.RSLRRDY says it holds data.
  std::vector<uint8_t> response() {
    std::vector<uint8_t> out;
    while (cd.readRegister(kAddr) & (1u << 5))
      out.push_back(cd.readRegister(kCmd));
    return out;
  }
  // HCLRCTL: acknowledge all HC05 flags (bank 1, port 3).
  void ack() {
    cd.writeRegister(kAddr, 1);
    cd.writeRegister(kFlag, 0x1F);
    cd.writeRegister(kAddr, 0);
  }
  void setLoc(uint8_t mm, uint8_t ss, uint8_t ff) {
    send(0x02, {mm, ss, ff});
    response();
    ack();
  }
};

TEST_F(CdromCommandTest, GetstatAcknowledgesWithTheMotorOnStatus) {
  send(0x01);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  const auto r = response();
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r[0], kStatMotor);
}

TEST_F(CdromCommandTest, AcknowledgeClearsTheInterruptFlag) {
  send(0x01);
  ack();
  EXPECT_EQ(intType(), INT_NONE);
}

TEST_F(CdromCommandTest, HintstsReservedBitsReadAsOne) {
  // psx-spx HINTSTS: bits 5-7 "Reserved (always 1)".
  send(0x01);
  cd.writeRegister(kAddr, 1);
  EXPECT_EQ(cd.readRegister(kFlag), 0xE0 | INT_ACKNOWLEDGE);
}

TEST_F(CdromCommandTest, HintmskReadsBackWithReservedBitsSet) {
  // psx-spx HINTMSK read (banks 0 and 2): bits 5-7 always 1; reset value 1Fh.
  cd.writeRegister(kAddr, 0);
  EXPECT_EQ(cd.readRegister(kFlag), 0xFF);
}

TEST_F(CdromCommandTest, HstsReportsTheBankAndFifoState) {
  cd.writeRegister(kAddr, 2);
  EXPECT_EQ(cd.readRegister(kAddr) & 3, 2);
  cd.writeRegister(kAddr, 0);
  EXPECT_NE(cd.readRegister(kAddr) & (1u << 3), 0) << "PRMEMPT: empty";
  EXPECT_NE(cd.readRegister(kAddr) & (1u << 4), 0) << "PRMWRDY: room left";
  EXPECT_EQ(cd.readRegister(kAddr) & (1u << 5), 0) << "RSLRRDY: no result";
  send(0x01);
  EXPECT_NE(cd.readRegister(kAddr) & (1u << 5), 0) << "RSLRRDY after INT3";
}

TEST_F(CdromCommandTest, PrmemptClearsWithAParameterWaiting) {
  cd.writeRegister(kParam, 0x01);
  EXPECT_EQ(cd.readRegister(kAddr) & (1u << 3), 0);
}

TEST_F(CdromCommandTest, FullParameterFifoClearsPrmwrdy) {
  // psx-spx: the FIFO holds 16 bytes; "once full, the decoder will clear the
  // PRMWRDY flag".
  cd.writeRegister(kAddr, 0);
  for (int i = 0; i < 16; ++i)
    cd.writeRegister(kParam, static_cast<uint8_t>(i));
  EXPECT_EQ(cd.readRegister(kAddr) & (1u << 4), 0);
}

TEST_F(CdromCommandTest, HclrctlBit6ClearsTheParameterFifo) {
  // psx-spx HCLRCTL bit6 CLRPRM: with the stale byte gone, 15 more still fit.
  cd.writeRegister(kAddr, 0);
  cd.writeRegister(kParam, 0x11);
  cd.writeRegister(kAddr, 1);
  cd.writeRegister(kFlag, 0x40);
  cd.writeRegister(kAddr, 0);
  for (int i = 0; i < 15; ++i)
    cd.writeRegister(kParam, 0);
  EXPECT_NE(cd.readRegister(kAddr) & (1u << 4), 0);
}

TEST_F(CdromCommandTest, SeeklAcknowledgesThenCompletes) {
  // psx-spx command table: SeekL -> INT3(stat), INT2(stat).
  setLoc(0x00, 0x02, 0x16);
  irqs.clear();
  send(0x15);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_NE(response().at(0) & kStatSeek, 0) << "seeking while acknowledged";
  ack();
  EXPECT_EQ(intType(), INT_COMPLETE);
  EXPECT_EQ(response().size(), 1u);
  EXPECT_EQ(irqs, (std::vector<uint8_t>{INT_ACKNOWLEDGE, INT_COMPLETE}));
}

TEST_F(CdromCommandTest, SeekpAlsoCompletesWithInt2) {
  setLoc(0x00, 0x02, 0x00);
  send(0x16);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  ack();
  EXPECT_EQ(intType(), INT_COMPLETE);
}

TEST_F(CdromCommandTest, SecondResponseIsDeliveredByTimeWithoutAnAck) {
  // A command's INT2 also arrives on its own once the mechanical delay passes.
  setLoc(0x00, 0x02, 0x00);
  send(0x15);
  response();
  cd.ackInterrupt(0x1F); // clear without the HCLRCTL fast path
  irqs.clear();
  cd.tick(1000);
  EXPECT_TRUE(irqs.empty()) << "INT2 before the seek delay elapsed";
  cd.tick(1000000);
  EXPECT_EQ(irqs, (std::vector<uint8_t>{INT_COMPLETE}));
  EXPECT_EQ(cd.interruptFlag(), INT_COMPLETE);
}

TEST_F(CdromCommandTest, GetloclReportsTheSeekTargetInBcd) {
  // psx-spx GetlocL -> INT3(amm,ass,asect,mode,file,channel,sm,ci).
  // ps1-tests cdrom/getloc on a console: "[00:02:16] mode 2" after this seek.
  HeaderFs fs;
  cd.attachVirtualFs(&fs);
  setLoc(0x00, 0x02, 0x16);
  send(0x15);
  ack();
  response();
  ack();
  send(0x10);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_EQ(response(), (std::vector<uint8_t>{0x00, 0x02, 0x16, 2, 1, 7, 0x08, 0x3F}));
}

// ps1-tests cdrom/getloc: GetlocL fails (IRQ 5) after power-on and still works
// after a later Init. psx-spx: error 80h, also while a read seeks.
TEST_F(CdromCommandTest, GetloclFailsUntilASectorWasRead) {
  HeaderFs fs;
  cd.attachVirtualFs(&fs);
  auto fails = [&] {
    send(0x10);
    const uint8_t type = intType();
    const auto r = response();
    ack();
    return type == INT_ERROR && r.size() == 2 && (r[0] & 1) && r[1] == 0x80;
  };
  EXPECT_TRUE(fails()) << "power-on";
  setLoc(0x00, 0x02, 0x10);
  send(0x06);
  ack();
  EXPECT_TRUE(fails()) << "seeking";
  for (int i = 0; i < 8 && !cd.hasSectorReady(); ++i)
    cd.tick(33868800 / 75);
  ASSERT_TRUE(cd.hasSectorReady());
  ack();
  EXPECT_FALSE(fails());
  send(0x10);
  EXPECT_EQ(response().at(2), 0x10) << "the sector read last";
  ack();
  send(0x0A);
  ack();
  EXPECT_FALSE(fails()) << "after Init";
}

// psx-spx "Setloc, Read, Pause".
TEST_F(CdromCommandTest, ReadWithoutSetlocGoesOnFromTheLastSector) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  auto next = [&]() -> uint32_t { // LBA of the next announced sector
    ack();
    cd.clearSectorReady();
    for (int i = 0; i < 12 && !cd.hasSectorReady(); ++i)
      cd.tick(33868800 / 75);
    return cd.hasSectorReady() ? cd.getSectorBuffer()[0] : 0xFFFF;
  };
  setLoc(0x00, 0x02, 0x20);
  send(0x06);
  EXPECT_EQ(next(), 20u);
  EXPECT_EQ(next(), 21u);
  send(0x06); // already reading: goes on
  EXPECT_EQ(next(), 22u);
  send(0x09);
  ack();
  ack();
  send(0x06); // paused: the last sector once more
  EXPECT_EQ(next(), 22u);
  EXPECT_EQ(next(), 23u);
  setLoc(0x00, 0x02, 0x40); // no effect on the read in progress
  EXPECT_EQ(next(), 24u);
  send(0x06);
  EXPECT_EQ(next(), 40u);
}

// The sector read last isn't in the save state; loading works it out.
TEST_F(CdromCommandTest, ALoadedStateKnowsTheSectorReadLast) {
  HeaderFs fs;
  cd.attachVirtualFs(&fs);
  auto reload = [&] {
    ps1::state::Writer w;
    cd.saveState(w);
    CdromController fresh; // clears what isn't saved
    fresh.attachVirtualFs(&fs);
    ps1::state::Reader r(w.data().data(), w.data().size());
    fresh.loadState(r);
    ASSERT_TRUE(r.ok());
    fresh.writeRegister(kAddr, 0);
    fresh.writeRegister(kCmd, 0x10);
    cd.writeRegister(kAddr, 0);
    cd.writeRegister(kCmd, 0x10);
    EXPECT_EQ(fresh.interruptFlag(), cd.interruptFlag());
    for (int i = 0; i < 8; ++i)
      EXPECT_EQ(fresh.readRegister(kCmd), cd.readRegister(kCmd)) << "byte " << i;
    ack();
  };
  setLoc(0x00, 0x02, 0x16);
  send(0x15);
  ack();
  ack();
  reload(); // after a seek: its target
  setLoc(0x00, 0x03, 0x10);
  send(0x06);
  ack();
  reload(); // a read still seeking: an error
  for (int i = 0; i < 8 && !cd.hasSectorReady(); ++i)
    cd.tick(33868800 / 75);
  ASSERT_TRUE(cd.hasSectorReady());
  ack();
  reload(); // reading: the last sector
}

// psx-spx Setloc: "invalid or out-of-range values return INT5(stat,10h)".
TEST_F(CdromCommandTest, SetlocRejectsInvalidPositions) {
  setLoc(0x01, 0x23, 0x45);
  const std::vector<std::vector<uint8_t>> bad = {
      {0x0A, 0x00, 0x00}, {0x00, 0x60, 0x00}, {0x00, 0x00, 0x75}, {0x00, 0x1F, 0x00}};
  for (const auto &p : bad) {
    send(0x02, {p[0], p[1], p[2]});
    EXPECT_EQ(intType(), INT_ERROR);
    const auto r = response();
    ASSERT_EQ(r.size(), 2u);
    EXPECT_EQ(r[0] & 1, 1);
    EXPECT_EQ(r[1], 0x10);
    ack();
  }
  send(0x02, {0x00, 0x02});
  EXPECT_EQ(response().at(1), 0x20) << "wrong number of parameters";
  ack();
  send(0x15); // the last good target still stands
  ack();
  send(0x11);
  EXPECT_EQ(response().at(6), 0x23);
}

TEST_F(CdromCommandTest, GetlocpReportsTrackIndexAndAbsoluteTime) {
  // psx-spx GetlocP -> INT3(track,index,mm,ss,sect,amm,ass,asect).
  setLoc(0x01, 0x23, 0x45);
  send(0x15);
  ack();
  ack();
  send(0x11);
  const auto r = response();
  ASSERT_EQ(r.size(), 8u);
  EXPECT_EQ(r[0], 0x01); // track 1
  EXPECT_EQ(r[1], 0x01); // index 1
  // Within the track, which starts at 00:02:00: a console says [00:00:11] for
  // absolute [00:02:11] (ps1-tests cdrom/getloc).
  EXPECT_EQ(r[2], 0x01);
  EXPECT_EQ(r[3], 0x21);
  EXPECT_EQ(r[4], 0x45);
  EXPECT_EQ(r[5], 0x01);
  EXPECT_EQ(r[6], 0x23);
  EXPECT_EQ(r[7], 0x45);
}

TEST_F(CdromCommandTest, GettnReportsFirstAndLastTrack) {
  // psx-spx GetTN -> INT3(stat,first,last), BCD; a data disc has one track.
  send(0x13);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  const auto r = response();
  ASSERT_EQ(r.size(), 3u);
  EXPECT_EQ(r[1], 0x01);
  EXPECT_EQ(r[2], 0x01);
}

TEST_F(CdromCommandTest, GettdRepliesWithStatusMinuteAndSecond) {
  // psx-spx GetTD -> INT3(stat,min,sec), both BCD.
  send(0x14, {0x00});
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  const auto r = response();
  ASSERT_EQ(r.size(), 3u);
  EXPECT_LE(r[1] & 0x0F, 9) << "minute is not BCD";
  EXPECT_LE(r[2] & 0x0F, 9) << "second is not BCD";
}

TEST_F(CdromCommandTest, SetmodeIsReportedByGetparam) {
  send(0x0E, {0xA0});
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  ack();
  EXPECT_EQ(cd.getMode(), 0xA0);
  response();
  send(0x0F);
  const auto r = response();
  ASSERT_GE(r.size(), 2u);
  EXPECT_EQ(r[1], 0xA0); // psx-spx Getparam: INT3(stat,mode,...)
}

TEST_F(CdromCommandTest, GetparamReportsTheFilterAfterANullByte) {
  // psx-spx Getparam -> INT3(stat,mode,null,file,channel).
  send(0x0D, {0x12, 0x34});
  ack();
  send(0x0F);
  const auto r = response();
  ASSERT_EQ(r.size(), 5u);
  EXPECT_EQ(r[2], 0x00);
  EXPECT_EQ(r[3], 0x12);
  EXPECT_EQ(r[4], 0x34);
}

TEST_F(CdromCommandTest, GettdTakesTheTrack) {
  // psx-spx: 1..NN a track's start, above NN error 10h.
  send(0x14, {0x01});
  const auto r = response();
  ASSERT_EQ(r.size(), 3u);
  EXPECT_EQ(r[1], 0x00);
  EXPECT_EQ(r[2], 0x02);
  ack();
  send(0x14, {0x02});
  EXPECT_EQ(intType(), INT_ERROR);
  EXPECT_EQ(response().at(1), 0x10);
}

TEST_F(CdromCommandTest, SetfilterAcknowledges) {
  send(0x0D, {0x01, 0x02});
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_EQ(response().size(), 1u);
}

TEST_F(CdromCommandTest, MuteAndDemuteAcknowledge) {
  send(0x0B);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  ack();
  send(0x0C);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_EQ(response().size(), 1u);
}

TEST_F(CdromCommandTest, PlaySetsThePlayStatusBit) {
  send(0x03);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_EQ(cd.getState(), CdromState::Playing);
  EXPECT_NE(response().at(0) & kStatPlay, 0);
}

TEST_F(CdromCommandTest, ReadnDeliversInt1PerSectorWithTheReadBit) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  setLoc(0x00, 0x02, 0x05); // LBA 5
  irqs.clear();
  send(0x06);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  response();
  ack();
  for (int i = 0; i < 40 && !cd.hasSectorReady(); ++i)
    cd.tick(100000);
  ASSERT_TRUE(cd.hasSectorReady());
  EXPECT_EQ(fs.lastLba, 5u) << "Setloc 00:02:05 is LBA 5";
  EXPECT_EQ(intType(), INT_DATA_READY);
  const auto r = response();
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r[0] & (kStatRead | kStatMotor), kStatRead | kStatMotor);
}

TEST_F(CdromCommandTest, ReadsWaitsForTheAckBeforeTheNextSector) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  send(0x1B); // ReadS
  ack();
  for (int i = 0; i < 40 && !cd.hasSectorReady(); ++i)
    cd.tick(100000);
  const uint32_t first = fs.lastLba;
  cd.tick(10000000);
  EXPECT_EQ(fs.lastLba, first) << "read on while INT1 was unacknowledged";
  ack();
  // The game takes the sector (index 0, request register: BFRD); the drive
  // holds the next one until then.
  cd.writeRegister(kAddr, 0);
  cd.writeRegister(kFlag, 0x80);
  cd.tick(cd.getCyclesPerSector());
  EXPECT_EQ(fs.lastLba, first + 1);
}

TEST_F(CdromCommandTest, DoubleSpeedModeHalvesTheSectorTime) {
  // Setmode bit7: 0=normal speed (75 sectors/s), 1=double speed (150/s).
  send(0x0E, {0x80});
  ack();
  send(0x06);
  EXPECT_EQ(cd.getCyclesPerSector(), 33868800u / 150);
}

TEST_F(CdromCommandTest, SetmodeBit5SelectsWholeSectorReads) {
  // Setmode bit5: 0=800h data bytes, 1=924h bytes (whole sector minus sync).
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  send(0x0E, {0x20});
  ack();
  send(0x06);
  ack();
  for (int i = 0; i < 40 && !cd.hasSectorReady(); ++i)
    cd.tick(100000);
  EXPECT_EQ(cd.getSectorSize(), 0x924u);
}

TEST_F(CdromCommandTest, PauseStopsReadingAndCompletes) {
  // psx-spx Pause -> INT3(stat), INT2(stat); the read bit drops.
  send(0x06);
  ack();
  send(0x09);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_NE(response().at(0) & kStatRead, 0) << "INT3 still shows the read";
  ack();
  EXPECT_EQ(intType(), INT_COMPLETE);
  EXPECT_EQ(cd.getState(), CdromState::Paused);
  EXPECT_EQ(response().at(0) & kStatRead, 0);
}

TEST_F(CdromCommandTest, StopSpinsDownAndCompletes) {
  // psx-spx Stop -> INT3(stat), INT2(stat); the motor bit drops.
  send(0x01); // motor on
  ack();
  send(0x08);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_NE(response().at(0) & kStatMotor, 0) << "INT3 comes before it stops";
  ack();
  EXPECT_EQ(intType(), INT_COMPLETE);
  EXPECT_EQ(response().at(0) & kStatMotor, 0);
  EXPECT_EQ(cd.getState(), CdromState::Idle);
}

TEST_F(CdromCommandTest, InitRaisesInt3ThenInt2AndResetsTheMode) {
  send(0x0E, {0x80});
  ack();
  irqs.clear();
  send(0x0A);
  EXPECT_EQ(irqs, (std::vector<uint8_t>{INT_ACKNOWLEDGE, INT_COMPLETE}));
  EXPECT_EQ(cd.getMode(), 0x20); // psx-spx Init: "Sets mode=20h"
  EXPECT_NE(response().at(0) & kStatMotor, 0);
}

TEST_F(CdromCommandTest, TestCommand20ReturnsTheControllerVersion) {
  // psx-spx Test(20h) -> INT3(yy,mm,dd,ver); 98h,06h,10h,C3h is PU-18 vC3.
  send(0x19, {0x20});
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_EQ(response(), (std::vector<uint8_t>{0x98, 0x06, 0x10, 0xC3}));
}

TEST_F(CdromCommandTest, UnusedCommandFailsWithInvalidCommandError) {
  // psx-spx command table: unused commands -> INT5(stat, 40h).
  send(0x17);
  EXPECT_EQ(intType(), INT_ERROR);
  const auto r = response();
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(r[0] & 1, 1) << "stat bit 0: error";
  EXPECT_EQ(r[1], 0x40);
}

TEST_F(CdromCommandTest, GetidAcknowledgesThenReportsALicensedMode2Disc) {
  // psx-spx GetID, Licensed:Mode2 -> INT3(stat), 2nd (02h,00h,20h,00h,"SCEx").
  send(0x1A);
  EXPECT_EQ(intType(), INT_ACKNOWLEDGE);
  EXPECT_EQ(response().size(), 1u);
  ack();
  const auto r = response();
  ASSERT_EQ(r.size(), 8u);
  EXPECT_EQ(r[0], 0x02);
  EXPECT_EQ(r[1], 0x00);
  EXPECT_EQ(r[2], 0x20);
  EXPECT_EQ(r[4], 'S');
  EXPECT_EQ(r[5], 'C');
  EXPECT_EQ(r[6], 'E');
}

TEST_F(CdromCommandTest, AckWithoutPendingSecondResponseRaisesNothing) {
  send(0x01);
  irqs.clear();
  ack();
  EXPECT_TRUE(irqs.empty());
  EXPECT_FALSE(cd.hasSecondaryResponse());
}

TEST_F(CdromCommandTest, CancelPendingInterruptDropsTheSecondResponse) {
  send(0x15);
  cd.cancelPendingInterrupt();
  irqs.clear();
  cd.tick(1000000);
  EXPECT_TRUE(irqs.empty());
  EXPECT_FALSE(cd.hasInterrupt());
}

} // namespace

// Fast loading: plain data reads deliver at kFastSectorCycles; streams
// (ReadS) and XA-ADPCM reads keep the drive's real period.
TEST_F(CdromCommandTest, FastLoadingSpeedsUpPlainDataReadsOnly) {
  cd.setFastLoad(true);
  send(0x0E, {0x80});
  ack();
  send(0x06); // ReadN
  EXPECT_EQ(cd.getCyclesPerSector(), CdromController::kFastSectorCycles);
  EXPECT_EQ(cd.getRealCyclesPerSector(), 33868800u / 150);
  send(0x0E, {0x00}); // 1x: twice the period, as the drive's is
  send(0x06);
  EXPECT_EQ(cd.getCyclesPerSector(), 2 * CdromController::kFastSectorCycles);
  send(0x0E, {0x80});
  send(0x1B); // ReadS
  EXPECT_EQ(cd.getCyclesPerSector(), 33868800u / 150) << "streams keep real time";
  send(0x0E, {0xC0}); // XA-ADPCM on
  send(0x06);
  EXPECT_EQ(cd.getCyclesPerSector(), 33868800u / 150) << "XA reads keep real time";
}

TEST_F(CdromCommandTest, SetmodeDuringAFastReadAppliesToTheNextSector) {
  cd.setFastLoad(true);
  send(0x0E, {0x80});
  ack();
  send(0x06);
  ack();
  EXPECT_EQ(cd.getCyclesPerSector(), CdromController::kFastSectorCycles);
  send(0x0E, {0xC0}); // XA on mid-read
  EXPECT_EQ(cd.getCyclesPerSector(), 33868800u / 150);
}

// The seek before the first sector stays real-time: libds installs its
// sector handler only after ReadN's GetStat completes (cmdReadN).
TEST_F(CdromCommandTest, FastLoadingKeepsTheRealSeekDelay) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  cd.setFastLoad(true);
  send(0x0E, {0x80});
  ack();
  send(0x06);
  ack();
  // The first sector comes 4 real sector times after ReadN, as without fast
  // loading; ticks of 10000 cycles step through that window.
  const uint32_t real = 33868800u / 150;
  for (uint32_t t = 0; t + 10000 < 4 * real; t += 10000)
    cd.tick(10000);
  EXPECT_FALSE(cd.hasSectorReady()) << "first sector before 4 real sector times";
  for (int i = 0; i < 40 && !cd.hasSectorReady(); ++i)
    cd.tick(100000);
  EXPECT_TRUE(cd.hasSectorReady());
}

// libds polls GetStat in the VBlank after ReadN and is listening for sectors
// once that completes: with gated delivery (native-IRQ games), a GetStat
// during a fast read's seek ends the seek, and the first sector comes one
// delivery period later, never over the GetStat's pending INT3.
TEST_F(CdromCommandTest, GetstatEndsTheSeekOfAFastRead) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  cd.setFastLoad(true);
  cd.setGatedDelivery(true);
  send(0x0E, {0x80});
  ack();
  send(0x06);
  ack();
  cd.tick(10000);
  send(0x01); // GetStat
  cd.tick(CdromController::kFastSectorCycles - 1);
  cd.deliverIfDue();
  EXPECT_FALSE(cd.hasSectorReady()) << "one delivery period after the GetStat";
  cd.tick(100000);
  cd.deliverIfDue();
  EXPECT_FALSE(cd.hasSectorReady()) << "not while the GetStat's INT3 is pending";
  ack();
  cd.deliverIfDue();
  EXPECT_TRUE(cd.hasSectorReady());
}

TEST_F(CdromCommandTest, GetstatKeepsTheSeekWithoutGatedDelivery) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  cd.setFastLoad(true);
  send(0x0E, {0x80});
  ack();
  send(0x06);
  ack();
  send(0x01);
  ack();
  for (int i = 0; i < 20; ++i)
    cd.tick(20000);
  EXPECT_FALSE(cd.hasSectorReady()) << "an ungated drive could announce over the INT3";
}

TEST_F(CdromCommandTest, GetstatKeepsTheRealSeekOfAStream) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  cd.setFastLoad(true);
  cd.setGatedDelivery(true);
  send(0x0E, {0x80});
  ack();
  send(0x1B); // ReadS: real timing
  ack();
  send(0x01);
  ack();
  for (int i = 0; i < 20; ++i) {
    cd.tick(20000);
    cd.deliverIfDue();
  }
  EXPECT_FALSE(cd.hasSectorReady()) << "a stream's seek isn't cut short";
}

TEST_F(CdromCommandTest, DeliveryDueOnlyOnceTheLastSectorIsTaken) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  cd.setFastLoad(true);
  cd.setGatedDelivery(true);
  send(0x0E, {0x80});
  ack();
  send(0x06);
  ack();
  send(0x01);
  ack();
  cd.tick(3 * CdromController::kFastSectorCycles);
  EXPECT_TRUE(cd.deliveryDue());
  cd.deliverIfDue(); // INT1
  ASSERT_TRUE(cd.hasSectorReady());
  EXPECT_FALSE(cd.deliveryDue()) << "INT1 not acknowledged";
  ack();
  EXPECT_FALSE(cd.deliveryDue()) << "sector not taken";
  uint8_t buf[2048];
  EXPECT_EQ(cd.takeSectorPayload(buf, sizeof buf), 2048u);
  EXPECT_TRUE(cd.deliveryDue()) << "banked drive time covers the next sector";
}

// A stream's seek is 3 real sector times, then one real period: the seek is
// computed with the stream's own (real) period, not the fast one.
TEST_F(CdromCommandTest, ReadsSeeksWithTheRealPeriodUnderFastLoading) {
  FilledFs fs;
  cd.attachVirtualFs(&fs);
  cd.setFastLoad(true);
  send(0x0E, {0x80});
  ack();
  send(0x1B);
  ack();
  const uint32_t real = 33868800u / 150;
  uint32_t t = 0;
  while (!cd.hasSectorReady() && t < 6 * real) {
    cd.tick(10000);
    t += 10000;
  }
  EXPECT_GE(t, 4 * real);
  EXPECT_LE(t, 4 * real + 20000);
}
