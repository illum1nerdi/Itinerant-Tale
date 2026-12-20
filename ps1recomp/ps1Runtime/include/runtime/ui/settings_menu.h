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
// Categories (L1/R1; tabs across the header):
//   Video     display mode, scaling, filter, scanline strength,
//             signal, CRT curvature, phosphor glow, brightness, gamma, dithering, internal resolution,
//             downsample (supersampling), geometry, aspect ratio, overscan,
//             second screen (dual-screen handhelds; PC: a second window),
//             texture packs (a sub-screen)
//   Motion    Classic Framerate, frame-rate cap, black frame insertion (mode,
//             brightness boost; always half lit, half black; a
//             photosensitivity line while on)
//   Audio     volume, sound while fast forwarding, stereo / mono (the game's
//             own flag, where it can be reached)
//   Gameplay  confirm/cancel layout, storage chest, chest limits, save list,
//             list paging, hold menu for map (and how long), fast-forward
//             speed
//   Controller button prompts follow (last device / always controller /
//             always keyboard), vibration (the game's own flag, where it
//             can be reached), rumble strength, Controls (rebinding screen,
//             runtime/ui/controls_menu.h)
//   System    language of the port's own text, skip the publisher logos and
//             the intro movie, run the First Boot menu again, back to the title
// (Motion sits after Gameplay so the older page numbers stay put.)

#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include "runtime/gpu/texture_pack_list.h"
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
  float crtGlow = gpu::kCrtGlowDefault; // CRT phosphor glow / afterglow, 0..1 (live)
  bool overscan = false;                // crop the TV-hidden border (live)
  /// The second screen (runtime/ui/second_screen.h): a ui::DualScreenMode
  /// (live). Android shows Off / On (Auto); PC Off / Auto / Window.
  int dualScreen = 0;
  /// Hide the game's field minimap while the second screen is showing (live).
  bool hideMinimap = false;
  float brightness = 0.0f;
  float gamma = 1.0f;
  gpu::DitherStyle dithering = gpu::DitherStyle::Original;
  bool textureFilter = false; // Bilinear on 3D at 2x-4x (live)
  bool geometryClean = true; // Clean (sub-pixel, perspective) or Original
  int internalRes = 1; // 1..4; applied live
  bool downsample = false; // supersampling: show the N x picture at 1x (live)
  bool gpuRenderer = true; // the graphics card draws above 1x (false: the CPU; live)
  int aspectRatio = 0; // a gpu::AspectRatio; takes effect on the next start
  bool cutscene43 = true; // 4:3 cutscenes in widescreen (live)
  gpu::texrep::PackList texturePacks; // the packs, in priority order, and which are on (live)
  bool classicFramerate = false; // 30 fps output (live)
  bool pal50 = false; // a PAL disc runs at 50 Hz, as on a PAL console (live; else 60 Hz)
  int bfi = 0;       // a gpu::BfiMode (live)
  int bfiBoost = 0;  // percent: 0, 25, 50
  int frameCap = 0;  // gpu::kFrameCaps: 0 = display, else 60..240 (live)
  // Audio
  int volumePercent = 50; // 0..100, steps of 10
  bool fastForwardMute = false;
  /// The game's own sound mode (true: mono) and vibration flag, kept in its
  /// RAM (vs_main_settings) and its saves. Shown only when
  /// SettingsContext::gameFlags (the USA disc, on the title).
  bool monoSound = false;
  bool vibration = true;
  /// Host rumble strength, percent: 0 (off), 25, 50, 75, 100. Scales the motor
  /// values sent to the pad (settings.toml [controller] rumble_strength).
  int rumbleStrength = 100;
  /// Button prompts follow: 0 last device used, 1 always controller, 2 always
  /// keyboard (an input::PromptMode).
  int promptsFollow = 0;
  /// Button icon set: 0 auto, 1 Xbox, 2 PlayStation, 3 Nintendo, 4 Generic.
  int promptIcons = 0;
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
  // System
  /// The language of the port's own text: "" follows the disc, else a code
  /// of strings::languages() (settings.toml [ui] language; live).
  std::string language;
  /// Start-up: skip the two publisher logos / the intro movie (settings.toml
  /// [startup] skip_logos, skip_intro_movie; take effect at the next boot,
  /// the movie also when it replays on the idle title).
  bool skipLogos = false;
  bool skipIntroMovie = false;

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
  /// The largest resolution the window's display offers (its native size;
  /// 0 unknown) and the picture's width in PS1 pixels (320, more in
  /// widescreen): the internal resolution offers no multiple whose picture
  /// is larger than the display.
  int displayW = 0, displayH = 0;
  int pictureW = 320;
  /// The width of the canvas the menu is drawn on (ui::Canvas): 320, or the
  /// wide picture's width when the game runs in widescreen, so the menu
  /// fills the same wide screen instead of sitting pillarboxed in it.
  int canvasW = 320;
  /// The display the window is on: its refresh (Hz, 0 unknown) and whether
  /// it looked variable (VRR). Black frame insertion needs a whole multiple
  /// of 60 Hz and no VRR.
  double displayHz = 60.0;
  bool displayVrr = false;
  /// The game's sound mode and vibration flag can be reached (they are
  /// read from and written to its RAM): their rows show.
  bool gameFlags = false;
  /// The language the disc picks (strings::languages() code): the Language
  /// row's "Automatic" shows its name.
  std::string discLanguage = "en";
  /// A PAL disc is running: the 50 Hz row shows.
  bool palDisc = false;
};

/// What Confirm on a Video row asks the host for: the in-game live preview
/// (runtime/ui/filter_preview.h) over the paused game, for Filter or Signal.
enum class PreviewRequest { None, Filter, Signal };

class SettingsMenu {
public:
  enum class Category { Video, Audio, Gameplay, Motion, Controller, System, Count };
  /// Rows, by category; the order they are shown in.
  enum class Item {
    // Video
    DisplayMode, Scaling, Overscan, DualScreen, HideMinimap, Filter, Scanlines, Signal, Curvature, Glow, Brightness,
    Gamma, Dither,
    InternalRes, Downsample, Renderer, Geometry, TextureFilter, Aspect, Cutscene43, TexturePack, ClassicFramerate, Pal50, FrameCap, Bfi, BfiBoost,
    BfiWarning, // a line, not a setting: shown while black frame insertion is on
    // Audio
    Volume, FastForwardAudio, SoundMode, // SoundMode: the game's stereo / mono
    // Controller
    Vibration, // the game's own vibration flag
    RumbleStrength, // the host pad's motor strength (always shown)
    PromptsFollow, // which device the button icons follow
    PromptIcons,   // which icon set a pad shows (override)
    Controls,      // opens the Controls screen (rebinding)
    // Gameplay
    Confirm, Chest, ChestLimits, SaveList, ListPaging, ForestMap, HoldMap, HoldMapMs, FastForwardSpeed,
    TouchControls, TouchOpacity, // Android only
    // System
    Language, SkipLogos, SkipIntroMovie, RunFirstBoot, BackToTitle,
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
  /// Set once after Confirm on the Filter or Signal row: the host runs the
  /// live preview panel, then hands the outcome back with reset().
  PreviewRequest takePreviewRequest();
  /// True once after "Controls" was chosen: the host shows the Controls screen.
  bool takeControlsRequest();
  /// True once after "Texture packs..." was chosen: the host shows its screen
  /// (runtime/ui/texture_packs_menu.h) and hands the list back with reset().
  bool takeTexturePacksRequest();
  /// Replaces the values (after the First Boot menu ran again).
  void reset(const PortSettings &v) { values_ = v; }
  /// The host's 60 Hz clock (ticks since the menu opened): the Motion
  /// page's preview moves by it, so black frame insertion and Classic
  /// Framerate show on it as they apply.
  void setClock(uint32_t ticks60) { clock_ = ticks60; }

  /// The highest internal resolution (1..4) whose picture fits the display.
  int maxInternalRes() const;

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
  uint32_t clock_ = 0;
  Row row(Item it) const;
  void change(Item it, int dir);
  std::string help(Item it) const;
  /// Black frame insertion mode `m` (a gpu::BfiMode) can run on this display.
  bool bfiModeUsable(int m) const;

  PortSettings values_;
  SettingsContext ctx_;
  Category category_ = Category::Video;
  int cursor_ = 0;
  int helpScroll_ = 0; // lines the help text is scrolled (right stick, wheel, swipe)
  bool finished_ = false, firstBoot_ = false, tone_ = false, controls_ = false, texturePacks_ = false;
  PreviewRequest preview_ = PreviewRequest::None;
};

} // namespace ps1::ui
