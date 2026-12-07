#include "runtime/gpu/host_screen.h"

namespace ps1::gpu {

HostScreen &hostScreen() {
  static HostScreen screen;
  return screen;
}

void HostScreen::show(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h) {
  std::lock_guard<std::mutex> lock(mu_);
  // Both presenters' source textures are VRAM-sized (1024x512).
  if (w == 0 || h == 0 || w > 1024 || h > 512 || rgb.size() < static_cast<size_t>(w) * h * 3) {
    active_ = false;
    return;
  }
  rgb_.assign(rgb.begin(), rgb.begin() + static_cast<size_t>(w) * h * 3);
  w_ = w;
  h_ = h;
  active_ = true;
}

void HostScreen::hide() {
  std::lock_guard<std::mutex> lock(mu_);
  active_ = false;
}

bool HostScreen::active() const {
  std::lock_guard<std::mutex> lock(mu_);
  return active_;
}

bool HostScreen::copy(std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (!active_)
    return false;
  rgb.assign(rgb_.begin(), rgb_.end());
  w = w_;
  h = h_;
  return true;
}

} // namespace ps1::gpu
