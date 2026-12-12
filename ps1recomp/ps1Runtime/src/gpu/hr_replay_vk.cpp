// GPU replay of the high-res pass, Vulkan back end (hr_replay_vk.h). The
// shaders are shaders/hr_replay.*, hr_mat.* and hr_comp.*, which include the
// same hr_replay.glsl as the OpenGL back end, so both draw the same samples.
#include "runtime/gpu/hr_replay_vk.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <fmt/format.h>

// SPIR-V, compiled at build time (ps1Runtime/CMakeLists.txt).
#include "hr_replay_vert.spv.h"
#include "hr_replay_frag.spv.h"
#include "hr_mat_vert.spv.h"
#include "hr_mat_frag.spv.h"
#include "hr_comp_vert.spv.h"
#include "hr_comp_frag.spv.h"

namespace ps1::gpu {

namespace {

// shaders/hr_push.glsl
struct HrPush {
  float targetW, targetH;
  int32_t n, pass;
  int32_t orgX, orgY;
};
static_assert(sizeof(HrPush) == 24);

constexpr VkFormat kRgba = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkShaderStageFlags kVF = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

VkDeviceSize align16(VkDeviceSize v) { return (v + 15) & ~VkDeviceSize{15}; }

} // namespace

int32_t HrReplayVk::memType(uint32_t bits, VkMemoryPropertyFlags want) const {
  for (uint32_t i = 0; i < d_.memProps.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (d_.memProps.memoryTypes[i].propertyFlags & want) == want)
      return static_cast<int32_t>(i);
  return -1;
}

bool HrReplayVk::makeImage(Image &im, uint32_t w, uint32_t h, VkFormat fmt,
                           VkImageUsageFlags usage, VkRenderPass pass) {
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = fmt;
  ci.extent = {w, h, 1};
  ci.mipLevels = 1;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = usage;
  ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (vkCreateImage(dev_, &ci, nullptr, &im.img) != VK_SUCCESS)
    return false;
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(dev_, im.img, &req);
  int32_t type = memType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (type < 0)
    type = memType(req.memoryTypeBits, 0);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = static_cast<uint32_t>(type);
  if (type < 0 || vkAllocateMemory(dev_, &ai, nullptr, &im.mem) != VK_SUCCESS ||
      vkBindImageMemory(dev_, im.img, im.mem, 0) != VK_SUCCESS)
    return false;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.img;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = fmt;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (vkCreateImageView(dev_, &vi, nullptr, &im.view) != VK_SUCCESS)
    return false;
  if (pass) {
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = pass;
    fi.attachmentCount = 1;
    fi.pAttachments = &im.view;
    fi.width = w;
    fi.height = h;
    fi.layers = 1;
    if (vkCreateFramebuffer(dev_, &fi, nullptr, &im.fb) != VK_SUCCESS)
      return false;
  }
  im.w = w;
  im.h = h;
  return true;
}

void HrReplayVk::freeImage(Image &im) {
  if (im.fb)
    vkDestroyFramebuffer(dev_, im.fb, nullptr);
  if (im.view)
    vkDestroyImageView(dev_, im.view, nullptr);
  if (im.img)
    vkDestroyImage(dev_, im.img, nullptr);
  if (im.mem)
    vkFreeMemory(dev_, im.mem, nullptr);
  im = Image{};
}

bool HrReplayVk::makeBuffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage, bool cached) {
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size;
  bi.usage = usage;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (vkCreateBuffer(dev_, &bi, nullptr, &b.buf) != VK_SUCCESS)
    return false;
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(dev_, b.buf, &req);
  constexpr VkMemoryPropertyFlags hv =
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  int32_t type = cached ? memType(req.memoryTypeBits, hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) : -1;
  if (type < 0)
    type = memType(req.memoryTypeBits, hv);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = static_cast<uint32_t>(type);
  if (type < 0 || vkAllocateMemory(dev_, &ai, nullptr, &b.mem) != VK_SUCCESS ||
      vkBindBufferMemory(dev_, b.buf, b.mem, 0) != VK_SUCCESS)
    return false;
  void *p = nullptr;
  if (vkMapMemory(dev_, b.mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS)
    return false;
  b.ptr = static_cast<uint8_t *>(p);
  b.size = size;
  return true;
}

void HrReplayVk::freeBuffer(Buffer &b) {
  if (b.ptr)
    vkUnmapMemory(dev_, b.mem);
  if (b.buf)
    vkDestroyBuffer(dev_, b.buf, nullptr);
  if (b.mem)
    vkFreeMemory(dev_, b.mem, nullptr);
  b = Buffer{};
}

VkShaderModule HrReplayVk::module(const uint32_t *code, size_t bytes) {
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  ci.codeSize = bytes;
  ci.pCode = code;
  VkShaderModule m = VK_NULL_HANDLE;
  if (vkCreateShaderModule(dev_, &ci, nullptr, &m) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  return m;
}

bool HrReplayVk::init(const Device &d) {
  destroy();
  if (!d.getDeviceProcAddr || !d.device || !d.queue)
    return false;
  if (d.maxImageDim < GPU::VRAM_WIDTH * 4 || d.maxImageDim < GPU::kHiResMaxW) {
    fmt::print(stderr, "[hr-gpu] Vulkan maxImageDimension2D {} is under 4096: no GPU replay\n",
               d.maxImageDim);
    return false;
  }
  d_ = d;
  dev_ = d.device;
#define PS1_HRVK_LOAD(fn)                                                                          \
  fn = reinterpret_cast<PFN_##fn>(d.getDeviceProcAddr(dev_, #fn));                                 \
  if (!fn) {                                                                                       \
    fmt::print(stderr, "[hr-gpu] Vulkan: no {}\n", #fn);                                           \
    dev_ = VK_NULL_HANDLE;                                                                         \
    return false;                                                                                  \
  }
  PS1_HRVK_FUNCS(PS1_HRVK_LOAD)
#undef PS1_HRVK_LOAD

  auto fail = [&](const char *what) {
    fmt::print(stderr, "[hr-gpu] Vulkan: {} failed: no GPU replay\n", what);
    destroy();
    return false;
  };

  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pci.queueFamilyIndex = d.queueFamily;
  if (vkCreateCommandPool(dev_, &pci, nullptr, &pool_) != VK_SUCCESS)
    return fail("command pool");
  VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cai.commandPool = pool_;
  cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cai.commandBufferCount = 1;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  if (vkAllocateCommandBuffers(dev_, &cai, &cmd) != VK_SUCCESS)
    return fail("command buffer");
  VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (vkCreateFence(dev_, &fci, nullptr, &fence_) != VK_SUCCESS)
    return fail("fence");

  // Render passes. The target keeps its content between passes (LOAD) and
  // waits for anything earlier in the queue that wrote it or the VRAM copy.
  for (int which = 0; which < 2; ++which) {
    VkAttachmentDescription a{};
    a.format = kRgba;
    a.samples = VK_SAMPLE_COUNT_1_BIT;
    a.loadOp = which == 0 ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    a.finalLayout = which == 0 ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                               : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1;
    sp.pColorAttachments = &ref;
    VkSubpassDependency dep[2]{};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                          VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    dep[1].srcSubpass = 0;
    dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
                           VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = 1;
    rci.pAttachments = &a;
    rci.subpassCount = 1;
    rci.pSubpasses = &sp;
    rci.dependencyCount = 2;
    rci.pDependencies = dep;
    if (vkCreateRenderPass(dev_, &rci, nullptr, which == 0 ? &rpTarget_ : &rpOut_) != VK_SUCCESS)
      return fail("render pass");
  }

  VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
  sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sci.maxLod = 0.0f;
  if (vkCreateSampler(dev_, &sci, nullptr, &sampler_) != VK_SUCCESS)
    return fail("sampler");

  VkDescriptorSetLayoutBinding b[2]{};
  for (uint32_t i = 0; i < 2; ++i) {
    b[i].binding = i;
    b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[i].descriptorCount = 1;
    b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  }
  VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  lci.bindingCount = 1;
  lci.pBindings = b;
  if (vkCreateDescriptorSetLayout(dev_, &lci, nullptr, &dslReplay_) != VK_SUCCESS)
    return fail("descriptor set layout");
  lci.bindingCount = 2;
  if (vkCreateDescriptorSetLayout(dev_, &lci, nullptr, &dslComp_) != VK_SUCCESS)
    return fail("descriptor set layout");
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpi.maxSets = 2;
  dpi.poolSizeCount = 1;
  dpi.pPoolSizes = &ps;
  if (vkCreateDescriptorPool(dev_, &dpi, nullptr, &dpool_) != VK_SUCCESS)
    return fail("descriptor pool");
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dai.descriptorPool = dpool_;
  dai.descriptorSetCount = 1;
  dai.pSetLayouts = &dslReplay_;
  if (vkAllocateDescriptorSets(dev_, &dai, &setReplay_) != VK_SUCCESS)
    return fail("descriptor set");
  dai.pSetLayouts = &dslComp_;
  if (vkAllocateDescriptorSets(dev_, &dai, &setComp_) != VK_SUCCESS)
    return fail("descriptor set");

  VkPushConstantRange pr{kVF, 0, sizeof(HrPush)};
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.setLayoutCount = 1;
  pli.pSetLayouts = &dslReplay_;
  pli.pushConstantRangeCount = 1;
  pli.pPushConstantRanges = &pr;
  if (vkCreatePipelineLayout(dev_, &pli, nullptr, &plReplay_) != VK_SUCCESS)
    return fail("pipeline layout");
  pli.pSetLayouts = &dslComp_;
  if (vkCreatePipelineLayout(dev_, &pli, nullptr, &plComp_) != VK_SUCCESS)
    return fail("pipeline layout");
  if (!makePipelines())
    return fail("pipelines");

  constexpr VkImageUsageFlags sampledDst =
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (!makeImage(vram_, GPU::VRAM_WIDTH, GPU::VRAM_HEIGHT, VK_FORMAT_R16_UINT, sampledDst,
                 VK_NULL_HANDLE) ||
      !makeImage(wordTag_, GPU::VRAM_WIDTH, GPU::VRAM_HEIGHT, VK_FORMAT_R16G16_UINT, sampledDst,
                 VK_NULL_HANDLE) ||
      !makeImage(out_, GPU::kHiResMaxW, GPU::kHiResMaxH, kRgba,
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, rpOut_))
    return fail("images");
  if (!makeBuffer(back_, VkDeviceSize{GPU::kHiResMaxW} * GPU::kHiResMaxH * 4,
                  VK_BUFFER_USAGE_TRANSFER_DST_BIT, true))
    return fail("read-back buffer");
  VkDescriptorImageInfo ii{sampler_, vram_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = setReplay_;
  w.dstBinding = 0;
  w.descriptorCount = 1;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  w.pImageInfo = &ii;
  vkUpdateDescriptorSets(dev_, 1, &w, 0, nullptr);
  vramFresh_ = targetFresh_ = wordTagFresh_ = true;
  n_ = 0;
  cmd_ = cmd; // ready() from here on
  return true;
}

bool HrReplayVk::makePipelines() {
  VkShaderModule mods[6] = {
      module(kHrReplayVertSpv, sizeof(kHrReplayVertSpv)),
      module(kHrReplayFragSpv, sizeof(kHrReplayFragSpv)),
      module(kHrMatVertSpv, sizeof(kHrMatVertSpv)),
      module(kHrMatFragSpv, sizeof(kHrMatFragSpv)),
      module(kHrCompVertSpv, sizeof(kHrCompVertSpv)),
      module(kHrCompFragSpv, sizeof(kHrCompFragSpv)),
  };
  bool ok = std::all_of(std::begin(mods), std::end(mods), [](VkShaderModule m) { return m; });

  // kind: 0 opaque, 1 add, 2 reverse subtract (replay); 3 block fill; 4 compose.
  auto build = [&](int kind, VkPipeline &out) {
    const int m = kind <= 2 ? 0 : kind == 3 ? 2 : 4;
    VkPipelineShaderStageCreateInfo st[2]{};
    for (int i = 0; i < 2; ++i) {
      st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      st[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
      st[i].module = mods[m + i];
      st[i].pName = "main";
    }
    VkVertexInputBindingDescription bind{0, 0, VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription at[6]{};
    uint32_t nat = 0;
    if (kind <= 2) {
      bind.stride = sizeof(hrgpu::Vert);
      at[0] = {0, 0, VK_FORMAT_R32G32B32A32_SINT, offsetof(hrgpu::Vert, x0)};
      at[1] = {1, 0, VK_FORMAT_R32G32_SINT, offsetof(hrgpu::Vert, x2)};
      at[2] = {2, 0, VK_FORMAT_R32G32_UINT, offsetof(hrgpu::Vert, uv01)};
      at[3] = {3, 0, VK_FORMAT_R32G32B32_UINT, offsetof(hrgpu::Vert, col)};
      at[4] = {4, 0, VK_FORMAT_R32G32B32A32_UINT, offsetof(hrgpu::Vert, tex)};
      at[5] = {5, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(hrgpu::Vert, iz)};
      nat = 6;
    } else if (kind == 3) {
      bind.stride = 8;
      at[0] = {0, 0, VK_FORMAT_R32G32_UINT, 0};
      nat = 1;
    }
    VkPipelineVertexInputStateCreateInfo vin{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (nat) {
      vin.vertexBindingDescriptionCount = 1;
      vin.pVertexBindingDescriptions = &bind;
      vin.vertexAttributeDescriptionCount = nat;
      vin.pVertexAttributeDescriptions = at;
    }
    VkPipelineInputAssemblyStateCreateInfo ia{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = kind == 3 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                            : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    // result = src + dst * src.a (add); mode 2: dst * src.a - src. Alpha kept.
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (kind == 1 || kind == 2) {
      ba.blendEnable = VK_TRUE;
      ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
      ba.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
      ba.colorBlendOp = kind == 2 ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
      ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
      ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      ba.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &ba;
    const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.stageCount = 2;
    gi.pStages = st;
    gi.pVertexInputState = &vin;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pColorBlendState = &cb;
    gi.pDynamicState = &ds;
    gi.layout = kind == 4 ? plComp_ : plReplay_;
    gi.renderPass = kind == 4 ? rpOut_ : rpTarget_;
    return vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &gi, nullptr, &out) == VK_SUCCESS;
  };
  ok = ok && build(0, pOpaque_) && build(1, pAdd_) && build(2, pSub_) && build(3, pMat_) &&
       build(4, pComp_);
  for (VkShaderModule m : mods)
    if (m)
      vkDestroyShaderModule(dev_, m, nullptr);
  return ok;
}

void HrReplayVk::idle() {
  if (pending_ && dev_) {
    vkWaitForFences(dev_, 1, &fence_, VK_TRUE, UINT64_MAX);
    pending_ = false;
  }
}

void HrReplayVk::destroy() {
  if (!dev_)
    return;
  idle();
  vkDeviceWaitIdle(dev_);
  freeImage(vram_);
  freeImage(wordTag_);
  freeImage(target_);
  freeImage(out_);
  freeBuffer(up_);
  freeBuffer(back_);
  for (VkPipeline *p : {&pOpaque_, &pAdd_, &pSub_, &pMat_, &pComp_})
    if (*p) {
      vkDestroyPipeline(dev_, *p, nullptr);
      *p = VK_NULL_HANDLE;
    }
  for (VkPipelineLayout *l : {&plReplay_, &plComp_})
    if (*l) {
      vkDestroyPipelineLayout(dev_, *l, nullptr);
      *l = VK_NULL_HANDLE;
    }
  if (dpool_)
    vkDestroyDescriptorPool(dev_, dpool_, nullptr);
  dpool_ = VK_NULL_HANDLE;
  setReplay_ = setComp_ = VK_NULL_HANDLE;
  for (VkDescriptorSetLayout *l : {&dslReplay_, &dslComp_})
    if (*l) {
      vkDestroyDescriptorSetLayout(dev_, *l, nullptr);
      *l = VK_NULL_HANDLE;
    }
  if (sampler_)
    vkDestroySampler(dev_, sampler_, nullptr);
  sampler_ = VK_NULL_HANDLE;
  for (VkRenderPass *r : {&rpTarget_, &rpOut_})
    if (*r) {
      vkDestroyRenderPass(dev_, *r, nullptr);
      *r = VK_NULL_HANDLE;
    }
  if (fence_)
    vkDestroyFence(dev_, fence_, nullptr);
  fence_ = VK_NULL_HANDLE;
  if (pool_)
    vkDestroyCommandPool(dev_, pool_, nullptr); // (frees cmd_)
  pool_ = VK_NULL_HANDLE;
  cmd_ = VK_NULL_HANDLE;
  n_ = 0;
  dev_ = VK_NULL_HANDLE;
}

bool HrReplayVk::ensureTarget(int n) {
  if (n == n_ && target_.img) {
    targetFresh_ = true; // a reset: cleared before the first draw
    return true;
  }
  freeImage(target_);
  n_ = 0;
  if (!makeImage(target_, GPU::VRAM_WIDTH * n, GPU::VRAM_HEIGHT * n, kRgba,
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                 rpTarget_)) {
    fmt::print(stderr, "[hr-gpu] Vulkan: the {}x target failed\n", n);
    freeImage(target_);
    return false;
  }
  n_ = n;
  targetFresh_ = true;
  writeCompSet();
  return true;
}

void HrReplayVk::writeCompSet() {
  VkDescriptorImageInfo ii[2] = {
      {sampler_, wordTag_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
      {sampler_, target_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = setComp_;
  w.dstBinding = 0;
  w.descriptorCount = 2;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  w.pImageInfo = ii;
  vkUpdateDescriptorSets(dev_, 1, &w, 0, nullptr);
}

bool HrReplayVk::run(hrgpu::Queue &q, uint64_t upTo, const HiResFrame *f,
                     std::vector<uint8_t> *rgb) {
  if (!ready())
    return false;
  // One submit in flight: the upload buffer and the command buffer are
  // reused, and a new target or descriptor needs the old one unused.
  idle();
  std::vector<hrgpu::Packet> packets = q.take(upTo);
  // A reset makes everything before it moot (every block stale, every tile
  // sent again), so replay starts at the last one.
  size_t start = 0;
  for (size_t i = 0; i < packets.size(); ++i)
    if (packets[i].reset)
      start = i;
  if (start < packets.size() && packets[start].reset && !ensureTarget(packets[start].reset)) {
    q.requestRestart(); // try again at the next reset
    return false;
  }
  const bool compose = f && n_ && static_cast<int>(f->n) == n_ && f->w && f->h &&
                       f->w <= GPU::VRAM_WIDTH && f->h <= GPU::VRAM_HEIGHT &&
                       f->w * f->n <= GPU::kHiResMaxW && f->h * f->n <= GPU::kHiResMaxH &&
                       f->word.size() >= static_cast<size_t>(f->w) * f->h &&
                       f->tag.size() >= static_cast<size_t>(f->w) * f->h;
  if (!n_)
    return false; // nothing to draw into yet (the first packet carries a reset)
  bool any = compose;
  for (size_t i = start; i < packets.size() && !any; ++i)
    for (const hrgpu::Segment &s : packets[i].segs)
      any = any || !s.empty();
  if (!any && !targetFresh_)
    return false;

  // Lay out this submit's data in the upload buffer.
  VkDeviceSize need = 0;
  for (size_t i = start; i < packets.size(); ++i)
    for (const hrgpu::Segment &s : packets[i].segs) {
      need += align16(s.mat.size() * 4) + align16(s.verts.size() * sizeof(hrgpu::Vert));
      for (const hrgpu::Op &op : s.ops)
        if (op.kind == hrgpu::Op::Upload)
          need += align16(static_cast<VkDeviceSize>(op.w) * op.h * 2);
    }
  if (compose)
    need += align16(static_cast<VkDeviceSize>(f->w) * f->h * 4);
  if (need > up_.size) {
    freeBuffer(up_);
    VkDeviceSize cap = 1 << 20;
    while (cap < need)
      cap *= 2;
    if (!makeBuffer(up_, cap,
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false)) {
      fmt::print(stderr, "[hr-gpu] Vulkan: upload buffer of {} bytes failed\n", cap);
      freeBuffer(up_);
      q.requestRestart();
      return false;
    }
  }
  VkDeviceSize at = 0;
  auto put = [&](const void *src, VkDeviceSize bytes) {
    const VkDeviceSize o = at;
    if (bytes)
      std::memcpy(up_.ptr + o, src, bytes);
    at += align16(bytes);
    return o;
  };

  VkCommandBuffer c = cmd_;
  vkResetCommandBuffer(c, 0);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(c, &bi);
  const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  auto barrier = [&](VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags sa,
                     VkAccessFlags da, VkPipelineStageFlags ss, VkPipelineStageFlags dstage) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = sa;
    b.dstAccessMask = da;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = whole;
    vkCmdPipelineBarrier(c, ss, dstage, 0, 0, nullptr, 0, nullptr, 1, &b);
  };
  constexpr VkPipelineStageFlags T = VK_PIPELINE_STAGE_TRANSFER_BIT;
  constexpr VkPipelineStageFlags FS = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  constexpr VkPipelineStageFlags CA = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  constexpr VkImageLayout RO = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  constexpr VkImageLayout DST = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  constexpr VkImageLayout COL = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const VkClearColorValue zero{};
  if (vramFresh_) {
    barrier(vram_.img, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, T);
    vkCmdClearColorImage(c, vram_.img, DST, &zero, 1, &whole);
    barrier(vram_.img, DST, RO, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, T, FS);
    vramFresh_ = false;
  }
  if (targetFresh_) {
    // (Every block starts stale on the CPU: the content is never shown.)
    barrier(target_.img, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            FS | CA, T);
    vkCmdClearColorImage(c, target_.img, DST, &zero, 1, &whole);
    barrier(target_.img, DST, COL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, T, CA);
    targetFresh_ = false;
  }

  const uint32_t tw = target_.w, th = target_.h;
  HrPush push{static_cast<float>(tw), static_cast<float>(th), n_, 0, 0, 0};
  bool inPass = false, setBound = false;
  VkPipeline bound = VK_NULL_HANDLE;
  const VkViewport fullVp{0.0f, 0.0f, static_cast<float>(tw), static_cast<float>(th), 0.0f, 1.0f};
  const VkRect2D fullRect{{0, 0}, {tw, th}};
  auto begin = [&] {
    if (inPass)
      return;
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = rpTarget_;
    rb.framebuffer = target_.fb;
    rb.renderArea = fullRect;
    vkCmdBeginRenderPass(c, &rb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdSetViewport(c, 0, 1, &fullVp);
    inPass = true;
  };
  auto end = [&] {
    if (inPass)
      vkCmdEndRenderPass(c);
    inPass = false;
  };
  auto use = [&](VkPipeline p) {
    if (p == bound)
      return;
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bound = p;
    if (!setBound) {
      vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, plReplay_, 0, 1, &setReplay_, 0,
                              nullptr);
      vkCmdPushConstants(c, plReplay_, kVF, 0, sizeof(push), &push);
      setBound = true;
    }
  };

  for (size_t i = start; i < packets.size(); ++i)
    for (const hrgpu::Segment &s : packets[i].segs) {
      if (!s.mat.empty()) {
        const VkDeviceSize o = put(s.mat.data(), s.mat.size() * 4);
        begin();
        use(pMat_);
        vkCmdSetScissor(c, 0, 1, &fullRect);
        vkCmdBindVertexBuffers(c, 0, 1, &up_.buf, &o);
        vkCmdDraw(c, 4, static_cast<uint32_t>(s.mat.size() / 2), 0, 0);
      }
      if (s.ops.empty())
        continue;
      const VkDeviceSize vo = put(s.verts.data(), s.verts.size() * sizeof(hrgpu::Vert));
      bool vboBound = false;
      for (size_t k = 0; k < s.ops.size(); ++k) {
        const hrgpu::Op &op = s.ops[k];
        if (op.kind == hrgpu::Op::Upload) {
          // A run of uploads between two render passes.
          end();
          barrier(vram_.img, RO, DST, 0, VK_ACCESS_TRANSFER_WRITE_BIT, FS, T);
          for (; k < s.ops.size() && s.ops[k].kind == hrgpu::Op::Upload; ++k) {
            const hrgpu::Op &u = s.ops[k];
            VkBufferImageCopy bc{};
            bc.bufferOffset = put(s.words.data() + u.first, static_cast<VkDeviceSize>(u.w) * u.h * 2);
            bc.bufferRowLength = u.w;
            bc.bufferImageHeight = u.h;
            bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            bc.imageOffset = {u.x, u.y, 0};
            bc.imageExtent = {u.w, u.h, 1};
            vkCmdCopyBufferToImage(c, up_.buf, vram_.img, DST, 1, &bc);
          }
          --k;
          barrier(vram_.img, DST, RO, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, T,
                  FS);
          continue;
        }
        begin();
        const bool opaque = op.pass == hrgpu::Pass::Opaque || op.pass == hrgpu::Pass::Sub2Opaque;
        use(opaque ? pOpaque_ : op.blendMode == 2 ? pSub_ : pAdd_);
        if (!vboBound) {
          vkCmdBindVertexBuffers(c, 0, 1, &up_.buf, &vo);
          vboBound = true;
        }
        const int pass = static_cast<int>(op.pass);
        if (pass != push.pass) {
          push.pass = pass;
          vkCmdPushConstants(c, plReplay_, kVF, 0, sizeof(push), &push);
        }
        const int32_t x0 = std::max(0, op.clipX0), y0 = std::max(0, op.clipY0);
        const int32_t x1 = std::min<int32_t>(static_cast<int32_t>(tw) - 1, op.clipX1);
        const int32_t y1 = std::min<int32_t>(static_cast<int32_t>(th) - 1, op.clipY1);
        if (x1 < x0 || y1 < y0)
          continue;
        const VkRect2D sc{{x0, y0},
                          {static_cast<uint32_t>(x1 - x0 + 1), static_cast<uint32_t>(y1 - y0 + 1)}};
        vkCmdSetScissor(c, 0, 1, &sc);
        vkCmdDraw(c, 6, op.count, 0, op.first);
      }
    }
  end();

  if (compose) {
    const uint32_t cw = f->w * f->n, ch = f->h * f->n;
    // The display area's words and tags, interleaved for one R16G16 image.
    const size_t px = static_cast<size_t>(f->w) * f->h;
    const VkDeviceSize wo = at;
    uint16_t *wt = reinterpret_cast<uint16_t *>(up_.ptr + wo);
    for (size_t i = 0; i < px; ++i) {
      wt[2 * i] = f->word[i];
      wt[2 * i + 1] = f->tag[i];
    }
    at += align16(px * 4);
    barrier(wordTag_.img, wordTagFresh_ ? VK_IMAGE_LAYOUT_UNDEFINED : RO, DST, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, FS, T);
    wordTagFresh_ = false;
    VkBufferImageCopy bc{};
    bc.bufferOffset = wo;
    bc.bufferRowLength = f->w;
    bc.bufferImageHeight = f->h;
    bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bc.imageExtent = {f->w, f->h, 1};
    vkCmdCopyBufferToImage(c, up_.buf, wordTag_.img, DST, 1, &bc);
    barrier(wordTag_.img, DST, RO, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, T, FS);
    barrier(target_.img, COL, RO, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            CA, FS);
    // The composed image: whatever read it before (a later copy by the
    // presenter, the read-back) is done before it is drawn again.
    barrier(out_.img, VK_IMAGE_LAYOUT_UNDEFINED, COL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, T,
            CA);
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = rpOut_;
    rb.framebuffer = out_.fb;
    rb.renderArea = {{0, 0}, {cw, ch}};
    vkCmdBeginRenderPass(c, &rb, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport vp{0.0f, 0.0f, static_cast<float>(cw), static_cast<float>(ch), 0.0f, 1.0f};
    vkCmdSetViewport(c, 0, 1, &vp);
    vkCmdSetScissor(c, 0, 1, &rb.renderArea);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pComp_);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, plComp_, 0, 1, &setComp_, 0,
                            nullptr);
    HrPush cp{0.0f, 0.0f, n_, 0, static_cast<int32_t>(f->x0), static_cast<int32_t>(f->y0)};
    vkCmdPushConstants(c, plComp_, kVF, 0, sizeof(cp), &cp);
    vkCmdDraw(c, 3, 1, 0, 0);
    vkCmdEndRenderPass(c); // -> TRANSFER_SRC_OPTIMAL
    barrier(out_.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, CA, T);
    barrier(target_.img, RO, COL, 0,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, FS, CA);
    if (rgb) {
      VkBufferImageCopy rc{};
      rc.bufferRowLength = cw;
      rc.bufferImageHeight = ch;
      rc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      rc.imageExtent = {cw, ch, 1};
      vkCmdCopyImageToBuffer(c, out_.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back_.buf, 1, &rc);
      VkBufferMemoryBarrier hb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
      hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      hb.buffer = back_.buf;
      hb.size = VK_WHOLE_SIZE;
      vkCmdPipelineBarrier(c, T, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hb, 0, nullptr);
    }
  }
  vkEndCommandBuffer(c);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &c;
  vkResetFences(dev_, 1, &fence_);
  if (vkQueueSubmit(d_.queue, 1, &si, fence_) != VK_SUCCESS) {
    fmt::print(stderr, "[hr-gpu] Vulkan: submit failed\n");
    q.requestRestart();
    return false;
  }
  pending_ = true;
  if (compose && rgb) {
    idle();
    const uint32_t cw = f->w * f->n, ch = f->h * f->n;
    rgb->resize(static_cast<size_t>(cw) * ch * 3);
    VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    mr.memory = back_.mem;
    mr.size = VK_WHOLE_SIZE;
    vkInvalidateMappedMemoryRanges(dev_, 1, &mr);
    const uint8_t *src = back_.ptr;
    uint8_t *dst = rgb->data();
    for (size_t i = 0, e = static_cast<size_t>(cw) * ch; i < e; ++i) {
      dst[i * 3 + 0] = src[i * 4 + 0];
      dst[i * 3 + 1] = src[i * 4 + 1];
      dst[i * 3 + 2] = src[i * 4 + 2];
    }
  }
  return compose;
}

} // namespace ps1::gpu
