// Late input polling: when to drain host events, and how stale they are at the
// pad latch (runtime/input/late_poll.h).
#include <runtime/input/late_poll.h>

#include <algorithm>

namespace ps1::input {

int64_t latePollWaitNs(int64_t nowNs, int64_t lastVBlankNs, int64_t periodNs, int64_t leadNs,
                       int64_t horizonNs, int64_t limitNs) {
  if (lastVBlankNs <= 0 || periodNs <= 0 || nowNs < lastVBlankNs)
    return 0;
  // The first predicted VBlank at or after now (never the one just run).
  const int64_t n = (nowNs - lastVBlankNs + periodNs - 1) / periodNs;
  const int64_t latch = lastVBlankNs + (n == 0 ? 1 : n) * periodNs;
  int64_t target = latch - leadNs;
  if (target <= nowNs)
    return 0;
  if (target - nowNs > horizonNs)
    return 0;
  if (limitNs > 0 && target > limitNs)
    target = limitNs;
  return target > nowNs ? target - nowNs : 0;
}

bool latePollAllowed(bool locked, double speed, bool presenterOk) {
  return locked && speed == 1.0 && presenterOk;
}

void PollProbe::noteLatch(int64_t ns) {
  const int64_t prevLatch = prevLatch_;
  prevLatch_ = ns;
  const int64_t last = last_.load(std::memory_order_acquire);
  ns = std::max(ns, last); // a drain noted after this latch's timestamp was taken
  const int64_t period = ns - prevLatch;
  if (prevLatch <= 0 || last <= 0 || period <= 0 || period > 100'000'000)
    return; // the first latch, or a pause (a menu), not a frame
  const double P = static_cast<double>(period) / 1e6;
  // The frame's last drain, after the previous latch (none: every press misses).
  const double a =
      last > prevLatch ? std::min(P, static_cast<double>(last - prevLatch) / 1e6) : 0.0;
  const double expected = (a * (P - a / 2) + (P - a) * (P + (P - a) / 2)) / P;
  std::lock_guard<std::mutex> lk(mu_);
  if (samples_.size() >= 1024) // keep the newest
    samples_.erase(samples_.begin());
  samples_.push_back({static_cast<double>(ns - last) / 1e6, expected, 2 * P - a});
}

std::vector<PollProbe::Sample> PollProbe::take() {
  std::lock_guard<std::mutex> lk(mu_);
  std::vector<Sample> out;
  out.swap(samples_);
  return out;
}

} // namespace ps1::input
