#pragma once

// ps1Runtime -- DualShock rumble: the game's motor bytes to host motor levels.
//
// A DualShock poll (0x01 0x42 0x00 <small> <large>) carries the two actuator
// bytes after the command. The pad's motors answer to them once the game has
// mapped them (config command 0x4D); the small motor is on/off (bit 0), the
// large one a speed 0-255. This file holds only the pure logic (no SDL): the
// decoding, the player's on/off and strength scale, and the timeout that
// stops the rumble when the game stops polling. main_host.cpp feeds the
// result to SDL_GameControllerRumble.
//
// Written by the game thread (the SIO transfer), read by the host thread.

#include <atomic>
#include <cstdint>

namespace ps1::input {

/// What the host motors should do, in SDL's range (0-65535).
struct RumbleLevels {
  uint16_t low = 0;  ///< Low-frequency (heavy) motor: the large actuator.
  uint16_t high = 0; ///< High-frequency (light) motor: the small actuator.
  bool operator==(const RumbleLevels &o) const { return low == o.low && high == o.high; }
  bool any() const { return low != 0 || high != 0; }
};

/// The small actuator byte: on when bit 0 is set (0x01 on hardware).
constexpr bool rumbleSmallOn(uint8_t small) { return (small & 1) != 0; }

/// Raw bytes to host levels. The small motor is full strength or off; the
/// large motor scales 0-255 to 0-65535. `strengthPercent` is clamped to
/// 0-100. A disabled rumble or a game that switched vibration off yields 0.
RumbleLevels decodeRumble(uint8_t small, uint8_t large, bool enabled, int strengthPercent);

class RumbleState {
public:
  /// A refresh older than this has expired: the game stopped polling.
  static constexpr uint32_t kTimeoutMs = 150;

  /// The game thread: the bytes of one poll, `nowMs` a monotonic clock.
  void setMotors(uint8_t small, uint8_t large, uint64_t nowMs);
  /// The game stopped vibration (the vibration flag is off, or the pad was
  /// not mapped): motors off now.
  void clear() { packed_.store(0, std::memory_order_relaxed); }

  /// The player's settings: settings.toml [controller] rumble / rumble_strength.
  void configure(bool enabled, int strengthPercent) {
    enabled_.store(enabled, std::memory_order_relaxed);
    strength_.store(strengthPercent < 0 ? 0 : strengthPercent > 100 ? 100 : strengthPercent,
                    std::memory_order_relaxed);
  }
  bool enabled() const { return enabled_.load(std::memory_order_relaxed); }
  int strength() const { return strength_.load(std::memory_order_relaxed); }

  /// The host thread, once per frame: the levels to hand to the pad at
  /// `nowMs`. Zero when the last refresh is older than kTimeoutMs.
  RumbleLevels levels(uint64_t nowMs) const;

  /// The raw bytes last received, and whether they are still fresh.
  uint8_t small() const { return static_cast<uint8_t>(packed() >> 8); }
  uint8_t large() const { return static_cast<uint8_t>(packed()); }

private:
  uint32_t packed() const { return static_cast<uint32_t>(packed_.load(std::memory_order_relaxed)); }
  // bits 0-7 large, 8-15 small; both zero when idle.
  std::atomic<uint64_t> packed_{0};
  std::atomic<uint64_t> stampMs_{0};
  std::atomic<bool> enabled_{true};
  std::atomic<int> strength_{100};
};

} // namespace ps1::input
