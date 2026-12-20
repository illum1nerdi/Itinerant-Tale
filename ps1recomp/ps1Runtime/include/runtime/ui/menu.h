#pragma once
// The host's menu toolkit, shared by the First Boot menu and the Settings
// menu (ROADMAP). Menus are drawn by the host, never by the game's code:
// into a 320x240 RGB888 Canvas, at the PS1's own UI scale, which
// gpu::hostScreen() then hands to the presenter in place of the game's
// picture. So the menu scales exactly like the game (one shared multiple, or
// the same Fill-screen size; never stretched) and gets the screen filter and
// brightness/gamma as live previews for free.
//
// Look: original pixel art matching Vagrant Story's menus (dark blue
// gradient windows with a thin light frame, light text with a dark drop
// shadow, 16x16 button icons). The proportional font below is hand-authored
// for this project (5 px wide capitals, 7 px cap height, 2 px descenders),
// drawn at 1:1 on the 320x240 grid like the game's own text. When the
// runtime builds the game's real menu font and frames into game_assets/
// (CLAUDE.md "Assets"), they can replace these; none is built yet.
//
// Button icons are the port's own prompt icons (assets/icons/, the same
// atlases the in-game icon swap paints), for the device used last.
//
// Pure drawing and logic, no SDL: unit-tested in test_menu.cpp.

#include "runtime/gpu/icon_swap.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace ps1::ui {

constexpr int kCanvasW = 320, kCanvasH = 240;

struct Rgb {
  uint8_t r = 0, g = 0, b = 0;
};

/// An RGB888 picture, top row first. 320x240, or wider in widescreen (the
/// Settings menu takes the wide picture's width, gpu::wideWidth(), so it
/// fills the screen like the game's wide picture does).
struct Canvas {
  Canvas() = default;
  explicit Canvas(int width, int height = kCanvasH)
      : w(width), h(height), rgb(static_cast<size_t>(width) * height * 3) {}
  int w = kCanvasW, h = kCanvasH;
  std::vector<uint8_t> rgb = std::vector<uint8_t>(static_cast<size_t>(kCanvasW) * kCanvasH * 3);
  /// Drawing outside this rect (x0, y0 inclusive; x1, y1 exclusive) is
  /// dropped: a list's cut-off row, a help box's scrolled text.
  int clipX0 = 0, clipY0 = 0, clipX1 = 1 << 30, clipY1 = 1 << 30;
  void setClip(int x, int y, int cw, int ch) {
    clipX0 = x, clipY0 = y, clipX1 = x + cw, clipY1 = y + ch;
  }
  void resetClip() { clipX0 = clipY0 = 0, clipX1 = clipY1 = 1 << 30; }

  void clear(Rgb c);
  void put(int x, int y, Rgb c);
  Rgb at(int x, int y) const;
  void fill(int x, int y, int w, int h, Rgb c);
  /// Mixes `c` over the rect: alpha 0..256.
  void blend(int x, int y, int w, int h, Rgb c, int alpha);
  /// A vertical gradient from `top` to `bottom`, mixed at `alpha` (0..256).
  void gradient(int x, int y, int w, int h, Rgb top, Rgb bottom, int alpha = 256);
  /// Draws `src` (RGBA) rect (sx, sy, sw, sh) at (x, y); alpha < 128 is
  /// transparent (the icons are 1-bit alpha pixel art).
  void blit(const gpu::Image &src, int sx, int sy, int sw, int sh, int x, int y);
};

// --- Text -----------------------------------------------------------------

constexpr int kLineH = 10;   // text line pitch
constexpr int kGlyphH = 9;   // cap height 7 + descenders 2
/// Width in pixels of `text` (proportional; the last glyph's spacing not
/// counted).
int textWidth(std::string_view text);
/// Draws `text` with its top at y: `color` fill, a lighter top row (the
/// game's text has a soft vertical gradient) and a dark 1px drop shadow.
/// Unknown characters draw as nothing (a space's width). Returns the width.
int drawText(Canvas &c, int x, int y, std::string_view text, Rgb color);
/// Splits `text` into lines no wider than `maxW` (at spaces; '\n' breaks).
/// Japanese, which has no spaces, breaks between any two kana or kanji,
/// keeping closing punctuation (、。」 small kana ...) off the start of a line
/// and opening brackets off its end.
std::vector<std::string> wrapText(std::string_view text, int maxW);

// --- Japanese glyphs -------------------------------------------------------

/// One kana or kanji: 10 x 11 pixels (ascent 9, descent 2), rows top first,
/// bit 9 the leftmost pixel. Drawn from one row above the Latin cap line, on
/// a 10 px pitch.
struct CjkGlyph {
  std::array<uint16_t, 11> rows{};
};
constexpr int kCjkW = 10, kCjkH = 11;
/// Replaces the kana and kanji the menus draw (a Japanese disc's own font,
/// built at runtime into game_assets/); an empty table goes back to the
/// bundled M+ BITMAP FONTS 10-dot font. `source` names it for logs and tests.
void setCjkGlyphs(std::map<char32_t, CjkGlyph> glyphs, std::string source);
/// "bundled" or the source given to setCjkGlyphs.
std::string cjkGlyphSource();
/// True when the menu font (Latin, accents or the Japanese glyphs) draws `cp`.
bool hasGlyph(char32_t cp);
/// The bundled table's text form (third_party/fonts/mplus/mplus_j10r.txt):
/// "<hex code point> <11 rows of hex>" per line, '#' comments.
std::map<char32_t, CjkGlyph> parseCjkTable(std::string_view text);

// Text colours, after the game's: light parchment white, a dim grey for
// what can't be chosen, a gold for headings, an amber for the asterisk.
constexpr Rgb kTextColor{232, 228, 214};
constexpr Rgb kDimColor{120, 124, 140};
constexpr Rgb kHeadColor{236, 206, 128};
constexpr Rgb kNoteColor{232, 176, 96};

// --- Frames ---------------------------------------------------------------

/// A menu window: a dark blue gradient body, slightly see-through, in a
/// two-tone frame (light outer edge, dark inner) with clipped corners.
void drawWindow(Canvas &c, int x, int y, int w, int h);
/// The highlight behind the row under the cursor.
void drawHighlight(Canvas &c, int x, int y, int w, int h);
/// The cursor: a small pointing triangle, its tip at (x, y + 4).
void drawCursor(Canvas &c, int x, int y);
/// A left (dir < 0) or right arrow for a value picker; dim when the value
/// can't move that way.
void drawArrow(Canvas &c, int x, int y, int dir, bool enabled);

/// A vertical scroll bar at (x, y), `h` tall: a faint track and a gold thumb
/// showing which `shown` of `total` entries, from `first`, are on show.
/// Nothing when everything fits.
void drawScrollBar(Canvas &c, int x, int y, int h, int total, int first, int shown);
/// A small diamond marking the setting in use.
void drawMark(Canvas &c, int x, int y);
/// The backdrop behind every menu: black, with a faint blue glow at the top.
void drawBackdrop(Canvas &c);

// --- Button icons ---------------------------------------------------------

/// The prompt-icon atlases (assets/icons/<family>.png and icons.toml), read
/// for drawing on a Canvas.
class IconAtlas {
public:
  bool load(const std::string &dir, std::string &err);
  /// For tests: one family from memory.
  void addFamily(const std::string &family, gpu::Image atlas,
                 std::map<std::string, std::array<int, 4>> rects);
  bool has(const std::string &family, const std::string &icon) const;
  /// Draws the icon with its top-left at (x, y); returns its width, or 0
  /// when the family or icon is unknown.
  int draw(Canvas &c, int x, int y, const std::string &family, const std::string &icon) const;
  /// The icon's size (0 x 0 when unknown).
  std::array<int, 2> size(const std::string &family, const std::string &icon) const;

private:
  struct Family {
    gpu::Image atlas;
    std::map<std::string, std::array<int, 4>> rects; // the native (16 px) rects
  };
  std::map<std::string, Family> families_;
};

/// One entry of the bottom prompt bar: icons (drawn left to right) and what
/// they do ("Select", "Back", "Change").
struct Prompt {
  std::vector<std::string> icons; // icon names in the shown family
  std::string label;
};

/// The prompt bar along the bottom of the screen, right-aligned like the
/// game's own hints. An icon the family lacks is written as text instead.
void drawPromptBar(Canvas &c, const IconAtlas &icons, const std::string &family,
                   const std::vector<Prompt> &prompts);

// --- Menus ----------------------------------------------------------------

/// What a press means to a menu, after the player's bindings and the
/// confirm/cancel layout.
enum class Action {
  None, Up, Down, Left, Right, Confirm, Back, PrevPage, NextPage,
  PrevStill, NextStill, // L2 / R2: the preview's picture (First Boot)
  Clear, // Delete / Square: unbind the highlighted input (Controls screen only)
  HelpUp, HelpDown, // right stick, mouse wheel, a swipe: scroll the help text a line
};

/// The action for a PS1 pad button (runtime/input/input.h BTN_*). `modern`:
/// Cross confirms and Circle goes back (the port's default); otherwise the
/// game's original layout, Circle confirms and Cross goes back. L1/R1 page;
/// L2/R2 flip a preview's picture.
Action actionForButton(uint16_t ps1Button, bool modern);
/// The PS1 button that confirms / goes back in that layout.
uint16_t confirmButton(bool modern);
uint16_t backButton(bool modern);

/// A button icon drawn in a row (the Controls screen): from `family`'s atlas,
/// or `text` where the atlas has no such icon.
struct RowIcon {
  std::string family, icon;
  std::string text;   // shown instead when the icon is missing ("" draws nothing)
  bool focus = false; // boxed: the cell the Confirm button will change
  bool dim = false;   // greyed (a fixed input)
};

struct Row {
  enum class Kind {
    Choice, // one of a set: the cursor previews it, Confirm picks it
    Picker, // a value changed with Left/Right, shown "< value >"
    Action, // does something on Confirm ("Continue")
  };
  Kind kind = Kind::Choice;
  std::string label;
  std::string value;       // Picker: the value shown
  bool marked = false;     // Choice: the setting in use (a diamond)
  bool canLeft = true;     // Picker: arrows lit
  bool canRight = true;
  bool enabled = true;
  /// Drawn at the bottom of the panel (above the footnote), set apart from
  /// the option rows by a divider and a gap: "Continue", "Start the game".
  /// Pinned rows come last in `rows`; the cursor still moves through them in
  /// order.
  bool pinned = false;
  /// An icon before the label, and cells of icons at the right (each a
  /// fixed width, matching `View::columnHeads`).
  RowIcon labelIcon;
  std::vector<RowIcon> icons;
};

/// One screen of a menu.
struct View {
  std::string title;    // the header: "FIRST BOOT", "SETTINGS"
  std::string heading;  // the page: "Screen filter"
  std::string pageInfo; // the header's right side: "3/9"
  std::vector<std::string> body; // paragraphs above the rows
  std::vector<Row> rows;
  int cursor = -1; // -1: nothing under the cursor yet
  /// A page with more rows than fit shows `maxRows` of them from `firstRow`
  /// (0: all); `cursor` stays an index into `rows`.
  int firstRow = 0, maxRows = 0;
  /// A page that slices its own rows out of a longer list: the list's length
  /// and the index of the first row on show (0: worked out from
  /// firstRow/maxRows). Either way, a list longer than what is shown gets a
  /// scroll bar on the right of the rows.
  int scrollTotal = 0, scrollFirst = 0;
  /// The row pitch (13; taller for rows that hold 16 px icons).
  int rowH = 13;
  /// Titles over the right-hand icon cells, in order (the Controls screen).
  std::vector<std::string> columnHeads;
  /// Width reserved on the right of the rows for `preview` (0: none).
  int previewW = 0;
  /// Draws a live preview in the rect it is given.
  std::function<void(Canvas &, int x, int y, int w, int h)> preview;
  /// The preview goes under the rows, as wide as they are, down to the
  /// footnote (for pages whose rows need the whole width); `previewW` only
  /// has to be non-zero then.
  bool previewBelow = false;
  /// Small print at the bottom of the body window ("* ...").
  std::string footnote;
  std::vector<Prompt> prompts;

  /// Tabs across the header in place of title / heading / pageInfo (the
  /// Settings categories): their names, the one on show, and the icons of
  /// the buttons that turn the page, drawn at the header's two ends. Tabs
  /// that don't fit scroll with the one on show; a < or > marks the side
  /// with more.
  std::vector<std::string> tabs;
  int tab = 0;
  std::string tabIconL, tabIconR;
  /// The footnote as a help box of fixed height (kHelpLines4 quarter lines:
  /// two lines and the top quarter of a third, so a longer text shows it
  /// goes on), scrolled `helpScroll` lines. The rows above never move with
  /// the help's length. With maxRows, the row after the last one shown peeks
  /// out a quarter of its height below the list when the list goes on.
  bool fixedHelp = false;
  int helpScroll = 0;
  /// The width of the canvas the view is laid out for (kCanvasW, or the
  /// wide picture's width in widescreen): the windows span it, so the rows,
  /// the help text and the tabs get the extra room. drawView goes by the
  /// canvas itself; layoutProblems() goes by this.
  int width = kCanvasW;
};

/// The fixed help box: two and a quarter lines.
constexpr int kHelpLines4 = 9;
/// How many lines `text` takes in the fixed help box, and how far it can
/// scroll (lines past the first two).
/// `width`: the canvas width (View::width).
int helpLines(const std::string &text, int width = kCanvasW);
int helpMaxScroll(const std::string &text, int width = kCanvasW);
/// With fixedHelp: how many whole rows of `v` fit above the help box (with
/// the quarter row that peeks out under them).
int rowsAboveHelp(const View &v);

/// Draws a whole menu screen: backdrop, header, body, rows, preview,
/// footnote and prompt bar.
void drawView(Canvas &c, const View &v, const IconAtlas &icons, const std::string &family);

/// A small window of rows over a picture already on `c` (the in-game live
/// previews, ROADMAP "In-game live preview"): sits at the bottom, just above
/// the prompt bar, `rows` drawn as in drawView (Picker rows with their
/// arrows), the highlight and cursor on `cursor`. Drawn with the same window
/// frame and font as every other port menu.
void drawRowsPanel(Canvas &c, const std::vector<Row> &rows, int cursor);

/// What drawView would draw outside its panels for `v`: a header that runs
/// into the page number, a label that runs into its value, rows or wrapped
/// paragraphs that spill past the body window or onto the footnote, a prompt
/// bar wider than the screen (icons counted at 16 px). One line per problem;
/// empty when everything fits. The translations are tested against it.
std::vector<std::string> layoutProblems(const View &v);

/// The Up/Down cursor over `rows`: skips disabled rows, wraps around; from -1
/// (nothing yet) Down goes to the first row and Up to the last.
int moveCursor(const std::vector<Row> &rows, int cursor, int step);

} // namespace ps1::ui
