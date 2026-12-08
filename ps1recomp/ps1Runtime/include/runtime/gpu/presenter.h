#pragma once

// A presenter shows the PS1 display area in the host window. Two backends:
// Vulkan (the default) and OpenGL (the fallback: desktop GL 3.3, or GLES 3.0
// on Android). See makePresenter.

#include "runtime/gpu/frame_pacing.h"
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/screen_filter.h"
#include <SDL2/SDL.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ps1::gpu {

// Where the picture goes in the window: layoutPicture() and the Scaling
// modes (runtime/gpu/display_layout.h, via screen_filter.h).

class Presenter {
public:
  virtual ~Presenter() = default;

  // Create the window and the backend's device state. On failure, log why;
  // the caller may then destroy() this presenter and try another.
  virtual bool init(const std::string &windowTitle) = 0;

  // Show the display snapshot taken at the last VBlank. Paced (setPaced),
  // after setPlan(): what that plan says (a held picture, black, a beam
  // sub-frame); without a fresh plan, the snapshot, lit.
  virtual void renderFrame() = 0;

  // Display-paced presentation (frame_pacing.h): true presents once per
  // display refresh (Vulkan FIFO, GL swap interval 1) with at most one
  // frame queued; false (the default) presents unpaced, as soon as a frame
  // exists. Takes effect at the next frame.
  virtual void setPaced(bool on) { paced_ = on; }
  bool paced() const { return paced_; }
  // Paced: waits until the next display refresh begins (the previous
  // present is on screen and its image free) and returns that time, steady
  // ns; 0 when there was nothing to wait on (a minimised window). Unpaced:
  // returns at once.
  virtual int64_t awaitRefresh() { return steadyNowNs(); }
  // Paced: the plan for the next renderFrame().
  void setPlan(const RefreshPlan &p) {
    plan_ = p;
    planFresh_ = true;
  }

  // Backend-specific event hook (the main loop owns SDL_PollEvent).
  virtual bool processEvents() { return true; }

  // Release everything init() created, including the window. Idempotent.
  virtual void destroy() = 0;

  virtual const char *name() const = 0;

  // The host window (null before init / after destroy).
  virtual SDL_Window *window() const = 0;

  // Takes the last VBlank snapshot once and renders it through each of
  // `filters` (a filter with its settings) into an offscreen `w` x `h` image (the picture laid
  // out by its params' scaling, black around it), read back as RGB888, top row first: exactly what
  // the window would show at that size, the same frame in every image. For
  // screenshots of the filters (PS1_SHOT_FILTERS). `images[i]` is left empty
  // when filters[i] failed. Call between frames, on the presenting thread;
  // false if unsupported or nothing could be captured.
  virtual bool capture(const std::vector<FilterParams> &filters, uint32_t w, uint32_t h,
                       std::vector<std::vector<uint8_t>> &images) {
    (void)filters, (void)w, (void)h, (void)images;
    return false;
  }

protected:
  bool paced_ = false;
  RefreshPlan plan_;
  bool planFresh_ = false;
  // The plan for this frame (consumed): a fresh one, else a lit new picture.
  RefreshPlan takePlan() {
    RefreshPlan p = planFresh_ ? plan_ : RefreshPlan{};
    planFresh_ = false;
    return p;
  }
};

// Pick the backend: `requested` is "vulkan", "opengl" (also "gles") or ""
// (then PS1_PRESENTER, or PS1_RENDERER; default: Vulkan). Falls back to OpenGL, with a log line saying why, when Vulkan
// can't start. PS1_VULKAN_BLOCK=1 makes Vulkan fail on purpose (to test the
// fallback). Returns nullptr only when no backend could start.
std::unique_ptr<Presenter> makePresenter(GPU &gpu, const std::string &requested,
                                         const std::string &windowTitle);

} // namespace ps1::gpu
