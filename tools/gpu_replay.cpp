// Replays a GPU input recording (PS1_GPU_RECORD=<file>.gpurec, see gpu.h)
// through ps1::gpu::GPU and prints one VRAM hash per recorded VBlank, then
// the final one. Build it against two versions of the GPU and diff the
// outputs to show a change leaves the rasteriser's output bit for bit the
// same on the game's real command stream (a game run never repeats a frame
// exactly). A recording holds the game's textures and screens: it is game
// data, kept out of git by *.gpurec in .gitignore and by its magic bytes in
// tools/guard_game_data.py. Keep it outside the repository.
//
// Build (MSYS2 MinGW shell, from the repository root):
//   R=ps1recomp/ps1Runtime
//   g++ -O2 -std=c++20 -DFMT_HEADER_ONLY -DGPU_REPLAY_OPTIONS -I$R/include
//       -Ips1recomp/third_party/fmt/include -Ips1recomp/third_party/toml11/include
//       tools/gpu_replay.cpp $R/src/gpu/{gpu,vram_dump,screen_filter,display_layout,osd}.cpp
//       $R/src/metrics.cpp -o gpu_replay.exe
// For an older GPU, put that version's gpu.cpp and include/runtime/gpu/gpu.h
// in a directory, pass it first with -I, compile its gpu.cpp instead of the
// $R/src/gpu files, and leave out -DGPU_REPLAY_OPTIONS.
// Run: gpu_replay <recording> [options]   (a recording cut off mid-record is
// fine). Options (the current GPU only, built with -DGPU_REPLAY_OPTIONS):
//   --true-color, --dither auto|on|off   the colour options (gpu.h)
//   --shot <vblank> <out.ppm>            write what the display shows then
//   --internal-res <n>                   the shadow raster at n x (2..4)
//   --hires-hash                         per VBlank, also a hash of the
//                                        live N x display picture
//   --hires-shot <vblank> <out.ppm>      write that N x picture then
//   --snapshot-hash                      per VBlank, also a hash of the
//                                        VBlank snapshot's N x frame (the
//                                        presenters' path)
//   --shadow-thread K                    the shadow pass on K workers (0: the inline
//                                        pass; default: as the game, see gpu.h);
//                                        the hashes must not change
// Shots of one recording with different options show the very same frame.
// The replay's wall time goes to stderr at the end (a benchmark of the
// rasterizer on the game's real command stream).
//
// Format: the magic "PS1GPUREC1", then records of a tag byte and its data:
// 'P' GP0 word, 'Q' GP1 word (u32 each), 'R' a GPUREAD read, 'W'
// writeVramWords (i32 x, y, w, h, then w*h u16), 'L' loadVram (1 MB), 'V' a
// VBlank.
#include "runtime/gpu/gpu.h"
#ifdef GPU_REPLAY_OPTIONS
#include "runtime/gpu/screen_filter.h"
#include "runtime/gpu/vram_dump.h"
#endif

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using ps1::gpu::GPU;

static uint64_t vramHash(const GPU &gpu) {
  const auto *p = reinterpret_cast<const uint8_t *>(gpu.getVRAM());
  uint64_t h = 0x9E3779B97F4A7C15ull;
  for (size_t i = 0; i < GPU::VRAM_WIDTH * GPU::VRAM_HEIGHT * 2; i += 8) {
    uint64_t w;
    std::memcpy(&w, p + i, 8);
    h = (h ^ w) * 0x100000001B3ull + (h >> 29);
  }
  return h;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: gpu_replay <recording> [options]\n");
    return 2;
  }
  std::FILE *f = std::fopen(argv[1], "rb");
  if (!f) {
    std::fprintf(stderr, "cannot open %s\n", argv[1]);
    return 2;
  }
  std::setvbuf(f, nullptr, _IOFBF, 1 << 22);
  // gpu.h's kGpuRecordMagic (spelled out: older gpu.h versions lack it).
  static const char kMagic[] = "PS1GPUREC1";
  char magic[sizeof(kMagic) - 1];
  if (std::fread(magic, 1, sizeof(magic), f) != sizeof(magic) ||
      std::memcmp(magic, kMagic, sizeof(magic)) != 0) {
    std::fprintf(stderr, "%s is not a GPU recording\n", argv[1]);
    return 2;
  }
  static GPU gpu;
  std::map<uint64_t, std::string> shots, hiShots;
  bool hiHash = false, snapHash = false;
  int internalRes = 0;
  for (int i = 2; i < argc; ++i) {
    const std::string a = argv[i];
#ifdef GPU_REPLAY_OPTIONS
    if (a == "--internal-res" && i + 1 < argc) {
      internalRes = std::atoi(argv[++i]); // after the options (--shadow-thread comes first)
      continue;
    }
    if (a == "--hires-hash") {
      hiHash = true;
      continue;
    }
    if (a == "--snapshot-hash") {
      snapHash = true;
      continue;
    }
    if (a == "--shadow-thread" && i + 1 < argc) {
      gpu.setShadowThreads(std::atoi(argv[++i]));
      continue;
    }
    if (a == "--hires-shot" && i + 2 < argc) {
      hiShots[std::strtoull(argv[i + 1], nullptr, 10)] = argv[i + 2];
      i += 2;
      continue;
    }
    if (a == "--true-color") {
      gpu.setTrueColor(true);
      continue;
    }
    ps1::gpu::DitherMode m;
    if (a == "--dither" && i + 1 < argc && ps1::gpu::parseDitherMode(argv[i + 1], m)) {
      gpu.setDither(m);
      ++i;
      continue;
    }
    if (a == "--shot" && i + 2 < argc) {
      shots[std::strtoull(argv[i + 1], nullptr, 10)] = argv[i + 2];
      i += 2;
      continue;
    }
#endif
    std::fprintf(stderr, "unknown option %s\n", a.c_str());
    return 2;
  }
  if (internalRes)
    gpu.setInternalRes(internalRes);
  uint64_t frames = 0, gp0 = 0;
  std::vector<uint8_t> buf, rgb;
  const auto t0 = std::chrono::steady_clock::now();
  auto read = [&](void *p, size_t n) { return std::fread(p, 1, n, f) == n; };
  for (int tag; (tag = std::fgetc(f)) != EOF;) {
    uint32_t w = 0;
    if (tag == 'P') {
      if (!read(&w, 4))
        break;
      gpu.writeGP0(w);
      ++gp0;
    } else if (tag == 'Q') {
      if (!read(&w, 4))
        break;
      gpu.writeGP1(w);
    } else if (tag == 'R') {
      gpu.readGPUREAD();
    } else if (tag == 'W') {
      int32_t r[4];
      if (!read(r, sizeof(r)) || r[2] <= 0 || r[3] <= 0)
        break;
      buf.resize(static_cast<size_t>(r[2]) * r[3] * 2);
      if (!read(buf.data(), buf.size()))
        break;
      gpu.writeVramWords(r[0], r[1], r[2], r[3], reinterpret_cast<const uint16_t *>(buf.data()));
    } else if (tag == 'L') {
      buf.resize(GPU::VRAM_WIDTH * GPU::VRAM_HEIGHT * 2);
      if (!read(buf.data(), buf.size()))
        break;
      gpu.loadVram(buf.data());
    } else if (tag == 'V') {
      std::printf("vblank %" PRIu64 " %016" PRIx64 "\n", ++frames, vramHash(gpu));
#ifdef GPU_REPLAY_OPTIONS
      if (auto s = shots.find(frames); s != shots.end()) {
        gpu.snapshotDisplayBuffer();
        if (!ps1::gpu::writeDisplaySnapshotPpm(gpu, s->second.c_str()))
          std::fprintf(stderr, "cannot write %s\n", s->second.c_str());
      }
      if (snapHash) {
        gpu.snapshotDisplayBuffer();
        uint32_t sw = 0, sh = 0;
        if (gpu.copyHiResSnapshot(rgb, sw, sh)) {
          uint64_t h = 0x9E3779B97F4A7C15ull;
          for (uint8_t b : rgb)
            h = (h ^ b) * 0x100000001B3ull;
          std::printf("snap %" PRIu64 " %ux%u %016" PRIx64 "\n", frames, sw, sh, h);
        }
      }
      const auto hs = hiShots.find(frames);
      uint32_t hw = 0, hh = 0;
      if ((hiHash || hs != hiShots.end()) && gpu.composeHiResDisplay(rgb, hw, hh)) {
        if (hiHash) {
          uint64_t h = 0x9E3779B97F4A7C15ull;
          for (uint8_t b : rgb)
            h = (h ^ b) * 0x100000001B3ull;
          std::printf("hires %" PRIu64 " %ux%u %016" PRIx64 "\n", frames, hw, hh, h);
        }
        if (hs != hiShots.end()) {
          if (std::FILE *o = std::fopen(hs->second.c_str(), "wb")) {
            std::fprintf(o, "P6\n%u %u\n255\n", hw, hh);
            std::fwrite(rgb.data(), 1, rgb.size(), o);
            std::fclose(o);
          }
        }
      }
#endif
    } else {
      std::fprintf(stderr, "bad tag 0x%02X\n", tag);
      return 1;
    }
  }
  std::fprintf(stderr, "replay: %.3f s\n",
               std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  std::printf("end: %" PRIu64 " vblanks, %" PRIu64 " GP0 words, %016" PRIx64 "\n", frames, gp0,
              vramHash(gpu));
  return 0;
}
