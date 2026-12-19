#pragma once
// GPU replay of the high-res pass, Vulkan back end (hr_gpu.h; the OpenGL
// twin is hr_replay_gl.h). Lives on the presenter's thread and submits on
// the presenter's queue, with its own command buffer and fence. Entry
// points come through vkGetDeviceProcAddr, so it needs no Vulkan loader
// at link time.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "runtime/gpu/gpu.h"
#include "runtime/gpu/hr_gpu.h"

#include <cstdint>
#include <vector>

namespace ps1::gpu {

class HrReplayVk {
public:
  struct Device {
    PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkPhysicalDeviceMemoryProperties memProps{};
    uint32_t maxImageDim = 0;
  };

  HrReplayVk() = default;
  HrReplayVk(const HrReplayVk &) = delete;
  HrReplayVk &operator=(const HrReplayVk &) = delete;
  ~HrReplayVk() { destroy(); }

  // Creates the pipelines and images (an N x VRAM target up to 4x needs
  // 4096 x 2048 images). False: replay is not offered.
  bool init(const Device &d);
  void destroy();
  // The target could not be made (out of memory): the presenter hands the
  // high-res pass back to the CPU.
  bool failed() const { return failed_; }
  bool ready() const { return cmd_ != VK_NULL_HANDLE; }

  // Replays every packet sealed up to `upTo` into the target and, with `f`
  // (a GPU-replay frame), composes it, in one submit on the queue. With
  // `rgb`, waits for it and reads the picture back as RGB888
  // ((f->w * f->n) x (f->h * f->n)). True when `f` was composed:
  // composedImage() holds it at (0,0) in TRANSFER_SRC_OPTIMAL for any later
  // submit on the same queue (a barrier is recorded after the compose).
  // `down`: the picture comes box-averaged to f->w x f->h (Downsample).
  // A frame composed before that can't be again (the target was remade at
  // another scale, e.g. while the game thread holds the last wide picture)
  // keeps the composed image, and counts as composed.
  bool run(hrgpu::Queue &q, uint64_t upTo, const HiResFrame *f, std::vector<uint8_t> *rgb,
           bool down = false);
  // R8G8B8A8_UNORM, GPU::kHiResMaxW x kHiResMaxH.
  VkImage composedImage() const { return out_.img; }
  // Waits for the last submit (before the device or the queue goes away).
  void idle();

private:
  struct Image {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
  };
  struct Buffer {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint8_t *ptr = nullptr;
    VkDeviceSize size = 0;
  };
  bool makeImage(Image &im, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                 VkRenderPass pass);
  void freeImage(Image &im);
  bool makeBuffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage, bool cached);
  void freeBuffer(Buffer &b);
  int32_t memType(uint32_t bits, VkMemoryPropertyFlags want) const;
  VkShaderModule module(const uint32_t *code, size_t bytes);
  bool makePipelines();
  bool ensureTarget(int n, int wideW);
  void writeCompSet();

#define PS1_HRVK_FUNCS(X)                                                                          \
  X(vkDeviceWaitIdle)                                                                              \
  X(vkQueueWaitIdle)                                                                               \
  X(vkCreateCommandPool)                                                                           \
  X(vkDestroyCommandPool)                                                                          \
  X(vkAllocateCommandBuffers)                                                                      \
  X(vkBeginCommandBuffer)                                                                          \
  X(vkEndCommandBuffer)                                                                            \
  X(vkResetCommandBuffer)                                                                          \
  X(vkQueueSubmit)                                                                                 \
  X(vkCreateFence)                                                                                 \
  X(vkDestroyFence)                                                                                \
  X(vkWaitForFences)                                                                               \
  X(vkResetFences)                                                                                 \
  X(vkCreateBuffer)                                                                                \
  X(vkDestroyBuffer)                                                                               \
  X(vkGetBufferMemoryRequirements)                                                                 \
  X(vkAllocateMemory)                                                                              \
  X(vkFreeMemory)                                                                                  \
  X(vkBindBufferMemory)                                                                            \
  X(vkMapMemory)                                                                                   \
  X(vkUnmapMemory)                                                                                 \
  X(vkInvalidateMappedMemoryRanges)                                                                \
  X(vkCreateImage)                                                                                 \
  X(vkDestroyImage)                                                                                \
  X(vkGetImageMemoryRequirements)                                                                  \
  X(vkBindImageMemory)                                                                             \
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
  X(vkCmdBindVertexBuffers)                                                                        \
  X(vkCmdPushConstants)                                                                            \
  X(vkCmdSetViewport)                                                                              \
  X(vkCmdSetScissor)                                                                               \
  X(vkCmdDraw)                                                                                     \
  X(vkCmdPipelineBarrier)                                                                          \
  X(vkCmdCopyBufferToImage)                                                                        \
  X(vkCmdCopyImage)                                                                                \
  X(vkCmdCopyImageToBuffer)                                                                        \
  X(vkCmdClearColorImage)
#define PS1_HRVK_DECL(fn) PFN_##fn fn = nullptr;
  PS1_HRVK_FUNCS(PS1_HRVK_DECL)
#undef PS1_HRVK_DECL

  Device d_{};
  VkDevice dev_ = VK_NULL_HANDLE;
  VkCommandPool pool_ = VK_NULL_HANDLE;
  VkCommandBuffer cmd_ = VK_NULL_HANDLE;
  VkFence fence_ = VK_NULL_HANDLE;
  bool pending_ = false; // a submit not yet waited for

  VkRenderPass rpTarget_ = VK_NULL_HANDLE, rpOut_ = VK_NULL_HANDLE;
  VkSampler sampler_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout dslReplay_ = VK_NULL_HANDLE, dslComp_ = VK_NULL_HANDLE;
  VkDescriptorPool dpool_ = VK_NULL_HANDLE;
  VkDescriptorSet setReplay_ = VK_NULL_HANDLE, setComp_ = VK_NULL_HANDLE;
  VkDescriptorSet setCompWide_ = VK_NULL_HANDLE; // ... from the wide atlas
  VkPipelineLayout plReplay_ = VK_NULL_HANDLE, plComp_ = VK_NULL_HANDLE;
  // Replay: opaque, add (modes 0, 1, 3), reverse subtract (mode 2).
  VkPipeline pOpaque_ = VK_NULL_HANDLE, pAdd_ = VK_NULL_HANDLE, pSub_ = VK_NULL_HANDLE;
  VkPipeline pMat_ = VK_NULL_HANDLE, pComp_ = VK_NULL_HANDLE, pAlpha_ = VK_NULL_HANDLE;

  Image vram_;    // 1024 x 512 R16_UINT: the 1x VRAM copy textures are read from
  Image wordTag_; // 1024 x 512 R16G16_UINT: the display area's (word, tag)
  Image target_;  // (1024 n) x (512 n) RGBA8
  Image out_;     // the composed picture, kHiResMaxW x kHiResMaxH RGBA8
  // Widescreen: the wide buffers' atlas (wideW n) x (kWideSlots * kWideRows n)
  // RGBA8 (alpha: bit 15), and the copy of one slot that framebuffer effects
  // sample (a small unused image without widescreen).
  Image wide_, slot_;
  bool vramFresh_ = true, targetFresh_ = true, wordTagFresh_ = true;
  bool wideFresh_ = true, slotFresh_ = true;
  bool failed_ = false;
  int n_ = 0, wideW_ = 0;
  // The last frame composed into out_ (its sequence number; 0: none).
  uint64_t outSeq_ = 0;
  uint32_t outN_ = 0, outW_ = 0, outH_ = 0;
  bool outDown_ = false;
  Buffer up_;   // host-visible: this submit's records, block fills, words
  Buffer back_; // host-visible: the read-back picture
};

} // namespace ps1::gpu
