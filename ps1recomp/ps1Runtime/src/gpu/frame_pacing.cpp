// ps1Runtime -- display-paced presentation; see runtime/gpu/frame_pacing.h.

#include "runtime/gpu/frame_pacing.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace ps1::gpu {

const char *bfiModeName(BfiMode m) {
  switch (m) {
  case BfiMode::Full: return "full";
  case BfiMode::Beam: return "beam";
  default: return "off";
  }
}

bool parseBfiMode(std::string_view s, BfiMode &out) {
  std::string l(s);
  for (char &c : l)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (l == "off" || l == "none" || l == "false")
    out = BfiMode::Off;
  else if (l == "full" || l == "full_frame" || l == "on" || l == "true")
    out = BfiMode::Full;
  else if (l == "beam" || l == "beam_simulation" || l == "rolling")
    out = BfiMode::Beam;
  else
    return false;
  return true;
}

int refreshMultiple(double hz) {
  if (!(hz > 0))
    return 0;
  const int k = static_cast<int>(std::lround(hz / 60.0));
  if (k < 1)
    return 0;
  return std::fabs(hz - 60.0 * k) <= 0.005 * 60.0 * k ? k : 0;
}

double refreshFromSdl(int sdlRate) {
  if (sdlRate <= 0)
    return 0;
  // SDL2 rounds 59.94 (and 119.88, ...) down to a whole Hz: one below a
  // multiple of 60 is the NTSC-style 1000/1001 rate.
  if ((sdlRate + 1) % 60 == 0)
    return (sdlRate + 1) * 1000.0 / 1001.0;
  return sdlRate;
}

bool bfiUsable(BfiMode m, int k, bool classic, bool vrr) {
  if (m == BfiMode::Off)
    return true;
  if (vrr || k <= 0)
    return false;
  if (m == BfiMode::Full)
    return k >= 2 || (k == 1 && classic);
  return k >= 2; // Beam: at least two sub-frames per sweep
}

int litPerSlot(int k, int litAt240) {
  if (k == 4)
    return std::clamp(litAt240, 1, 2);
  return 1;
}

void Cadence::configure(const PacingOptions &o, int k, bool bfiOn) {
  const int kk = std::max(k, 1);
  const bool on = bfiOn && o.bfi != BfiMode::Off && k > 0;
  if (o.bfi != opt_.bfi || o.classic != opt_.classic || o.litAt240 != opt_.litAt240 ||
      o.boost != opt_.boost || kk != k_ || on != bfiOn_)
    started_ = false;
  opt_ = o;
  k_ = kk;
  bfiOn_ = on;
}

RefreshPlan Cadence::next(uint32_t elapsed, uint32_t vblank, bool flipped) {
  bool boundary = false;
  uint64_t slotsAdvanced = 0;
  if (!started_) {
    started_ = true;
    refresh_ = 0;
    slot_ = 0;
    boundary = true;
    slotsAdvanced = 1;
    mismatches_ = 0;
    skipAccept_ = 0;
    haveShown_ = false;
  } else {
    const uint64_t before = refresh_ / k_;
    refresh_ += std::max<uint32_t>(elapsed, 1);
    slotsAdvanced = refresh_ / k_ - before;
    boundary = slotsAdvanced > 0;
  }
  slot_ = refresh_ / k_;
  const int phase = static_cast<int>(refresh_ % k_);

  RefreshPlan p;
  p.refresh = refresh_;
  p.slot = slot_;
  p.newPicture = false;
  if (boundary) {
    bool take = true;
    if (opt_.classic) {
      bool accept = static_cast<int>(slot_ & 1) == acceptParity_;
      if (flipped) {
        if (accept)
          mismatches_ = 0;
        else
          ++mismatches_;
      }
      if (!accept && mismatches_ >= 3) {
        // The game's pictures now change on the other parity: move the
        // pairing to it. The picture on show holds one period longer (3)
        // rather than the next showing for 1.
        acceptParity_ = static_cast<int>(slot_ & 1);
        mismatches_ = 0;
        ++realigns_;
        skipAccept_ = 1;
      }
      accept = static_cast<int>(slot_ & 1) == acceptParity_;
      // A skipped accept slot (re-aligning) holds the picture lit, so the
      // pause is lit, lit, black rather than a double-length black gap.
      slotLit_ = accept;
      if (accept && skipAccept_ > 0) {
        --skipAccept_;
        accept = false;
      }
      take = accept;
    }
    const bool fresh = !haveShown_ || vblank != shownV_;
    p.newPicture = take && fresh;
    if (p.newPicture) {
      shownV_ = vblank;
      haveShown_ = true;
    }
    prevSlotSame_ = !p.newPicture;
    slotNew_ = p.newPicture;
  }
  p.vblank = shownV_;
  p.lit = true;
  if (bfiOn_) {
    const float boost = 1.0f + static_cast<float>(std::clamp(opt_.boost, 0, 100)) / 100.0f;
    p.gain = boost;
    if (opt_.bfi == BfiMode::Full) {
      p.lit = opt_.classic ? slotLit_ : phase < litPerSlot(k_, opt_.litAt240);
    } else if (opt_.bfi == BfiMode::Beam) {
      p.beam = true;
      p.beamPhase = phase;
      p.beamFrames = k_;
      p.beamPrevSame = prevSlotSame_;
    }
  }
  return p;
}

void RefreshClock::reset(int64_t nominalNs) {
  period_ = static_cast<double>(nominalNs > 0 ? nominalNs : 16666667);
  nominal_ = period_;
  offRun_ = 0;
  started_ = false;
  misses_ = 0;
  window_ = unsteady_ = 0;
  lastFraction_ = 0;
}

uint32_t RefreshClock::tick(int64_t t) {
  const double tt = static_cast<double>(t);
  if (!started_) {
    started_ = true;
    phase_ = tt;
    return 1;
  }
  const double d = tt - phase_;
  const double n = std::round(d / period_);
  if (n < 1)
    return 0;
  const double err = d - n * period_;
  // Wake-ups jitter by a few ms behind a compositor: only a large or
  // persistent error moves the grid; small ones are averaged out.
  const bool off = std::fabs(err) > std::max(period_ / 3, 3.0e6);
  ++window_;
  unsteady_ += off ? 1 : 0;
  if (window_ >= 240) {
    lastFraction_ = static_cast<double>(unsteady_) / window_;
    window_ = unsteady_ = 0;
  }
  if (off && ++offRun_ >= 8) {
    phase_ = tt; // the grid moved: re-seed on the wake-up itself
    offRun_ = 0;
  } else {
    if (!off)
      offRun_ = 0;
    phase_ += n * period_ + err * 0.02;
    period_ = std::clamp(period_ + err * 0.002 / n, nominal_ * 0.97, nominal_ * 1.03);
  }
  if (n > 1)
    misses_ += static_cast<uint64_t>(n) - 1;
  return static_cast<uint32_t>(std::min(n, 1000.0));
}

double RefreshClock::unsteadyFraction() const { return lastFraction_; }

PacingShared &pacingShared() {
  static PacingShared s;
  return s;
}

int64_t phaseLockAdjustNs(int64_t nextNs, int64_t periodNs, int64_t slotStartNs,
                          int64_t slotPeriodNs, int64_t leadNs) {
  if (slotPeriodNs <= 0 || periodNs <= 0)
    return 0;
  const int64_t target = slotStartNs - leadNs;
  int64_t e = (nextNs - target) % slotPeriodNs;
  if (e < 0)
    e += slotPeriodNs;
  if (e > slotPeriodNs / 2)
    e -= slotPeriodNs; // (-P/2, P/2]: > 0 means the VBlank comes late
  const int64_t bound = periodNs / 400;
  return std::clamp<int64_t>(-e / 8, -bound, bound);
}

namespace {
constexpr int kTimes = 64;
std::atomic<int64_t> g_vbTime[kTimes];
std::atomic<uint32_t> g_vbTag[kTimes];
} // namespace

void noteVBlankTime(uint32_t vblank, int64_t ns) {
  const int i = static_cast<int>(vblank % kTimes);
  g_vbTime[i].store(ns, std::memory_order_relaxed);
  g_vbTag[i].store(vblank, std::memory_order_release);
}

int64_t vblankTime(uint32_t vblank) {
  const int i = static_cast<int>(vblank % kTimes);
  if (g_vbTag[i].load(std::memory_order_acquire) != vblank)
    return 0;
  return g_vbTime[i].load(std::memory_order_relaxed);
}

bool shotBeam(int &phase, int &frames) {
  static const std::pair<int, int> v = [] {
    const char *e = std::getenv("PS1_SHOT_BEAM");
    int p = 0, f = 0;
    if (!e || std::sscanf(e, "%d/%d", &p, &f) != 2 || f < 2 || p < 0 || p >= f)
      return std::pair<int, int>{0, 0};
    return std::pair<int, int>{p, f};
  }();
  phase = v.first;
  frames = v.second;
  return frames >= 2;
}

int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

int snapFrameCap(int v) {
  for (int c : kFrameCaps)
    if (c == v)
      return v;
  return 0;
}

double effectiveFrameCap(int cap, double displayHz) {
  cap = snapFrameCap(cap);
  if (cap == 0)
    return 0;
  double c = cap;
  if (displayHz > 1.0 && displayHz < c)
    c = displayHz;
  return c;
}

void FrameLimiter::configure(double capHz) {
  if (capHz == capHz_)
    return;
  capHz_ = capHz > 0 ? capHz : 0;
  periodNs_ = capHz_ > 0 ? static_cast<int64_t>(1e9 / capHz_) : 0;
  slackNs_ = periodNs_ / 4;
  started_ = false;
}

bool FrameLimiter::admit(int64_t nowNs) {
  if (capHz_ <= 0)
    return true;
  if (!started_) {
    started_ = true;
    nextNs_ = nowNs + periodNs_;
    ++presents_;
    return true;
  }
  if (nowNs < nextNs_ - slackNs_)
    return false;
  nextNs_ += periodNs_;
  if (nextNs_ + 2 * periodNs_ <= nowNs) // behind by 3+ periods: re-sync, no long catch-up burst
    nextNs_ = nowNs + periodNs_;
  ++presents_;
  return true;
}

} // namespace ps1::gpu
