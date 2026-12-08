#include "runtime/input/rumble.h"

#include <chrono>

namespace ps1::input {

uint64_t rumbleNowMs() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}

RumbleLevels decodeRumble(uint8_t small, uint8_t large, bool enabled, int strengthPercent) {
  RumbleLevels out;
  if (!enabled)
    return out;
  const int pct = strengthPercent < 0 ? 0 : strengthPercent > 100 ? 100 : strengthPercent;
  const uint32_t high = rumbleSmallOn(small) ? 0xFFFFu : 0u;
  const uint32_t low = static_cast<uint32_t>(large) * 257u;
  out.high = static_cast<uint16_t>(high * static_cast<uint32_t>(pct) / 100u);
  out.low = static_cast<uint16_t>(low * static_cast<uint32_t>(pct) / 100u);
  return out;
}

void RumbleState::setMotors(uint8_t small, uint8_t large, uint64_t nowMs) {
  packed_.store((static_cast<uint64_t>(small) << 8) | large, std::memory_order_relaxed);
  stampMs_.store(nowMs, std::memory_order_relaxed);
}

RumbleLevels RumbleState::levels(uint64_t nowMs) const {
  const uint64_t stamp = stampMs_.load(std::memory_order_relaxed);
  if (nowMs >= stamp && nowMs - stamp > kTimeoutMs)
    return {};
  return decodeRumble(small(), large(), enabled(), strength());
}

} // namespace ps1::input
