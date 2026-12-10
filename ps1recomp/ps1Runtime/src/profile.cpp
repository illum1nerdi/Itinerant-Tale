#include "runtime/profile.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <string>
#include <vector>

namespace ps1::prof {

std::atomic<uint64_t> g_ns[kStageCount];
thread_local int t_depth[kStageCount];

namespace {
using clk = std::chrono::steady_clock;

constexpr double kBudgetMs = 1000.0 / 60.0;
const char *const kNames[kStageCount] = {"gpu", "shadow", "swait", "mdec", "snapshot", "idle", "spu",
                                         "present", "cd", "modelscan"};

struct Window {
  std::vector<double> stage[kStageCount];
  std::vector<double> wall, guest;
  uint64_t last[kStageCount] = {};
  uint64_t lastShadow = 0;
  clk::time_point lastTick{}, windowStart{};
  bool started = false;
  double secs = 5.0;
};
Window g_w;

struct Stat {
  double avg = 0, p95 = 0, max = 0;
};
Stat stats(std::vector<double> &v) {
  Stat s;
  if (v.empty())
    return s;
  double sum = 0;
  for (double x : v)
    sum += x;
  s.avg = sum / static_cast<double>(v.size());
  std::sort(v.begin(), v.end());
  s.p95 = v[std::min(v.size() - 1, static_cast<size_t>(static_cast<double>(v.size()) * 0.95))];
  s.max = v.back();
  return s;
}
} // namespace

void init() {
  const char *e = std::getenv("PS1_PROFILE");
  g_on = e && *e && std::strcmp(e, "0") != 0;
  if (const char *s = std::getenv("PS1_PROFILE_SECS"); s && *s) {
    const double v = std::atof(s);
    if (v > 0)
      g_w.secs = v;
  }
}

void onVBlank(uint32_t vblank, uint64_t shadowNsTotal, int internalRes) {
  if (!g_on)
    return;
  Window &w = g_w;
  const auto now = clk::now();
  if (!w.started) {
    w.started = true;
    w.lastTick = w.windowStart = now;
    for (int i = 0; i < kStageCount; ++i)
      w.last[i] = g_ns[i].load(std::memory_order_relaxed);
    w.lastShadow = shadowNsTotal;
    return;
  }
  const double wall = std::chrono::duration<double, std::milli>(now - w.lastTick).count();
  w.lastTick = now;
  double ms[kStageCount];
  for (int i = 0; i < kStageCount; ++i) {
    if (i == Shadow)
      continue;
    const uint64_t cur = g_ns[i].load(std::memory_order_relaxed);
    ms[i] = static_cast<double>(cur - w.last[i]) / 1e6;
    w.last[i] = cur;
  }
  ms[Shadow] = static_cast<double>(shadowNsTotal - w.lastShadow) / 1e6;
  w.lastShadow = shadowNsTotal;
  // Game-thread time that is not a timed stage: the guest CPU (interpreter)
  // plus the small rest (timers, CD, DMA, input, pad).
  const double guest = std::max(0.0, wall - ms[Gpu] - ms[Mdec] - ms[Snapshot] - ms[Idle] - ms[Cd]);
  w.wall.push_back(wall);
  w.guest.push_back(guest);
  for (int i = 0; i < kStageCount; ++i)
    w.stage[i].push_back(ms[i]);

  if (std::chrono::duration<double>(now - w.windowStart).count() < w.secs)
    return;
  const size_t n = w.wall.size();
  const Stat sw = stats(w.wall), sg = stats(w.guest);
  std::string line =
      fmt::format("[profile] v={} res={}x n={} wall {:.2f}/{:.2f}/{:.2f} (x{:.1f} real time)",
                  vblank, internalRes, n, sw.avg, sw.p95, sw.max,
                  sw.avg > 0 ? kBudgetMs / sw.avg : 0.0);
  line += fmt::format(" | guest {:.2f}/{:.2f}/{:.2f} {:.0f}%", sg.avg, sg.p95, sg.max,
                      100.0 * sg.avg / kBudgetMs);
  for (int i = 0; i < kStageCount; ++i) {
    const Stat s = stats(w.stage[i]);
    line += fmt::format(" | {} {:.2f}/{:.2f}/{:.2f} {:.0f}%", kNames[i], s.avg, s.p95, s.max,
                        100.0 * s.avg / kBudgetMs);
  }
  line += " (ms avg/p95/max, % of 16.67 ms)\n";
  std::fputs(line.c_str(), stderr);
  for (auto &v : w.stage)
    v.clear();
  w.wall.clear();
  w.guest.clear();
  w.windowStart = now;
}

} // namespace ps1::prof
