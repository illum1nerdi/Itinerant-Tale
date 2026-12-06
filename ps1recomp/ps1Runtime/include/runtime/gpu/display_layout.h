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
  Stretch,     // the whole window, aspect ignored
  Count
};

/// How the window is shown.
enum class WindowMode : int {
  Fullscreen = 0, // the default: borderless, desktop-sized, on the current display
  Windowed,       // a PS1_WINDOW_SCALE x 800x600 window
  Count
};

/// "integer", "fit", "stretch".
const char *scalingName(Scaling s);
/// Case-insensitive; "pixel" and "pixel-perfect" also mean integer, "aspect"
/// and "4:3" mean fit, "fill" means stretch.
bool parseScaling(std::string_view name, Scaling &out);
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
/// 256/320/368/512/640), and a 480-line interlaced line is half as tall. So
/// 320x224 stays 320x224, the 512x448 title is 320x224 too, 640x480 and
/// 256x240 are 320x240, and the integer-scaled picture keeps its size and
/// shape when the game changes mode. Unknown widths keep their size.
struct PictureSize {
  int w, h;
};
PictureSize logicalPictureSize(int srcW, int srcH);

/// The largest centred 4:3 box inside `w` x `h` (Scaling::Fit).
Viewport fitViewport(int w, int h);

/// The whole multiple of the logical picture size (logicalPictureSize) that
/// fits `outW` x `outH`; 0 when even 1x does not fit.
int integerScale(int outW, int outH, int srcW, int srcH);

/// Where a `srcW` x `srcH` PS1 picture goes in an `outW` x `outH` window:
///   Integer: integerScale() x the logical size, centred. A window smaller
///            than 1x gets the largest box of the logical shape instead.
///   Fit:     fitViewport().
///   Stretch: the whole window.
/// An empty window or source gives an empty rectangle.
Viewport layoutPicture(int outW, int outH, int srcW, int srcH, Scaling s);

} // namespace ps1::gpu
