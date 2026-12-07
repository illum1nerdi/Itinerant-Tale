#include "runtime/gpu/presenter.h"
#include "runtime/gpu/presenter_vulkan.h"
#if !defined(__ANDROID__) // Android: Vulkan only (the GL presenter is desktop GL 3.3)
#include "runtime/gpu/renderer_opengl.h"
#endif

#include <cstdlib>
#include <fmt/format.h>

namespace ps1::gpu {

std::unique_ptr<Presenter> makePresenter(GPU &gpu, const std::string &requested,
                                         const std::string &windowTitle) {
  std::string want = requested;
  if (want.empty())
    if (const char *e = std::getenv("PS1_RENDERER"))
      want = e;
  if (want.empty())
    want = "vulkan";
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

#if defined(__ANDROID__)
  return nullptr;
#else
  auto gl = std::make_unique<RendererOpenGL>(gpu);
  if (gl->init(windowTitle)) {
    fmt::print("[Presenter] OpenGL\n");
    return gl;
  }
  gl->destroy();
  return nullptr;
#endif
}

} // namespace ps1::gpu
