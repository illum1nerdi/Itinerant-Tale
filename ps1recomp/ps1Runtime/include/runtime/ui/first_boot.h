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
// Pages (the rest keep their defaults and stay in Settings): language (a
// list of the languages the exe carries, beside "Welcome to Itinerant Tale!
// Please choose a language." fading through each of them; user request
// 2026-12-10), scaling (carrying the welcome line), screen filter (nothing
// preselected; the signal picker, and with CRT the curvature picker, sit on
// the same page), storage chest limits, and brightness/gamma calibration,
// whose last row starts the game.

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
  /// A gpu::AspectRatio (widescreen.h): 0 = 4:3. A start-up setting: it
  /// takes effect when First Boot ends, before the guest runs.
  int aspect = 0;
  /// Empty until the player picks one: the menu preselects no filter.
  std::optional<gpu::ScreenFilter> filter;
  gpu::VideoSignal signal = gpu::VideoSignal::Rgb;
  float crtCurvature = 0.0f;
  float crtGlow = gpu::kCrtGlowDefault; // phosphor glow, 0..1 (CRT only)
  bool confirmModern = true;
  bool chestModern = false;
  float brightness = 0.0f;
  float gamma = 1.0f;
  int volumePercent = 50; // 0..100, steps of 10
  /// The language of the port's own text (a strings::languages() code; the
  /// one in use when the menu opens). Applied live as the cursor moves.
  std::string language = "en";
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
    Language, // the first screen: the welcome phrase cycles through every language
    Scaling, // with the welcome line
    Filter,  // + the signal picker, + the curvature picker with CRT
    Chest,
    Calibration, // the last: ends with "Start the game"
  };

  explicit FirstBootMenu(FirstBootChoices initial);

  /// Mid-game (Settings > "Run First Boot again"): the aspect the running
  /// game was started with. A different pick shows Settings' "(on restart)"
  /// note, as the aspect only changes at the next start. -1: no note.
  void setActiveAspect(int a) { activeAspect_ = a; }
  /// The host's 60 Hz clock (ticks since the menu opened): the language
  /// page's welcome phrase fades from one language to the next by it.
  void setClock(uint32_t ticks60) { clock_ = ticks60; }
  /// The welcome phrase's language and opacity (0..256) at `ticks60`: each
  /// language holds kWelcomeTicks, fading in and out over kWelcomeFade.
  static constexpr uint32_t kWelcomeTicks = 180, kWelcomeFade = 24;
  static std::pair<std::string, int> welcomeAt(uint32_t ticks60);

  void handle(Action a);

  /// What the runtime should show now: chosen(), with the page's previewed
  /// option (the one under the cursor) in place of the chosen one.
  const FirstBootChoices &live() const { return live_; }
  /// What the player has chosen so far.
  const FirstBootChoices &chosen() const { return chosen_; }
  /// True once after each choice: save chosen().
  bool takeSaveRequest();
    /// "Start the game" was confirmed: set first_boot_done and start the game.
  bool finished() const { return finished_; }

  Page page() const { return page_; }
  int cursor() const { return cursor_; }
  /// The page's number (1-based) and how many pages there are.
  int pageNumber() const;
  int pageCount() const;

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
  void enterPage(Page p);
  void preview();
  void choose(int row);

  FirstBootChoices chosen_, live_;
  const std::vector<Still> *stills_ = nullptr;
  int still_ = 0;
  Page page_ = Page::Language;
  uint32_t clock_ = 0;
  int activeAspect_ = -1;
  int cursor_ = 0;
  bool save_ = false, finished_ = false;
};

/// Draws the scene the filter/scaling pages preview on without the game's
/// stills: a small night view with a moon, a stone keep, colour bars and
/// fine detail, all procedural.
void drawPreviewScene(Canvas &c, int x, int y, int w, int h);
/// The aspect picture: a frame of the aspect with width `wideW` (320 for
/// 4:3; gpu::aspectWideWidth) over a 240-high picture, scaled to fit the box,
/// the 4:3 middle marked in gold and the extra view at the sides tinted.
void drawAspectPreview(Canvas &c, int x, int y, int w, int h, int wideW);
/// The brightness calibration panel: a black and a white field, each with a
/// symbol only just darker/lighter than it.
void drawCalibration(Canvas &c, int x, int y, int w, int h);

} // namespace ps1::ui
