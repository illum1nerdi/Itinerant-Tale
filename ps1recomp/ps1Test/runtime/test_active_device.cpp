// Tests for ps1Runtime -- the sticky prompt-device policy
// (runtime/input/active_device.h): synthetic event sequences, no SDL window.

#include <gtest/gtest.h>
#include <runtime/input/active_device.h>

#include <SDL2/SDL_gamecontroller.h>

using namespace ps1::input;

namespace {
ActiveDeviceTracker onGamepad() {
  ActiveDeviceTracker t;
  t.onPadButton(PadFamily::PlayStation, 0);
  return t;
}
} // namespace

TEST(ActiveDevice, StartsOnTheKeyboard) {
  ActiveDeviceTracker t;
  EXPECT_EQ(t.device(), PromptDevice::Keyboard);
  EXPECT_EQ(t.padFamily(), PadFamily::Xbox);
}

TEST(ActiveDevice, AButtonPressSwitchesImmediately) {
  ActiveDeviceTracker t;
  EXPECT_TRUE(t.onPadButton(PadFamily::Xbox, 10));
  EXPECT_EQ(t.device(), PromptDevice::Gamepad);
  EXPECT_EQ(t.padFamily(), PadFamily::Xbox);
}

TEST(ActiveDevice, AKeyPressSwitchesBackImmediatelyEvenDuringTheHoldOff) {
  auto t = onGamepad();
  EXPECT_TRUE(t.onKeyPress(5));
  EXPECT_EQ(t.device(), PromptDevice::Keyboard);
}

TEST(ActiveDevice, ASmallMouseBumpChangesNothing) {
  auto t = onGamepad();
  EXPECT_FALSE(t.onMouseMotion(3, 2, 2000));
  EXPECT_FALSE(t.onMouseMotion(-4, 1, 2010));
  EXPECT_EQ(t.device(), PromptDevice::Gamepad);
}

TEST(ActiveDevice, OneLargeJumpIsNotEnough) {
  // A single big delta (e.g. the cursor warping) is one event, not a drag.
  auto t = onGamepad();
  EXPECT_FALSE(t.onMouseMotion(400, 0, 2000));
  EXPECT_EQ(t.device(), PromptDevice::Gamepad);
}

TEST(ActiveDevice, ASustainedDragSwitches) {
  auto t = onGamepad();
  bool changed = false;
  for (int i = 0; i < 6; ++i)
    changed |= t.onMouseMotion(30, 0, 2000 + i * 50);
  EXPECT_TRUE(changed);
  EXPECT_EQ(t.device(), PromptDevice::Keyboard);
}

TEST(ActiveDevice, SlowDriftSpreadPastTheWindowNeverSwitches) {
  auto t = onGamepad();
  for (int i = 0; i < 40; ++i)
    t.onMouseMotion(40, 0, 2000 + i * 600); // 40 px every 600 ms
  EXPECT_EQ(t.device(), PromptDevice::Gamepad);
}

TEST(ActiveDevice, AMouseClickSwitches) {
  auto t = onGamepad();
  EXPECT_TRUE(t.onMouseButton(2000));
  EXPECT_EQ(t.device(), PromptDevice::Keyboard);
}

TEST(ActiveDevice, StickDriftInsideTheDeadzoneIsIgnored) {
  ActiveDeviceTracker t;
  EXPECT_FALSE(t.onPadAxis(PadFamily::Xbox, 6000, 2000)); // ~18%
  EXPECT_FALSE(t.onPadAxis(PadFamily::Xbox, -7000, 2100));
  EXPECT_EQ(t.device(), PromptDevice::Keyboard);
}

TEST(ActiveDevice, AStickPushedPastTheDeadzoneSwitches) {
  ActiveDeviceTracker t;
  EXPECT_TRUE(t.onPadAxis(PadFamily::Nintendo, 20000, 2000));
  EXPECT_EQ(t.device(), PromptDevice::Gamepad);
  EXPECT_EQ(t.padFamily(), PadFamily::Nintendo);
}

TEST(ActiveDevice, NoPingPongOnSoftSignalsDuringTheHoldOff) {
  ActiveDeviceTracker t;
  t.onKeyPress(1000);
  // A stick push right after typing doesn't flip the prompts...
  EXPECT_FALSE(t.onPadAxis(PadFamily::Xbox, 30000, 1500));
  EXPECT_EQ(t.device(), PromptDevice::Keyboard);
  // ...but it does once the hold-off has passed.
  EXPECT_TRUE(t.onPadAxis(PadFamily::Xbox, 30000, 2100));
  EXPECT_EQ(t.device(), PromptDevice::Gamepad);
  // And a drag straight after is held off too.
  for (int i = 0; i < 6; ++i)
    EXPECT_FALSE(t.onMouseMotion(50, 0, 2200 + i * 20));
  EXPECT_EQ(t.device(), PromptDevice::Gamepad);
}

TEST(ActiveDevice, AnotherPadFamilySwitchesTheGlyphs) {
  auto t = onGamepad();
  EXPECT_FALSE(t.onPadButton(PadFamily::PlayStation, 100)) << "same pad: nothing changes";
  EXPECT_TRUE(t.onPadButton(PadFamily::Xbox, 200));
  EXPECT_EQ(t.padFamily(), PadFamily::Xbox);
}

TEST(ActiveDevice, TheModeSettingOverridesTheLastDevice) {
  ActiveDeviceConfig cfg;
  cfg.mode = PromptMode::AlwaysGamepad;
  ActiveDeviceTracker t(cfg);
  EXPECT_EQ(t.device(), PromptDevice::Gamepad);
  EXPECT_FALSE(t.onKeyPress(10)) << "shown prompts don't change";
  EXPECT_EQ(t.lastUsed(), PromptDevice::Keyboard);
  t.setMode(PromptMode::AlwaysKeyboard);
  EXPECT_FALSE(t.onPadButton(PadFamily::Xbox, 20)) << "keyboard glyphs stay";
  EXPECT_EQ(t.device(), PromptDevice::Keyboard);
  EXPECT_EQ(t.lastUsed(), PromptDevice::Gamepad);
}

TEST(ActiveDevice, SdlControllerTypesMapToFamilies) {
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_XBOXONE), PadFamily::Xbox);
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_XBOX360), PadFamily::Xbox);
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_PS3), PadFamily::PlayStation);
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_PS4), PadFamily::PlayStation);
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_PS5), PadFamily::PlayStation);
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO), PadFamily::Nintendo);
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR),
            PadFamily::Nintendo);
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_UNKNOWN), PadFamily::Xbox);
  EXPECT_EQ(padFamilyFromSdlType(SDL_CONTROLLER_TYPE_VIRTUAL), PadFamily::Xbox);
  EXPECT_EQ(padFamilyFromSdlType(12345), PadFamily::Xbox);
}

TEST(ActiveDevice, UnpluggingTheLastPadGoesBackToTheKeyboard) {
  ActiveDeviceTracker t;
  t.onPadButton(PadFamily::Xbox, 1000);
  EXPECT_TRUE(t.onAllPadsRemoved(1100)) << "even inside the hold-off";
  EXPECT_EQ(t.device(), PromptDevice::Keyboard);
}
