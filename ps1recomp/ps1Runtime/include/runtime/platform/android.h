// Android host glue (src/platform/android_main.cpp; the Java side is
// android/app/src/main/java/io/github/itineranttale/ItinerantActivity.java).
//
// SDLActivity loads the game as libItinerantTale.so and calls SDL_main, which
// moves into the app's own storage folder (so the desktop's relative paths --
// memcards/, settings.toml, game_assets/, bug_reports/ -- land there) and
// runs main() on a thread with a desktop-sized stack.
#pragma once

#if defined(__ANDROID__)

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <pthread.h>
#include <string>
#include <system_error>

namespace ps1::platform {

// A std::thread look-alike with a big stack. Bionic gives every thread 1 MB;
// the desktop game thread has 64 MB (Windows link option) or 8 MB (glibc),
// and recompiled guest code nests deeply.
class BigStackThread {
public:
  static constexpr std::size_t kDefaultStack = std::size_t(64) << 20;

  template <class F> explicit BigStackThread(F &&f, std::size_t stackBytes = kDefaultStack) {
    auto fn = std::make_unique<std::function<void()>>(std::forward<F>(f));
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stackBytes);
    const int rc = pthread_create(&thread_, &attr, &run, fn.get());
    pthread_attr_destroy(&attr);
    if (rc != 0)
      throw std::system_error(rc, std::generic_category(), "pthread_create");
    fn.release(); // the thread owns it now
    joinable_ = true;
  }
  BigStackThread(const BigStackThread &) = delete;
  BigStackThread &operator=(const BigStackThread &) = delete;
  ~BigStackThread() {
    if (joinable_)
      std::terminate(); // as std::thread
  }

  bool joinable() const { return joinable_; }
  void join() {
    pthread_join(thread_, nullptr);
    joinable_ = false;
  }
  void detach() {
    pthread_detach(thread_);
    joinable_ = false;
  }
  pthread_t native_handle() const { return thread_; }

private:
  static void *run(void *p) {
    std::unique_ptr<std::function<void()>> fn(static_cast<std::function<void()> *>(p));
    (*fn)();
    return nullptr;
  }
  pthread_t thread_{};
  bool joinable_ = false;
};

// Opens the system file picker (Storage Access Framework, ACTION_OPEN_DOCUMENT)
// and blocks until the player chooses a file or backs out. The result is a
// path the disc readers can open: /proc/self/fd/<n> for a descriptor the
// Java side opened (and keeps open for the life of the process). The choice
// is remembered (a persisted URI permission) and handed to the next launch as
// PS1_DISC.
std::optional<std::string> pickDiscImage();

// The on-screen touch buttons (android/.../TouchControls.java, a View over
// the game): the PS1 buttons (input::BTN_* bits) the fingers hold now, plus
// kTouchFastForward. Zero while the overlay is hidden. A button tapped and
// let go since the last call is included once. Main thread only.
inline constexpr uint32_t kTouchFastForward = 1u << 16;
uint32_t touchButtons();
// A finger dragged over the overlay on no button (the Settings menu's help
// text scrolls by it): its upward travel since the last call, as a fraction
// of the view's height (negative: down). Main thread only.
float takeTouchSwipe();
// The Settings menu's choices: the overlay on (it still hides itself while a
// gamepad is connected) and its opacity, 10..100 percent.
/// `pictureAspectX100`: the picture's width over height times 100 (133 at 4:3),
/// so the buttons stay in the side bars.
void setTouchControls(bool enabled, int opacityPercent, int pictureAspectX100);

// The second screen (runtime/ui/second_screen.h) on a second display
// (android/.../SecondScreen.java: a Presentation on the dual-screen
// handheld's bottom screen, found with DisplayManager; follows hot-plug).
// The size in pixels of the display it would use; false when there is none.
bool secondScreenDisplay(int &w, int &h);
// Shows an RGB888 picture there, scaled to fit (nearest neighbour), opening
// the Presentation first if needed. Main thread; cheap enough to call at
// 30 Hz for a 320-wide picture.
void secondScreenShow(const uint8_t *rgb, int w, int h);
// Closes the Presentation (the setting was turned off).
void secondScreenHide();
// A tap on the second screen since the last call, in the picture's own
// 0..1 coordinates; false when there was none.
bool secondScreenTakeTap(float &x, float &y);

} // namespace ps1::platform

#endif // __ANDROID__
