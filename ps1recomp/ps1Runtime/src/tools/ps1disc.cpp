// ps1disc: inspect, verify and convert PlayStation disc images in any
// format the runtime reads.
//
//   ps1disc info    <image>                 format, tracks, warnings, serial
//   ps1disc verify  <image> [--db f.toml]   hash + EDC check, compare to dumps
//   ps1disc ls      <image>                 ISO 9660 files (LBA, sectors)
//   ps1disc convert <image> <out.bin>       raw 2352-byte BIN + CUE
//   ps1disc convert <image> <out.bin.ecm>   ECM (whole disc)
//   ps1disc filehashes <image>              [files.<serial>] TOML table
//
// Exit status: 0 ok / verified good, 1 bad dump or unknown release,
// 2 wrong disc or unplayable image, 3 can't open, 4 usage.

#include "runtime/cdrom/disc_image.h"
#include "runtime/cdrom/disc_verify.h"

#include <cstdio>
#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace ps1::cdrom;

namespace {

int usage() {
  std::fputs("usage: ps1disc info|verify|ls|convert|filehashes <image> [args]\n"
             "  verify  [--db known_dumps.toml]\n"
             "  convert <out.bin>   (also writes <out>.cue), or <out.bin.ecm>\n",
             stderr);
  return 4;
}

std::unique_ptr<DiscImage> openOrDie(const std::string &path) {
  std::string err;
  auto img = DiscImage::open(detail::utf8Path(path), &err);
  if (!img) {
    fmt::print(stderr, "error: {}\n", err);
    return img;
  }
  // An ECM image is sized in the background; damage shows up here.
  img->getTotalSectors();
  if (const std::string damage = img->error(); !damage.empty()) {
    fmt::print(stderr, "error: {}\n", damage);
    return nullptr;
  }
  return img;
}

const char *kindName(TrackKind k) {
  return k == TrackKind::Audio ? "AUDIO" : k == TrackKind::Mode1 ? "MODE1" : "MODE2";
}

std::string msf(uint32_t frames) {
  return fmt::format("{:02}:{:02}:{:02}", frames / 4500, frames / 75 % 60, frames % 75);
}

int cmdInfo(DiscImage &img) {
  fmt::print("format:   {}\n", img.format());
  fmt::print("files:   ");
  for (const auto &f : img.files())
    fmt::print(" {}", f);
  fmt::print("\nsectors:  {}{}\n", img.getTotalSectors(),
             img.hasSubchannel() ? " (with subchannel)" : "");
  for (const auto &t : img.tracks())
    fmt::print("track {:02}: {} start {} pregap {} length {} ({})\n", t.number,
               kindName(t.kind), t.start, t.pregap, t.length, t.file);
  for (const auto &w : img.warnings())
    fmt::print("warning:  {}\n", w);
  const auto id = identify(img);
  if (id.filesystem)
    fmt::print("boot:     {} (serial {})\n", id.bootPath.empty() ? "-" : id.bootPath,
               id.serial.empty() ? "-" : id.serial);
  else
    fmt::print("boot:     no ISO 9660 file system\n");
  return 0;
}

int cmdVerify(DiscImage &img, const std::string &path, const std::string &dbPath) {
  DumpDb db;
  if (!dbPath.empty()) {
    std::string err;
    auto loaded = DumpDb::load(dbPath, &err);
    if (!loaded) {
      fmt::print(stderr, "error: {}\n", err);
      return 3;
    }
    db = std::move(*loaded);
  }
  VerifyOptions opt;
  opt.sidecarSubchannel = hasSubchannelSidecar(detail::utf8Path(path));
  opt.progress = [](uint32_t done, uint32_t total) {
    std::fprintf(stderr, "\r%3u%%", unsigned(uint64_t(done) * 100 / (total ? total : 1)));
    return true;
  };
  const auto r = verifyDisc(img, db, opt);
  std::fprintf(stderr, "\r     \r");
  fmt::print("format:  {}\n", img.format());
  if (!r.id.serial.empty())
    fmt::print("serial:  {}\n", r.id.serial);
  if (!r.sha1.empty())
    fmt::print("track 1: {} sectors, CRC-32 {:08x}, SHA-1 {}\n", r.sectors, r.crc32, r.sha1);
  fmt::print("result:  {}: {}\n", verdictName(r.verdict), r.summary);
  for (const auto &d : r.details)
    fmt::print("         {}\n", d);
  switch (r.verdict) {
  case Verdict::Good: return 0;
  case Verdict::BadDump:
  case Verdict::UnknownRelease: return 1;
  default: return 2;
  }
}

int cmdLs(DiscImage &img) {
  for (const auto &f : listFiles(img))
    fmt::print("{:8} {:7} {}\n", f.lba, f.sectors, f.path);
  return 0;
}

int cmdConvert(DiscImage &img, const std::string &out) {
  const fs::path binPath = detail::utf8Path(out);
  if (detail::lower(binPath.extension().string()) == ".ecm") {
    std::ofstream ecm(binPath, std::ios::binary);
    uint32_t missing = 0;
    if (!ecm || !writeEcm(img, ecm, &missing)) {
      fmt::print(stderr, "error: can't write {}\n", out);
      return 3;
    }
    fmt::print("wrote {} ({} sectors)\n", binPath.string(), img.getTotalSectors());
    return missing ? 1 : 0;
  }
  std::ofstream bin(binPath, std::ios::binary);
  if (!bin) {
    fmt::print(stderr, "error: can't write {}\n", out);
    return 3;
  }
  const uint32_t n = img.getTotalSectors();
  uint32_t missing = 0;
  for (uint32_t lba = 0; lba < n; ++lba) {
    auto s = img.readSector(lba);
    Sector zero{};
    if (!s)
      ++missing;
    bin.write(reinterpret_cast<const char *>(s ? s->raw : zero.raw), 2352);
    if ((lba & 0x3FFF) == 0)
      std::fprintf(stderr, "\r%3u%%", unsigned(uint64_t(lba) * 100 / (n ? n : 1)));
  }
  std::fprintf(stderr, "\r     \r");
  fs::path cuePath = binPath;
  cuePath.replace_extension(".cue");
  std::ofstream cue(cuePath);
  cue << "FILE \"" << binPath.filename().string() << "\" BINARY\n";
  for (const auto &t : img.tracks()) {
    cue << fmt::format("  TRACK {:02} {}\n", t.number,
                       t.kind == TrackKind::Audio   ? "AUDIO"
                       : t.kind == TrackKind::Mode1 ? "MODE1/2352"
                                                    : "MODE2/2352");
    if (t.pregap && t.start >= t.pregap)
      cue << "    INDEX 00 " << msf(t.start - t.pregap) << "\n";
    cue << "    INDEX 01 " << msf(t.start) << "\n";
  }
  fmt::print("wrote {} ({} sectors) and {}\n", binPath.string(), n, cuePath.string());
  if (missing) {
    fmt::print(stderr, "warning: {} sectors could not be read and were written as zeros\n",
               missing);
    return 1;
  }
  return 0;
}

int cmdFileHashes(DiscImage &img) {
  DumpDb empty;
  VerifyOptions opt;
  opt.wantFileCrcs = true;
  const auto r = verifyDisc(img, empty, opt);
  if (r.id.serial.empty()) {
    fmt::print(stderr, "error: {}\n", r.summary);
    return 2;
  }
  fmt::print("# {} sectors, CRC-32 {:08x}, SHA-1 {}\n", r.sectors, r.crc32, r.sha1);
  fmt::print("[files.{}]\n", r.id.serial);
  for (const auto &[path, crc] : r.fileCrcs)
    fmt::print("\"{}\" = \"{:08x}\"\n", path, crc);
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 3)
    return usage();
  const std::string cmd = argv[1];
  const std::string path = argv[2];
  auto img = openOrDie(path);
  if (!img)
    return 3;
  if (cmd == "info")
    return cmdInfo(*img);
  if (cmd == "verify") {
    std::string db;
    for (int i = 3; i + 1 < argc; ++i)
      if (std::strcmp(argv[i], "--db") == 0)
        db = argv[i + 1];
    return cmdVerify(*img, path, db);
  }
  if (cmd == "ls")
    return cmdLs(*img);
  if (cmd == "convert" && argc >= 4)
    return cmdConvert(*img, argv[3]);
  if (cmd == "filehashes")
    return cmdFileHashes(*img);
  return usage();
}
