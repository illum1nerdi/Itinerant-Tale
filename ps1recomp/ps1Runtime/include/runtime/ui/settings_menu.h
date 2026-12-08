#pragma once
// The Settings menu (ROADMAP "Settings menu on the title screen"): the
// port's settings, by category, opened from the title screen over the paused
// game. Built on the menu toolkit (runtime/ui/menu.h), like the First Boot
// menu.
//
// This is the menu's logic only. The host fills PortSettings from the
// running runtime, feeds Actions, and after each one compares values() with
// what it had: every difference is applied at once and written to
// settings.toml. No SDL; unit-tested in test_menu.cpp.
//
// Categories (L1/R1, or Left/Right on the category row at the top):
//   Video     display mode, scaling, filter, scanline strength, signal, CRT
//             curvature, brightness, gamma, dithering, internal resolution,
//             geometry, aspect ratio
//   Audio     volume, sound while fast forwarding
//   Gameplay  confirm/cancel layout, storage chest, chest limits, save list,
//             list paging, hold menu for map (and how long), fast-forward
//             speed
//   System    run the First Boot menu again, back to the title

#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/ui/first_boot.h"
#include "runtime/ui/menu.h"

#include <string>
#include <vector>

namespace ps1::ui {

/// Every setting the Settings menu shows, as the runtime has it.
struct PortSettings {
  // Video
  gpu::WindowMode windowMode = gpu::WindowMode::Fullscreen;
  gpu::Scaling scaling = gpu::Scaling::Integer;
  gpu::ScreenFilter filter = gpu::ScreenFilter::None;
  float scanlineStrength = 0.5f;
  gpu::VideoSignal signal = gpu::VideoSignal::Rgb;
  float crtCurvature = 0.0f;
  float brightness = 0.0f;
  float gamma = 1.0f;
  gpu::DitherStyle dithering = gpu::DitherStyle::Original;
  bool geometryClean = true; // Clean (sub-pixel, perspective) or Original
  int internalRes = 1; // 1..4; takes effect on the next start
  int aspectRatio = 0; // a gpu::AspectRatio; takes effect on the next start
  std::string texturePack; // a folder in texture_packs/; "" for none (live)
  // Audio
  int volumePercent = 50; // 0..100, steps of 10
  bool fastForwardMute = false;
  // Gameplay
  bool confirmModern = true;
  bool chestInstant = true;
  bool chestModern = false;
  bool saveList = true; // the 50-slot list (false: the classic two-card picker)
  bool listPaging = true;
  bool forestMap = true; // the Snowfly Forest map (false: classic)
  bool holdMenuForMap = true;
  int holdMenuForMapMs = 500; // 100..3000, steps of 100
  int fastForwardSpeed = 4;   // one of kFastForwardSpeeds
  // Controls (Android only: the on-screen touch buttons)
  bool touchControls = true;
  int touchOpacity = 60; // 10..100, steps of 10

  bool operator==(const PortSettings &) const = default;
};

/// Facts about the player's saves the menu warns about (not settings).
struct SettingsContext {
  /// A save's Modern second chest half exists beside a card file.
  bool chestHalf2Saved = false;
  /// The internal resolution this run started with (a changed setting
  /// shows "on restart").
  int activeInternalRes = 1;
  /// The aspect ratio (a gpu::AspectRatio) this run started with.
  int activeAspect = 0;
  /// The texture packs found (folder names, sorted).
  std::vector<std::string> texturePacks;
};

class SettingsMenu {
public:
  enum class Category { Video, Audio, Gameplay, System, Count };
  /// Rows, by category; the order they are shown in.
  enum class Item {
    // Video
    DisplayMode, Scaling, Filter, Scanlines, Signal, Curvature, Brightness, Gamma, Dither,
    InternalRes, Geometry, Aspect, TexturePack,
    // Audio
    Volume, FastForwardAudio,
    // Gameplay
    Confirm, Chest, ChestLimits, SaveList, ListPaging, ForestMap, HoldMap, HoldMapMs, FastForwardSpeed,
    TouchControls, TouchOpacity, // Android only
    // System
    RunFirstBoot, BackToTitle,
  };
#if defined(__ANDROID__) // as input::kFastForwardSpeeds
  static constexpr int kFastForwardSpeeds[] = {2, 3, 4};
#else
  static constexpr int kFastForwardSpeeds[] = {2, 3, 4, 8};
#endif

  SettingsMenu(PortSettings initial, SettingsContext ctx);

  void handle(Action a);

  /// The settings as the player has them now (each change applies at once).
  const PortSettings &values() const { return values_; }
  /// Back pressed: return to the title.
  bool finished() const { return finished_; }
  /// True once after "Run First Boot again" was confirmed.
  bool takeFirstBootRequest();
  /// True once after a volume change: play the preview tone.
  bool takeToneRequest();
  /// Replaces the values (after the First Boot menu ran again).
  void reset(const PortSettings &v) { values_ = v; }

  Category category() const { return category_; }
  int cursor() const { return cursor_; }
  /// The rows of the category on show, in order.
  std::vector<Item> items() const;
  static std::string categoryName(Category c);

  /// The screen for the toolkit to draw.
  View view(const FirstBootIcons &icons) const;

  /// The note shown under the chest limits when Classic is chosen while a
  /// save already uses the Modern second half.
  static std::string chestHalf2Note();

private:
  Row row(Item it) const;
  void change(Item it, int dir);
  std::string help(Item it) const;

  PortSettings values_;
  SettingsContext ctx_;
  Category category_ = Category::Video;
  int cursor_ = 0;
  bool finished_ = false, firstBoot_ = false, tone_ = false;
};

} // namespace ps1::ui
