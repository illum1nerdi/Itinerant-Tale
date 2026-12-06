// Replays a GPU input recording (PS1_GPU_RECORD=<file>, see gpu.h) through
// ps1::gpu::GPU and prints one VRAM hash per recorded VBlank, then the final
// one. Build it against two versions of the GPU and diff the outputs to show
// a change leaves the rasteriser's output bit for bit the same on the game's
// real command stream (a game run itself never repeats a frame exactly).
//
// Build (MSYS2 MinGW shell, from the repository root; for an older GPU, put
// that version's gpu.cpp and include/runtime/gpu/gpu.h in a directory and
// pass it first with -I, compiling its gpu.cpp instead):
//   g++ -O2 -std=c++20 -DFMT_HEADER_ONLY -Ips1recomp/ps1Runtime/include
//       -Ips1recomp/third_party/fmt/include tools/gpu_replay.cpp
//       ps1recomp/ps1Runtime/src/gpu/{gpu,vram_dump,osd}.cpp
//       ps1recomp/ps1Runtime/src/metrics.cpp -o gpu_replay.exe
// Run: gpu_replay <recording> [options]   (a recording cut off mid-record is
// fine). Options (the current GPU only; compile with -DGPU_REPLAY_OPTIONS):
//   --true-color, --dither auto|on|off   the colour options (gpu.h)
//   --shot <vblank> <out.ppm>            write what the display shows then
// Shots of one recording with different options show the very same frame.
//
// Record format: a tag byte, then its data: 'P' GP0 word, 'Q' GP1 word (u32
// each), 'R' a GPUREAD read, 'W' writeVramWords (i32 x, y, w, h, then w*h
// u16), 'L' loadVram (1 MB), 'V' a VBlank.
#include "runtime/gpu/gpu.h"
#ifdef GPU_REPLAY_OPTIONS
#include "runtime/gpu/screen_filter.h"
#include "runtime/gpu/vram_dump.h"
#endif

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
  static GPU gpu;
  std::map<uint64_t, std::string> shots;
  for (int i = 2; i < argc; ++i) {
    const std::string a = argv[i];
#ifdef GPU_REPLAY_OPTIONS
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
  uint64_t frames = 0, gp0 = 0;
  std::vector<uint8_t> buf;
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
#endif
    } else {
      std::fprintf(stderr, "bad tag 0x%02X\n", tag);
      return 1;
    }
  }
  std::printf("end: %" PRIu64 " vblanks, %" PRIu64 " GP0 words, %016" PRIx64 "\n", frames, gp0,
              vramHash(gpu));
  return 0;
}
