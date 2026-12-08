#include "runtime/gpu/presenter.h"
#include "runtime/gpu/presenter_vulkan.h"
#include "runtime/gpu/renderer_opengl.h" // desktop GL 3.3, or GLES 3.0 (PS1_GLES: Android)

#include <cstdlib>
#include <fmt/format.h>

namespace ps1::gpu {

std::unique_ptr<Presenter> makePresenter(GPU &gpu, const std::string &requested,
                                         const std::string &windowTitle) {
  std::string want = requested;
  // PS1_PRESENTER, then PS1_RENDERER (the older name): the same choice.
  for (const char *var : {"PS1_PRESENTER", "PS1_RENDERER"})
    if (want.empty())
      if (const char *e = std::getenv(var))
        want = e;
  if (want.empty())
    want = "vulkan";
  // "gles" and "opengl" name the one GL presenter: GLES 3.0 on Android,
  // desktop GL 3.3 elsewhere.
  if (want == "gles" || want == "gl")
    want = "opengl";
  if (want != "vulkan" && want != "opengl") {
    fmt::print(stderr, "[Presenter] unknown renderer '{}'; using the default (Vulkan)\n", want);
    want = "vulkan";
  }

  if (want == "vulkan") {
    auto vk = std::make_unique<PresenterVulkan>(gpu);
    if (vk->init(windowTitle)) {
      fmt::print("[Presenter] Vulkan ({})\n", vk->deviceName());
      return vk;
    }
    const std::string why = vk->failure();
    vk->destroy();
    fmt::print(stderr, "[Presenter] Vulkan unavailable ({}); falling back to OpenGL\n", why);
  }

  auto gl = std::make_unique<RendererOpenGL>(gpu);
  if (gl->init(windowTitle)) {
    fmt::print("[Presenter] {}\n", gl->name());
    return gl;
  }
  gl->destroy();
  return nullptr;
}

} // namespace ps1::gpu
