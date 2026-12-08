// Save states (runtime/save_state.h, docs/notes/save-states.md).

#include "runtime/save_state.h"

#include "runtime/bios/bios.h"
#include "runtime/cdrom/cdrom_controller.h"
#include "runtime/cpu_exec.h"
#include "runtime/debug/bug_report.h"
#include "runtime/dma/dma.h"
#include "runtime/gpu/gpu.h"
#include "runtime/input/input.h"
#include "runtime/mdec/mdec.h"
#include "runtime/memory.h"
#include "runtime/psyq/psyq_state.h"
#include "runtime/spu/spu.h"
#include "runtime/timers/timers.h"

#include <miniz.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fmt/format.h>

extern "C" void ps1_code_epoch_bump(); // dma.cpp

namespace ps1::savestate {
namespace {

constexpr char kMagic[8] = {'I', 'T', 'S', 'T', 'A', 'T', 'E', 0};

// One visitor for both directions: the body's section order.
template <class Ar> void cpuIo(Ar &a, CPUContext &c, uint32_t &pc, uint8_t &via) {
  a.begin("CPU ");
  a.io(c);
  a.io(pc);
  a.io(via);
  a.end();
}

template <class Ar> void infoIo(Ar &a, Info &i) {
  a.io(i.game);
  a.io(i.build);
  a.io(i.cpu);
  a.io(i.vblank);
  a.io(i.time);
  a.io(i.thumb);
}

bool readWhole(const std::string &path, std::vector<uint8_t> &out) {
  std::FILE *f = std::fopen(path.c_str(), "rb");
  if (!f)
    return false;
  std::fseek(f, 0, SEEK_END);
  const long n = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  if (n < 0) {
    std::fclose(f);
    return false;
  }
  out.resize(static_cast<size_t>(n));
  const bool ok = n == 0 || std::fread(out.data(), 1, out.size(), f) == out.size();
  std::fclose(f);
  return ok;
}

// Parses the file's header; `bodyAt` is where the compressed body starts.
Problem parseHeader(const std::vector<uint8_t> &file, Info &info, size_t &bodyAt,
                    std::string &err) {
  if (file.size() < 16 || std::memcmp(file.data(), kMagic, 8) != 0) {
    err = "not a save state";
    return Problem::Damaged;
  }
  uint32_t version = 0, headLen = 0;
  std::memcpy(&version, file.data() + 8, 4);
  std::memcpy(&headLen, file.data() + 12, 4);
  if (version != kFormatVersion) {
    err = fmt::format("format version {} (this build reads {})", version, kFormatVersion);
    return Problem::OtherBuild;
  }
  if (headLen > file.size() - 16) {
    err = "header truncated";
    return Problem::Damaged;
  }
  state::Reader r(file.data() + 16, headLen);
  infoIo(r, info);
  if (!r.ok()) {
    err = "header: " + r.error();
    return Problem::Damaged;
  }
  bodyAt = 16 + headLen;
  return Problem::None;
}

} // namespace

std::string currentBuild() {
  return fmt::format("{} {}", debug::buildGitHash(), debug::buildDate());
}

std::string slotPath(const std::string &dir, const std::string &game, int slot) {
  std::string g = game.empty() ? std::string("game") : game;
  for (char &c : g)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_')
      c = '_';
  return (std::filesystem::path(dir) / fmt::format("{}.s{}.state", g, slot)).string();
}

std::vector<uint8_t> makeThumb(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h) {
  std::vector<uint8_t> out;
  if (w == 0 || h == 0 || rgb.size() < size_t{w} * h * 3)
    return out;
  out.resize(size_t{kThumbW} * kThumbH * 3);
  for (int ty = 0; ty < kThumbH; ++ty) {
    const uint32_t y0 = ty * h / kThumbH, y1 = std::max(y0 + 1, (ty + 1) * h / kThumbH);
    for (int tx = 0; tx < kThumbW; ++tx) {
      const uint32_t x0 = tx * w / kThumbW, x1 = std::max(x0 + 1, (tx + 1) * w / kThumbW);
      uint32_t sum[3] = {}, n = 0;
      for (uint32_t y = y0; y < y1; ++y)
        for (uint32_t x = x0; x < x1; ++x, ++n)
          for (int c = 0; c < 3; ++c)
            sum[c] += rgb[(size_t{y} * w + x) * 3 + c];
      for (int c = 0; c < 3; ++c)
        out[(size_t{static_cast<uint32_t>(ty)} * kThumbW + tx) * 3 + c] =
            static_cast<uint8_t>(sum[c] / n);
    }
  }
  return out;
}

std::vector<uint8_t> capture(const Machine &m, uint32_t resumePc, uint8_t resumeVia) {
  state::Writer w;
  w.data().reserve(5u << 20);
  CPUContext cpu = *m.ctx;
  cpu.pc = resumePc;
  cpuIo(w, cpu, resumePc, resumeVia);
  w.begin("RAM ");
  w.block(m.mem->ramPtr(), Memory::RAM_SIZE);
  w.end();
  w.begin("SPAD");
  w.block(m.mem->scratchpadPtr(), Memory::SCRATCHPAD_SIZE);
  w.end();
  m.mem->saveState(w);
  m.gpu->saveState(w);
  m.spu->saveState(w);
  m.cdrom->saveState(w);
  m.mdec->saveState(w);
  m.dma->saveState(w);
  m.timers->saveState(w);
  m.irq->saveState(w);
  m.input->saveState(w);
  m.bios->saveState(w);
  psyq::psyq_save_state(w);
  w.begin("HOST");
  if (m.saveHost)
    m.saveHost(w);
  w.end();
  return std::move(w.data());
}

bool verifyLayout(const std::vector<uint8_t> &body, std::string &err) {
  // Walks the top-level sections: tags and lengths only.
  static const char *const kOrder[] = {"CPU ", "RAM ", "SPAD", "MEMR", "GPU ", "SPU ",
                                       "CDRM", "MDEC", "DMA ", "TMRS", "IRQC", "INPT",
                                       "BIOS", "EVNT", "PSYQ", "HOST"};
  size_t at = 0;
  for (const char *tag : kOrder) {
    if (body.size() - at < 8) {
      err = fmt::format("missing section {}", tag);
      return false;
    }
    if (std::memcmp(body.data() + at, tag, 4) != 0) {
      err = fmt::format("expected section {}, found {}",
                        tag, std::string(reinterpret_cast<const char *>(body.data() + at), 4));
      return false;
    }
    uint32_t len = 0;
    std::memcpy(&len, body.data() + at + 4, 4);
    if (len > body.size() - at - 8) {
      err = fmt::format("section {} truncated", tag);
      return false;
    }
    at += 8 + len;
  }
  if (at != body.size()) {
    err = "trailing data";
    return false;
  }
  return true;
}

bool apply(const Machine &m, const std::vector<uint8_t> &body, uint32_t &resumePc,
           uint8_t &resumeVia, std::string &err) {
  if (!verifyLayout(body, err))
    return false;
  state::Reader r(body.data(), body.size());
  CPUContext cpu{};
  cpuIo(r, cpu, resumePc, resumeVia);
  r.begin("RAM ");
  r.block(m.mem->ramPtr(), Memory::RAM_SIZE);
  r.end();
  r.begin("SPAD");
  r.block(m.mem->scratchpadPtr(), Memory::SCRATCHPAD_SIZE);
  r.end();
  if (r.ok()) {
    static_cast<CPUContext &>(*m.ctx) = cpu;
    m.ctx->pc = resumePc;
    // Code cached from the old RAM (interpreter blocks, overlay residency).
    ps1_ram_written(0, Memory::RAM_SIZE);
    ps1_code_epoch_bump();
  }
  m.mem->loadState(r);
  m.gpu->loadState(r);
  m.spu->loadState(r);
  m.cdrom->loadState(r);
  m.mdec->loadState(r);
  m.dma->loadState(r);
  m.timers->loadState(r);
  m.irq->loadState(r);
  m.input->loadState(r);
  m.bios->loadState(r);
  psyq::psyq_load_state(r);
  r.begin("HOST");
  if (m.loadHost && r.ok())
    m.loadHost(r);
  r.end();
  if (!r.ok()) {
    err = r.error();
    return false;
  }
  return true;
}

bool writeFile(const std::string &path, const Info &info, const std::vector<uint8_t> &body,
               std::string &err) {
  state::Writer head;
  Info copy = info;
  infoIo(head, copy);
  mz_ulong compLen = mz_compressBound(static_cast<mz_ulong>(body.size()));
  std::vector<uint8_t> comp(compLen);
  if (mz_compress2(comp.data(), &compLen, body.data(), static_cast<mz_ulong>(body.size()), 1) !=
      MZ_OK) {
    err = "compression failed";
    return false;
  }
  const uint32_t rawLen = static_cast<uint32_t>(body.size());
  const uint32_t cLen = static_cast<uint32_t>(compLen);
  const uint32_t crc = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, body.data(), body.size()));
  const uint32_t version = kFormatVersion;
  const uint32_t headLen = static_cast<uint32_t>(head.data().size());

  std::error_code ec;
  const std::filesystem::path p(path);
  if (p.has_parent_path())
    std::filesystem::create_directories(p.parent_path(), ec);
  // Written beside, then renamed over: a crash mid-write keeps the old one.
  const std::string tmp = path + ".tmp";
  std::FILE *f = std::fopen(tmp.c_str(), "wb");
  if (!f) {
    err = "can't write " + tmp;
    return false;
  }
  bool ok = std::fwrite(kMagic, 1, 8, f) == 8 && std::fwrite(&version, 4, 1, f) == 1 &&
            std::fwrite(&headLen, 4, 1, f) == 1 &&
            std::fwrite(head.data().data(), 1, headLen, f) == headLen &&
            std::fwrite(&rawLen, 4, 1, f) == 1 && std::fwrite(&cLen, 4, 1, f) == 1 &&
            std::fwrite(&crc, 4, 1, f) == 1 && std::fwrite(comp.data(), 1, cLen, f) == cLen;
  ok = std::fclose(f) == 0 && ok;
  if (!ok) {
    err = "write failed";
    std::filesystem::remove(tmp, ec);
    return false;
  }
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    err = "rename failed: " + ec.message();
    return false;
  }
  return true;
}

Problem readInfo(const std::string &path, Info &info, std::string &err) {
  // The header only (F6 shows a slot from the main thread): not the body.
  std::FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) {
    err = "no file";
    return Problem::Missing;
  }
  std::vector<uint8_t> file(16);
  uint32_t headLen = 0;
  if (std::fread(file.data(), 1, 16, f) == 16) {
    std::memcpy(&headLen, file.data() + 12, 4);
    if (headLen < (1u << 20)) {
      file.resize(16 + headLen);
      file.resize(16 + std::fread(file.data() + 16, 1, headLen, f));
    }
  }
  std::fclose(f);
  size_t bodyAt = 0;
  return parseHeader(file, info, bodyAt, err);
}

Problem readFile(const std::string &path, const std::string &game, const std::string &build,
                 Info &info, std::vector<uint8_t> &body, std::string &err) {
  std::vector<uint8_t> file;
  if (!readWhole(path, file)) {
    err = "no file";
    return Problem::Missing;
  }
  size_t at = 0;
  if (const Problem p = parseHeader(file, info, at, err); p != Problem::None)
    return p;
  if (!game.empty() && info.game != game) {
    err = fmt::format("saved by {}, this is {}", info.game, game);
    return Problem::OtherGame;
  }
  if (!build.empty() && info.build != build) {
    err = fmt::format("saved by build {}, this is {}", info.build, build);
    return Problem::OtherBuild;
  }
  if (file.size() - at < 12) {
    err = "body truncated";
    return Problem::Damaged;
  }
  uint32_t rawLen = 0, cLen = 0, crc = 0;
  std::memcpy(&rawLen, file.data() + at, 4);
  std::memcpy(&cLen, file.data() + at + 4, 4);
  std::memcpy(&crc, file.data() + at + 8, 4);
  at += 12;
  if (cLen > file.size() - at || rawLen > (64u << 20)) {
    err = "body truncated";
    return Problem::Damaged;
  }
  body.resize(rawLen);
  mz_ulong outLen = rawLen;
  if (mz_uncompress(body.data(), &outLen, file.data() + at, cLen) != MZ_OK || outLen != rawLen ||
      static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, body.data(), body.size())) != crc) {
    err = "body damaged (CRC or deflate)";
    return Problem::Damaged;
  }
  if (!verifyLayout(body, err))
    return Problem::Damaged;
  return Problem::None;
}

} // namespace ps1::savestate
