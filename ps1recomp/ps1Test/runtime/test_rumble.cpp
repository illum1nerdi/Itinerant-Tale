#include <gtest/gtest.h>

#include "runtime/input/input.h"
#include "runtime/input/rumble.h"

using namespace ps1::input;

TEST(Rumble, SmallMotorIsOnOffOnBitZero) {
  EXPECT_EQ(decodeRumble(0x01, 0, true, 100).high, 0xFFFF);
  EXPECT_EQ(decodeRumble(0xFF, 0, true, 100).high, 0xFFFF);
  EXPECT_EQ(decodeRumble(0x00, 0, true, 100).high, 0);
  EXPECT_EQ(decodeRumble(0xFE, 0, true, 100).high, 0) << "bit 0 clear is off";
}

TEST(Rumble, LargeMotorScalesToSdlRange) {
  EXPECT_EQ(decodeRumble(0, 0x00, true, 100).low, 0);
  EXPECT_EQ(decodeRumble(0, 0xFF, true, 100).low, 0xFFFF);
  EXPECT_EQ(decodeRumble(0, 0x80, true, 100).low, 0x8080);
  EXPECT_EQ(decodeRumble(0, 0x80, true, 100).high, 0);
}

TEST(Rumble, StrengthScalesBothMotorsAndClamps) {
  const auto half = decodeRumble(1, 0xFF, true, 50);
  EXPECT_EQ(half.low, 0xFFFF * 50 / 100);
  EXPECT_EQ(half.high, 0xFFFF * 50 / 100);
  EXPECT_EQ(decodeRumble(1, 0xFF, true, 250), decodeRumble(1, 0xFF, true, 100));
  EXPECT_FALSE(decodeRumble(1, 0xFF, true, 0).any());
  EXPECT_FALSE(decodeRumble(1, 0xFF, true, -5).any());
}

TEST(Rumble, DisabledStaysSilent) {
  EXPECT_FALSE(decodeRumble(1, 0xFF, false, 100).any());
}

TEST(Rumble, StateExpiresWhenThePollsStop) {
  RumbleState s;
  s.setMotors(1, 0xC0, 1000);
  EXPECT_TRUE(s.levels(1000).any());
  EXPECT_TRUE(s.levels(1000 + RumbleState::kTimeoutMs).any());
  EXPECT_FALSE(s.levels(1000 + RumbleState::kTimeoutMs + 1).any()) << "no refresh: stop";
  s.setMotors(1, 0xC0, 1200); // a refresh brings it back
  EXPECT_TRUE(s.levels(1250).any());
}

TEST(Rumble, StateHonoursTheSettings) {
  RumbleState s;
  s.setMotors(1, 0xFF, 10);
  s.configure(true, 40);
  EXPECT_EQ(s.levels(10).low, 0xFFFF * 40 / 100);
  s.configure(false, 100);
  EXPECT_FALSE(s.levels(10).any());
  s.configure(true, 100);
  s.setMotors(0x40, 0, 10);
  EXPECT_FALSE(s.levels(10).any()) << "the game switched vibration off";
}

// The motor bytes ride on the poll: 01 42 00 <small> <large>. A DualShock
// that the game mapped (config 4D) receives them; a digital pad ignores them.
namespace {
void send(InputController &in, std::initializer_list<uint8_t> bytes) {
  for (uint8_t b : bytes)
    in.writeRegister(0x1F801040, b);
}
} // namespace

TEST(RumbleSio, PollCarriesTheMotorBytesToTheState) {
  InputController in;
  in.setPadType(0, PadType::DualShock);
  send(in, {0x01, 0x42, 0x00, 0x01, 0x80});
  EXPECT_EQ(in.rumble().small(), 0x01);
  EXPECT_EQ(in.rumble().large(), 0x80);
}

TEST(RumbleSio, DigitalPadIgnoresTheMotorBytes) {
  InputController in; // digital by default
  send(in, {0x01, 0x42, 0x00, 0x01, 0xFF});
  EXPECT_EQ(in.rumble().large(), 0);
  EXPECT_EQ(in.rumble().small(), 0);
}
