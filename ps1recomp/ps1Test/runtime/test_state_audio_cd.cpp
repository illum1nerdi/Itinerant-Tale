// Save-state round trips for the SPU and the CD-ROM drive.
#include <cstring>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

#include "runtime/cdrom/cdrom_controller.h"
#include "runtime/spu/spu.h"
#include "runtime/state_io.h"

using namespace ps1;

namespace {

void setupVoice(spu::SPU &s) {
  uint8_t *ram = s.soundRamPtr();
  uint32_t seed = 12345;
  for (int b = 0; b < 8; ++b) {
    uint8_t *blk = ram + 0x1000 + b * 16;
    blk[0] = static_cast<uint8_t>(0x1B + (b & 1) * 0x10); // filter 1/2, shift 11
    blk[1] = b == 0 ? 0x04 : (b == 7 ? 0x03 : 0x00);      // loop start ... loop end
    for (int i = 2; i < 16; ++i) {
      seed = seed * 1664525u + 1013904223u;
      blk[i] = static_cast<uint8_t>(seed >> 24);
    }
  }
  s.writeRegister(0x1F801C06, 0x1000 / 8); // start address
  s.writeRegister(0x1F801C04, 0x0F00);     // pitch
  s.writeRegister(0x1F801C00, 0x3FFF);
  s.writeRegister(0x1F801C02, 0x2FFF);
  s.writeRegister(0x1F801C08, 0x00FF);
  s.writeRegister(0x1F801D80, 0x3FFF);
  s.writeRegister(0x1F801D82, 0x3FFF);
  s.writeRegister(0x1F801D88, 0x0001); // key on voice 0
}

} // namespace

TEST(StateSpu, RoundTripContinuesIdentically) {
  spu::SPU a;
  setupVoice(a);
  std::vector<int16_t> warm(2 * 700);
  a.generateSamples(warm.data(), 700);
  // Leave a write queued and some CD audio waiting: both must survive.
  a.writeRegister(0x1F801C04, 0x0800);
  std::vector<int16_t> xa(2 * 300, 1000);
  a.pushXaSamples(xa.data(), static_cast<uint32_t>(xa.size()));

  state::Writer w;
  a.saveState(w);

  spu::SPU b;
  state::Reader r(w.data().data(), w.data().size());
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();

  for (int round = 0; round < 3; ++round) {
    std::vector<int16_t> oa(2 * 900), ob(2 * 900);
    a.generateSamples(oa.data(), 900);
    b.generateSamples(ob.data(), 900);
    ASSERT_EQ(oa, ob) << "round " << round;
  }
  EXPECT_EQ(a.debugVoiceState(0).currentAddr, b.debugVoiceState(0).currentAddr);

  // And the saved bytes of the two now agree on the mixer-visible state.
  EXPECT_EQ(a.readRegister(0x1F801D9C), b.readRegister(0x1F801D9C));
}

TEST(StateSpu, TruncatedBufferFailsCleanly) {
  spu::SPU a;
  setupVoice(a);
  state::Writer w;
  a.saveState(w);
  for (size_t n : {size_t{0}, size_t{3}, size_t{100}, w.data().size() / 2, w.data().size() - 1}) {
    spu::SPU b;
    state::Reader r(w.data().data(), n);
    b.loadState(r);
    EXPECT_FALSE(r.ok()) << "length " << n;
  }
}

namespace {

class CountingFs : public cdrom::VirtualFs {
public:
  std::optional<cdrom::Sector> readSector(uint32_t lba) override {
    cdrom::Sector s{};
    std::memset(s.raw, static_cast<int>(lba & 0xFF), cdrom::SECTOR_SIZE_RAW);
    return s;
  }
};

void startRead(cdrom::CdromController &c) {
  c.writeRegister(0x1F801800, 0x00);
  c.writeRegister(0x1F801802, 0x00);
  c.writeRegister(0x1F801802, 0x02);
  c.writeRegister(0x1F801802, 0x00);
  c.writeRegister(0x1F801801, 0x02); // SetLoc
  c.tick(100000);
  c.writeRegister(0x1F801801, 0x06); // ReadN
}

// What a game would observe over a few drive ticks.
std::vector<uint32_t> observe(cdrom::CdromController &c, int ticks) {
  std::vector<uint32_t> log;
  for (int i = 0; i < ticks; ++i) {
    c.tick(100000);
    log.push_back(c.interruptFlag());
    log.push_back(static_cast<uint32_t>(c.getState()));
    uint8_t buf[2048];
    const uint32_t n = c.takeSectorPayload(buf, sizeof buf);
    log.push_back(n);
    log.push_back(n ? buf[0] : 0xFFFF);
    if (c.hasInterrupt())
      c.ackInterrupt(0x1F);
    c.clearWaitingForAck();
  }
  return log;
}

} // namespace

TEST(StateCdrom, RoundTripMidReadDeliversTheSameSectors) {
  CountingFs fs;
  cdrom::CdromController a;
  a.attachVirtualFs(&fs);
  startRead(a);
  for (int i = 0; i < 40; ++i) {
    a.tick(100000);
    if (a.hasSectorReady())
      break;
  }
  ASSERT_TRUE(a.hasSectorReady());

  state::Writer w;
  a.saveState(w);

  cdrom::CdromController b;
  b.attachVirtualFs(&fs);
  bool fired = false;
  b.setInterruptCallback([&](uint8_t) { fired = true; });
  state::Reader r(w.data().data(), w.data().size());
  b.loadState(r);
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_FALSE(fired);
  EXPECT_EQ(a.getState(), b.getState());
  EXPECT_EQ(a.interruptFlag(), b.interruptFlag());

  const auto la = observe(a, 20);
  const auto lb = observe(b, 20);
  EXPECT_EQ(la, lb);
}

TEST(StateCdrom, TruncatedBufferFailsCleanly) {
  cdrom::CdromController a;
  state::Writer w;
  a.saveState(w);
  for (size_t n : {size_t{0}, size_t{5}, size_t{50}, w.data().size() - 1}) {
    cdrom::CdromController b;
    state::Reader r(w.data().data(), n);
    b.loadState(r);
    EXPECT_FALSE(r.ok()) << "length " << n;
  }
}
