#include "runtime/gpu/presenter_vulkan.h"
#include "runtime/gpu/hr_replay_vk.h"
#include "runtime/gpu/vram_dump.h"
#include "runtime/gpu/host_screen.h"
#include "runtime/gpu/widescreen.h"
#include "runtime/gpu/osd.h"
#include "runtime/psyq/psyq_state.h"

// Headers only (Khronos Vulkan-Headers submodule); every entry point is
// fetched at runtime through SDL's loader, so a machine without Vulkan
// still starts and falls back to OpenGL.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <SDL2/SDL_vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>

// SPIR-V of shaders/present.vert and present.frag, compiled at build time
// (kPresentVertSpv, kPresentFragSpv; see ps1Runtime/CMakeLists.txt).
#include "present_vert.spv.h"
#include "present_frag.spv.h"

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
  X(vkCmdCopyImage)                                                                                \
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
  X(vkBindImageMemory)                                                                             \
  X(vkCmdCopyImageToBuffer)                                                                        \
  X(vkCreateImageView)                                                                             \
  X(vkDestroyImageView)                                                                            \
  X(vkCreateSampler)                                                                               \
  X(vkDestroySampler)                                                                              \
  X(vkCreateRenderPass)                                                                            \
  X(vkDestroyRenderPass)                                                                           \
  X(vkCreateFramebuffer)                                                                           \
  X(vkDestroyFramebuffer)                                                                          \
  X(vkCreateShaderModule)                                                                          \
  X(vkDestroyShaderModule)                                                                         \
  X(vkCreateDescriptorSetLayout)                                                                   \
  X(vkDestroyDescriptorSetLayout)                                                                  \
  X(vkCreateDescriptorPool)                                                                        \
  X(vkDestroyDescriptorPool)                                                                       \
  X(vkAllocateDescriptorSets)                                                                      \
  X(vkUpdateDescriptorSets)                                                                        \
  X(vkCreatePipelineLayout)                                                                        \
  X(vkDestroyPipelineLayout)                                                                       \
  X(vkCreateGraphicsPipelines)                                                                     \
  X(vkDestroyPipeline)                                                                             \
  X(vkCmdBeginRenderPass)                                                                          \
  X(vkCmdEndRenderPass)                                                                            \
  X(vkCmdBindPipeline)                                                                             \
  X(vkCmdBindDescriptorSets)                                                                       \
  X(vkCmdPushConstants)                                                                            \
  X(vkCmdSetViewport)                                                                              \
  X(vkCmdSetScissor)                                                                               \
  X(vkCmdDraw)                                                                                      \
  X(vkCreateQueryPool)                                                                             \
  X(vkDestroyQueryPool)                                                                            \
  X(vkCmdResetQueryPool)                                                                           \
  X(vkCmdWriteTimestamp)                                                                           \
  X(vkGetQueryPoolResults)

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
  // Paced: signalled when the acquired image is really free (the previous
  // present is on screen), so at most one frame waits for the display.
  VkFence acquired = VK_NULL_HANDLE;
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
  // The source image's (and staging's) size: 1024x512, or at an internal
  // resolution GPU::kHiResMaxW x kHiResMaxH (the largest N x picture).
  uint32_t srcW = 1024, srcH = 512;

  // Screen filters (any filter but "none"): a fragment-shader pass that
  // samples the source image and draws into the swapchain image's viewport.
  // Missing (null pipeline) if any of it failed: filters then fall back to
  // the blit path, with one log line.
  VkImageView srcView = VK_NULL_HANDLE;
  VkSampler sampler = VK_NULL_HANDLE;
  VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
  VkDescriptorPool descPool = VK_NULL_HANDLE;
  VkDescriptorSet descSet = VK_NULL_HANDLE;
  VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
  VkRenderPass renderPass = VK_NULL_HANDLE; // for passFormat
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkFormat passFormat = VK_FORMAT_UNDEFINED;
  // Video-signal pass: its own RGBA8 target at PS1 resolution, and the
  // descriptor set the filter pass reads it through.
  VkImage sigImg = VK_NULL_HANDLE;
  VkDeviceMemory sigMem = VK_NULL_HANDLE;
  VkImageView sigView = VK_NULL_HANDLE;
  VkRenderPass sigPass = VK_NULL_HANDLE;
  VkPipeline sigPipeline = VK_NULL_HANDLE;
  VkFramebuffer sigFb = VK_NULL_HANDLE;
  VkDescriptorSet descSetSig = VK_NULL_HANDLE;
  // Phosphor glow (screen_filter.h crtGlow): the glow pass renders into
  // glowImg at PS1 resolution (through the signal pass's render pass and
  // pipeline); the afterglow keeps two history images the swapchain's size
  // and format, ping-ponged: the filter pass draws the new picture with the
  // old history into the other one, which then goes on screen. Descriptor
  // set 1 of the pipeline layout holds them (present.frag); unused bindings
  // get a 1x1 black image. All optional: without them the glow is off.
  VkDescriptorSetLayout auxLayout = VK_NULL_HANDLE;
  VkDescriptorPool auxPool = VK_NULL_HANDLE;
  VkImage dummyImg = VK_NULL_HANDLE, glowImg = VK_NULL_HANDLE;
  VkDeviceMemory dummyMem = VK_NULL_HANDLE, glowMem = VK_NULL_HANDLE;
  VkImageView dummyView = VK_NULL_HANDLE, glowView = VK_NULL_HANDLE;
  VkFramebuffer glowFb = VK_NULL_HANDLE;
  // Set 1: idle {black x3}; glow {glow, black, black}; write[c] {glow,
  // hist[c], black} (the filter into hist[1-c]); show[c] {glow, hist[c],
  // hist[1-c]} (hist[c] on screen).
  VkDescriptorSet auxIdle = VK_NULL_HANDLE, auxGlow = VK_NULL_HANDLE;
  VkDescriptorSet auxWrite[2] = {}, auxShow[2] = {};
  bool auxFresh = true; // dummyImg and glowImg not yet in SHADER_READ_ONLY
  VkImage hist[2] = {};
  VkDeviceMemory histMem[2] = {};
  VkImageView histView[2] = {};
  VkFramebuffer histFb[2] = {};
  uint32_t histW = 0, histH = 0;
  VkFormat histFormat = VK_FORMAT_UNDEFINED;
  int histCur = 0;          // the history holding the newest picture
  bool histClear = true;    // both to be cleared to black before use
  bool histHasPrev = false; // hist[1-histCur] holds the picture before
  bool histLive = false;    // the last frame went through the history
  bool histPending = false; // a new picture not yet drawn into the history
  Viewport histVp{0, 0, 0, 0}; // where the picture was in it
  // The size/format the last history creation failed at (not retried until it changes).
  uint32_t histFailW = 0, histFailH = 0;
  VkFormat histFailFormat = VK_FORMAT_UNDEFINED;
  std::vector<VkImageView> swapViews;      // one per swapchain image
  std::vector<VkFramebuffer> framebuffers; // one per swapchain image

  // Offscreen target and readback buffer for capture().
  VkImage capImg = VK_NULL_HANDLE;
  VkDeviceMemory capMem = VK_NULL_HANDLE;
  VkImageView capView = VK_NULL_HANDLE;
  VkFramebuffer capFb = VK_NULL_HANDLE;
  uint32_t capW = 0, capH = 0;
  VkFormat capFormat = VK_FORMAT_UNDEFINED;
  VkBuffer readback = VK_NULL_HANDLE;
  VkDeviceMemory readbackMem = VK_NULL_HANDLE;
  uint8_t *readbackPtr = nullptr;
  VkDeviceSize readbackSize = 0;
};

// Push constants of present.frag (std430 layout: vec2s at 0/8/16/24, then
// int mode, floats, int signal, float frame, int stage).
struct FilterPush {
  float srcW, srcH;
  float outW, outH;
  float texW, texH;
  float outX, outY;
  int32_t mode;
  float scanline;
  float curvature;
  int32_t signal;
  float frame;
  int32_t stage; // 0: screen filter, 1: video-signal pass
  float gain, invGamma; // brightness gain, gamma exponent
  float res;            // texels per PS1 pixel (the internal resolution)
  // Black frame insertion, beam simulation (frame_pacing.h): sub-frame,
  // refreshes per 60 Hz (< 2: off), light gain, previous picture's row
  // offset in the source (0: the same picture).
  float beamPhase, beamFrames, beamGain, prevOff;
  // Phosphor glow, 0..1; the afterglow's decay (0: no history read); stage
  // 4: the second history holds the previous picture.
  float glow, afterglow, histPrev;
  float crop[4]; // the visible part (overscan), 0..1 (a vec4: offset 96)
};
static_assert(sizeof(FilterPush) == 112);
static_assert(offsetof(FilterPush, crop) == 96);

// Black frame insertion for one refresh's filter pass.
struct BeamParams {
  float phase = 0, frames = 0, gain = 0.7f, prevOff = 0;
  float boost = 1.0f; // brightness gain multiplier (Full frame boost)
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

bool createImage(VulkanState &v, uint32_t w, uint32_t h, VkImage &img, VkDeviceMemory &mem,
                 VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                 VkFormat format = kImageFormat) {
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = format;
  ci.extent = {w, h, 1};
  ci.mipLevels = 1;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = usage;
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

VkImageView createView(VulkanState &v, VkImage img, VkFormat format) {
  VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  ci.image = img;
  ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  ci.format = format;
  ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageView view = VK_NULL_HANDLE;
  if (v.vkCreateImageView(v.device, &ci, nullptr, &view) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  return view;
}

VkFramebuffer createFramebuffer(VulkanState &v, VkRenderPass pass, VkImageView view, uint32_t w,
                                uint32_t h) {
  VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  ci.renderPass = pass;
  ci.attachmentCount = 1;
  ci.pAttachments = &view;
  ci.width = w;
  ci.height = h;
  ci.layers = 1;
  VkFramebuffer fb = VK_NULL_HANDLE;
  if (v.vkCreateFramebuffer(v.device, &ci, nullptr, &fb) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  return fb;
}

VkShaderModule createModule(VulkanState &v, const uint32_t *code, size_t bytes) {
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  ci.codeSize = bytes;
  ci.pCode = code;
  VkShaderModule m = VK_NULL_HANDLE;
  if (v.vkCreateShaderModule(v.device, &ci, nullptr, &m) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  return m;
}

// Points descriptor set 1 `set`'s three bindings at these views.
void writeAux(VulkanState &v, VkDescriptorSet set, VkImageView glow, VkImageView a,
              VkImageView b) {
  VkDescriptorImageInfo ii[3] = {
      {v.sampler, glow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
      {v.sampler, a, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
      {v.sampler, b, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = set;
  w.dstBinding = 0;
  w.descriptorCount = 3;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  w.pImageInfo = ii;
  v.vkUpdateDescriptorSets(v.device, 1, &w, 0, nullptr);
}

// The format-independent half of the filter pass: the source image's view,
// a linear sampler, the descriptor set and the pipeline layout.
bool initFilterResources(VulkanState &v) {
  if (!(v.srcView = createView(v, v.src, kImageFormat)))
    return false;
  VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sci.magFilter = VK_FILTER_LINEAR;
  sci.minFilter = VK_FILTER_LINEAR;
  sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sci.maxLod = 0.0f;
  if (v.vkCreateSampler(v.device, &sci, nullptr, &v.sampler) != VK_SUCCESS)
    return false;

  VkDescriptorSetLayoutBinding bind{};
  bind.binding = 0;
  bind.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  bind.descriptorCount = 1;
  bind.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  lci.bindingCount = 1;
  lci.pBindings = &bind;
  if (v.vkCreateDescriptorSetLayout(v.device, &lci, nullptr, &v.setLayout) != VK_SUCCESS)
    return false;

  // Two sets: the source image, and the video-signal pass's output.
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
  VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pci.maxSets = 2;
  pci.poolSizeCount = 1;
  pci.pPoolSizes = &ps;
  if (v.vkCreateDescriptorPool(v.device, &pci, nullptr, &v.descPool) != VK_SUCCESS)
    return false;
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = v.descPool;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &v.setLayout;
  if (v.vkAllocateDescriptorSets(v.device, &ai, &v.descSet) != VK_SUCCESS)
    return false;
  VkDescriptorImageInfo ii{v.sampler, v.srcView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = v.descSet;
  w.dstBinding = 0;
  w.descriptorCount = 1;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  w.pImageInfo = &ii;
  v.vkUpdateDescriptorSets(v.device, 1, &w, 0, nullptr);

  // Set 1: the phosphor glow's images (glow, two histories).
  VkDescriptorSetLayoutBinding aux[3]{};
  for (uint32_t i = 0; i < 3; ++i) {
    aux[i].binding = i;
    aux[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    aux[i].descriptorCount = 1;
    aux[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  }
  VkDescriptorSetLayoutCreateInfo alci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  alci.bindingCount = 3;
  alci.pBindings = aux;
  if (v.vkCreateDescriptorSetLayout(v.device, &alci, nullptr, &v.auxLayout) != VK_SUCCESS)
    return false;
  // Six sets: idle, glow, write[2], show[2].
  VkDescriptorPoolSize aps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 18};
  VkDescriptorPoolCreateInfo apci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  apci.maxSets = 6;
  apci.poolSizeCount = 1;
  apci.pPoolSizes = &aps;
  if (v.vkCreateDescriptorPool(v.device, &apci, nullptr, &v.auxPool) != VK_SUCCESS)
    return false;
  VkDescriptorSet *sets[] = {&v.auxIdle, &v.auxGlow, &v.auxWrite[0], &v.auxWrite[1],
                             &v.auxShow[0], &v.auxShow[1]};
  for (VkDescriptorSet *s : sets) {
    VkDescriptorSetAllocateInfo aai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    aai.descriptorPool = v.auxPool;
    aai.descriptorSetCount = 1;
    aai.pSetLayouts = &v.auxLayout;
    if (v.vkAllocateDescriptorSets(v.device, &aai, s) != VK_SUCCESS)
      return false;
  }
  // The 1x1 black image every unused binding points at.
  if (!createImage(v, 1, 1, v.dummyImg, v.dummyMem,
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
      !(v.dummyView = createView(v, v.dummyImg, kImageFormat)))
    return false;
  for (VkDescriptorSet *s : sets)
    writeAux(v, *s, v.dummyView, v.dummyView, v.dummyView);

  VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(FilterPush)};
  VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  const VkDescriptorSetLayout layouts[] = {v.setLayout, v.auxLayout};
  plci.setLayoutCount = 2;
  plci.pSetLayouts = layouts;
  plci.pushConstantRangeCount = 1;
  plci.pPushConstantRanges = &range;
  return v.vkCreatePipelineLayout(v.device, &plci, nullptr, &v.pipeLayout) == VK_SUCCESS;
}

void destroyRenderPass(VulkanState &v) {
  if (v.pipeline)
    v.vkDestroyPipeline(v.device, v.pipeline, nullptr);
  if (v.renderPass)
    v.vkDestroyRenderPass(v.device, v.renderPass, nullptr);
  v.pipeline = VK_NULL_HANDLE;
  v.renderPass = VK_NULL_HANDLE;
  v.passFormat = VK_FORMAT_UNDEFINED;
}

// The render pass (one colour attachment of `format`, cleared to black, left
// in COLOR_ATTACHMENT_OPTIMAL for the caller to transition) and the
// pipeline for it.
bool buildPass(VulkanState &v, VkFormat format, VkRenderPass &pass, VkPipeline &pipe) {

  VkAttachmentDescription att{};
  att.format = format;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &ref;
  // The layout transition at the start waits for the swapchain semaphore,
  // which the submit waits on at the colour-output stage.
  VkSubpassDependency dep{};
  dep.srcSubpass = VK_SUBPASS_EXTERNAL;
  dep.dstSubpass = 0;
  dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep.srcAccessMask = 0;
  dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rci.attachmentCount = 1;
  rci.pAttachments = &att;
  rci.subpassCount = 1;
  rci.pSubpasses = &sub;
  rci.dependencyCount = 1;
  rci.pDependencies = &dep;
  if (v.vkCreateRenderPass(v.device, &rci, nullptr, &pass) != VK_SUCCESS)
    return false;

  VkShaderModule vs = createModule(v, kPresentVertSpv, sizeof(kPresentVertSpv));
  VkShaderModule fs = createModule(v, kPresentFragSpv, sizeof(kPresentFragSpv));
  bool ok = vs && fs;
  if (ok) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gci.stageCount = 2;
    gci.pStages = stages;
    gci.pVertexInputState = &vi;
    gci.pInputAssemblyState = &ia;
    gci.pViewportState = &vps;
    gci.pRasterizationState = &rs;
    gci.pMultisampleState = &ms;
    gci.pColorBlendState = &cb;
    gci.pDynamicState = &ds;
    gci.layout = v.pipeLayout;
    gci.renderPass = pass;
    gci.subpass = 0;
    ok = v.vkCreateGraphicsPipelines(v.device, VK_NULL_HANDLE, 1, &gci, nullptr, &pipe) ==
         VK_SUCCESS;
  }
  if (vs)
    v.vkDestroyShaderModule(v.device, vs, nullptr);
  if (fs)
    v.vkDestroyShaderModule(v.device, fs, nullptr);
  if (!ok) {
    if (pipe)
      v.vkDestroyPipeline(v.device, pipe, nullptr);
    v.vkDestroyRenderPass(v.device, pass, nullptr);
    pipe = VK_NULL_HANDLE;
    pass = VK_NULL_HANDLE;
    return false;
  }
  return true;
}

// The presenting pass and pipeline, for the swapchain's format.
bool initRenderPass(VulkanState &v, VkFormat format) {
  if (v.passFormat == format && v.pipeline)
    return true;
  destroyRenderPass(v);
  if (!v.pipeLayout || !buildPass(v, format, v.renderPass, v.pipeline))
    return false;
  v.passFormat = format;
  return true;
}

// The video-signal pass (screen_filter.h VideoSignal): renders the source
// through signalPixel() into sigImg at PS1 resolution, which the filter pass
// then samples instead of the source. Optional: without it, signals other
// than rgb are ignored (one log line).
bool initSignalResources(VulkanState &v) {
  if (!v.pipeLayout || !v.descPool)
    return false;
  if (!createImage(v, kSrcW, kSrcH, v.sigImg, v.sigMem,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
    return false;
  if (!(v.sigView = createView(v, v.sigImg, kImageFormat)))
    return false;
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = v.descPool;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &v.setLayout;
  if (v.vkAllocateDescriptorSets(v.device, &ai, &v.descSetSig) != VK_SUCCESS) {
    v.descSetSig = VK_NULL_HANDLE;
    return false;
  }
  VkDescriptorImageInfo ii{v.sampler, v.sigView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = v.descSetSig;
  w.dstBinding = 0;
  w.descriptorCount = 1;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  w.pImageInfo = &ii;
  v.vkUpdateDescriptorSets(v.device, 1, &w, 0, nullptr);
  if (!buildPass(v, kImageFormat, v.sigPass, v.sigPipeline))
    return false;
  return (v.sigFb = createFramebuffer(v, v.sigPass, v.sigView, kSrcW, kSrcH)) != VK_NULL_HANDLE;
}

bool signalReady(const VulkanState &v) { return v.sigPipeline && v.sigFb && v.descSetSig; }

// The glow pass's target (PS1 resolution, drawn like the signal pass).
bool initGlowResources(VulkanState &v) {
  if (!signalReady(v) || !v.auxPool || !v.dummyView)
    return false;
  if (!createImage(v, kSrcW, kSrcH, v.glowImg, v.glowMem,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                       VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
      !(v.glowView = createView(v, v.glowImg, kImageFormat)) ||
      !(v.glowFb = createFramebuffer(v, v.sigPass, v.glowView, kSrcW, kSrcH)))
    return false;
  writeAux(v, v.auxGlow, v.glowView, v.dummyView, v.dummyView);
  return true;
}

bool glowReady(const VulkanState &v) { return v.glowFb != VK_NULL_HANDLE; }

void destroyHistory(VulkanState &v) {
  for (int i = 0; i < 2; ++i) {
    if (v.histFb[i])
      v.vkDestroyFramebuffer(v.device, v.histFb[i], nullptr);
    if (v.histView[i])
      v.vkDestroyImageView(v.device, v.histView[i], nullptr);
    if (v.hist[i])
      v.vkDestroyImage(v.device, v.hist[i], nullptr);
    if (v.histMem[i])
      v.vkFreeMemory(v.device, v.histMem[i], nullptr);
    v.histFb[i] = VK_NULL_HANDLE;
    v.histView[i] = VK_NULL_HANDLE;
    v.hist[i] = VK_NULL_HANDLE;
    v.histMem[i] = VK_NULL_HANDLE;
  }
  v.histW = v.histH = 0;
  v.histFormat = VK_FORMAT_UNDEFINED;
  v.histLive = false;
}

// The two afterglow histories, `w` x `h` of the filter pass's format (so its
// render pass and pipeline draw into them). Made again on a size change
// (after the device is idle: the old ones may be in use).
bool ensureHistory(VulkanState &v, uint32_t w, uint32_t h) {
  if (v.hist[0] && v.histW == w && v.histH == h && v.histFormat == v.passFormat)
    return v.histFb[0] && v.histFb[1];
  if (v.histFailW == w && v.histFailH == h && v.histFailFormat == v.passFormat)
    return false;
  v.vkDeviceWaitIdle(v.device);
  destroyHistory(v);
  if (!v.renderPass || !glowReady(v))
    return false;
  for (int i = 0; i < 2; ++i)
    if (!createImage(v, w, h, v.hist[i], v.histMem[i],
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     v.passFormat) ||
        !(v.histView[i] = createView(v, v.hist[i], v.passFormat)) ||
        !(v.histFb[i] = createFramebuffer(v, v.renderPass, v.histView[i], w, h))) {
      destroyHistory(v);
      v.histFailW = w;
      v.histFailH = h;
      v.histFailFormat = v.passFormat;
      return false;
    }
  v.histFailW = v.histFailH = 0;
  for (int c = 0; c < 2; ++c) {
    writeAux(v, v.auxWrite[c], v.glowView, v.histView[c], v.dummyView);
    writeAux(v, v.auxShow[c], v.glowView, v.histView[c], v.histView[1 - c]);
  }
  v.histW = w;
  v.histH = h;
  v.histFormat = v.passFormat;
  v.histClear = true;
  return true;
}

void destroyGlowResources(VulkanState &v) {
  destroyHistory(v);
  if (v.glowFb)
    v.vkDestroyFramebuffer(v.device, v.glowFb, nullptr);
  if (v.glowView)
    v.vkDestroyImageView(v.device, v.glowView, nullptr);
  if (v.glowImg)
    v.vkDestroyImage(v.device, v.glowImg, nullptr);
  if (v.glowMem)
    v.vkFreeMemory(v.device, v.glowMem, nullptr);
  if (v.dummyView)
    v.vkDestroyImageView(v.device, v.dummyView, nullptr);
  if (v.dummyImg)
    v.vkDestroyImage(v.device, v.dummyImg, nullptr);
  if (v.dummyMem)
    v.vkFreeMemory(v.device, v.dummyMem, nullptr);
  if (v.auxPool)
    v.vkDestroyDescriptorPool(v.device, v.auxPool, nullptr); // frees the sets
  if (v.auxLayout)
    v.vkDestroyDescriptorSetLayout(v.device, v.auxLayout, nullptr);
  v.glowFb = VK_NULL_HANDLE;
  v.glowView = v.dummyView = VK_NULL_HANDLE;
  v.glowImg = v.dummyImg = VK_NULL_HANDLE;
  v.glowMem = v.dummyMem = VK_NULL_HANDLE;
  v.auxPool = VK_NULL_HANDLE;
  v.auxLayout = VK_NULL_HANDLE;
}

// Clears `img` to black and leaves it SHADER_READ_ONLY (recorded in v.cmd).
void recordClearToRead(VulkanState &v, VkImage img) {
  constexpr VkPipelineStageFlags T = VK_PIPELINE_STAGE_TRANSFER_BIT;
  barrier(v, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, T);
  const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
  const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  v.vkCmdClearColorImage(v.cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &whole);
  barrier(v, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, T,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
}

// At the start of a command buffer: the images set 1 points at, out of
// their first (UNDEFINED) layout, and fresh histories black.
void recordAuxInit(VulkanState &v) {
  if (v.auxFresh && v.dummyImg) {
    recordClearToRead(v, v.dummyImg);
    if (v.glowImg)
      recordClearToRead(v, v.glowImg);
    v.auxFresh = false;
  }
  if (v.histClear && v.hist[0]) {
    recordClearToRead(v, v.hist[0]);
    recordClearToRead(v, v.hist[1]);
    v.histClear = false;
    v.histHasPrev = false;
  }
}

void destroySignalResources(VulkanState &v) {
  if (v.sigFb)
    v.vkDestroyFramebuffer(v.device, v.sigFb, nullptr);
  if (v.sigPipeline)
    v.vkDestroyPipeline(v.device, v.sigPipeline, nullptr);
  if (v.sigPass)
    v.vkDestroyRenderPass(v.device, v.sigPass, nullptr);
  if (v.sigView)
    v.vkDestroyImageView(v.device, v.sigView, nullptr);
  if (v.sigImg)
    v.vkDestroyImage(v.device, v.sigImg, nullptr);
  if (v.sigMem)
    v.vkFreeMemory(v.device, v.sigMem, nullptr);
  v.sigFb = VK_NULL_HANDLE;
  v.sigPipeline = VK_NULL_HANDLE;
  v.sigPass = VK_NULL_HANDLE;
  v.sigView = VK_NULL_HANDLE;
  v.sigImg = VK_NULL_HANDLE;
  v.sigMem = VK_NULL_HANDLE;
  v.descSetSig = VK_NULL_HANDLE; // freed with the pool
}

void destroyCapture(VulkanState &v) {
  if (v.capFb)
    v.vkDestroyFramebuffer(v.device, v.capFb, nullptr);
  if (v.capView)
    v.vkDestroyImageView(v.device, v.capView, nullptr);
  if (v.capImg)
    v.vkDestroyImage(v.device, v.capImg, nullptr);
  if (v.capMem)
    v.vkFreeMemory(v.device, v.capMem, nullptr);
  if (v.readback)
    v.vkDestroyBuffer(v.device, v.readback, nullptr);
  if (v.readbackMem)
    v.vkFreeMemory(v.device, v.readbackMem, nullptr); // unmaps
  v.capFb = VK_NULL_HANDLE;
  v.capView = VK_NULL_HANDLE;
  v.capImg = VK_NULL_HANDLE;
  v.capMem = VK_NULL_HANDLE;
  v.readback = VK_NULL_HANDLE;
  v.readbackMem = VK_NULL_HANDLE;
  v.readbackPtr = nullptr;
  v.readbackSize = 0;
  v.capW = v.capH = 0;
  v.capFormat = VK_FORMAT_UNDEFINED;
}

// The offscreen capture target: `w` x `h` of `format` (the swapchain's, so
// the same render pass and pipeline draw into it), and a host-visible
// readback buffer for it.
bool ensureCapture(VulkanState &v, uint32_t w, uint32_t h, VkFormat format) {
  if (v.capImg && v.capW == w && v.capH == h && v.capFormat == format &&
      (v.capFb || !v.renderPass))
    return true;
  destroyCapture(v);
  if (!createImage(v, w, h, v.capImg, v.capMem,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                       VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                   format))
    return false;
  if (v.renderPass) {
    if (!(v.capView = createView(v, v.capImg, format)) ||
        !(v.capFb = createFramebuffer(v, v.renderPass, v.capView, w, h)))
      return false;
  }
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = static_cast<VkDeviceSize>(w) * h * 4;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (v.vkCreateBuffer(v.device, &bci, nullptr, &v.readback) != VK_SUCCESS)
    return false;
  VkMemoryRequirements req;
  v.vkGetBufferMemoryRequirements(v.device, v.readback, &req);
  const int32_t type =
      findMemory(v, req.memoryTypeBits,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = static_cast<uint32_t>(type);
  void *mapped = nullptr;
  if (type < 0 || v.vkAllocateMemory(v.device, &ai, nullptr, &v.readbackMem) != VK_SUCCESS ||
      v.vkBindBufferMemory(v.device, v.readback, v.readbackMem, 0) != VK_SUCCESS ||
      v.vkMapMemory(v.device, v.readbackMem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
    return false;
  v.readbackPtr = static_cast<uint8_t *>(mapped);
  v.readbackSize = bci.size;
  v.capW = w;
  v.capH = h;
  v.capFormat = format;
  return true;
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
                             // Hidden: the host sizes it (or makes it full
                             // screen), then shows it.
                             SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                                 SDL_WINDOW_HIDDEN);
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
      v.vkCreateFence(v.device, &fci, nullptr, &v.acquired) != VK_SUCCESS ||
      v.vkCreateSemaphore(v.device, &sci, nullptr, &v.imageReady) != VK_SUCCESS)
    return fail("sync objects");

  // Staging buffer, persistently mapped.
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  // Always sized for the largest N x picture: the internal resolution can be
  // switched live (GPU::requestInternalRes).
  v.srcW = std::max(kSrcW, GPU::kHiResMaxW);
  v.srcH = std::max(kSrcH, GPU::kHiResMaxH);
  bci.size = static_cast<VkDeviceSize>(v.srcW) * v.srcH * 4;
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

  if (!createImage(v, v.srcW, v.srcH, v.src, v.srcMem,
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                       VK_IMAGE_USAGE_SAMPLED_BIT))
    return fail("source image");
  // The high-res pass's GPU replay (PS1_GPU_REPLAY). Not fatal: without it
  // the high-res pass stays on the CPU.
  {
    HrReplayVk::Device hd;
    hd.getDeviceProcAddr = v.vkGetDeviceProcAddr;
    hd.device = v.device;
    hd.queue = v.queue;
    hd.queueFamily = v.queueFamily;
    hd.memProps = v.memProps;
    hd.maxImageDim = v.props.limits.maxImageDimension2D;
    hrReplay_ = new HrReplayVk;
    if (!hrReplay_->init(hd)) {
      delete hrReplay_;
      hrReplay_ = nullptr;
    }
    gpu_.setGpuReplayAvailable(hrReplay_ != nullptr);
  }
  // Not fatal: without it the filters fall back to the default blit path.
  if (!initFilterResources(v))
    fmt::print(stderr, "[Vulkan] screen-filter resources failed; filters unavailable\n");
  else if (!initSignalResources(v))
    fmt::print(stderr, "[Vulkan] video-signal pass unavailable; signals show as rgb\n");
  else if (!initGlowResources(v))
    fmt::print(stderr, "[Vulkan] phosphor glow pass unavailable; glow off\n");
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
  VkResult capsResult = v.surface
                            ? v.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(v.phys, v.surface, &caps)
                            : VK_ERROR_SURFACE_LOST_KHR;
  if (capsResult == VK_ERROR_SURFACE_LOST_KHR || surfaceLost_) {
    // The window's surface went away (Android destroys it while the app is
    // in the background, e.g. behind the file picker): make a new one.
    v.vkDeviceWaitIdle(v.device);
    destroySwapchain();
    if (v.surface)
      v.vkDestroySurfaceKHR(v.instance, v.surface, nullptr);
    v.surface = VK_NULL_HANDLE;
    if (!SDL_Vulkan_CreateSurface(window_, v.instance, &v.surface)) {
      v.surface = VK_NULL_HANDLE; // no window yet (in the background): try again later
      surfaceLost_ = true;
      return true;
    }
    surfaceLost_ = false;
    fmt::print("[Vulkan] surface lost: made a new one\n");
    capsResult = v.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(v.phys, v.surface, &caps);
  }
  if (capsResult != VK_SUCCESS)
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
  VkSurfaceTransformFlagBitsKHR preTransform = caps.currentTransform;
#if defined(__ANDROID__)
  // A rotated display reports a 90/270 transform. Draw upright at the
  // window's size and let the compositor rotate (the blit can't): identity,
  // and the extent the same way round as the window.
  if ((caps.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
                                VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) &&
      (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)) {
    preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    if ((extent.width > extent.height) != (lastDrawW_ > lastDrawH_))
      std::swap(extent.width, extent.height);
  }
  fmt::print("[Vulkan] swapchain {}x{} (window {}x{}, transform {:#x} -> {:#x})\n", extent.width,
             extent.height, lastDrawW_, lastDrawH_, static_cast<unsigned>(caps.currentTransform),
             static_cast<unsigned>(preTransform));
#endif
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
  // Paced (black frame insertion, Classic Framerate): FIFO, every refresh,
  // with as few images as allowed so no more than one frame queues.
  uint32_t nModes = 0;
  v.vkGetPhysicalDeviceSurfacePresentModesKHR(v.phys, v.surface, &nModes, nullptr);
  std::vector<VkPresentModeKHR> modes(nModes);
  v.vkGetPhysicalDeviceSurfacePresentModesKHR(v.phys, v.surface, &nModes, modes.data());
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  for (VkPresentModeKHR want : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR})
    if (!paced_ && std::find(modes.begin(), modes.end(), want) != modes.end()) {
      mode = want;
      break;
    }

  uint32_t count = paced_ ? std::max(2u, caps.minImageCount) : caps.minImageCount + 1;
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
  // Colour attachment too, for the screen filters' render pass (core Vulkan
  // guarantees it for swapchains).
  const bool canRender = caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                  (canRender ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0u);
  ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.preTransform = preTransform;
  ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
    ci.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(
        caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1)); // lowest set bit
  ci.presentMode = mode;
  ci.clipped = VK_TRUE;
  ci.oldSwapchain = old;
  VkSwapchainKHR sc = VK_NULL_HANDLE;
  if (VkResult r = v.vkCreateSwapchainKHR(v.device, &ci, nullptr, &sc); r != VK_SUCCESS) {
    if (r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) {
      surfaceLost_ = true; // a new surface next frame
      return true;
    }
    return fail(fmt::format("vkCreateSwapchainKHR: VkResult {}", static_cast<int>(r)));
  }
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

  // Screen filters: the render pass and pipeline for this format, and a
  // framebuffer per swapchain image. Failing here only disables filters.
  bool filtersOk = canRender && v.pipeLayout && initRenderPass(v, chosen.format);
  if (filtersOk) {
    for (VkImage img : v.swapImages) {
      VkImageView view = createView(v, img, chosen.format);
      VkFramebuffer fb = view ? createFramebuffer(v, v.renderPass, view, extent.width, extent.height)
                              : VK_NULL_HANDLE;
      v.swapViews.push_back(view);
      v.framebuffers.push_back(fb);
      filtersOk = filtersOk && view && fb;
    }
  }
  if (!filtersOk) {
    if (!filterWarned_)
      fmt::print(stderr, "[Vulkan] screen-filter pipeline unavailable; filters show the "
                         "default look\n");
    filterWarned_ = true;
    for (VkFramebuffer fb : v.framebuffers)
      if (fb)
        v.vkDestroyFramebuffer(v.device, fb, nullptr);
    for (VkImageView view : v.swapViews)
      if (view)
        v.vkDestroyImageView(v.device, view, nullptr);
    v.framebuffers.clear();
    v.swapViews.clear();
  }
  needRecreate_ = false;
  return true;
}

bool PresenterVulkan::filtersReady() const {
  const VulkanState &v = *vk_;
  return v.pipeline && v.framebuffers.size() == v.swapImages.size() && !v.framebuffers.empty();
}

void PresenterVulkan::destroySwapchain() {
  if (!vk_ || !vk_->device)
    return;
  VulkanState &v = *vk_;
  for (VkFramebuffer fb : v.framebuffers)
    if (fb)
      v.vkDestroyFramebuffer(v.device, fb, nullptr);
  for (VkImageView view : v.swapViews)
    if (view)
      v.vkDestroyImageView(v.device, view, nullptr);
  v.framebuffers.clear();
  v.swapViews.clear();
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

// Nearest integer prescale to at least the viewport size (the blit path
// then blits it down linearly: flat PS1 pixels with only the seams blended).
bool PresenterVulkan::preparePrescale(const Viewport &vp, uint32_t w, uint32_t h) {
  VulkanState &v = *vk_;
  const uint32_t maxDim = v.props.limits.maxImageDimension2D;
  uint32_t kx = std::max<uint32_t>(1, (static_cast<uint32_t>(vp.w) + w - 1) / w);
  uint32_t ky = std::max<uint32_t>(1, (static_cast<uint32_t>(vp.h) + h - 1) / h);
  kx = std::max<uint32_t>(1, std::min(kx, maxDim / w));
  ky = std::max<uint32_t>(1, std::min(ky, maxDim / h));
  if (!ensurePrescale(w * kx, h * ky)) {
    fmt::print(stderr, "[Vulkan] prescale image {}x{} failed\n", w * kx, h * ky);
    return false;
  }
  return true;
}

// RGB888 -> RGBA8 into the staging buffer.
void PresenterVulkan::fillStaging(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h) {
  VulkanState &v = *vk_;
  for (uint32_t i = 0, n = w * h; i < n; ++i) {
    v.stagingPtr[i * 4 + 0] = rgb[i * 3 + 0];
    v.stagingPtr[i * 4 + 1] = rgb[i * 3 + 1];
    v.stagingPtr[i * 4 + 2] = rgb[i * 3 + 2];
    v.stagingPtr[i * 4 + 3] = 0xFF;
  }
}

// staging -> source image, left ready for the blits (TRANSFER_SRC) or for
// the filter shader (SHADER_READ_ONLY).
void PresenterVulkan::recordUpload(uint32_t w, uint32_t h, bool forShader, bool fromReplay) {
  VulkanState &v = *vk_;
  constexpr VkPipelineStageFlags T = VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr VkImageLayout DST = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  constexpr VkAccessFlags W = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier(v, v.src, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, W, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, T);
  if (fromReplay && hrReplay_) {
    // The replay's submit (earlier on this queue) left its picture in
    // TRANSFER_SRC_OPTIMAL behind a barrier for transfers.
    VkImageCopy ic{};
    ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    ic.extent = {w, h, 1};
    v.vkCmdCopyImage(v.cmd, hrReplay_->composedImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     v.src, DST, 1, &ic);
  } else {
    VkBufferImageCopy copy{};
    copy.bufferRowLength = w;
    copy.bufferImageHeight = h;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {w, h, 1};
    v.vkCmdCopyBufferToImage(v.cmd, v.staging, v.src, DST, 1, &copy);
  }
  if (forShader)
    barrier(v, v.src, DST, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, W,
            VK_ACCESS_SHADER_READ_BIT, T, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  else
    barrier(v, v.src, DST, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, W, VK_ACCESS_TRANSFER_READ_BIT,
            T, T);
}

// The default look: nearest integer prescale, black bars, then the linear
// blit into the picture's viewport of `dst` (left in TRANSFER_DST). The
// prescale is the smallest whole multiple of the picture at least the
// viewport's size, so the linear blit only blends the seams. With integer
// scaling of a 240- or 224-line, 320-wide picture the prescale is exactly
// the viewport, and the blit copies it 1:1: every PS1 pixel a sharp k x k
// block. It is not 1:1 for 512- and 368-wide pictures (5/8 and 7/8 of a
// 320 pixel), for 640 at odd and 256 at non-multiple-of-4 scales, nor
// vertically for a 448/480-line picture at an odd multiple (k/2 lines per
// line): those blend their seams.
//
// With an overscan crop (`crop`: the visible part, 0..1) only that part of
// the prescale is blitted (whole texels at an integer scale).
static void recordBlit(VulkanState &v, VkImage dst, const Viewport &vp, uint32_t w,
                       uint32_t h, const float *crop = nullptr) {
  constexpr VkPipelineStageFlags T = VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr VkImageLayout DST = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  constexpr VkImageLayout SRC = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  constexpr VkAccessFlags W = VK_ACCESS_TRANSFER_WRITE_BIT;
  constexpr VkAccessFlags R = VK_ACCESS_TRANSFER_READ_BIT;

  // nearest integer prescale
  barrier(v, v.pre, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, W, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, T);
  VkImageBlit up{};
  up.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  up.srcOffsets[1] = {static_cast<int32_t>(w), static_cast<int32_t>(h), 1};
  up.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  up.dstOffsets[1] = {static_cast<int32_t>(v.preW), static_cast<int32_t>(v.preH), 1};
  v.vkCmdBlitImage(v.cmd, v.src, SRC, v.pre, DST, 1, &up, VK_FILTER_NEAREST);
  barrier(v, v.pre, DST, SRC, W, R, T, T);

  // black bars, then the linear blit into the viewport
  barrier(v, dst, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, W, T, T);
  const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
  const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  v.vkCmdClearColorImage(v.cmd, dst, DST, &black, 1, &whole);
  barrier(v, dst, DST, DST, W, W, T, T);
  VkImageBlit down{};
  down.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  down.srcOffsets[1] = {static_cast<int32_t>(v.preW), static_cast<int32_t>(v.preH), 1};
  if (crop) {
    auto at = [](float f, uint32_t n) { return static_cast<int32_t>(std::lround(f * n)); };
    down.srcOffsets[0] = {at(crop[0], v.preW), at(crop[1], v.preH), 0};
    down.srcOffsets[1] = {at(crop[0] + crop[2], v.preW), at(crop[1] + crop[3], v.preH), 1};
  }
  down.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  down.dstOffsets[0] = {vp.x, vp.y, 0};
  down.dstOffsets[1] = {vp.x + vp.w, vp.y + vp.h, 1};
  v.vkCmdBlitImage(v.cmd, v.pre, SRC, dst, DST, 1, &down, VK_FILTER_LINEAR);
}

// `w` x `h`: the picture's logical (PS1) size; `res` texels per PS1 pixel
// of a `texW` x `texH` source.
static FilterPush makePush(const FilterParams &filter, uint32_t w, uint32_t h, const Viewport &vp,
                           int32_t stage, uint32_t res = 1, uint32_t texW = kSrcW,
                           uint32_t texH = kSrcH) {
  FilterPush push{};
  push.srcW = static_cast<float>(w);
  push.srcH = static_cast<float>(h);
  push.outW = static_cast<float>(vp.w);
  push.outH = static_cast<float>(vp.h);
  push.texW = static_cast<float>(texW);
  push.texH = static_cast<float>(texH);
  push.res = static_cast<float>(res);
  push.outX = static_cast<float>(vp.x);
  push.outY = static_cast<float>(vp.y);
  push.mode = screenFilterMode(filter.filter);
  push.scanline = clampUnit(filter.scanlineStrength);
  push.curvature = clampUnit(filter.crtCurvature);
  push.signal = static_cast<int32_t>(filter.signal);
  push.frame = static_cast<float>(filter.frame & 0xFFFF);
  push.stage = stage;
  push.gain = brightnessGain(filter.brightness);
  push.invGamma = gammaExponent(filter.gamma);
  push.beamGain = 0.7f;
  push.crop[2] = push.crop[3] = 1.0f;
  return push;
}

// Brightness or gamma is off neutral: "none" takes the shader path too.
static bool adjusts(const FilterParams &f) {
  return brightnessGain(f.brightness) != 1.0f || gammaExponent(f.gamma) != 1.0f;
}

static bool wantsSignal(const VulkanState &v, const FilterParams &filter) {
  return filter.signal != VideoSignal::Rgb && signalReady(v);
}

// The video-signal pass: the source image (w x h at (0,0)) through
// signalPixel() into sigImg, left SHADER_READ_ONLY for the filter pass.
// (`w` x `h` logical; an internal-resolution source, `res` > 1, is averaged
// per PS1 pixel on the way in: the signal runs at PS1 resolution.)
static void recordSignal(VulkanState &v, const FilterParams &filter, uint32_t w, uint32_t h,
                         uint32_t res) {
  VkClearValue clear{};
  clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
  VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  rbi.renderPass = v.sigPass;
  rbi.framebuffer = v.sigFb;
  rbi.renderArea = {{0, 0}, {w, h}};
  rbi.clearValueCount = 1;
  rbi.pClearValues = &clear;
  v.vkCmdBeginRenderPass(v.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
  v.vkCmdBindPipeline(v.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, v.sigPipeline);
  const VkDescriptorSet sets[] = {v.descSet, v.auxIdle};
  v.vkCmdBindDescriptorSets(v.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, v.pipeLayout, 0, 2, sets, 0,
                            nullptr);
  const Viewport vp{0, 0, static_cast<int>(w), static_cast<int>(h)};
  const VkViewport viewport{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
  v.vkCmdSetViewport(v.cmd, 0, 1, &viewport);
  const VkRect2D scissor{{0, 0}, {w, h}};
  v.vkCmdSetScissor(v.cmd, 0, 1, &scissor);
  const FilterPush push = makePush(filter, w, h, vp, 1, res, v.srcW, v.srcH);
  v.vkCmdPushConstants(v.cmd, v.pipeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
  v.vkCmdDraw(v.cmd, 3, 1, 0, 0);
  v.vkCmdEndRenderPass(v.cmd);
  barrier(v, v.sigImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

// The phosphor glow is on (CRT filter, glow above 0) and can be drawn.
static bool wantsGlow(const VulkanState &v, const FilterParams &filter) {
  return filter.filter == ScreenFilter::Crt && clampUnit(filter.crtGlow) > 0.0f && glowReady(v);
}

// The glow pass: the picture (the signal pass's output with a signal)
// through glowPixel() into glowImg at PS1 resolution, left SHADER_READ_ONLY.
static void recordGlow(VulkanState &v, const FilterParams &filter, uint32_t w, uint32_t h,
                       uint32_t res, bool sig) {
  barrier(v, v.glowImg, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  VkClearValue clear{};
  clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
  VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  rbi.renderPass = v.sigPass;
  rbi.framebuffer = v.glowFb;
  rbi.renderArea = {{0, 0}, {w, h}};
  rbi.clearValueCount = 1;
  rbi.pClearValues = &clear;
  v.vkCmdBeginRenderPass(v.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
  v.vkCmdBindPipeline(v.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, v.sigPipeline);
  const VkDescriptorSet sets[] = {sig ? v.descSetSig : v.descSet, v.auxIdle};
  v.vkCmdBindDescriptorSets(v.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, v.pipeLayout, 0, 2, sets, 0,
                            nullptr);
  const Viewport vp{0, 0, static_cast<int>(w), static_cast<int>(h)};
  const VkViewport viewport{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
  v.vkCmdSetViewport(v.cmd, 0, 1, &viewport);
  const VkRect2D scissor{{0, 0}, {w, h}};
  v.vkCmdSetScissor(v.cmd, 0, 1, &scissor);
  const FilterPush push =
      sig ? makePush(filter, w, h, vp, 2) : makePush(filter, w, h, vp, 2, res, v.srcW, v.srcH);
  v.vkCmdPushConstants(v.cmd, v.pipeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
  v.vkCmdDraw(v.cmd, 3, 1, 0, 0);
  v.vkCmdEndRenderPass(v.cmd);
  barrier(v, v.glowImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

// How one filter pass uses the phosphor glow (recordFilter).
struct GlowPass {
  int32_t stage = 0;                     // 0 screen, 3 into a history, 4 a history on screen
  VkDescriptorSet aux = VK_NULL_HANDLE;  // set 1 (null: idle, or glow when glowing)
  float afterglow = 0.0f;                // the history's decay (0: none read)
  float histPrev = 0.0f;                 // stage 4: the previous history is valid
  bool prepared = false;                 // the signal and glow passes already ran
};

// A screen filter: clear `fb` (`ext`) to black and draw the picture through
// the shader into the layout's viewport (left in COLOR_ATTACHMENT_OPTIMAL).
// With a video signal, the signal pass runs first and the filter reads its
// output; with the phosphor glow, the glow pass too (unless `g.prepared`).
// `w` x `h`: the logical size; the source holds `res` texels per pixel.
static void recordFilter(VulkanState &v, VkFramebuffer fb, VkExtent2D ext,
                         const PictureLayout &layout, const FilterParams &filter, uint32_t w,
                         uint32_t h, uint32_t res, const BeamParams &beam = BeamParams{},
                         const GlowPass &g = GlowPass{}) {
  const Viewport &vp = layout.vp;
  const bool sig = wantsSignal(v, filter);
  const bool glow = wantsGlow(v, filter);
  if (!g.prepared) {
    if (sig)
      recordSignal(v, filter, w, h, res);
    if (glow)
      recordGlow(v, filter, w, h, res, sig);
  }
  VkClearValue clear{};
  clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
  VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  rbi.renderPass = v.renderPass;
  rbi.framebuffer = fb;
  rbi.renderArea = {{0, 0}, ext};
  rbi.clearValueCount = 1;
  rbi.pClearValues = &clear;
  v.vkCmdBeginRenderPass(v.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
  v.vkCmdBindPipeline(v.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, v.pipeline);
  const VkDescriptorSet sets[] = {sig ? v.descSetSig : v.descSet,
                                  g.aux ? g.aux : glow ? v.auxGlow : v.auxIdle};
  v.vkCmdBindDescriptorSets(v.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, v.pipeLayout, 0, 2, sets, 0,
                            nullptr);
  const VkViewport viewport{static_cast<float>(vp.x), static_cast<float>(vp.y),
                            static_cast<float>(vp.w), static_cast<float>(vp.h), 0.0f, 1.0f};
  v.vkCmdSetViewport(v.cmd, 0, 1, &viewport);
  const VkRect2D scissor{{vp.x, vp.y}, {static_cast<uint32_t>(vp.w), static_cast<uint32_t>(vp.h)}};
  v.vkCmdSetScissor(v.cmd, 0, 1, &scissor);
  // The signal pass's output is at PS1 resolution, in its own image.
  FilterPush push = sig ? makePush(filter, w, h, vp, g.stage)
                        : makePush(filter, w, h, vp, g.stage, res, v.srcW, v.srcH);
  // The whole picture's size (larger than the viewport with an overscan
  // crop), and the part that shows.
  push.outW = static_cast<float>(layout.full.w);
  push.outH = static_cast<float>(layout.full.h);
  std::copy(std::begin(layout.crop), std::end(layout.crop), push.crop);
  push.gain *= beam.boost;
  push.beamPhase = beam.phase;
  push.beamFrames = beam.frames;
  push.beamGain = beam.gain;
  push.prevOff = sig ? 0.0f : beam.prevOff; // the signal pass ran on this picture only
  push.glow = glow ? clampUnit(filter.crtGlow) : 0.0f;
  push.afterglow = g.afterglow;
  push.histPrev = g.histPrev;
  v.vkCmdPushConstants(v.cmd, v.pipeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
  v.vkCmdDraw(v.cmd, 3, 1, 0, 0);
  v.vkCmdEndRenderPass(v.cmd);
}

void PresenterVulkan::composeSnapshot(std::vector<uint8_t> &rgb, DisplayState &ds, uint32_t &w,
                                      uint32_t &h, uint32_t &scale, bool needRgb,
                                      bool &gpuOnly) {
  gpuOnly = false;
  std::shared_ptr<const HiResFrame> hi;
  gpu_.copyDisplaySnapshot(snapVram_, ds, rgb, hi);
  scale = 1;
  const bool replayed = hi && hi->gpu;
  // Downsample (supersampling): the N x picture averaged to the logical size.
  const bool down =
      hi && hi->n > 1 && filterSettings().downsample.load(std::memory_order_relaxed);
  if (hrReplay_) {
    // GPU replay: what the game thread recorded up to this snapshot (or all
    // of it, when this picture isn't a replayed one), so the stream never
    // waits. A host menu hides the picture: then only the stream is drained.
    const bool show = replayed && !hostScreen().active();
    const bool shot = show && gpu_.wantGpuReplayShots();
    const bool read = needRgb || shot;
    if (hrReplay_->run(gpu_.gpuReplayQueue(), replayed ? hi->gpuSeq : ~uint64_t{0},
                       show ? hi.get() : nullptr, read ? &rgb : nullptr, down)) {
      scale = down ? 1 : hi->n;
      w = hi->w * scale;
      h = hi->h * scale;
      gpuOnly = !read;
      if (shot)
        gpu_.putGpuReplayShot(std::vector<uint8_t>(rgb), w, h);
      return;
    }
    if (hrReplay_->failed()) // out of memory: the CPU draws it instead
      gpu_.setGpuReplayAvailable(false);
  }
  // (A replayed frame that could not be composed shows its 1x words; a
  // widescreen one has none, so the 1x display is shown.)
  if (hi && !(hi->gpu && hi->direct)) {
    composeHiResFrame(*hi, rgb);
    if (down)
      downsampleRgb(rgb, hi->w * hi->n, hi->h * hi->n, hi->n);
    scale = down ? 1 : hi->n;
    w = hi->w * scale;
    h = hi->h * scale;
    return;
  }
  if (!rgb.empty()) {
    displaySize(ds, w, h);
    return;
  }
  composeDisplay(ds, snapVram_.data(), rgb, w, h);
}

bool PresenterVulkan::capture(const std::vector<FilterParams> &filters, uint32_t outW,
                              uint32_t outH, std::vector<std::vector<uint8_t>> &images) {
  images.assign(filters.size(), {});
  if (!vk_ || !vk_->device || outW == 0 || outH == 0)
    return false;
  VulkanState &v = *vk_;
  const uint32_t maxDim = v.props.limits.maxImageDimension2D;
  if (outW > maxDim || outH > maxDim)
    return false;

  // The same picture renderFrame shows: the last VBlank snapshot, with the
  // OSD. Taken once, so every filter shows the same frame.
  uint32_t w = 0, h = 0;
  DisplayState ds;
  uint32_t scale = 1;
  bool gpuOnly = false;
  composeSnapshot(capRgb_, ds, w, h, scale, true, gpuOnly);
  // The GPU replay's composed image now holds this picture: a held picture
  // on show from it is composed again at the next refresh.
  if (picGpu_)
    havePic_ = false;
  // A host menu (host_screen.h) replaces the game's picture.
  const bool hostPic = hostScreen().copy(capRgb_, w, h);
  if (hostPic)
    scale = 1;
  drawOsd(capRgb_, w, h, osd().fastForward.load(std::memory_order_relaxed),
          osd().banner());
  if (w == 0 || h == 0 || w > v.srcW || h > v.srcH)
    return false;
  const bool lines480 = !hostPic && displayLines480(ds);
  bool any = false;
  for (size_t i = 0; i < filters.size(); ++i) {
    FilterParams f = filters[i];
    f.overscan = f.overscan && !hostPic; // overscan crops the game, never a host menu
    any = captureOne(f, outW, outH, w, h, scale, lines480, images[i]) || any;
  }
  return any;
}

// PS1_GLOW_BENCH=<n>: the GPU time of the CRT filter at the shot's size,
// without and with the phosphor glow (glow pass, filter into a history, the
// history onto the target), n times each, timed with timestamp queries and
// printed. The source is staged already. The live history is made again at
// the shot's size (a measurement run, not a play session).
void PresenterVulkan::benchGlow(const FilterParams &filter, const PictureLayout &layout,
                                uint32_t outW, uint32_t outH, uint32_t w, uint32_t h,
                                uint32_t scale) {
  static const int n = [] {
    const char *e = std::getenv("PS1_GLOW_BENCH");
    return e ? std::clamp(std::atoi(e), 0, 1000) : 0;
  }();
  VulkanState &v = *vk_;
  if (n <= 0 || v.props.limits.timestampPeriod <= 0.0f || !ensureHistory(v, outW, outH))
    return;
  VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
  qci.queryCount = 4;
  VkQueryPool qp = VK_NULL_HANDLE;
  if (v.vkCreateQueryPool(v.device, &qci, nullptr, &qp) != VK_SUCCESS)
    return;
  FilterParams off = filter;
  off.crtGlow = 0.0f;
  const uint32_t lw = w / scale, lh = h / scale;
  v.vkResetCommandBuffer(v.cmd, 0);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  v.vkBeginCommandBuffer(v.cmd, &bi);
  v.vkCmdResetQueryPool(v.cmd, qp, 0, 4);
  recordAuxInit(v);
  recordUpload(w, h, true);
  constexpr VkPipelineStageFlagBits B = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
  const VkExtent2D ext{outW, outH};
  v.vkCmdWriteTimestamp(v.cmd, B, qp, 0);
  for (int i = 0; i < n; ++i)
    recordFilter(v, v.capFb, ext, layout, off, lw, lh, scale);
  v.vkCmdWriteTimestamp(v.cmd, B, qp, 1);
  const float decay = crtAfterglowDecay(filter.crtGlow);
  for (int i = 0; i < n; ++i) {
    const int c = v.histCur;
    GlowPass g;
    g.stage = 3;
    g.aux = v.auxWrite[c];
    g.afterglow = decay;
    // The last run's show pass read this history: done before it is drawn.
    if (i > 0)
      barrier(v, v.hist[1 - c], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    recordFilter(v, v.histFb[1 - c], ext, layout, filter, lw, lh, scale, BeamParams{}, g);
    barrier(v, v.hist[1 - c], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    v.histCur = 1 - c;
    GlowPass show;
    show.stage = 4;
    show.aux = v.auxShow[v.histCur];
    show.prepared = true;
    recordFilter(v, v.capFb, ext, layout, filter, lw, lh, scale, BeamParams{}, show);
  }
  v.vkCmdWriteTimestamp(v.cmd, B, qp, 2);
  v.vkEndCommandBuffer(v.cmd);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &v.cmd;
  if (v.vkQueueSubmit(v.queue, 1, &si, v.inFlight) == VK_SUCCESS) {
    v.vkWaitForFences(v.device, 1, &v.inFlight, VK_TRUE, UINT64_MAX);
    v.vkResetFences(v.device, 1, &v.inFlight);
    uint64_t t[3] = {};
    if (v.vkGetQueryPoolResults(v.device, qp, 0, 3, sizeof t, t, sizeof(uint64_t),
                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
      const double ns = v.props.limits.timestampPeriod;
      const double base = (t[1] - t[0]) * ns / 1e6 / n, glow = (t[2] - t[1]) * ns / 1e6 / n;
      fmt::print("[glow] bench {}x{} (picture {}x{}), {} runs: crt {:.3f} ms, crt + glow "
                 "{:.3f} ms, glow adds {:.3f} ms\n",
                 outW, outH, layout.vp.w, layout.vp.h, n, base, glow, glow - base);
    }
  }
  v.histLive = false; // the bench's pictures are not the window's
  v.vkDestroyQueryPool(v.device, qp, nullptr);
}

// One filter of capture(): capRgb_ (w x h) through `filter` into `out`.
// `w` x `h` is the picture in texels, `scale` texels per PS1 pixel.
bool PresenterVulkan::captureOne(const FilterParams &filter, uint32_t outW, uint32_t outH, uint32_t w,
                                 uint32_t h, uint32_t scale, bool lines480,
                                 std::vector<uint8_t> &out) {
  VulkanState &v = *vk_;
  // A signal shot without the signal pass would be the plain picture saved
  // under the signal's name.
  if (filter.signal != VideoSignal::Rgb && !signalReady(v))
    return false;
  // "none" with a video signal takes the shader path too (its sharp mode).
  int shotPhase = 0, shotFrames = 0;
  const bool shaded = filter.filter != ScreenFilter::None || wantsSignal(v, filter) || adjusts(filter) ||
                      shotBeam(shotPhase, shotFrames);
  if (shaded && !v.pipeline)
    return false;
  if (v.submitted) {
    v.vkWaitForFences(v.device, 1, &v.inFlight, VK_TRUE, UINT64_MAX);
    v.vkResetFences(v.device, 1, &v.inFlight);
    v.submitted = false;
  }
  // The pipeline's format (the swapchain's), so the same pipeline draws it.
  const VkFormat format = v.pipeline ? v.passFormat : kImageFormat;
  if (!ensureCapture(v, outW, outH, format) || (shaded && !v.capFb))
    return false;
  // Laid out by the logical size: the internal resolution never changes it.
  const PictureLayout layout = layoutPictureOverscan(
      static_cast<int>(outW), static_cast<int>(outH), static_cast<int>(w / scale),
      static_cast<int>(h / scale), lines480, filter.scaling, wideWidth(), filter.overscan);
  const Viewport &vp = layout.vp;
  if (vp.w <= 0 || vp.h <= 0)
    return false;
  if (!shaded && !preparePrescale(layout.full, w, h))
    return false;
  fillStaging(capRgb_, w, h);
  if (shaded && wantsGlow(v, filter))
    benchGlow(filter, layout, outW, outH, w, h, scale); // PS1_GLOW_BENCH only

  v.vkResetCommandBuffer(v.cmd, 0);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  v.vkBeginCommandBuffer(v.cmd, &bi);
  recordAuxInit(v);
  recordUpload(w, h, shaded);
  constexpr VkPipelineStageFlags T = VK_PIPELINE_STAGE_TRANSFER_BIT;
  if (shaded) {
    BeamParams beam; // PS1_SHOT_BEAM: a beam-simulation sub-frame
    int phase = 0, frames = 0;
    if (shotBeam(phase, frames)) {
      beam.phase = static_cast<float>(phase);
      beam.frames = static_cast<float>(frames);
    }
    // The afterglow: the live history, when the shot is the window's size
    // and the picture sits where it did (PS1_SHOT_WINDOW): the history
    // before the newest picture, so the shot merges this picture with it
    // as the window did.
    GlowPass g;
    if (wantsGlow(v, filter) && v.histLive && v.histHasPrev && v.histW == outW &&
        v.histH == outH && v.histVp.x == vp.x && v.histVp.y == vp.y && v.histVp.w == vp.w &&
        v.histVp.h == vp.h) {
      g.aux = v.auxWrite[1 - v.histCur];
      g.afterglow = crtAfterglowDecay(filter.crtGlow);
    }
    recordFilter(v, v.capFb, {outW, outH}, layout, filter, w / scale, h / scale, scale, beam, g);
    barrier(v, v.capImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, T);
  } else {
    recordBlit(v, v.capImg, vp, w, h, filter.overscan ? layout.crop : nullptr);
    barrier(v, v.capImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, T, T);
  }
  VkBufferImageCopy copy{};
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copy.imageExtent = {outW, outH, 1};
  v.vkCmdCopyImageToBuffer(v.cmd, v.capImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, v.readback, 1,
                           &copy);
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  v.vkCmdPipelineBarrier(v.cmd, T, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  v.vkEndCommandBuffer(v.cmd);

  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &v.cmd;
  if (v.vkQueueSubmit(v.queue, 1, &si, v.inFlight) != VK_SUCCESS)
    return false;
  v.vkWaitForFences(v.device, 1, &v.inFlight, VK_TRUE, UINT64_MAX);
  v.vkResetFences(v.device, 1, &v.inFlight);

  const bool bgr = format == VK_FORMAT_B8G8R8A8_UNORM;
  out.resize(static_cast<size_t>(outW) * outH * 3);
  for (size_t i = 0, n = static_cast<size_t>(outW) * outH; i < n; ++i) {
    const uint8_t *p = v.readbackPtr + i * 4;
    out[i * 3 + 0] = bgr ? p[2] : p[0];
    out[i * 3 + 1] = p[1];
    out[i * 3 + 2] = bgr ? p[0] : p[2];
  }
  return true;
}

// Android reports SUBOPTIMAL for as long as preTransform isn't the display's
// rotation, which createSwapchain chooses on purpose; size changes are still
// caught by the drawable-size check.
#if defined(__ANDROID__)
static constexpr bool kRecreateOnSuboptimal = false;
#else
static constexpr bool kRecreateOnSuboptimal = true;
#endif

// An image awaitRefresh() acquired but never presented: its imageReady
// signal was never waited on, so the semaphore is replaced (the image goes
// back with the swapchain that is about to be made again).
void PresenterVulkan::dropAcquired() {
  if (!acquired_ || !vk_ || !vk_->device)
    return;
  acquired_ = false;
  VulkanState &v = *vk_;
  v.vkDeviceWaitIdle(v.device);
  v.vkDestroySemaphore(v.device, v.imageReady, nullptr);
  VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  v.vkCreateSemaphore(v.device, &sci, nullptr, &v.imageReady);
  needRecreate_ = true;
}

void PresenterVulkan::setPaced(bool on) {
  if (on == paced_)
    return;
  dropAcquired();
  paced_ = on;
  needRecreate_ = true; // FIFO and fewer images, or back to mailbox
  havePic_ = false;
}

// The swapchain exists and matches the window; false when there is nothing
// to draw into (minimised, or not complete yet).
bool PresenterVulkan::ensureSwapchain() {
  VulkanState &v = *vk_;
  int dw = 0, dh = 0;
  SDL_Vulkan_GetDrawableSize(window_, &dw, &dh);
  if (dw <= 0 || dh <= 0)
    return false; // minimised
  if (needRecreate_ || !v.swapchain || dw != lastDrawW_ || dh != lastDrawH_) {
    dropAcquired(); // the image awaitRefresh() took goes with the old swapchain
    if (!createSwapchain()) {
      fmt::print(stderr, "[Vulkan] swapchain: {}\n", failure_);
      return false;
    }
    if (needRecreate_ || !v.swapchain)
      return false; // minimised, or not complete yet
  }
  return true;
}

// The previous submit is done: the staging buffer and command buffer are free.
static void waitSubmitted(VulkanState &v) {
  if (v.submitted) {
    v.vkWaitForFences(v.device, 1, &v.inFlight, VK_TRUE, UINT64_MAX);
    v.vkResetFences(v.device, 1, &v.inFlight);
    v.submitted = false;
  }
}

// Acquires the next swapchain image (signalling imageReady); with `wait`,
// also waits until the image is really free. False if none.
bool PresenterVulkan::acquire(uint32_t &idx, bool wait) {
  VulkanState &v = *vk_;
  if (wait)
    v.vkResetFences(v.device, 1, &v.acquired);
  VkResult r = v.vkAcquireNextImageKHR(v.device, v.swapchain, UINT64_MAX, v.imageReady,
                                       wait ? v.acquired : VK_NULL_HANDLE, &idx);
  if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) {
    needRecreate_ = true; // createSwapchain makes a new surface if it's lost
    surfaceLost_ = surfaceLost_ || r == VK_ERROR_SURFACE_LOST_KHR;
    return false;
  }
  if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
    return false;
  if (r == VK_SUBOPTIMAL_KHR && kRecreateOnSuboptimal)
    needRecreate_ = true; // still present this image
  if (wait)
    v.vkWaitForFences(v.device, 1, &v.acquired, VK_TRUE, UINT64_MAX);
  return true;
}

int64_t PresenterVulkan::awaitRefresh() {
  if (!paced_ || !vk_ || !vk_->device || !window_)
    return steadyNowNs();
  if (acquired_)
    return acquiredAt_;
  waitSubmitted(*vk_);
  if (!ensureSwapchain() || !acquire(acquiredIdx_, true))
    return 0; // nothing to wait on (minimised, swapchain being made)
  acquired_ = true;
  acquiredAt_ = steadyNowNs();
  return acquiredAt_;
}

void PresenterVulkan::renderFrame() {
  if (!vk_ || !vk_->device || !window_)
    return;
  VulkanState &v = *vk_;
  const RefreshPlan plan = takePlan();

  // Compose the display area (15- or 24-bit, or the true-colour picture)
  // exactly as the display dump does. Paced, a held picture (Classic
  // Framerate, the refreshes between two pictures) is the last one composed.
  uint32_t w = 0, h = 0;
  DisplayState ds;
  // At an internal resolution, the N x picture (composed here, on the
  // presenter's thread), `scale` texels per PS1 pixel.
  uint32_t scale = 1;
  bool hostPic = false;
  bool fresh = false; // a newly composed picture (the afterglow advances)
  if (!paced_ || plan.newPicture || !havePic_) {
    fresh = true;
    if (paced_ && havePic_) { // the beam simulation's previous picture
      std::swap(prevRgb_, rgb_);
      prevW_ = picGpu_ ? 0 : picW_; // (none when it never left the GPU)
      prevH_ = picH_;
    }
    // A picture composed by the GPU replay stays on the GPU unless the CPU
    // paints on it (the OSD) or the beam simulation stacks it.
    const bool ff = osd().fastForward.load(std::memory_order_relaxed);
    const OsdBanner banner = osd().banner();
    const bool needRgb = ff || banner != OsdBanner::None || osd().hintShown() ||
                         osd().noticeShown() || (paced_ && plan.beam);
    bool gpuOnly = false;
    composeSnapshot(rgb_, ds, w, h, scale, needRgb, gpuOnly);
    // A host menu (host_screen.h) replaces the game's picture.
    hostPic = hostScreen().copy(rgb_, w, h);
    if (hostPic) {
      scale = 1;
      gpuOnly = false;
    }
    picGpu_ = gpuOnly;
    if (!picGpu_)
      drawOsd(rgb_, w, h, ff, banner);
    picW_ = w;
    picH_ = h;
    picScale_ = scale;
    picDs_ = ds;
    picHost_ = hostPic;
    havePic_ = true;
  } else {
    w = picW_;
    h = picH_;
    scale = picScale_;
    ds = picDs_;
    hostPic = picHost_;
  }
  // Paced, a refresh with nothing to show is black: every refresh presents,
  // so the display keeps pacing the loop.
  const bool noPicture = w == 0 || h == 0 || w > v.srcW || h > v.srcH;
  if (noPicture && !paced_)
    return;

  // One frame in flight: the previous submit must be done before the
  // staging buffer and command buffer are reused.
  waitSubmitted(v);

  if (!acquired_ && !ensureSwapchain())
    return;

  // "none" keeps the transfer-only blit path; the other filters, and any
  // video signal but rgb, draw with the fragment shader (when its pipeline
  // exists).
  FilterParams filter = filterSettings().params();
  // The subcarrier phase flips every emulated VBlank (field), so dot crawl
  // follows the game's frame rate, not the host's.
  filter.frame = ps1::psyq::psyq_state().vsyncCounter.load(std::memory_order_relaxed);
  // Overscan crops the game's picture, never a host menu's.
  filter.overscan = filter.overscan && !hostPic;
  // Laid out every frame: follows the game's display mode and the window.
  const PictureLayout layout =
      noPicture ? PictureLayout{}
                : layoutPictureOverscan(static_cast<int>(v.extent.width),
                                        static_cast<int>(v.extent.height),
                                        static_cast<int>(w / scale), static_cast<int>(h / scale),
                                        !hostPic && displayLines480(ds), filter.scaling,
                                        wideWidth(), filter.overscan);
  const Viewport &vp = layout.vp;
  if ((vp.w <= 0 || vp.h <= 0) && !paced_)
    return;
  bool black = paced_ && (!plan.lit || noPicture || vp.w <= 0 || vp.h <= 0);
  // Black frame insertion's beam simulation and brightness boost draw with
  // the shader.
  const bool bfiShader = paced_ && (plan.beam || plan.gain != 1.0f);
  const bool shaded =
      (filter.filter != ScreenFilter::None || wantsSignal(v, filter) || adjusts(filter) ||
       bfiShader) &&
      filtersReady();
  BeamParams beam;
  uint32_t rows = h;
  if (!black && !shaded && !preparePrescale(layout.full, w, h)) {
    if (!paced_)
      return;
    black = true;
  }
  if (!black) {
    if (!picGpu_)
      fillStaging(rgb_, w, h);
    if (shaded && paced_ && plan.beam) {
      beam.phase = static_cast<float>(plan.beamPhase);
      beam.frames = static_cast<float>(plan.beamFrames);
      beam.gain = std::min(1.0f, 0.7f * plan.gain);
      // The previous 60 Hz period's picture, stacked below this one, when
      // it differs and fits.
      if (!picGpu_ && !plan.beamPrevSame && prevW_ == w && prevH_ == h && 2 * h <= v.srcH &&
          prevRgb_.size() >= static_cast<size_t>(w) * h * 3) {
        uint8_t *dst = v.stagingPtr + static_cast<size_t>(w) * h * 4;
        for (uint32_t i = 0, n = w * h; i < n; ++i) {
          dst[i * 4 + 0] = prevRgb_[i * 3 + 0];
          dst[i * 4 + 1] = prevRgb_[i * 3 + 1];
          dst[i * 4 + 2] = prevRgb_[i * 3 + 2];
          dst[i * 4 + 3] = 0xFF;
        }
        beam.prevOff = static_cast<float>(h);
        rows = 2 * h;
      }
    } else if (shaded && paced_) {
      beam.boost = plan.gain;
    }
  }

  // Phosphor glow with its afterglow: the filter draws each new picture
  // into a history image (with the last one, decayed), and every lit
  // refresh shows the newest history. A black refresh leaves the history
  // alone, so the afterglow advances per picture, never per refresh.
  bool glowLive = false, glowWrite = false;
  // A new picture that lands on a black refresh is drawn into the history
  // at the next lit one.
  if (fresh)
    v.histPending = true;
  if (shaded && !black && wantsGlow(v, filter) &&
      ensureHistory(v, v.extent.width, v.extent.height)) {
    glowLive = true;
    // A history from before the glow was off, or with the picture elsewhere
    // (a mode switch, a resize), starts black.
    if (!v.histLive || vp.x != v.histVp.x || vp.y != v.histVp.y || vp.w != v.histVp.w ||
        vp.h != v.histVp.h)
      v.histClear = true;
    glowWrite = v.histPending || v.histClear;
  }
  const bool histWasCleared = v.histClear;

  uint32_t idx = 0;
  if (acquired_) {
    idx = acquiredIdx_;
    acquired_ = false;
  } else if (!acquire(idx, paced_)) {
    return;
  }
  const VkImage swapImg = v.swapImages[idx];

  v.vkResetCommandBuffer(v.cmd, 0);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  v.vkBeginCommandBuffer(v.cmd, &bi);
  recordAuxInit(v);
  if (black) {
    // Black frame insertion: the whole image black.
    constexpr VkPipelineStageFlags T = VK_PIPELINE_STAGE_TRANSFER_BIT;
    barrier(v, swapImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, T, T);
    const VkClearColorValue clear{{0.0f, 0.0f, 0.0f, 1.0f}};
    const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    v.vkCmdClearColorImage(v.cmd, swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1,
                           &whole);
    barrier(v, swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_WRITE_BIT, 0, T, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  } else {
    recordUpload(w, rows, shaded, picGpu_);
    if (glowLive) {
      if (glowWrite) {
        const int c = v.histCur;
        GlowPass g;
        g.stage = 3;
        g.aux = v.auxWrite[c];
        g.afterglow = crtAfterglowDecay(filter.crtGlow);
        recordFilter(v, v.histFb[1 - c], v.extent, layout, filter, w / scale, h / scale, scale,
                     BeamParams{}, g);
        barrier(v, v.hist[1 - c], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        v.histCur = 1 - c;
        v.histHasPrev = !histWasCleared; // the other one now holds the picture before
        v.histPending = false;
      }
      GlowPass s;
      s.stage = 4;
      s.aux = v.auxShow[v.histCur];
      s.histPrev = v.histHasPrev && !(paced_ && plan.beamPrevSame) ? 1.0f : 0.0f;
      s.prepared = true;
      recordFilter(v, v.framebuffers[idx], v.extent, layout, filter, w / scale, h / scale, scale,
                   beam, s);
      v.histLive = true;
      v.histVp = vp;
      barrier(v, swapImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    } else if (shaded) {
      v.histLive = false;
      recordFilter(v, v.framebuffers[idx], v.extent, layout, filter, w / scale, h / scale, scale,
                   beam);
      barrier(v, swapImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    } else {
      v.histLive = false;
      recordBlit(v, swapImg, vp, w, h, filter.overscan ? layout.crop : nullptr);
      barrier(v, swapImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
              VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    }
  }
  v.vkEndCommandBuffer(v.cmd);

  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  const VkPipelineStageFlags waitStage = shaded && !black
                                             ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                                             : VK_PIPELINE_STAGE_TRANSFER_BIT;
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
  const VkResult r = v.vkQueuePresentKHR(v.queue, &pi);
  if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR ||
      (r == VK_SUBOPTIMAL_KHR && kRecreateOnSuboptimal))
    needRecreate_ = true;
  if (r == VK_ERROR_SURFACE_LOST_KHR)
    surfaceLost_ = true;
}

void PresenterVulkan::destroy() {
  if (vk_) {
    VulkanState &v = *vk_;
    if (v.device) {
      if (hrReplay_) {
        gpu_.setGpuReplayAvailable(false);
        delete hrReplay_; // (waits for its last submit)
        hrReplay_ = nullptr;
      }
      v.vkDeviceWaitIdle(v.device);
      destroySwapchain();
      destroyCapture(v);
      destroyGlowResources(v);
      destroySignalResources(v);
      destroyRenderPass(v);
      if (v.pipeLayout)
        v.vkDestroyPipelineLayout(v.device, v.pipeLayout, nullptr);
      if (v.descPool)
        v.vkDestroyDescriptorPool(v.device, v.descPool, nullptr); // frees descSet
      if (v.setLayout)
        v.vkDestroyDescriptorSetLayout(v.device, v.setLayout, nullptr);
      if (v.sampler)
        v.vkDestroySampler(v.device, v.sampler, nullptr);
      if (v.srcView)
        v.vkDestroyImageView(v.device, v.srcView, nullptr);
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
      if (v.acquired)
        v.vkDestroyFence(v.device, v.acquired, nullptr);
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
