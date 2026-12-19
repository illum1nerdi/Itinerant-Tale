// Checks the high-res pass's GPU replay (ps1recomp/ps1Runtime/include/runtime/gpu/hr_gpu.h)
// against the CPU shadow pass, headless (EGL, no window): two GPUs get the
// same random GP0 stream (textures and CLUTs uploaded, fills, sprites, and
// polygons of every kind: flat, Gouraud, 4/8/15-bit textured, raw,
// semi-transparent in all four modes, dithered, texture windows), one with
// the CPU pass and one recording for the GPU; after each frame both N x
// pictures are composed and compared sample by sample. No game data.
//
// Build (Linux, after a CMake build in <build>, which makes libps1Runtime_lib.a
// and the generated shader header):
//   R=ps1recomp/ps1Runtime B=<build>/ps1recomp/ps1Runtime
//   g++ -O2 -std=c++20 [-DPS1_GLES] -I$R/include -I$B/shaders \
//     -Ips1recomp/third_party/fmt/include -Ips1recomp/third_party/toml11/include \
//     tools/hr_gpu_test.cpp -o hr_gpu_test $B/libps1Runtime_lib.a <the lib's deps> \
//     -lEGL -l(GLESv2|OpenGL)
// (tools/hr_gpu_test.sh does this.) Run: hr_gpu_test [--n 2..4] [--frames F]
// [--polys P] [--seed S] [--shots DIR] [--wide W] (W 428: 16:9 widescreen, the
// wide buffers: most polygons tagged as 3D, plus lines, framebuffer copies,
// uploads into the picture and the mask bit). On Windows the GL context is a
// hidden SDL window's. Exit status 0 when every frame is within
// the tolerance (--max-diff-pct, default 0.5% of samples differing).
#include "runtime/gpu/gpu.h"
#include "runtime/gpu/vram_dump.h"
#include "runtime/gpu/widescreen.h"
#if defined(_WIN32)
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <SDL_loadso.h>
#endif
#if defined(PS1_HR_TEST_VK)
// The Vulkan replayer instead (hr_replay_vk.h), on the first Vulkan device
// (Mesa's lavapipe is enough), loaded with dlopen.
#include "runtime/gpu/hr_replay_vk.h"
#include "runtime/gpu/presenter_vulkan.h"
#if !defined(_WIN32)
#include <dlfcn.h>
#endif
#else
#include "runtime/gpu/hr_replay_gl.h"

#if !defined(_WIN32)
#if !defined(PS1_GLES)
extern "C" void glGetTexImage(GLenum, GLint, GLenum, GLenum, void *);
#endif
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif
#endif
#include <chrono>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using ps1::gpu::GPU;

namespace {

#if defined(PS1_HR_TEST_VK)
bool makeVulkan(ps1::gpu::HrReplayVk::Device &d) {
#if defined(_WIN32)
  void *lib = SDL_LoadObject("vulkan-1.dll");
  void *sym = lib ? SDL_LoadFunction(lib, "vkGetInstanceProcAddr") : nullptr;
#else
  void *lib = dlopen("libvulkan.so.1", RTLD_NOW);
  void *sym = lib ? dlsym(lib, "vkGetInstanceProcAddr") : nullptr;
#endif
  if (!sym) {
    std::fprintf(stderr, "no Vulkan loader\n");
    return false;
  }
  auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(sym);
  auto createInstance =
      reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_0;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  const char *layer = "VK_LAYER_KHRONOS_validation";
  if (std::getenv("HR_VK_VALIDATION")) {
    ici.enabledLayerCount = 1;
    ici.ppEnabledLayerNames = &layer;
  }
  VkInstance inst = VK_NULL_HANDLE;
  if (createInstance(&ici, nullptr, &inst) != VK_SUCCESS) {
    std::fprintf(stderr, "vkCreateInstance failed\n");
    return false;
  }
#define GET(fn) auto fn = reinterpret_cast<PFN_##fn>(gipa(inst, #fn))
  GET(vkEnumeratePhysicalDevices);
  GET(vkGetPhysicalDeviceProperties);
  GET(vkGetPhysicalDeviceMemoryProperties);
  GET(vkGetPhysicalDeviceQueueFamilyProperties);
  GET(vkCreateDevice);
  GET(vkGetDeviceProcAddr);
#undef GET
  uint32_t n = 1;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  vkEnumeratePhysicalDevices(inst, &n, &phys);
  if (!phys) {
    std::fprintf(stderr, "no Vulkan device\n");
    return false;
  }
  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(phys, &props);
  std::printf("Vulkan: %s\n", props.deviceName);
  uint32_t nq = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, nullptr);
  std::vector<VkQueueFamilyProperties> qf(nq);
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qf.data());
  uint32_t fam = 0;
  while (fam < nq && !(qf[fam].queueFlags & VK_QUEUE_GRAPHICS_BIT))
    ++fam;
  const float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = fam;
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  VkDevice dev = VK_NULL_HANDLE;
  if (vkCreateDevice(phys, &dci, nullptr, &dev) != VK_SUCCESS) {
    std::fprintf(stderr, "vkCreateDevice failed\n");
    return false;
  }
  auto getQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(vkGetDeviceProcAddr(dev, "vkGetDeviceQueue"));
  d.getDeviceProcAddr = vkGetDeviceProcAddr;
  d.device = dev;
  getQueue(dev, fam, 0, &d.queue);
  d.queueFamily = fam;
  vkGetPhysicalDeviceMemoryProperties(phys, &d.memProps);
  d.maxImageDim = props.limits.maxImageDimension2D;
  return true;
}
#elif defined(_WIN32)
bool makeContext() {
  SDL_SetMainReady();
  SDL_Init(SDL_INIT_VIDEO);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_Window *win = SDL_CreateWindow("hr_gpu_test", 0, 0, 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  if (!win || !SDL_GL_CreateContext(win) || !ps1::gpu::loadGLFunctions()) {
    std::fprintf(stderr, "no GL context: %s\n", SDL_GetError());
    return false;
  }
  std::printf("GL: %s / %s\n", reinterpret_cast<const char *>(glGetString(GL_VERSION)),
              reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
  return true;
}
#else
bool makeContext() {
  auto getPlatformDisplay =
      reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
  EGLDisplay dpy = getPlatformDisplay
                       ? getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr)
                       : eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, nullptr, nullptr)) {
    std::fprintf(stderr, "no EGL display\n");
    return false;
  }
#if defined(PS1_GLES)
  eglBindAPI(EGL_OPENGL_ES_API);
  const EGLint cfgAttr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE,
                            EGL_PBUFFER_BIT, EGL_NONE};
  const EGLint ctxAttr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
#else
  eglBindAPI(EGL_OPENGL_API);
  const EGLint cfgAttr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE,
                            EGL_PBUFFER_BIT, EGL_NONE};
  const EGLint ctxAttr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
                            EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
                            EGL_NONE};
#endif
  EGLConfig cfg;
  EGLint nCfg = 0;
  EGLConfig *pick = nullptr;
  if (eglChooseConfig(dpy, cfgAttr, &cfg, 1, &nCfg) && nCfg > 0)
    pick = &cfg;
  EGLContext ctx = eglCreateContext(dpy, pick ? *pick : EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctxAttr);
  if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
    std::fprintf(stderr, "no EGL context (0x%x)\n", eglGetError());
    return false;
  }
  std::printf("GL: %s / %s\n", reinterpret_cast<const char *>(glGetString(GL_VERSION)),
              reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
  return true;
}
#endif

struct Rng {
  std::mt19937 m;
  int operator()(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(m); }
};

uint32_t xy(int x, int y) { return (static_cast<uint32_t>(y & 0xFFFF) << 16) | (x & 0xFFFF); }

void writePpm(const std::string &path, const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h) {
  if (FILE *f = std::fopen(path.c_str(), "wb")) {
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    std::fwrite(rgb.data(), 1, rgb.size(), f);
    std::fclose(f);
  }
}

} // namespace

int main(int argc, char **argv) {
  int n = 4, frames = 6, polys = 400;
  unsigned seed = 1;
  double maxPct = 0.5;
  std::string shots;
  std::string kinds = "fgtusFU"; // flat, Gouraud, textured, Gouraud-textured, sprite, fill, upload
  int forceSemi = -1, forceTex = -1, size = 0, trace = -1, skip = -1;
  bool tracing = false, mute = false;
  int wide = 320;
  bool down = false; // compare the Downsample pictures
  int present = 0; // Vulkan: 1 through the presenter, read back; 2 kept on the GPU (no compare)
  uint32_t lastE2 = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&] { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--n") n = std::atoi(next());
    else if (a == "--frames") frames = std::atoi(next());
    else if (a == "--polys") polys = std::atoi(next());
    else if (a == "--seed") seed = static_cast<unsigned>(std::atoi(next()));
    else if (a == "--shots") shots = next();
    else if (a == "--max-diff-pct") maxPct = std::atof(next());
    else if (a == "--kinds") kinds = next();
    else if (a == "--semi") forceSemi = std::atoi(next()); // 0: never, 1: always
    else if (a == "--depth") forceTex = std::atoi(next());
    else if (a == "--skip") skip = std::atoi(next()); // leave polygon #k out
    else if (a == "--trace") trace = std::atoi(next()); // print polygon #k's words
    else if (a == "--present") present = std::atoi(next()); // (needs a display: xvfb-run)
    else if (a == "--wide") wide = std::atoi(next());
    else if (a == "--down") down = true;
    else if (a == "--size") size = std::atoi(next()); // polygons within this many pixels of a point
  }
#if defined(PS1_HR_TEST_VK)
  ps1::gpu::HrReplayVk::Device dev;
  if (!present && !makeVulkan(dev))
    return 2;
  ps1::gpu::HrReplayVk replay;
  if (!present && !replay.init(dev)) {
#else
  if (!makeContext())
    return 2;
  ps1::gpu::HrReplayGL replay;
  if (!replay.init()) {
#endif
    std::fprintf(stderr, "replay init failed\n");
    return 2;
  }
  GPU cpu, gpu, base; // base: 1x only (the cost both share)
  base.setShadowThreads(0);
  cpu.setShadowThreads(0);
  gpu.setShadowThreads(0);
  cpu.setInternalRes(n);
  gpu.setInternalRes(n);
  const bool ws = wide > 320;
  const int second = ws ? 256 : 240, clut0 = ws ? 496 : 480; // the second buffer, the CLUT rows
  if (ws) {
    if (kinds == "fgtusFU")
      kinds += "lbcm"; // line, buffer as a texture, copy into the picture, mask set
    for (GPU *g : {&cpu, &gpu, &base})
      g->setWidescreen(wide);
    ps1::gpu::gtetag::setOn(true);
    ps1::gpu::gtetag::setSqueeze(3, 4);
  }
  cpu.setGpuReplay(false);
  base.setGpuReplay(false);
  gpu.setGpuReplayAvailable(true);
  gpu.setGpuReplay(true);
#if defined(PS1_HR_TEST_VK)
  std::unique_ptr<ps1::gpu::PresenterVulkan> pres;
  if (present) {
    pres = std::make_unique<ps1::gpu::PresenterVulkan>(gpu);
    if (!pres->init("hr_gpu_test")) {
      std::fprintf(stderr, "Vulkan presenter: %s\n", pres->failure().c_str());
      return 2;
    }
    gpu.setGpuReplayShots(present == 1); // the presenter reads its picture back
  }
#endif
  GPU *both[3] = {&cpu, &gpu, &base};
  // The game thread's time per GPU: the CPU pass vs recording for the GPU.
  double ns[3] = {0, 0, 0};
  auto gp0 = [&](std::initializer_list<uint32_t> w) {
    if (mute)
      return;
    for (uint32_t x : w)
      if ((x >> 24) == 0xE2 && w.size() == 1)
        lastE2 = x;
    if (tracing) {
      std::printf("(E2 %08x)", lastE2);
      for (uint32_t x : w)
        std::printf(" %08x", x);
      std::printf("\n");
    }
    for (int k = 0; k < 3; ++k) {
      const auto t0 = std::chrono::steady_clock::now();
      for (uint32_t x : w)
        both[k]->writeGP0(x);
      ns[k] += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    }
  };
  auto gp1 = [&](uint32_t w) {
    for (GPU *g : both)
      g->writeGP1(w);
  };
  Rng r{std::mt19937(seed)};
  // Display: 320x240, 15-bit, two buffers at (0,0) and (0,240).
  gp1(0x00000000);
  gp1(0x08000001);               // 320 wide
  gp1(0x06000000 | (0x260) | (0xC60 << 12)); // horizontal range (2560 clocks)
  gp1(0x07000000 | 16 | (256 << 10));        // vertical range: 240 lines
  gp1(0x03000000);
  // Textures: random pages at x >= 512 (4-bit, 8-bit, 15-bit) and CLUTs at y 480+.
  auto upload = [&](int x, int y, int w, int h, auto gen) {
    std::vector<uint32_t> cmd = {0xA0000000, xy(x, y), xy(w, h)};
    for (int i = 0; i < w * h; i += 2)
      cmd.push_back(gen(i) | (gen(i + 1) << 16));
    for (GPU *g : both)
      for (uint32_t c : cmd)
        g->writeGP0(c);
  };
  // Texels: mostly opaque, some transparent (0), some with bit 15.
  auto texel = [&](int) -> uint32_t {
    const int k = r(0, 99);
    if (k < 6)
      return 0;
    return static_cast<uint32_t>(r(1, 0x7FFF)) | (k < 30 ? 0x8000u : 0u);
  };
  upload(512, 0, 256, 256, [&](int) { return static_cast<uint32_t>(r(0, 0xFFFF)); }); // indices
  upload(768, 0, 256, 256, texel);                                                     // 15-bit
  upload(512, 256, 256, 256, [&](int) { return static_cast<uint32_t>(r(0, 0xFFFF)); });
  for (int row = clut0; row < 512; ++row)
    upload(0, row, 256, 1, texel); // CLUTs (below the second buffer)
  if (ws) { // both buffers shown once: they get their wide buffers
    gp1(0x05000000 | (static_cast<uint32_t>(second) << 10));
    gp1(0x05000000);
  }
  int bad = 0;
  for (int f = 0; f < frames; ++f) {
    const int bufY = ((f + ws) & 1) * second;
    if (ws)
      gp1(0x05000000 | (static_cast<uint32_t>(second - bufY) << 10)); // show the other one
    gp0({0xE1000000 | (1u << 10) | (1u << 9)}); // draw to display allowed, dither on
    gp0({0xE3000000 | (static_cast<uint32_t>(bufY) << 10)});
    gp0({0xE4000000 | 319 | (static_cast<uint32_t>(bufY + 239) << 10)});
    gp0({0xE5000000 | (static_cast<uint32_t>(bufY) << 11)});
    // Clear.
    gp0({0x02000000 | static_cast<uint32_t>(r(0, 0xFFFFFF)), xy(0, bufY), xy(320, 240)});
    for (int p = 0; p < polys; ++p) {
      tracing = p == trace && f == 0;
      if (const char *pk = std::getenv("HR_PEEK")) {
        const int px = std::atoi(pk), py = std::atoi(std::strchr(pk, ',') + 1);
        static uint16_t last = 0xFFFF;
        const uint16_t now = cpu.getVRAM()[py * 1024 + px].raw;
        if (now != last)
          std::printf("peek before #%d: %04x\n", p, now);
        last = now;
      }
      const int kind = r(0, ws ? 119 : 99);
      const int cx = r(0, 319), cy = r(0, 239);
      auto vx = [&] { return size ? cx + r(-size, size) : r(-20, 340); };
      auto vy = [&] { return size ? cy + r(-size, size) : r(-20, 260); };
      auto col = [&] { return static_cast<uint32_t>(r(0, 0xFFFFFF)); };
      // Texture window now and then.
      if (r(0, 9) == 0)
        gp0({0xE2000000 | static_cast<uint32_t>(r(0, 0xFFFFF))});
      else if (r(0, 3) == 0)
        gp0({0xE2000000});
      if (r(0, 7) == 0)
        gp0({0xE1000000 | (1u << 10) | (r(0, 1) ? (1u << 9) : 0u)});
      uint32_t semi = r(0, 3) == 0 ? 0x02000000u : 0u;
      if (forceSemi >= 0)
        semi = forceSemi ? 0x02000000u : 0u;
      const uint32_t raw = r(0, 4) == 0 ? 0x01000000u : 0u;
      const int depth = forceTex >= 0 ? forceTex : r(0, 2);
      auto on = [&](char k) { return kinds.find(k) != std::string::npos; };
      const uint32_t tpX = depth == 2 ? 12 : 8 + r(0, 3);
      const uint32_t tpY = depth == 1 && r(0, 1) ? 1 : 0;
      const uint32_t tpage = tpX | (tpY << 4) | (static_cast<uint32_t>(r(0, 3)) << 5) |
                             (static_cast<uint32_t>(depth) << 7);
      const uint32_t clut = static_cast<uint32_t>(r(0, 15)) | (static_cast<uint32_t>(r(clut0, 511)) << 6);
      // Widescreen: most vertices come from the GTE, squeezed 3/4 around x 160.
      const bool tagged = ws && r(0, 4) != 0;
      auto xy = [&](int x, int y) {
        const uint32_t w = ::xy(x, y);
        if (tagged)
          ps1::gpu::gtetag::record(w, 160 + (x - 160) * 4 / 3);
        return w;
      };
      auto uv = [&](uint32_t hi) {
        return static_cast<uint32_t>(r(0, 255)) | (static_cast<uint32_t>(r(0, 255)) << 8) | (hi << 16);
      };
      const char kc = kind < 15 ? 'f' : kind < 35 ? 'g' : kind < 60 ? 't' : kind < 85 ? 'u'
                      : kind < 92 ? 's' : kind < 96 ? 'F' : kind < 100 ? 'U'
                      : kind < 108 ? 'l' : kind < 112 ? 'b' : kind < 116 ? 'c' : 'm';
      if (!on(kc))
        continue;
      mute = p == skip;
      if (kind < 15) { // flat triangle / quad
        if (r(0, 1))
          gp0({0x20000000 | semi | col(), xy(vx(), vy()), xy(vx(), vy()), xy(vx(), vy())});
        else
          gp0({0x28000000 | semi | col(), xy(vx(), vy()), xy(vx(), vy()), xy(vx(), vy()),
               xy(vx(), vy())});
      } else if (kind < 35) { // Gouraud
        gp0({0x30000000 | semi | col(), xy(vx(), vy()), col(), xy(vx(), vy()), col(),
             xy(vx(), vy())});
      } else if (kind < 60) { // textured triangle / quad
        if (r(0, 1))
          gp0({0x24000000 | semi | raw | col(), xy(vx(), vy()), uv(clut), xy(vx(), vy()),
               uv(tpage), xy(vx(), vy()), uv(0)});
        else
          gp0({0x2C000000 | semi | raw | col(), xy(vx(), vy()), uv(clut), xy(vx(), vy()),
               uv(tpage), xy(vx(), vy()), uv(0), xy(vx(), vy()), uv(0)});
      } else if (kind < 85) { // Gouraud textured
        gp0({0x34000000 | semi | col(), xy(vx(), vy()), uv(clut), col(), xy(vx(), vy()),
             uv(tpage), col(), xy(vx(), vy()), uv(0)});
      } else if (kind < 92) { // a sprite (drops blocks back to 1x)
        gp0({0xE1000000 | (1u << 10) | tpage});
        gp0({0x64000000 | semi | raw | col(), xy(vx(), vy()), uv(clut),
             xy(r(1, 64), r(1, 64))});
      } else if (kind < 96) { // a small fill
        gp0({0x02000000 | col(), xy(r(0, 19) * 16, bufY + r(0, 200)), xy(r(1, 4) * 16, r(1, 40))});
      } else if (kind < 100) { // a texture upload between polygons (the GPU copy must follow)
        upload(768 + r(0, 15) * 16, r(0, 15) * 16, 16, 16, texel);
      } else if (kind < 108) { // a line, flat or Gouraud
        if (r(0, 1))
          gp0({0x40000000 | semi | col(), xy(vx(), vy()), xy(vx(), vy())});
        else
          gp0({0x50000000 | semi | col(), xy(vx(), vy()), col(), xy(vx(), vy())});
      } else if (kind < 112) { // a piece of either buffer as a 15-bit sprite
        const int from = r(0, 1) * second, page = r(0, 1) * 4, w = r(0, 2) ? r(1, 64) : 256;
        const int u = w == 256 ? 0 : r(0, page ? 0 : 190), v = r(0, 100), h = r(1, 120);
        gp0({0xE2000000});
        gp0({0xE1000000 | (1u << 10) | static_cast<uint32_t>(page) | (from ? 16u : 0u) |
             (static_cast<uint32_t>(r(0, 3)) << 5) | (2u << 7)});
        // (A buffer drawn into itself stays in place: shifted onto itself, the
        // CPU reads back pixels it just drew, the GPU a copy from before.)
        const bool self = from == bufY;
        gp0({0x64000000 | semi | raw | col(),
             self ? ::xy(page * 64 + u, v) : ::xy(w == 256 ? 0 : r(0, 300), r(0, 200)),
             static_cast<uint32_t>(u | v << 8), ::xy(page ? std::min(w, 64) : w, h)});
      } else if (kind < 116) { // an upload into the picture
        upload(r(0, 18) * 16, bufY + r(0, 200), 16, r(1, 32), texel);
      } else { // the mask bit, on or off
        gp0({0xE6000000 | static_cast<uint32_t>(r(0, 1))});
      }
    }
    gp0({0xE6000000});
    if (const char *pk = std::getenv("HR_PEEK")) { // HR_PEEK=x,y: both GPUs' VRAM word there
      const int px = std::atoi(pk), py = std::atoi(std::strchr(pk, ',') + 1);
      std::printf("peek (%d,%d): cpu %04x gpu %04x\n", px, py, cpu.getVRAM()[py * 1024 + px].raw,
                  gpu.getVRAM()[py * 1024 + px].raw);
    }
    mute = false;
    gp1(0x05000000 | (static_cast<uint32_t>(bufY) << 10)); // show it
    for (GPU *g : both)
      g->snapshotDisplayBuffer();
    // CPU picture.
    std::vector<uint8_t> want;
    uint32_t w = 0, h = 0;
    if (!cpu.copyHiResSnapshot(want, w, h)) {
      std::fprintf(stderr, "frame %d: no CPU picture\n", f);
      return 2;
    }
    if (down) {
      ps1::gpu::downsampleRgb(want, w, h, static_cast<uint32_t>(n));
      w /= n;
      h /= n;
    }
    // GPU picture.
    std::vector<ps1::gpu::Color16> v;
    ps1::gpu::DisplayState ds;
    std::vector<uint8_t> tc;
    std::shared_ptr<const ps1::gpu::HiResFrame> hi;
    gpu.copyDisplaySnapshot(v, ds, tc, hi);
    if (!hi || !hi->gpu || hi->direct != ws) {
      std::fprintf(stderr, "frame %d: no GPU-replay frame\n", f);
      return 2;
    }
#if defined(PS1_HR_TEST_VK)
    std::vector<uint8_t> got;
    if (present) {
      pres->renderFrame();
      if (present == 2) {
        std::printf("frame %d: presented (kept on the GPU)\n", f);
        continue;
      }
      uint32_t gw = 0, gh = 0;
      if (!gpu.copyHiResSnapshot(got, gw, gh) || gw != w || gh != h) {
        std::fprintf(stderr, "frame %d: no presented picture (%ux%u)\n", f, gw, gh);
        return 2;
      }
    } else if (!replay.run(gpu.gpuReplayQueue(), hi->gpuSeq, hi.get(), &got, down)) {
      std::fprintf(stderr, "frame %d: compose failed\n", f);
      return 2;
    }
#else
    replay.drain(gpu.gpuReplayQueue(), hi->gpuSeq);
#if !defined(PS1_GLES)
    if (std::getenv("HR_CHECK_VRAM")) { // the GPU's VRAM copy against VRAM, where it was sent
      std::vector<uint16_t> gv(1024 * 512);
      glBindTexture(GL_TEXTURE_2D, replay.vramTexture());
      glPixelStorei(GL_PACK_ALIGNMENT, 2);
      glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_SHORT, gv.data());
      int bad = 0;
      for (int y = 0; y < 512; ++y)
        for (int x = 512; x < 1024; ++x)
          if (gv[y * 1024 + x] && gv[y * 1024 + x] != gpu.getVRAM()[y * 1024 + x].raw && bad++ < 10)
            std::printf("vram copy (%d,%d): %04x, VRAM %04x\n", x, y, gv[y * 1024 + x],
                        gpu.getVRAM()[y * 1024 + x].raw);
      std::printf("vram copy: %d words differ\n", bad);
    }
#endif
    if (!replay.compose(*hi, down)) {
      std::fprintf(stderr, "frame %d: compose failed\n", f);
      return 2;
    }
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4), got(static_cast<size_t>(w) * h * 3);
    glBindFramebuffer(GL_FRAMEBUFFER, replay.composedFbo());
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i)
      for (int c = 0; c < 3; ++c)
        got[i * 3 + c] = rgba[i * 4 + c];
#endif
    size_t diff = 0, big = 0;
    int maxd = 0;
    std::vector<uint8_t> dmap(got.size(), 0);
    for (size_t i = 0; i < got.size() / 3; ++i) {
      int d = 0;
      for (int c = 0; c < 3; ++c)
        d = std::max(d, std::abs(int(got[i * 3 + c]) - int(want[i * 3 + c])));
      if (d) {
        ++diff;
        if (d > 8)
          ++big;
        maxd = std::max(maxd, d);
        dmap[i * 3] = 255;
        dmap[i * 3 + 1] = static_cast<uint8_t>(std::min(255, d * 8));
      }
    }
    const double pct = 100.0 * diff / (got.size() / 3);
    std::printf("frame %d: %ux%u, %zu samples differ (%.3f%%), %zu by more than one step, max %d\n",
                f, w, h, diff, pct, big, maxd);
    if (pct > maxPct)
      ++bad;
    if (!shots.empty()) {
      writePpm(shots + "/cpu_" + std::to_string(f) + ".ppm", want, w, h);
      writePpm(shots + "/gpu_" + std::to_string(f) + ".ppm", got, w, h);
      writePpm(shots + "/diff_" + std::to_string(f) + ".ppm", dmap, w, h);
    }
  }
  replay.destroy();
  std::printf("game thread, drawing (ms/frame): 1x alone %.2f, with the CPU pass %.2f, with GPU "
              "recording %.2f\n",
              ns[2] / 1e6 / frames, ns[0] / 1e6 / frames, ns[1] / 1e6 / frames);
  std::printf("%s\n", bad ? "FAIL" : "PASS");
  return bad ? 1 : 0;
}
