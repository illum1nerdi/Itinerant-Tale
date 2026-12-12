#pragma once

// Vulkan presenter. Loads Vulkan through SDL at runtime (no link-time loader
// dependency), composes the display area on the CPU (composeDisplay, shared
// with the display dump) and shows it. The default look (screen filter
// "none") uses transfer-only commands:
//   staging buffer -> source image -> nearest integer prescale -> linear blit
//   into the swapchain image's viewport (layoutPicture; 1:1 for a 320-wide
//   picture at integer scale).
// The integer prescale followed by a linear blit approximates the OpenGL
// presenter's sharp-bilinear shader. Every other screen filter is a
// fragment-shader pass over the source image (shaders/present.frag, SPIR-V
// built at compile time; runtime/gpu/screen_filter.h).

#include "runtime/gpu/presenter.h"
#include "runtime/gpu/display_layout.h"

#include <SDL2/SDL.h>
#include <cstdint>
#include <string>
#include <vector>

namespace ps1::gpu {

struct VulkanState; // backend objects and function pointers (presenter_vulkan.cpp)
class HrReplayVk;   // the high-res pass's GPU replay (hr_replay_vk.h)

class PresenterVulkan : public Presenter {
public:
  explicit PresenterVulkan(GPU &gpu);
  ~PresenterVulkan() override;

  bool init(const std::string &windowTitle) override;
  void renderFrame() override;
  void setPaced(bool on) override;
  int64_t awaitRefresh() override;
  void destroy() override;
  const char *name() const override { return "Vulkan"; }
  SDL_Window *window() const override { return window_; }
  bool capture(const std::vector<FilterParams> &filters, uint32_t w, uint32_t h,
               std::vector<std::vector<uint8_t>> &images) override;

  // Why init() failed (empty on success), and the chosen GPU's name.
  const std::string &failure() const { return failure_; }
  std::string deviceName() const;

private:
  bool fail(const std::string &why);
  bool createSwapchain();
  void destroySwapchain();
  bool ensurePrescale(uint32_t w, uint32_t h);
  bool filtersReady() const;
  bool captureOne(const FilterParams &filter, uint32_t outW, uint32_t outH, uint32_t w, uint32_t h,
                  uint32_t scale,
                  bool lines480, std::vector<uint8_t> &out);
  bool preparePrescale(const Viewport &vp, uint32_t w, uint32_t h);
  void benchGlow(const FilterParams &filter, const PictureLayout &layout, uint32_t outW,
                 uint32_t outH, uint32_t w, uint32_t h, uint32_t scale);
  void fillStaging(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h);
  // fromReplay: from the GPU replay's composed image instead of staging.
  void recordUpload(uint32_t w, uint32_t h, bool forShader, bool fromReplay = false);
  // The snapshot's picture, as composePresentSnapshot makes it, or composed
  // by the GPU replay: then into `rgb` only when needRgb, else it stays on
  // the GPU (gpuOnly).
  void composeSnapshot(std::vector<uint8_t> &rgb, DisplayState &ds, uint32_t &w, uint32_t &h,
                       uint32_t &scale, bool needRgb, bool &gpuOnly);

  GPU &gpu_;
  SDL_Window *window_ = nullptr;
  VulkanState *vk_ = nullptr;
  std::string failure_;
  bool videoInit_ = false;       // this presenter's SDL video subsystem ref
  bool sdlVulkanLoaded_ = false; // SDL_Vulkan_LoadLibrary succeeded
  bool needRecreate_ = false;    // swapchain out of date / suboptimal
  bool surfaceLost_ = false;     // the window's VkSurface must be made again
  int lastDrawW_ = 0, lastDrawH_ = 0;
  std::vector<uint8_t> rgb_; // composed RGB888 display
  std::vector<Color16> snapVram_; // VRAM of the snapshot being presented
  std::vector<uint8_t> capRgb_;    // composed picture for capture()
  bool filterWarned_ = false;      // logged that filters are unavailable
  // Paced presentation (frame_pacing.h): the image awaitRefresh() acquired,
  // and when; the picture on show (held between pictures) and the one
  // before it (the beam simulation's previous period).
  bool ensureSwapchain();
  bool acquire(uint32_t &idx, bool wait);
  void dropAcquired();
  bool acquired_ = false;
  uint32_t acquiredIdx_ = 0;
  int64_t acquiredAt_ = 0;
  bool havePic_ = false, picHost_ = false;
  uint32_t picW_ = 0, picH_ = 0, picScale_ = 1, prevW_ = 0, prevH_ = 0;
  DisplayState picDs_{};
  std::vector<uint8_t> prevRgb_;
  HrReplayVk *hrReplay_ = nullptr; // null: no GPU replay on this device
  bool picGpu_ = false;            // the picture on show is only on the GPU
};

} // namespace ps1::gpu
