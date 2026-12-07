#pragma once
// A whole picture the host draws instead of the game's (the First Boot and
// Settings menus, runtime/ui/menu.h). While one is shown, the presenters take
// it in place of the composed display area: the same path as a 24-bit or
// true-colour picture, so it is scaled exactly like the game (Integer or Fill
// screen, never stretched) and goes through the screen filter, signal and
// brightness/gamma like the game would. That is what makes the menus' live
// previews free.
//
// The image is RGB888 at the PS1's resolution (320x240 for the menus).

#include <cstdint>
#include <mutex>
#include <vector>

namespace ps1::gpu {

class HostScreen {
public:
  /// Shows `rgb` (w x h, 3 bytes a pixel, top row first) from the next
  /// presented frame on.
  void show(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h);
  /// Back to the game's picture.
  void hide();
  bool active() const;
  /// The picture on show, if any: copies it into `rgb` and sets w, h.
  bool copy(std::vector<uint8_t> &rgb, uint32_t &w, uint32_t &h) const;

private:
  mutable std::mutex mu_;
  std::vector<uint8_t> rgb_;
  uint32_t w_ = 0, h_ = 0;
  bool active_ = false;
};

/// The process-wide one: the host's menus set it, the presenters read it.
HostScreen &hostScreen();

} // namespace ps1::gpu
