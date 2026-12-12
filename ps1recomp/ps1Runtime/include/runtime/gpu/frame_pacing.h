#pragma once

// ps1Runtime -- display-paced presentation: black frame insertion (BFI),
// Classic Framerate and the latency probe (ROADMAP "Black frame insertion",
// "Classic Framerate", "Low latency").
//
// With both settings off the host presents each new guest frame as soon as
// it exists, unpaced (mailbox / swap interval 0), exactly as before. With
// either on it presents once per display refresh (FIFO / swap interval 1,
// one frame queued at most) and a Cadence decides, for each refresh, which
// picture it shows and whether it is lit or black:
//
//   - The display's refreshes are grouped into 60 Hz periods ("slots") of k
//     refreshes, k = refresh / 60 (the display must be a whole multiple of
//     60 Hz, within 0.5%). The guest's VBlank pump is phase-locked to the
//     slots (pacingShared()), so each slot starts with exactly one new guest
//     VBlank.
//   - Full frame BFI: the first refreshes of a slot are lit, the rest black
//     (120 Hz 1+1, 180 Hz 1+2, 240 Hz 1+3 or 2+2 by the ratio setting).
//   - Classic Framerate: a new picture is taken only every other slot (30
//     fps), the pairing aligned to the game's own picture changes (the
//     display start moving), so each picture shows for exactly two 60 Hz
//     periods. With Full frame BFI the 2k refreshes split evenly: k lit, k
//     black (60 Hz 1+1, 120 Hz 2+2, 240 Hz 4+4); the ratio setting is
//     ignored.
//   - Beam simulation: every refresh is drawn by the rolling-scan shader
//     (Blur Busters / Timothy Lottes CRT beam simulator, MIT; see
//     THIRD_PARTY.md) as sub-frame `phase` of k, from the slot's picture and
//     the previous slot's. Needs k >= 2.
//
// Pure logic (no SDL, no GPU): unit-tested in test_frame_pacing.cpp.

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace ps1::gpu {

enum class BfiMode { Off = 0, Full = 1, Beam = 2, Count };

const char *bfiModeName(BfiMode m); // "off", "full", "beam"
bool parseBfiMode(std::string_view s, BfiMode &out);

/// k when `hz` is within 0.5% of 60 * k (k >= 1), else 0.
int refreshMultiple(double hz);
/// The refresh SDL reports (whole Hz, rounded down: 59 for 59.94) as Hz.
/// 0 (unknown) stays 0.
double refreshFromSdl(int sdlRate);

/// What the player chose (Settings -> Video).
struct PacingOptions {
  BfiMode bfi = BfiMode::Off;
  bool classic = false; // Classic Framerate
  int boost = 0;        // brightness boost, percent (0, 25, 50)
};

/// Whether `m` can run on a display refreshing at k x 60 Hz (k = 0: not a
/// multiple), with or without Classic Framerate. VRR never.
bool bfiUsable(BfiMode m, int k, bool classic, bool vrr);

/// Display pacing is wanted: BFI or Classic Framerate is on. (Off/off keeps
/// the unpaced path, bit for bit.)
inline bool wantsPacing(const PacingOptions &o) { return o.bfi != BfiMode::Off || o.classic; }

/// Full frame BFI, no Classic Framerate: lit refreshes per 60 Hz slot of k.
/// Half of them, lit then black (1:1 at 120 and 240 Hz); 180 Hz can't split
/// evenly and shows 1 lit + 2 black.
int litPerSlot(int k);

/// One display refresh: what to show.
struct RefreshPlan {
  bool newPicture = true; // take the newest guest snapshot (else hold the last)
  bool lit = true;        // false: a black refresh
  bool beam = false;      // draw through the beam simulation
  int beamPhase = 0;      // beam: sub-frame of the slot, 0..beamFrames-1
  int beamFrames = 1;     // beam: refreshes per 60 Hz slot (k)
  bool beamPrevSame = true; // beam: the previous slot showed this same picture
  float gain = 1.0f;      // brightness boost (1 = none)
  uint64_t refresh = 0;   // display refreshes since pacing started
  uint64_t slot = 0;      // 60 Hz slots since pacing started
  uint32_t vblank = 0;    // the guest VBlank of the picture shown
};

/// The per-refresh decisions. Call next() once per display refresh (or, with
/// k == 0, once per new guest VBlank: unpaced Classic Framerate).
class Cadence {
public:
  /// `k`: refreshes per 60 Hz slot (0: unpaced, one call per guest VBlank;
  /// BFI then shows nothing black). `bfiOn`: the BFI mode is usable here
  /// (bfiUsable); otherwise it acts as Off.
  void configure(const PacingOptions &o, int k, bool bfiOn);
  const PacingOptions &options() const { return opt_; }
  int k() const { return k_; }

  /// The next refresh. `elapsed`: display refreshes since the previous call
  /// (1 normally; more after a missed one). `vblank`: the newest guest
  /// snapshot's VBlank; `flipped`: the game moved its display start (showed
  /// a new picture) at that VBlank.
  RefreshPlan next(uint32_t elapsed, uint32_t vblank, bool flipped);

  /// Classic Framerate: the slot parity pictures are taken on (tests).
  int acceptParity() const { return acceptParity_; }
  /// Classic Framerate re-alignments to the game's rhythm so far.
  uint32_t realigns() const { return realigns_; }

private:
  PacingOptions opt_;
  int k_ = 1;
  bool bfiOn_ = false;
  bool started_ = false;
  uint64_t refresh_ = 0; // index of the refresh being planned
  uint64_t slot_ = 0;
  bool slotNew_ = true;      // the current slot took a new picture
  bool slotLit_ = true;      // classic + BFI: this slot is the pair's lit half
  bool prevSlotSame_ = true; // beam: previous slot's picture == this slot's
  uint32_t shownV_ = 0;      // VBlank of the picture on show
  bool haveShown_ = false;
  int acceptParity_ = 0;     // classic: slots with (slot & 1) == this take pictures
  int mismatches_ = 0;       // classic: game flips seen on the other parity, in a row
  int skipAccept_ = 0;       // classic: re-aligning, skip this many accept slots
  uint32_t realigns_ = 0;
};

/// Frame-rate cap (Settings -> Motion "Frame-rate cap", ROADMAP "Frame-rate
/// cap setting"): the most pictures per second the host presents, in the
/// unpaced path only. 0 = "Display" (no cap of its own: the display's rate).
/// Guest timing is untouched: the cap only decides which of the guest's new
/// frames the host shows (always the newest) and when. Today the guest makes
/// at most 60 pictures a second, so a cap of 60 or more changes nothing at
/// normal speed; it bites while fast forwarding, and bounds frame generation
/// later. BFI and Classic Framerate hold the display's rate (paced path) and
/// ignore it.
constexpr int kFrameCaps[] = {0, 60, 90, 120, 144, 240};
constexpr int kFrameCapCount = 6;
/// Snap `v` to a valid cap value (0 for anything else).
int snapFrameCap(int v);
/// The cap in force: `cap` (0 = none) clamped to a known display refresh
/// (`displayHz` 0 = unknown: not clamped). Returns Hz as a double, 0 = none.
double effectiveFrameCap(int cap, double displayHz);

/// The host's present limiter for a cap. admit(now) answers "may a picture
/// be presented now"; when it says no, dueNs() is when it can. Presents ride
/// a grid of the cap's period that re-syncs when the host falls behind, so a
/// cap at the guest's own 60 Hz never drops a frame to jitter: a present up
/// to a quarter period early still passes.
class FrameLimiter {
public:
  /// `capHz` 0: off (admit always true).
  void configure(double capHz);
  double capHz() const { return capHz_; }
  bool admit(int64_t nowNs);
  /// When the next present is allowed (valid after admit() said no).
  int64_t dueNs() const { return nextNs_ - slackNs_; }
  /// Presents admitted since configure().
  uint64_t presents() const { return presents_; }

private:
  double capHz_ = 0;
  int64_t periodNs_ = 0, slackNs_ = 0, nextNs_ = 0;
  bool started_ = false;
  uint64_t presents_ = 0;
};

/// A display-refresh clock fed with the time each refresh began (the
/// presenter's wake-up after the flip): a phase-locked estimate of the
/// period, the refreshes elapsed between wake-ups, and the misses.
class RefreshClock {
public:
  /// `nominalNs`: the expected period (from the display mode).
  void reset(int64_t nominalNs);
  /// A wake-up at `t` (steady ns): returns the refreshes elapsed since the
  /// previous one (1 normally; 0 for a spurious early wake-up).
  uint32_t tick(int64_t t);
  int64_t periodNs() const { return static_cast<int64_t>(period_); }
  /// The estimated time the latest refresh began (smoothed).
  int64_t phaseNs() const { return static_cast<int64_t>(phase_); }
  uint64_t misses() const { return misses_; }
  /// Wake-ups far from the predicted refresh (> 1/3 period and 3 ms): with FIFO
  /// these mean the refresh isn't steady (variable refresh, or the
  /// compositor), counted over the last window.
  double unsteadyFraction() const;

private:
  double period_ = 16666666.7, nominal_ = 16666666.7;
  double phase_ = 0;
  int offRun_ = 0;
  bool started_ = false;
  uint64_t misses_ = 0;
  uint32_t window_ = 0, unsteady_ = 0;
  double lastFraction_ = 0;
};

/// State shared between the presenter thread and the guest's VBlank pump.
struct PacingShared {
  /// The pump locks the guest VBlank to the display's 60 Hz slots.
  std::atomic<bool> lock{false};
  /// Steady-clock ns at which a slot's first refresh began, and the slot
  /// period (k refreshes).
  std::atomic<int64_t> slotStartNs{0};
  std::atomic<int64_t> slotPeriodNs{16666667};
  /// The display: refresh (Hz x 1000), k (0: not a multiple of 60), and
  /// whether its refresh looked variable (VRR) while paced.
  std::atomic<int> refreshMilliHz{0};
  std::atomic<int> multiple{0};
  std::atomic<bool> vrr{false};
  /// PS1_LATENCY=1: the probe runs.
  std::atomic<bool> latency{false};
};
PacingShared &pacingShared();

/// The guest VBlank pump's period correction for the phase lock: `nextNs`
/// is when the next VBlank is scheduled, `periodNs` the guest frame. Returns
/// the period adjustment in ns (bounded: +-0.25% of a frame per VBlank), so
/// that VBlanks land `leadNs` before a slot starts. 0 when not locked.
int64_t phaseLockAdjustNs(int64_t nextNs, int64_t periodNs, int64_t slotStartNs,
                          int64_t slotPeriodNs, int64_t leadNs);

/// The latency probe: the host time of each guest VBlank (when the pad is
/// latched and the display snapshot taken), by VBlank number (the last 64).
void noteVBlankTime(uint32_t vblank, int64_t ns);
int64_t vblankTime(uint32_t vblank); // 0 if not recorded (or overwritten)

/// PS1_SHOT_BEAM=<phase>/<frames> (e.g. 1/2): captures (PS1_SHOT_WINDOW,
/// PS1_SHOT_FILTERS) draw that beam-simulation sub-frame, the previous
/// period's picture taken as the same one. False when unset.
bool shotBeam(int &phase, int &frames);

/// Steady-clock ns now (the clock every timestamp above uses).
int64_t steadyNowNs();

} // namespace ps1::gpu
