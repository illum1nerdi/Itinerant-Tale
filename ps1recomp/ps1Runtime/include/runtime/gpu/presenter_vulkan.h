#pragma once

// Vulkan presenter. Loads Vulkan through SDL at runtime (no link-time loader
// dependency), composes the display area on the CPU (composeDisplay, shared
// with the display dump) and shows it with transfer-only commands:
//   staging buffer -> source image -> nearest integer prescale -> linear blit
//   into the swapchain image's 4:3 viewport.
// The integer prescale followed by a linear blit approximates the OpenGL
// presenter's sharp-bilinear shader without needing SPIR-V.

#include "runtime/gpu/presenter.h"

#include <SDL2/SDL.h>
#include <cstdint>
#include <string>
#include <vector>

namespace ps1::gpu {

struct VulkanState; // backend objects and function pointers (presenter_vulkan.cpp)

class PresenterVulkan : public Presenter {
public:
  explicit PresenterVulkan(GPU &gpu);
  ~PresenterVulkan() override;

  bool init(const std::string &windowTitle) override;
  void renderFrame() override;
  void destroy() override;
  const char *name() const override { return "Vulkan"; }
  SDL_Window *window() const override { return window_; }

  // Why init() failed (empty on success), and the chosen GPU's name.
  const std::string &failure() const { return failure_; }
  std::string deviceName() const;

private:
  bool fail(const std::string &why);
  bool createSwapchain();
  void destroySwapchain();
  bool ensurePrescale(uint32_t w, uint32_t h);

  GPU &gpu_;
  SDL_Window *window_ = nullptr;
  VulkanState *vk_ = nullptr;
  std::string failure_;
  bool videoInit_ = false;       // this presenter's SDL video subsystem ref
  bool sdlVulkanLoaded_ = false; // SDL_Vulkan_LoadLibrary succeeded
  bool needRecreate_ = false;    // swapchain out of date / suboptimal
  int lastDrawW_ = 0, lastDrawH_ = 0;
  std::vector<uint8_t> rgb_; // composed RGB888 display
  std::vector<Color16> snapVram_; // VRAM of the snapshot being presented
};

} // namespace ps1::gpu
