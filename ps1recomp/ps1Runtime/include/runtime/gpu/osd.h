#pragma once
// On-screen indicators the host draws over the game picture: never in VRAM,
// so the game can't see or overwrite them. They are painted into the
// composed display image (RGB888, PS1 resolution) right before it is shown,
// so they scale with the picture and keep its pixel look. The display
// snapshot dumps (disp_*.ppm) get them too: shots show what the window shows.

#include <atomic>
#include <cstdint>
#include <vector>

namespace ps1::gpu {

struct Osd {
  /// The game runs faster than real time (the fast-forward button is held).
  std::atomic<bool> fastForward{false};
};

/// The process-wide indicator state: the host sets it, the presenters read it.
Osd &osd();

/// Paints the active indicators into `rgb` (w x h, 3 bytes a pixel).
/// Fast forward: a ">>" glyph in the top-right corner, light with a dark
/// outline, sized for a 320x240 picture and scaled up for wider or
/// interlaced modes so it keeps its shape once the image is stretched to 4:3.
void drawOsd(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, bool fastForward);

} // namespace ps1::gpu
