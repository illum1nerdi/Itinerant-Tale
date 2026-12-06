#pragma once

// A presenter shows the PS1 display area in the host window. Two backends:
// Vulkan (the default) and OpenGL 3.3 (the fallback). See makePresenter.

#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include <SDL2/SDL.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ps1::gpu {

/// Where the PS1 picture goes inside a window of `w` x `h` pixels: the
/// largest centred 4:3 box (the TV shape, whatever the pixel width).  Any
/// scale is fine -- the sharp-bilinear shader keeps pixels even.
struct Viewport {
  int x, y, w, h;
};
inline Viewport fitViewport(int w, int h) {
  int vh = h;
  int vw = vh * 4 / 3;
  if (vw > w) {
    vw = w;
    vh = w * 3 / 4;
  }
  return {(w - vw) / 2, (h - vh) / 2, vw, vh};
}

class Presenter {
public:
  virtual ~Presenter() = default;

  // Create the window and the backend's device state. On failure, log why;
  // the caller may then destroy() this presenter and try another.
  virtual bool init(const std::string &windowTitle) = 0;

  // Show the display snapshot taken at the last VBlank.
  virtual void renderFrame() = 0;

  // Backend-specific event hook (the main loop owns SDL_PollEvent).
  virtual bool processEvents() { return true; }

  // Release everything init() created, including the window. Idempotent.
  virtual void destroy() = 0;

  virtual const char *name() const = 0;

  // The host window (null before init / after destroy).
  virtual SDL_Window *window() const = 0;

  // Takes the last VBlank snapshot once and renders it through each of
  // `filters` (a filter with its settings) into an offscreen `w` x `h` image (the picture in its 4:3 box,
  // black bars around it), read back as RGB888, top row first: exactly what
  // the window would show at that size, the same frame in every image. For
  // screenshots of the filters (PS1_SHOT_FILTERS). `images[i]` is left empty
  // when filters[i] failed. Call between frames, on the presenting thread;
  // false if unsupported or nothing could be captured.
  virtual bool capture(const std::vector<FilterParams> &filters, uint32_t w, uint32_t h,
                       std::vector<std::vector<uint8_t>> &images) {
    (void)filters, (void)w, (void)h, (void)images;
    return false;
  }
};

// Pick the backend: `requested` is "vulkan", "opengl" or "" (default:
// Vulkan). Falls back to OpenGL, with a log line saying why, when Vulkan
// can't start. PS1_VULKAN_BLOCK=1 makes Vulkan fail on purpose (to test the
// fallback). Returns nullptr only when no backend could start.
std::unique_ptr<Presenter> makePresenter(GPU &gpu, const std::string &requested,
                                         const std::string &windowTitle);

} // namespace ps1::gpu
