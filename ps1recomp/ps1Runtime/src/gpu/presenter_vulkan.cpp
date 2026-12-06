#include "runtime/gpu/presenter_vulkan.h"
#include "runtime/gpu/vram_dump.h"
#include "runtime/gpu/osd.h"

// Headers only (Khronos Vulkan-Headers submodule); every entry point is
// fetched at runtime through SDL's loader, so a machine without Vulkan
// still starts and falls back to OpenGL.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <SDL2/SDL_vulkan.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>

namespace ps1::gpu {

#define PS1_VK_INSTANCE_FUNCS(X)                                                                   \
  X(vkDestroyInstance)                                                                             \
  X(vkEnumeratePhysicalDevices)                                                                    \
  X(vkGetPhysicalDeviceProperties)                                                                 \
  X(vkGetPhysicalDeviceQueueFamilyProperties)                                                      \
  X(vkGetPhysicalDeviceSurfaceSupportKHR)                                                          \
  X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                                                     \
  X(vkGetPhysicalDeviceSurfaceFormatsKHR)                                                          \
  X(vkGetPhysicalDeviceSurfacePresentModesKHR)                                                     \
  X(vkGetPhysicalDeviceMemoryProperties)                                                           \
  X(vkGetPhysicalDeviceFormatProperties)                                                           \
  X(vkEnumerateDeviceExtensionProperties)                                                          \
  X(vkCreateDevice)                                                                                \
  X(vkGetDeviceProcAddr)                                                                           \
  X(vkDestroySurfaceKHR)

#define PS1_VK_DEVICE_FUNCS(X)                                                                     \
  X(vkDestroyDevice)                                                                               \
  X(vkGetDeviceQueue)                                                                              \
  X(vkCreateSwapchainKHR)                                                                          \
  X(vkDestroySwapchainKHR)                                                                         \
  X(vkGetSwapchainImagesKHR)                                                                       \
  X(vkAcquireNextImageKHR)                                                                         \
  X(vkQueuePresentKHR)                                                                             \
  X(vkQueueSubmit)                                                                                 \
  X(vkDeviceWaitIdle)                                                                              \
  X(vkCreateCommandPool)                                                                           \
  X(vkDestroyCommandPool)                                                                          \
  X(vkAllocateCommandBuffers)                                                                      \
  X(vkBeginCommandBuffer)                                                                          \
  X(vkEndCommandBuffer)                                                                            \
  X(vkResetCommandBuffer)                                                                          \
  X(vkCmdPipelineBarrier)                                                                          \
  X(vkCmdCopyBufferToImage)                                                                        \
  X(vkCmdBlitImage)                                                                                \
  X(vkCmdClearColorImage)                                                                          \
  X(vkCreateFence)                                                                                 \
  X(vkDestroyFence)                                                                                \
  X(vkWaitForFences)                                                                               \
  X(vkResetFences)                                                                                 \
  X(vkCreateSemaphore)                                                                             \
  X(vkDestroySemaphore)                                                                            \
  X(vkCreateBuffer)                                                                                \
  X(vkDestroyBuffer)                                                                               \
  X(vkGetBufferMemoryRequirements)                                                                 \
  X(vkAllocateMemory)                                                                              \
  X(vkFreeMemory)                                                                                  \
  X(vkBindBufferMemory)                                                                            \
  X(vkMapMemory)                                                                                   \
  X(vkUnmapMemory)                                                                                 \
  X(vkCreateImage)                                                                                 \
  X(vkDestroyImage)                                                                                \
  X(vkGetImageMemoryRequirements)                                                                  \
  X(vkBindImageMemory)

struct VulkanState {
  PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
  PFN_vkCreateInstance vkCreateInstance = nullptr;
#define PS1_VK_DECL(fn) PFN_##fn fn = nullptr;
  PS1_VK_INSTANCE_FUNCS(PS1_VK_DECL)
  PS1_VK_DEVICE_FUNCS(PS1_VK_DECL)
#undef PS1_VK_DECL

  VkInstance instance = VK_NULL_HANDLE;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkPhysicalDeviceProperties props{};
  VkPhysicalDeviceMemoryProperties memProps{};
  uint32_t queueFamily = 0;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;

  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  VkFormat swapFormat = VK_FORMAT_UNDEFINED;
  VkExtent2D extent{};
  std::vector<VkImage> swapImages;
  std::vector<VkSemaphore> renderDone; // one per swapchain image

  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  VkFence inFlight = VK_NULL_HANDLE;
  VkSemaphore imageReady = VK_NULL_HANDLE;
  bool submitted = false;

  // Host-visible staging for the composed frame (RGBA8, up to 1024x512).
  VkBuffer staging = VK_NULL_HANDLE;
  VkDeviceMemory stagingMem = VK_NULL_HANDLE;
  uint8_t *stagingPtr = nullptr;

  // Source image (display-sized region of a 1024x512 RGBA8 image) and the
  // nearest-neighbour integer prescale of it.
  VkImage src = VK_NULL_HANDLE;
  VkDeviceMemory srcMem = VK_NULL_HANDLE;
  VkImage pre = VK_NULL_HANDLE;
  VkDeviceMemory preMem = VK_NULL_HANDLE;
  uint32_t preW = 0, preH = 0;
};

namespace {

constexpr uint32_t kSrcW = 1024, kSrcH = 512;
constexpr VkFormat kImageFormat = VK_FORMAT_R8G8B8A8_UNORM;

bool envOn(const char *name) {
  const char *e = std::getenv(name);
  return e && *e && std::strcmp(e, "0") != 0;
}

int32_t findMemory(const VulkanState &v, uint32_t typeBits, VkMemoryPropertyFlags want) {
  for (uint32_t i = 0; i < v.memProps.memoryTypeCount; ++i)
    if ((typeBits & (1u << i)) && (v.memProps.memoryTypes[i].propertyFlags & want) == want)
      return static_cast<int32_t>(i);
  return -1;
}

bool createImage(VulkanState &v, uint32_t w, uint32_t h, VkImage &img, VkDeviceMemory &mem) {
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = kImageFormat;
  ci.extent = {w, h, 1};
  ci.mipLevels = 1;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (v.vkCreateImage(v.device, &ci, nullptr, &img) != VK_SUCCESS)
    return false;
  VkMemoryRequirements req;
  v.vkGetImageMemoryRequirements(v.device, img, &req);
  int32_t type = findMemory(v, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (type < 0)
    type = findMemory(v, req.memoryTypeBits, 0);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = static_cast<uint32_t>(type);
  if (type < 0 || v.vkAllocateMemory(v.device, &ai, nullptr, &mem) != VK_SUCCESS)
    return false;
  return v.vkBindImageMemory(v.device, img, mem, 0) == VK_SUCCESS;
}

void barrier(VulkanState &v, VkImage img, VkImageLayout from, VkImageLayout to,
             VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage,
             VkPipelineStageFlags dstStage) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.oldLayout = from;
  b.newLayout = to;
  b.srcAccessMask = srcAccess;
  b.dstAccessMask = dstAccess;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  v.vkCmdPipelineBarrier(v.cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

} // namespace

PresenterVulkan::PresenterVulkan(GPU &gpu) : gpu_(gpu) {}

PresenterVulkan::~PresenterVulkan() { destroy(); }

bool PresenterVulkan::fail(const std::string &why) {
  failure_ = why;
  return false;
}

std::string PresenterVulkan::deviceName() const {
  return vk_ ? std::string(vk_->props.deviceName) : std::string();
}

bool PresenterVulkan::init(const std::string &windowTitle) {
  if (envOn("PS1_VULKAN_BLOCK"))
    return fail("blocked by PS1_VULKAN_BLOCK");
  if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0)
    return fail(fmt::format("SDL video: {}", SDL_GetError()));
  videoInit_ = true;
  if (SDL_Vulkan_LoadLibrary(nullptr) != 0)
    return fail(fmt::format("no Vulkan loader: {}", SDL_GetError()));
  sdlVulkanLoaded_ = true;

  window_ = SDL_CreateWindow(windowTitle.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             800, 600,
                             SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if (!window_)
    return fail(fmt::format("window: {}", SDL_GetError()));

  vk_ = new VulkanState;
  VulkanState &v = *vk_;
  v.getInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
  if (!v.getInstanceProcAddr)
    return fail("vkGetInstanceProcAddr unavailable");
  v.vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
      v.getInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
  if (!v.vkCreateInstance)
    return fail("vkCreateInstance unavailable");

  // Instance, with the surface extensions SDL needs for this window.
  unsigned extCount = 0;
  if (!SDL_Vulkan_GetInstanceExtensions(window_, &extCount, nullptr))
    return fail(fmt::format("instance extensions: {}", SDL_GetError()));
  std::vector<const char *> exts(extCount);
  SDL_Vulkan_GetInstanceExtensions(window_, &extCount, exts.data());
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "Itinerant Tale";
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  ici.enabledExtensionCount = extCount;
  ici.ppEnabledExtensionNames = exts.data();
  if (VkResult r = v.vkCreateInstance(&ici, nullptr, &v.instance); r != VK_SUCCESS)
    return fail(fmt::format("vkCreateInstance: VkResult {}", static_cast<int>(r)));
#define PS1_VK_LOAD_I(fn)                                                                          \
  v.fn = reinterpret_cast<PFN_##fn>(v.getInstanceProcAddr(v.instance, #fn));                       \
  if (!v.fn)                                                                                       \
    return fail("missing " #fn);
  PS1_VK_INSTANCE_FUNCS(PS1_VK_LOAD_I)
#undef PS1_VK_LOAD_I

  if (!SDL_Vulkan_CreateSurface(window_, v.instance, &v.surface))
    return fail(fmt::format("surface: {}", SDL_GetError()));

  // Device: needs a graphics queue that can present (blits are graphics
  // commands), VK_KHR_swapchain, and RGBA8 images it can blit with linear
  // filtering. Prefer a discrete GPU.
  uint32_t nPhys = 0;
  v.vkEnumeratePhysicalDevices(v.instance, &nPhys, nullptr);
  std::vector<VkPhysicalDevice> physs(nPhys);
  v.vkEnumeratePhysicalDevices(v.instance, &nPhys, physs.data());
  int bestScore = -1;
  for (VkPhysicalDevice pd : physs) {
    VkFormatProperties fp;
    v.vkGetPhysicalDeviceFormatProperties(pd, kImageFormat, &fp);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                                      VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((fp.optimalTilingFeatures & need) != need)
      continue;
    uint32_t nExt = 0;
    v.vkEnumerateDeviceExtensionProperties(pd, nullptr, &nExt, nullptr);
    std::vector<VkExtensionProperties> dexts(nExt);
    v.vkEnumerateDeviceExtensionProperties(pd, nullptr, &nExt, dexts.data());
    if (std::none_of(dexts.begin(), dexts.end(), [](const VkExtensionProperties &e) {
          return std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
        }))
      continue;
    uint32_t nQ = 0;
    v.vkGetPhysicalDeviceQueueFamilyProperties(pd, &nQ, nullptr);
    std::vector<VkQueueFamilyProperties> qs(nQ);
    v.vkGetPhysicalDeviceQueueFamilyProperties(pd, &nQ, qs.data());
    for (uint32_t q = 0; q < nQ; ++q) {
      VkBool32 present = VK_FALSE;
      v.vkGetPhysicalDeviceSurfaceSupportKHR(pd, q, v.surface, &present);
      if (!(qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present)
        continue;
      VkPhysicalDeviceProperties p;
      v.vkGetPhysicalDeviceProperties(pd, &p);
      const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 2
                        : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1
                                                                                 : 0;
      if (score > bestScore) {
        bestScore = score;
        v.phys = pd;
        v.queueFamily = q;
        v.props = p;
      }
      break;
    }
  }
  if (!v.phys)
    return fail(fmt::format("no suitable device among {}", nPhys));
  v.vkGetPhysicalDeviceMemoryProperties(v.phys, &v.memProps);

  const float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = v.queueFamily;
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  const char *devExt = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = 1;
  dci.ppEnabledExtensionNames = &devExt;
  if (VkResult r = v.vkCreateDevice(v.phys, &dci, nullptr, &v.device); r != VK_SUCCESS)
    return fail(fmt::format("vkCreateDevice: VkResult {}", static_cast<int>(r)));
#define PS1_VK_LOAD_D(fn)                                                                          \
  v.fn = reinterpret_cast<PFN_##fn>(v.vkGetDeviceProcAddr(v.device, #fn));                         \
  if (!v.fn)                                                                                       \
    return fail("missing " #fn);
  PS1_VK_DEVICE_FUNCS(PS1_VK_LOAD_D)
#undef PS1_VK_LOAD_D
  v.vkGetDeviceQueue(v.device, v.queueFamily, 0, &v.queue);

  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pci.queueFamilyIndex = v.queueFamily;
  if (v.vkCreateCommandPool(v.device, &pci, nullptr, &v.pool) != VK_SUCCESS)
    return fail("command pool");
  VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cai.commandPool = v.pool;
  cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cai.commandBufferCount = 1;
  if (v.vkAllocateCommandBuffers(v.device, &cai, &v.cmd) != VK_SUCCESS)
    return fail("command buffer");
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  if (v.vkCreateFence(v.device, &fci, nullptr, &v.inFlight) != VK_SUCCESS ||
      v.vkCreateSemaphore(v.device, &sci, nullptr, &v.imageReady) != VK_SUCCESS)
    return fail("sync objects");

  // Staging buffer, persistently mapped.
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = static_cast<VkDeviceSize>(kSrcW) * kSrcH * 4;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (v.vkCreateBuffer(v.device, &bci, nullptr, &v.staging) != VK_SUCCESS)
    return fail("staging buffer");
  VkMemoryRequirements breq;
  v.vkGetBufferMemoryRequirements(v.device, v.staging, &breq);
  const int32_t btype =
      findMemory(v, breq.memoryTypeBits,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkMemoryAllocateInfo bai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  bai.allocationSize = breq.size;
  bai.memoryTypeIndex = static_cast<uint32_t>(btype);
  void *mapped = nullptr;
  if (btype < 0 || v.vkAllocateMemory(v.device, &bai, nullptr, &v.stagingMem) != VK_SUCCESS ||
      v.vkBindBufferMemory(v.device, v.staging, v.stagingMem, 0) != VK_SUCCESS ||
      v.vkMapMemory(v.device, v.stagingMem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
    return fail("staging memory");
  v.stagingPtr = static_cast<uint8_t *>(mapped);

  if (!createImage(v, kSrcW, kSrcH, v.src, v.srcMem))
    return fail("source image");
  if (!createSwapchain())
    return false; // createSwapchain set failure_
  failure_.clear();
  return true;
}

bool PresenterVulkan::createSwapchain() {
  VulkanState &v = *vk_;
  needRecreate_ = true; // cleared only when a complete swapchain exists
  SDL_Vulkan_GetDrawableSize(window_, &lastDrawW_, &lastDrawH_);
  VkSurfaceCapabilitiesKHR caps;
  if (v.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(v.phys, v.surface, &caps) != VK_SUCCESS)
    return fail("surface capabilities");
  if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
    return fail("swapchain images can't be transfer destinations");
  VkExtent2D extent = caps.currentExtent;
  if (extent.width == 0xFFFFFFFFu) {
    extent.width = std::clamp<uint32_t>(static_cast<uint32_t>(std::max(lastDrawW_, 1)),
                                        caps.minImageExtent.width, caps.maxImageExtent.width);
    extent.height = std::clamp<uint32_t>(static_cast<uint32_t>(std::max(lastDrawH_, 1)),
                                         caps.minImageExtent.height, caps.maxImageExtent.height);
  }
  if (extent.width == 0 || extent.height == 0) {
    needRecreate_ = true; // minimised: try again later
    return true;
  }

  // A UNORM BGRA/RGBA format the blit can write (no sRGB: same output as
  // the OpenGL presenter).
  uint32_t nFmt = 0;
  v.vkGetPhysicalDeviceSurfaceFormatsKHR(v.phys, v.surface, &nFmt, nullptr);
  std::vector<VkSurfaceFormatKHR> fmts(nFmt);
  v.vkGetPhysicalDeviceSurfaceFormatsKHR(v.phys, v.surface, &nFmt, fmts.data());
  VkSurfaceFormatKHR chosen{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
  for (const auto &f : fmts) {
    if (f.format != VK_FORMAT_B8G8R8A8_UNORM && f.format != VK_FORMAT_R8G8B8A8_UNORM)
      continue;
    VkFormatProperties fp;
    v.vkGetPhysicalDeviceFormatProperties(v.phys, f.format, &fp);
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) {
      chosen = f;
      break;
    }
  }
  if (chosen.format == VK_FORMAT_UNDEFINED)
    return fail("no blittable UNORM swapchain format");

  // Not paced by the display, like the OpenGL presenter's swap interval 0:
  // the host loop presents each new guest frame as soon as it exists.
  uint32_t nModes = 0;
  v.vkGetPhysicalDeviceSurfacePresentModesKHR(v.phys, v.surface, &nModes, nullptr);
  std::vector<VkPresentModeKHR> modes(nModes);
  v.vkGetPhysicalDeviceSurfacePresentModesKHR(v.phys, v.surface, &nModes, modes.data());
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  for (VkPresentModeKHR want : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR})
    if (std::find(modes.begin(), modes.end(), want) != modes.end()) {
      mode = want;
      break;
    }

  uint32_t count = caps.minImageCount + 1;
  if (caps.maxImageCount && count > caps.maxImageCount)
    count = caps.maxImageCount;

  if (v.device)
    v.vkDeviceWaitIdle(v.device);
  VkSwapchainKHR old = v.swapchain;
  VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  ci.surface = v.surface;
  ci.minImageCount = count;
  ci.imageFormat = chosen.format;
  ci.imageColorSpace = chosen.colorSpace;
  ci.imageExtent = extent;
  ci.imageArrayLayers = 1;
  ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.preTransform = caps.currentTransform;
  ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
    ci.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(
        caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1)); // lowest set bit
  ci.presentMode = mode;
  ci.clipped = VK_TRUE;
  ci.oldSwapchain = old;
  VkSwapchainKHR sc = VK_NULL_HANDLE;
  if (VkResult r = v.vkCreateSwapchainKHR(v.device, &ci, nullptr, &sc); r != VK_SUCCESS)
    return fail(fmt::format("vkCreateSwapchainKHR: VkResult {}", static_cast<int>(r)));
  destroySwapchain(); // the old one, and its per-image semaphores
  v.swapchain = sc;
  v.swapFormat = chosen.format;
  v.extent = extent;

  uint32_t nImg = 0;
  v.vkGetSwapchainImagesKHR(v.device, sc, &nImg, nullptr);
  v.swapImages.resize(nImg);
  v.vkGetSwapchainImagesKHR(v.device, sc, &nImg, v.swapImages.data());
  VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  v.renderDone.assign(nImg, VK_NULL_HANDLE);
  for (auto &s : v.renderDone)
    if (v.vkCreateSemaphore(v.device, &sci, nullptr, &s) != VK_SUCCESS)
      return fail("swapchain semaphores");
  needRecreate_ = false;
  return true;
}

void PresenterVulkan::destroySwapchain() {
  if (!vk_ || !vk_->device)
    return;
  VulkanState &v = *vk_;
  for (VkSemaphore s : v.renderDone)
    if (s)
      v.vkDestroySemaphore(v.device, s, nullptr);
  v.renderDone.clear();
  v.swapImages.clear();
  if (v.swapchain) {
    v.vkDestroySwapchainKHR(v.device, v.swapchain, nullptr);
    v.swapchain = VK_NULL_HANDLE;
  }
}

bool PresenterVulkan::ensurePrescale(uint32_t w, uint32_t h) {
  VulkanState &v = *vk_;
  if (v.pre && v.preW == w && v.preH == h)
    return true;
  v.vkDeviceWaitIdle(v.device);
  if (v.pre)
    v.vkDestroyImage(v.device, v.pre, nullptr);
  if (v.preMem)
    v.vkFreeMemory(v.device, v.preMem, nullptr);
  v.pre = VK_NULL_HANDLE;
  v.preMem = VK_NULL_HANDLE;
  v.preW = v.preH = 0;
  if (!createImage(v, w, h, v.pre, v.preMem))
    return false;
  v.preW = w;
  v.preH = h;
  return true;
}

void PresenterVulkan::renderFrame() {
  if (!vk_ || !vk_->device || !window_)
    return;
  VulkanState &v = *vk_;

  // Compose the display area (15- or 24-bit) exactly as the display dump does.
  uint32_t w = 0, h = 0;
  DisplayState ds;
  gpu_.copyDisplaySnapshot(snapVram_, ds);
  composeDisplay(ds, snapVram_.data(), rgb_, w, h);
  drawOsd(rgb_, w, h, osd().fastForward.load(std::memory_order_relaxed));
  if (w == 0 || h == 0 || w > kSrcW || h > kSrcH)
    return;

  // One frame in flight: the previous submit must be done before the
  // staging buffer and command buffer are reused.
  if (v.submitted) {
    v.vkWaitForFences(v.device, 1, &v.inFlight, VK_TRUE, UINT64_MAX);
    v.vkResetFences(v.device, 1, &v.inFlight);
    v.submitted = false;
  }

  int dw = 0, dh = 0;
  SDL_Vulkan_GetDrawableSize(window_, &dw, &dh);
  if (dw <= 0 || dh <= 0)
    return; // minimised
  if (needRecreate_ || !v.swapchain || dw != lastDrawW_ || dh != lastDrawH_) {
    if (!createSwapchain()) {
      fmt::print(stderr, "[Vulkan] swapchain: {}\n", failure_);
      return;
    }
    if (needRecreate_ || !v.swapchain)
      return; // minimised, or not complete yet
  }

  // Nearest integer prescale to at least the viewport size, then a linear
  // blit down to it: flat PS1 pixels with only the seams blended.
  const Viewport vp = fitViewport(static_cast<int>(v.extent.width),
                                  static_cast<int>(v.extent.height));
  if (vp.w <= 0 || vp.h <= 0)
    return;
  const uint32_t maxDim = v.props.limits.maxImageDimension2D;
  uint32_t kx = std::max<uint32_t>(1, (static_cast<uint32_t>(vp.w) + w - 1) / w);
  uint32_t ky = std::max<uint32_t>(1, (static_cast<uint32_t>(vp.h) + h - 1) / h);
  kx = std::max<uint32_t>(1, std::min(kx, maxDim / w));
  ky = std::max<uint32_t>(1, std::min(ky, maxDim / h));
  if (!ensurePrescale(w * kx, h * ky)) {
    fmt::print(stderr, "[Vulkan] prescale image {}x{} failed\n", w * kx, h * ky);
    return;
  }

  // RGB888 -> RGBA8 into the staging buffer.
  for (uint32_t i = 0, n = w * h; i < n; ++i) {
    v.stagingPtr[i * 4 + 0] = rgb_[i * 3 + 0];
    v.stagingPtr[i * 4 + 1] = rgb_[i * 3 + 1];
    v.stagingPtr[i * 4 + 2] = rgb_[i * 3 + 2];
    v.stagingPtr[i * 4 + 3] = 0xFF;
  }

  uint32_t idx = 0;
  VkResult r = v.vkAcquireNextImageKHR(v.device, v.swapchain, UINT64_MAX, v.imageReady,
                                       VK_NULL_HANDLE, &idx);
  if (r == VK_ERROR_OUT_OF_DATE_KHR) {
    needRecreate_ = true;
    return;
  }
  if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
    return;
  if (r == VK_SUBOPTIMAL_KHR)
    needRecreate_ = true; // still present this image
  const VkImage swapImg = v.swapImages[idx];

  v.vkResetCommandBuffer(v.cmd, 0);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  v.vkBeginCommandBuffer(v.cmd, &bi);

  constexpr VkPipelineStageFlags T = VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr VkImageLayout DST = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  constexpr VkImageLayout SRC = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  constexpr VkAccessFlags W = VK_ACCESS_TRANSFER_WRITE_BIT;
  constexpr VkAccessFlags R = VK_ACCESS_TRANSFER_READ_BIT;

  // 1. staging -> source image
  barrier(v, v.src, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, W, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, T);
  VkBufferImageCopy copy{};
  copy.bufferRowLength = w;
  copy.bufferImageHeight = h;
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copy.imageExtent = {w, h, 1};
  v.vkCmdCopyBufferToImage(v.cmd, v.staging, v.src, DST, 1, &copy);
  barrier(v, v.src, DST, SRC, W, R, T, T);

  // 2. nearest integer prescale
  barrier(v, v.pre, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, W, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, T);
  VkImageBlit up{};
  up.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  up.srcOffsets[1] = {static_cast<int32_t>(w), static_cast<int32_t>(h), 1};
  up.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  up.dstOffsets[1] = {static_cast<int32_t>(v.preW), static_cast<int32_t>(v.preH), 1};
  v.vkCmdBlitImage(v.cmd, v.src, SRC, v.pre, DST, 1, &up, VK_FILTER_NEAREST);
  barrier(v, v.pre, DST, SRC, W, R, T, T);

  // 3. black bars, then the linear blit into the 4:3 viewport
  barrier(v, swapImg, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, W, T, T);
  const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
  const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  v.vkCmdClearColorImage(v.cmd, swapImg, DST, &black, 1, &whole);
  barrier(v, swapImg, DST, DST, W, W, T, T);
  VkImageBlit down{};
  down.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  down.srcOffsets[1] = {static_cast<int32_t>(v.preW), static_cast<int32_t>(v.preH), 1};
  down.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  down.dstOffsets[0] = {vp.x, vp.y, 0};
  down.dstOffsets[1] = {vp.x + vp.w, vp.y + vp.h, 1};
  v.vkCmdBlitImage(v.cmd, v.pre, SRC, swapImg, DST, 1, &down, VK_FILTER_LINEAR);
  barrier(v, swapImg, DST, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, W, 0, T,
          VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  v.vkEndCommandBuffer(v.cmd);

  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  const VkPipelineStageFlags waitStage = T;
  si.waitSemaphoreCount = 1;
  si.pWaitSemaphores = &v.imageReady;
  si.pWaitDstStageMask = &waitStage;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &v.cmd;
  si.signalSemaphoreCount = 1;
  si.pSignalSemaphores = &v.renderDone[idx];
  if (v.vkQueueSubmit(v.queue, 1, &si, v.inFlight) != VK_SUCCESS) {
    fmt::print(stderr, "[Vulkan] vkQueueSubmit failed\n");
    // imageReady stays signalled (nothing waited on it): replace it so the
    // next acquire gets an unsignalled semaphore.
    v.vkDeviceWaitIdle(v.device);
    v.vkDestroySemaphore(v.device, v.imageReady, nullptr);
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    v.vkCreateSemaphore(v.device, &sci, nullptr, &v.imageReady);
    needRecreate_ = true;
    return;
  }
  v.submitted = true;

  VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  pi.waitSemaphoreCount = 1;
  pi.pWaitSemaphores = &v.renderDone[idx];
  pi.swapchainCount = 1;
  pi.pSwapchains = &v.swapchain;
  pi.pImageIndices = &idx;
  r = v.vkQueuePresentKHR(v.queue, &pi);
  if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR)
    needRecreate_ = true;
}

void PresenterVulkan::destroy() {
  if (vk_) {
    VulkanState &v = *vk_;
    if (v.device) {
      v.vkDeviceWaitIdle(v.device);
      destroySwapchain();
      if (v.pre)
        v.vkDestroyImage(v.device, v.pre, nullptr);
      if (v.preMem)
        v.vkFreeMemory(v.device, v.preMem, nullptr);
      if (v.src)
        v.vkDestroyImage(v.device, v.src, nullptr);
      if (v.srcMem)
        v.vkFreeMemory(v.device, v.srcMem, nullptr);
      if (v.staging)
        v.vkDestroyBuffer(v.device, v.staging, nullptr);
      if (v.stagingMem)
        v.vkFreeMemory(v.device, v.stagingMem, nullptr); // unmaps
      if (v.imageReady)
        v.vkDestroySemaphore(v.device, v.imageReady, nullptr);
      if (v.inFlight)
        v.vkDestroyFence(v.device, v.inFlight, nullptr);
      if (v.pool)
        v.vkDestroyCommandPool(v.device, v.pool, nullptr);
      v.vkDestroyDevice(v.device, nullptr);
    }
    if (v.surface && v.vkDestroySurfaceKHR)
      v.vkDestroySurfaceKHR(v.instance, v.surface, nullptr);
    if (v.instance && v.vkDestroyInstance)
      v.vkDestroyInstance(v.instance, nullptr);
    delete vk_;
    vk_ = nullptr;
  }
  if (window_) {
    SDL_DestroyWindow(window_);
    window_ = nullptr;
  }
  if (sdlVulkanLoaded_) {
    SDL_Vulkan_UnloadLibrary();
    sdlVulkanLoaded_ = false;
  }
  if (videoInit_) {
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    videoInit_ = false;
  }
}

} // namespace ps1::gpu
