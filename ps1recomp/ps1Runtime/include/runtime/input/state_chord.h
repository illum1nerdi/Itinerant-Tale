#pragma once
// The save-state pad chords (Select+R1 save, Select+L1 load, Select+Right slot)
// and what the game may see while they are used. Works on SDL controller
// button bit masks (bit n = SDL button n) and an injected millisecond clock,
// so it is testable without a window.
//
//  * A closed chord's buttons stay hidden until all of them are up again.
//  * A chord's lead button (its first: Select) is held back for kLeadMs after
//    it goes down, because the second button follows a moment later; the
//    game would see a few frames of a lone Select otherwise. A lead tapped
//    shorter than that (no chord closed) is given to the game as a short
//    pulse afterwards, so a Select tap still works.

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace ps1::input {

class StateChordGate {
public:
  static constexpr uint64_t kLeadMs = 150;
  static constexpr uint64_t kPulseMs = 80;

  struct Out {
    bool save = false, load = false, slot = false; // rising edges: act once
    uint32_t hidden = 0;                           // SDL buttons to hide from the game
    uint32_t pulse = 0;                            // SDL buttons to show as a short tap
  };

  StateChordGate(std::vector<int> save, std::vector<int> load, std::vector<int> slot)
      : chords_{std::move(save), std::move(load), std::move(slot)} {}

  /// Call on every pad event and once per loop iteration.
  Out update(uint32_t down, uint64_t nowMs) {
    Out out;
    bool closed[3];
    for (int i = 0; i < 3; ++i) {
      closed[i] = held(chords_[i], down);
      if (closed[i])
        for (int b : chords_[i])
          latch_ |= bit(b);
    }
    out.save = closed[0] && !wasClosed_[0];
    out.load = closed[1] && !wasClosed_[1];
    out.slot = closed[2] && !wasClosed_[2];
    for (int i = 0; i < 3; ++i)
      wasClosed_[i] = closed[i];
    const uint32_t wasLatched = latch_; // a chord member let go now was no tap
    if (latch_ && !(down & latch_))
      latch_ = 0;

    uint32_t leads = 0;
    for (const auto &c : chords_)
      if (c.size() >= 2)
        leads |= bit(c[0]);
    for (int b = 0; b < 32; ++b) {
      const uint32_t m = 1u << b;
      if (!(leads & m))
        continue;
      const bool now = (down & m) != 0, was = (prevDown_ & m) != 0;
      if (now && !was)
        since_[b] = nowMs;
      if (now && !(latch_ & m) && nowMs - since_[b] < kLeadMs)
        out.hidden |= m; // maybe the start of a chord
      if (!now && was && !(wasLatched & m) && nowMs - since_[b] < kLeadMs) {
        pulseBits_ |= m;
        pulseUntil_[b] = nowMs + kPulseMs;
      }
    }
    prevDown_ = down;
    out.hidden |= latch_;
    for (int b = 0; b < 32; ++b)
      if ((pulseBits_ >> b) & 1u) {
        if (nowMs < pulseUntil_[b])
          out.pulse |= 1u << b;
        else
          pulseBits_ &= ~(1u << b);
      }
    return out;
  }

private:
  static uint32_t bit(int b) { return b >= 0 && b < 32 ? 1u << b : 0u; }
  static bool held(const std::vector<int> &c, uint32_t down) {
    if (c.empty())
      return false;
    for (int b : c)
      if (!(down & bit(b)))
        return false;
    return true;
  }
  std::array<std::vector<int>, 3> chords_;
  bool wasClosed_[3] = {false, false, false};
  uint32_t latch_ = 0, prevDown_ = 0, pulseBits_ = 0;
  uint64_t since_[32] = {};
  uint64_t pulseUntil_[32] = {};
};

} // namespace ps1::input
