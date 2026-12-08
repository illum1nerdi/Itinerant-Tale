#pragma once
// Where the PS1 picture goes in the window, and how the window itself is
// shown. Pure math and names, no SDL: the presenters call layoutPicture()
// every frame with the drawable size and the current display mode, so the
// picture re-fits by itself when the game switches mode (320x224 gameplay,
// the 512x448 interlaced title) or the window/display changes.
//
// Settings: controls.toml [display] `mode` and `scaling`, PS1_DISPLAY_MODE /
// PS1_SCALING, --fullscreen / --windowed / --scaling; F11 or Alt+Enter
// toggles full screen, F7 cycles the scaling. (A controller-reachable switch
// belongs in the future Settings > Video menu.)

#include <string_view>

namespace ps1::gpu {

/// A rectangle in window pixels (origin top-left).
struct Viewport {
  int x, y, w, h;
};

/// How the picture is scaled to the window.
enum class Scaling : int {
  Integer = 0, // the default: the largest whole multiple that fits, square
               // pixels, centred on black (320x224 -> 4x on 1080p, 6x on 1440p)
  Fit,         // the largest centred 4:3 box (the TV shape), any scale; the
               // sharp-bilinear look keeps pixels even
  Count
};

/// How the window is shown.
enum class WindowMode : int {
  Fullscreen = 0, // the default: borderless, desktop-sized, on the current display
  Windowed,       // a PS1_WINDOW_SCALE x 800x600 window
  Count
};

/// "integer", "fit". (There is no stretch mode: the picture never scales one
/// axis without the other.)
const char *scalingName(Scaling s);
/// Case-insensitive; "pixel" and "pixel-perfect" also mean integer, "aspect"
/// "4:3", "fill" and the retired "stretch" mean fit.
bool parseScaling(std::string_view name, Scaling &out);
/// True for the retired "stretch" name (parseScaling maps it to fit); callers
/// log a note.
bool isRetiredStretch(std::string_view name);
/// The next scaling (`step` = +1) or the previous one (-1), wrapping.
Scaling cycleScaling(Scaling s, int step);

/// "fullscreen", "windowed".
const char *windowModeName(WindowMode m);
/// Case-insensitive; "borderless" and "full" also mean fullscreen, "window"
/// means windowed.
bool parseWindowMode(std::string_view name, WindowMode &out);

/// The picture's size in square pixels of the PS1's 320-wide, progressive
/// modes. Every PS1 mode spans the same width and height of a TV: a 512-wide
/// pixel is 5/8 of a 320-wide one (dot clock dividers 10/8/7/5/4 for widths
/// 256/320/368/512/640), and a line of a 480-line (`interlaced`: GPUSTAT
/// bits 19 and 22) mode is half as tall. So 320x224 stays 320x224, the
/// 512x448 interlaced title is 320x224 too, 640x480 and 256x240 are 320x240.
/// Unknown widths keep their size.
struct PictureSize {
  int w, h;
};
PictureSize logicalPictureSize(int srcW, int srcH, bool interlaced);

/// The integer scale is taken from this envelope, not the picture itself: at
/// least 320x240 (the logical picture, if larger). So a 224-line and a
/// 240-line mode get the same multiple, and the picture never changes scale
/// when the game switches between them (the 224-line one just has taller
/// black bars). The cost: where 224 lines would fit one more multiple than
/// 240 (2560x1600: 7x vs 6x; 1600x900 and 1440x900: 4x vs 3x; 2880x1800:
/// 8x vs 7x), the 224-line picture is one multiple smaller. 1080p (4x),
/// 1440p (6x), 4K (9x), 1280x800 (3x), 1920x1200 (5x), 1680x1050 (4x), 720p
/// and 768p (3x) lose nothing.
PictureSize scaleEnvelope(const PictureSize &logical);

/// The largest centred 4:3 box inside `w` x `h` (Scaling::Fit).
Viewport fitViewport(int w, int h);

/// The whole multiple of the scale envelope (scaleEnvelope of the logical
/// picture size) that fits `outW` x `outH`; 0 when even 1x does not fit.
int integerScale(int outW, int outH, int srcW, int srcH, bool interlaced);

/// Where a `srcW` x `srcH` PS1 picture (`interlaced`: a 480-line mode) goes
/// in an `outW` x `outH` window:
///   Integer: integerScale() x the logical size, centred. A window smaller
///            than the envelope at 1x scales it down to fit instead (the
///            same fraction for every mode).
///   Fit:     fitViewport().
/// An empty window or source gives an empty rectangle.
///
/// Widescreen (widescreen.h): `boxW` is the wide picture's logical width
/// (e.g. 428 for 16:9; 320 = 4:3). The scale is then chosen for a box that
/// wide (Integer: the envelope is at least `boxW` wide; Fit: the largest box
/// of that shape), and the picture keeps its own logical width in it, so a
/// 4:3 picture is pillarboxed at the same height as the wide one. Both axes
/// always scale together.
Viewport layoutPicture(int outW, int outH, int srcW, int srcH, bool interlaced, Scaling s,
                       int boxW = 320);

/// Overscan (the Video setting): the border a TV's bezel hid, in logical
/// (320-wide, progressive) pixels per side. Vagrant Story's display range
/// already shows only 224 of the 240 lines, its HUD starts 9 lines down and
/// its status figure reaches the last line, so only 4 lines go top and
/// bottom; at the sides 8 columns go (its menus bleed into them, the HUD
/// starts at column 10). In widescreen a wide picture keeps its sides (the
/// extra width is the port's, not the TV's); a 4:3 picture in widescreen
/// (cutscenes, menus) loses them like at 4:3.
struct Overscan {
  int l = 0, t = 0, r = 0, b = 0;
  bool none() const { return l == 0 && t == 0 && r == 0 && b == 0; }
};
constexpr int kOverscanSide = 8, kOverscanLines = 4;
/// The crop for a picture of logical width `logicalW` shown in a box
/// `boxW` wide (widescreen.h; 320 = 4:3).
Overscan overscanCrop(int logicalW, int boxW);

/// Where a picture goes, and which part of it shows.
struct PictureLayout {
  Viewport vp;   // the part that shows, in window pixels
  Viewport full; // the whole picture at the same scale (larger than vp,
                 // reaching past it by the crop; equal to vp without one)
  /// The part that shows, in the picture's 0..1 coordinates: x, y, w, h.
  float crop[4] = {0.0f, 0.0f, 1.0f, 1.0f};
};

/// layoutPicture(), with the overscan crop when `overscan` is on: the
/// visible part (the logical picture less overscanCrop()) is scaled
/// uniformly to fill: Integer takes the largest whole multiple of the
/// visible envelope (at least the box's visible width by 216 lines), Fit
/// the largest scale at which it fits. Off: exactly layoutPicture().
PictureLayout layoutPictureOverscan(int outW, int outH, int srcW, int srcH, bool interlaced,
                                    Scaling s, int boxW, bool overscan);

/// The default windowed size, in real pixels, for a display whose desktop
/// scale is `dpiScale` (1.0 = 100%, 1.5 = 150%, ...). `userScale` is
/// PS1_WINDOW_SCALE times the presenters' 800x600 (default 2). `areaW` x
/// `areaH` is the room the window may take (90% of the usable area, or its
/// left third). At 100% the window is 800*userScale x 600*userScale, shrunk
/// (both axes together) to fit the area. Above 100% it grows by the scale
/// factor, so it looks the same size beside other apps, and snaps to a whole
/// multiple of 320x240 (the picture's envelope), so integer scaling stays
/// exact; it steps down to a smaller multiple until it fits the area. Always
/// 4:3.
struct WindowSize {
  int w, h;
};
WindowSize chooseWindowSize(double userScale, double dpiScale, int areaW, int areaH);

} // namespace ps1::gpu
