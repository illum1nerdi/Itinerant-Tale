// Save states: the whole-machine capture/apply and the file format
// (runtime/save_state.h). Device round trips: test_state_*.cpp.
#include "runtime/save_state.h"

#include "runtime/bios/bios.h"
#include "runtime/cdrom/cdrom_controller.h"
#include "runtime/cdrom/virtual_fs.h"
#include "runtime/dma/dma.h"
#include "runtime/gpu/gpu.h"
#include "runtime/input/input.h"
#include "runtime/mdec/mdec.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/spu/spu.h"
#include "runtime/timers/timers.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>

using namespace ps1;

namespace {

// A machine of its own devices, wired as main_host does it (enough for the
// state code: it never runs guest code).
struct Rig {
  Memory mem;
  gpu::GPU gpu;
  spu::SPU spu;
  DMA dma;
  InterruptController irq;
  Timers timers;
  input::InputController input;
  mdec::MDEC mdec;
  cdrom::CdromController cdrom;
  cdrom::VirtualFs fs;
  recomp_context ctx;
  std::unique_ptr<bios::Bios> bios;
  std::string host = "host";
  Rig() {
    ctx.reset();
    ctx.mem = &mem;
    bios = std::make_unique<bios::Bios>(ctx, fs, mem);
    ctx.bios = bios.get();
  }
  savestate::Machine machine() {
    savestate::Machine m;
    m.ctx = &ctx;
    m.mem = &mem;
    m.gpu = &gpu;
    m.spu = &spu;
    m.dma = &dma;
    m.cdrom = &cdrom;
    m.timers = &timers;
    m.irq = &irq;
    m.input = &input;
    m.mdec = &mdec;
    m.bios = bios.get();
    m.saveHost = [this](state::Writer &w) { w.io(host); };
    m.loadHost = [this](state::Reader &r) { r.io(host); };
    return m;
  }
};

std::string tempPath(const char *name) {
  auto *info = ::testing::UnitTest::GetInstance()->current_test_info();
  return (std::filesystem::temp_directory_path() /
          (std::string("ps1_state_") + info->name() + name))
      .string();
}

} // namespace

TEST(SaveState, CaptureApplyRoundTrip) {
  auto a = std::make_unique<Rig>();
  a->mem.write32(0x80010000, 0xDEADBEEF);
  a->mem.write32(0x801FFFFC, 0x12345678);
  a->mem.scratchpadPtr()[17] = 0x5A;
  a->ctx.r[29] = 0x801FFF00;
  a->ctx.cop2c[3] = 77;
  a->irq.writeIMask(0x0D);
  a->host = "chest open";
  psyq::psyq_state().vsyncCounter.store(1234);
  const auto body = savestate::capture(a->machine(), 0x80012340, 2);
  std::string err;
  ASSERT_TRUE(savestate::verifyLayout(body, err)) << err;

  psyq::psyq_state().vsyncCounter.store(1);
  auto b = std::make_unique<Rig>();
  uint32_t pc = 0;
  uint8_t via = 0;
  ASSERT_TRUE(savestate::apply(b->machine(), body, pc, via, err)) << err;
  EXPECT_EQ(pc, 0x80012340u);
  EXPECT_EQ(via, 2);
  EXPECT_EQ(b->ctx.pc, 0x80012340u);
  EXPECT_EQ(b->mem.read32(0x80010000), 0xDEADBEEFu);
  EXPECT_EQ(b->mem.read32(0x801FFFFC), 0x12345678u);
  EXPECT_EQ(b->mem.scratchpadPtr()[17], 0x5A);
  EXPECT_EQ(b->ctx.r[29], 0x801FFF00u);
  EXPECT_EQ(b->ctx.cop2c[3], 77u);
  EXPECT_EQ(b->irq.readIMask(), 0x0Du);
  EXPECT_EQ(b->host, "chest open");
  EXPECT_EQ(psyq::psyq_state().vsyncCounter.load(), 1234u);
  // The wiring stays the new machine's.
  EXPECT_EQ(b->ctx.mem, &b->mem);
  EXPECT_EQ(b->ctx.bios, b->bios.get());
  // Capturing again gives the same bytes, section by section.
  const auto again = savestate::capture(b->machine(), pc, via);
  ASSERT_EQ(again.size(), body.size());
  for (size_t at = 0; at + 8 <= body.size();) {
    uint32_t len = 0;
    std::memcpy(&len, body.data() + at + 4, 4);
    const std::string tag(reinterpret_cast<const char *>(body.data() + at), 4);
    for (size_t i = 0; i < len + 8; ++i)
      if (again[at + i] != body[at + i]) {
        ADD_FAILURE() << "section " << tag << " differs at +" << i - 8;
        break;
      }
    at += 8 + len;
  }
}

TEST(SaveState, FileRoundTripAndChecks) {
  auto a = std::make_unique<Rig>();
  a->mem.write32(0x80020000, 0xCAFEF00D);
  const auto body = savestate::capture(a->machine(), 0x80030000, 0);
  savestate::Info info;
  info.game = "SLUS-01040";
  info.build = "test build";
  info.vblank = 42;
  info.time = 1700000000;
  std::vector<uint8_t> rgb(320 * 240 * 3, 0x40);
  info.thumb = savestate::makeThumb(rgb, 320, 240);
  ASSERT_EQ(info.thumb.size(), size_t{savestate::kThumbW} * savestate::kThumbH * 3);
  EXPECT_EQ(info.thumb[100], 0x40);

  const std::string path = tempPath(".state");
  std::string err;
  ASSERT_TRUE(savestate::writeFile(path, info, body, err)) << err;
  EXPECT_LT(std::filesystem::file_size(path), body.size() / 2); // deflated

  savestate::Info got;
  std::vector<uint8_t> back;
  ASSERT_EQ(savestate::readFile(path, "SLUS-01040", "test build", got, back, err),
            savestate::Problem::None)
      << err;
  EXPECT_EQ(back, body);
  EXPECT_EQ(got.vblank, 42u);
  EXPECT_EQ(got.thumb, info.thumb);
  EXPECT_EQ(savestate::readFile(path, "SLUS-01041", "", got, back, err),
            savestate::Problem::OtherGame);
  EXPECT_EQ(savestate::readFile(path, "", "another build", got, back, err),
            savestate::Problem::OtherBuild);
  EXPECT_EQ(savestate::readInfo(path, got, err), savestate::Problem::None);
  EXPECT_EQ(savestate::readInfo(path + ".none", got, err), savestate::Problem::Missing);

  // A flipped byte in the body: CRC.
  {
    std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
    f.seekp(-100, std::ios::end);
    char c = 0;
    f.read(&c, 1);
    f.seekp(-100, std::ios::end);
    c ^= 0x55;
    f.write(&c, 1);
  }
  EXPECT_EQ(savestate::readFile(path, "", "", got, back, err), savestate::Problem::Damaged);
  std::filesystem::remove(path);
}

TEST(SaveState, ApplyRejectsAnotherLayout) {
  auto a = std::make_unique<Rig>();
  auto body = savestate::capture(a->machine(), 0, 0);
  std::string err;
  // Drop the last byte: the HOST section is truncated.
  body.pop_back();
  auto b = std::make_unique<Rig>();
  uint32_t pc = 0;
  uint8_t via = 0;
  EXPECT_FALSE(savestate::verifyLayout(body, err));
  EXPECT_FALSE(savestate::apply(b->machine(), body, pc, via, err));
  // A section renamed.
  body = savestate::capture(a->machine(), 0, 0);
  body[0] = 'X';
  EXPECT_FALSE(savestate::verifyLayout(body, err));
  EXPECT_NE(err.find("CPU"), std::string::npos);
}

TEST(SaveState, SlotPathIsSafe) {
  EXPECT_EQ(std::filesystem::path(savestate::slotPath("dir", "SLUS-01040", 3)).filename().string(),
            "SLUS-01040.s3.state");
  EXPECT_EQ(std::filesystem::path(savestate::slotPath("dir", "a/b:c", 0)).filename().string(),
            "a_b_c.s0.state");
}
