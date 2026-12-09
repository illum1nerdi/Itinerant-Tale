#pragma once
// The First Boot menu (ROADMAP "First Boot menu"): a one-time setup the host
// shows before the guest starts, before the PS1 and Square logos. Built on
// the menu toolkit (runtime/ui/menu.h).
//
// This is the menu's logic only: pages, the cursor, what is previewed and
// what is chosen. The host feeds it Actions, applies live() to the runtime
// every frame (so the screen filter, scaling and brightness preview on the
// menu itself), saves chosen() when takeSaveRequest() says so, and stops when
// finished(). No SDL; unit-tested in test_first_boot.cpp.
//
// Pages: display mode (on a fixed screen, Android: a welcome page with no
// choice), scaling, screen filter (nothing preselected), CRT
// curvature (only with the CRT filter: a second step of the filter page,
// under the same page number), video signal, confirm/cancel
// layout (Modern preselected), storage chest limits, brightness/gamma
// calibration, volume, controller check (the pad found, its icon family, the
// buttons lighting as they are pressed; Start or Enter continues), and a last page that ends it.

#include "runtime/gpu/screen_filter.h"
#include "runtime/ui/first_boot_stills.h"
#include "runtime/ui/menu.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ps1::ui {

/// Every setting the First Boot menu asks about.
struct FirstBootChoices {
  gpu::WindowMode windowMode = gpu::WindowMode::Fullscreen;
  gpu::Scaling scaling = gpu::Scaling::Integer;
  /// Empty until the player picks one: the menu preselects no filter.
  std::optional<gpu::ScreenFilter> filter;
  gpu::VideoSignal signal = gpu::VideoSignal::Rgb;
  float crtCurvature = 0.0f;
  bool confirmModern = true;
  bool chestModern = false;
  float brightness = 0.0f;
  float gamma = 1.0f;
  int volumePercent = 50; // 0..100, steps of 10
};

/// Icon names (in the family on show) the pages need.
struct FirstBootIcons {
  std::string confirm, back; // the buttons that confirm / go back now
  std::string left, right;   // the d-pad (or arrow keys)
  std::string cross, circle; // the buttons bound to the PS1's Cross / Circle
  std::string pageL, pageR;  // the buttons bound to L1 / R1 (Settings categories)
  std::string stillL, stillR; // the buttons bound to L2 / R2 (the preview's picture)
  /// The icon for each PS1 button (input.h BTN_*) as the pad on show presses
  /// it: the controller-check page's diagram. Missing: nothing is drawn.
  std::vector<std::pair<uint16_t, std::string>> pad;
};

/// The pad the controller-check page reports (the host fills it in).
struct ControllerInfo {
  bool present = false;
  std::string name;   // SDL's name for the pad
  std::string family; // the icon family on show: "xbox", "playstation", ...
};

class FirstBootMenu {
public:
  enum class Page {
    Display,
    Scaling,
    Filter,
    Curvature, // a sub-step of Filter (CRT only): it shares Filter's number
    Signal,
    Buttons,
    Chest,
    Calibration,
    Volume,
    Controller, // detected pad + its icon family; buttons light as pressed
    Done,
  };

  /// A platform whose game always fills the screen (Android): no window or
  /// full-screen choice and no keyboard shortcut on the first page.
#if defined(__ANDROID__)
  static constexpr bool kFixedScreen = true;
#else
  static constexpr bool kFixedScreen = false;
#endif

  /// `fixedScreen`: the first page welcomes without asking full screen or
  /// window (the window mode is left as it is).
  explicit FirstBootMenu(FirstBootChoices initial, bool fixedScreen = kFixedScreen);

  void handle(Action a);

  /// What the runtime should show now: chosen(), with the page's previewed
  /// option (the one under the cursor) in place of the chosen one.
  const FirstBootChoices &live() const { return live_; }
  /// What the player has chosen so far.
  const FirstBootChoices &chosen() const { return chosen_; }
  /// True once after each choice: save chosen().
  bool takeSaveRequest();
  /// True once after a volume change: play the preview tone.
  bool takeToneRequest();
  /// The last page was confirmed: set first_boot_done and start the game.
  bool finished() const { return finished_; }

  Page page() const { return page_; }
  int cursor() const { return cursor_; }
  /// The page's number (1-based) and how many pages there are. Both stay
  /// put whatever filter is chosen: CRT curvature is a second step of the
  /// filter page and shows the filter page's number, so the count never
  /// jumps when CRT adds it.
  int pageNumber() const;
  int pageCount() const;

  /// The controller-check page: the pad found (the host refreshes it every
  /// frame) and the PS1 buttons held now (bits of input.h BTN_*).
  void setController(ControllerInfo info) { controller_ = std::move(info); }
  void setHeld(uint16_t held) { held_ = held; }
  uint16_t held() const { return held_; }
  /// True on the controller-check page: pad buttons are being tested, so the
  /// host must not turn them into menu actions (except Start, which the host
  /// sends as Confirm; the keyboard's Enter and Esc work as usual).
  bool capturesButtons() const { return page_ == Page::Controller; }

  /// The game stills the previews show (first_boot_stills.h), owned by the
  /// caller; none (or nullptr): the procedural scene. L2/R2 flip between
  /// them on every page with a preview, and the choice stays across pages.
  void setStills(const std::vector<Still> *stills);
  /// The still on show (an index into the stills).
  int still() const { return still_; }
  /// Whether this page's preview shows a still.
  bool showsStill() const;

  /// The screen for the toolkit to draw. `icons`: names in `family`.
  View view(const FirstBootIcons &icons, const IconAtlas *atlas, const std::string &family) const;

  /// The footnote of the chest page, exactly as the roadmap words it.
  static std::string chestFootnote();

private:
  std::vector<Row> rows() const;
  void enterPage(Page p, int dir);
  void preview();
  void choose(int row);
  bool pageShown(Page p) const;
  Page nextPage(Page p, int dir) const;

  FirstBootChoices chosen_, live_;
  const std::vector<Still> *stills_ = nullptr;
  int still_ = 0;
  ControllerInfo controller_;
  uint16_t held_ = 0;
  Page page_ = Page::Display;
  bool fixedScreen_ = false;
  int cursor_ = 0;
  bool save_ = false, tone_ = false, finished_ = false;
};

/// Draws the scene the filter/scaling pages preview on without the game's
/// stills: a small night view with a moon, a stone keep, colour bars and
/// fine detail, all procedural.
void drawPreviewScene(Canvas &c, int x, int y, int w, int h);
/// The brightness calibration panel: a black and a white field, each with a
/// symbol only just darker/lighter than it.
void drawCalibration(Canvas &c, int x, int y, int w, int h);

} // namespace ps1::ui
