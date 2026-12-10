// PS1_PROFILE=1: a per-frame host-time breakdown (see docs/notes/performance.md).
//
// Stages are timed with a Scope (RAII) at the call sites; the game thread's
// onVBlank() closes a frame, takes each stage's time since the last one, and
// every PS1_PROFILE_SECS (default 5) logs one line with avg / p95 / max ms per
// stage and the share of the 16.67 ms guest frame. Off, a Scope is one test of
// a cached bool: no clock is read.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace ps1::prof {

enum Stage : int {
  Gpu,      // game thread: GP0 command execution (rasterising at 1x, incl. Shadow)
  Shadow,   // the N x shadow pass (filled by onVBlank from the GPU's counter); with the
            // shadow worker it is the worker's time, not part of Gpu
  ShadowWait, // game thread: blocked on the shadow worker (a full queue, a snapshot or join)
  Mdec,     // game thread: MDEC command / slice decode
  Snapshot, // game thread: display-buffer snapshot at VBlank
  Idle,     // game thread: sleeping for the next VBlank (real-time pacing)
  Spu,      // audio thread (or game thread in lockstep): generateSamples
  Present,  // main thread: renderFrame (compose, upload, draw, swap)
  Cd,       // game thread: disc image sector reads (VirtualFs::readSector: raw/ECM/CHD decode)
  ModelScan, // game thread: model RAM scans and rechecks (SHP/WEP/MPD key matching; inside Gpu)
  kStageCount
};

// Set once at startup (init) before any thread starts; read everywhere.
inline bool g_on = false;
inline bool on() { return g_on; }
void init(); // reads PS1_PROFILE / PS1_PROFILE_SECS

extern std::atomic<uint64_t> g_ns[kStageCount];
extern thread_local int t_depth[kStageCount];

// Times a stage; nested scopes of the same stage on one thread count once.
class Scope {
public:
  explicit Scope(Stage s) : s_(s) {
    if (g_on) {
      outer_ = t_depth[s]++ == 0;
      if (outer_)
        t0_ = now();
    }
  }
  ~Scope() {
    if (!g_on)
      return;
    --t_depth[s_];
    if (outer_)
      g_ns[s_].fetch_add(static_cast<uint64_t>(now() - t0_), std::memory_order_relaxed);
  }
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;

private:
  static int64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
  Stage s_;
  bool outer_ = false;
  int64_t t0_ = 0;
};

// Game thread, once per VBlank. `shadowNsTotal` is the running total of the
// N x shadow pass (a monotonic counter); `internalRes` is printed in the header.
void onVBlank(uint32_t vblank, uint64_t shadowNsTotal, int internalRes);

} // namespace ps1::prof
