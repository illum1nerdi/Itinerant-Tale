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
  for (uint32_t i = 0; i < 2; ++i) { // replay: VRAM, the slot copy; compose: words, samples
    b[i].binding = i;
    b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[i].descriptorCount = 1;
    b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  }
  VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  lci.bindingCount = 2;
  lci.pBindings = b;
  if (vkCreateDescriptorSetLayout(dev_, &lci, nullptr, &dslReplay_) != VK_SUCCESS)
    return fail("descriptor set layout");
  if (vkCreateDescriptorSetLayout(dev_, &lci, nullptr, &dslComp_) != VK_SUCCESS)
    return fail("descriptor set layout");
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpi.maxSets = 3;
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
  if (vkAllocateDescriptorSets(dev_, &dai, &setComp_) != VK_SUCCESS ||
      vkAllocateDescriptorSets(dev_, &dai, &setCompWide_) != VK_SUCCESS)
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
  vramFresh_ = targetFresh_ = wordTagFresh_ = wideFresh_ = slotFresh_ = true;
  n_ = wideW_ = 0;
  outSeq_ = 0;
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

  // kind: 0 opaque, 1 add, 2 reverse subtract, 5 bit 15 only (replay);
  // 3 block fill; 4 compose.
  auto build = [&](int kind, VkPipeline &out) {
    const bool replay = kind <= 2 || kind == 5;
    const int m = replay ? 0 : kind == 3 ? 2 : 4;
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
    if (replay) {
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
    // result = src + dst * src.a (add); mode 2: dst * src.a - src. The alpha
    // is the draw's (bit 15: hrgpu::Pass::Alpha).
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (kind == 5)
      ba.colorWriteMask = VK_COLOR_COMPONENT_A_BIT;
    if (kind == 1 || kind == 2) {
      ba.blendEnable = VK_TRUE;
      ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
      ba.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
      ba.colorBlendOp = kind == 2 ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
      ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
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
       build(4, pComp_) && build(5, pAlpha_);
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
  freeImage(wide_);
  freeImage(slot_);
  freeImage(out_);
  freeBuffer(up_);
  freeBuffer(back_);
  for (VkPipeline *p : {&pOpaque_, &pAdd_, &pSub_, &pMat_, &pComp_, &pAlpha_})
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
  setReplay_ = setComp_ = setCompWide_ = VK_NULL_HANDLE;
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
  n_ = wideW_ = 0;
  dev_ = VK_NULL_HANDLE;
}

bool HrReplayVk::ensureTarget(int n, int wideW) {
  if (n == n_ && wideW == wideW_ && target_.img) {
    targetFresh_ = true; // a reset: cleared before the first draw
    return true;         // (the wide atlas keeps its pictures)
  }
  freeImage(target_);
  freeImage(wide_);
  freeImage(slot_);
  n_ = wideW_ = 0;
  constexpr VkImageUsageFlags drawn = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                      VK_IMAGE_USAGE_SAMPLED_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  const uint32_t un = static_cast<uint32_t>(n), uw = static_cast<uint32_t>(wideW);
  const uint32_t slotH = static_cast<uint32_t>(hrgpu::kWideRows) * un;
  if (!makeImage(target_, GPU::VRAM_WIDTH * un, GPU::VRAM_HEIGHT * un, kRgba, drawn, rpTarget_) ||
      (wideW && !makeImage(wide_, uw * un, slotH * hrgpu::kWideSlots, kRgba,
                           drawn | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, rpTarget_)) ||
      !makeImage(slot_, wideW ? uw * un : 16, wideW ? slotH : 16, kRgba,
                 VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_NULL_HANDLE)) {
    fmt::print(stderr, "[hr-gpu] Vulkan: the {}x target failed\n", n);
    freeImage(target_);
    freeImage(wide_);
    freeImage(slot_);
    return false;
  }
  n_ = n;
  wideW_ = wideW;
  targetFresh_ = wideFresh_ = slotFresh_ = true;
  writeCompSet();
  return true;
}

void HrReplayVk::writeCompSet() {
  constexpr VkImageLayout RO = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  auto write = [&](VkDescriptorSet set, uint32_t binding, VkImageView view) {
    const VkDescriptorImageInfo ii{sampler_, view, RO};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(dev_, 1, &w, 0, nullptr);
  };
  write(setReplay_, 1, slot_.view);
  write(setComp_, 0, wordTag_.view);
  write(setComp_, 1, target_.view);
  write(setCompWide_, 0, wordTag_.view);
  write(setCompWide_, 1, wide_.view ? wide_.view : target_.view);
}

bool HrReplayVk::run(hrgpu::Queue &q, uint64_t upTo, const HiResFrame *f,
                     std::vector<uint8_t> *rgb, bool down) {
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
  if (start < packets.size() && packets[start].reset &&
      !ensureTarget(packets[start].reset, packets[start].wideW)) {
    failed_ = true;
    return false;
  }
  const bool direct = f && f->direct; // from the wide atlas
  const bool compose =
      f && n_ && static_cast<int>(f->n) == n_ && f->w && f->h && f->w <= GPU::VRAM_WIDTH &&
      f->h <= GPU::VRAM_HEIGHT && f->w * f->n <= GPU::kHiResMaxW &&
      f->h * f->n <= GPU::kHiResMaxH &&
      (direct ? wide_.img && f->x0 + f->w * f->n <= wide_.w && f->y0 + f->h * f->n <= wide_.h
              : f->word.size() >= static_cast<size_t>(f->w) * f->h &&
                    f->tag.size() >= static_cast<size_t>(f->w) * f->h);
  if (!n_)
    return false; // nothing to draw into yet (the first packet carries a reset)
  // The composed picture's size, and whether out_ holds this very frame from
  // before (see run's comment).
  const uint32_t cw = f ? f->w * (down ? 1 : f->n) : 0, ch = f ? f->h * (down ? 1 : f->n) : 0;
  const bool again = f && !compose && direct && outSeq_ && outSeq_ == f->gpuSeq &&
                     outN_ == f->n && outW_ == cw && outH_ == ch && outDown_ == down;
  bool any = compose || (again && rgb);
  for (size_t i = start; i < packets.size() && !any; ++i)
    for (const hrgpu::Segment &s : packets[i].segs)
      any = any || !s.empty();
  if (!any && !targetFresh_)
    return again;

  // Lay out this submit's data in the upload buffer.
  VkDeviceSize need = 0;
  for (size_t i = start; i < packets.size(); ++i)
    for (const hrgpu::Segment &s : packets[i].segs) {
      need += align16(s.mat.size() * 4) + align16(s.verts.size() * sizeof(hrgpu::Vert));
      for (const hrgpu::Op &op : s.ops)
        if (op.kind == hrgpu::Op::Upload)
          need += align16(static_cast<VkDeviceSize>(op.w) * op.h * 2);
    }
  if (compose && !direct)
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
  if (wide_.img && wideFresh_) {
    barrier(wide_.img, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            FS | CA, T);
    vkCmdClearColorImage(c, wide_.img, DST, &zero, 1, &whole);
    barrier(wide_.img, DST, COL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, T, CA);
    wideFresh_ = false;
  }
  if (slotFresh_) {
    barrier(slot_.img, VK_IMAGE_LAYOUT_UNDEFINED, DST, 0, VK_ACCESS_TRANSFER_WRITE_BIT, FS, T);
    vkCmdClearColorImage(c, slot_.img, DST, &zero, 1, &whole);
    barrier(slot_.img, DST, RO, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, T, FS);
    slotFresh_ = false;
  }

  // One render pass per run of draws into one image, over just the area they
  // can touch (a phone's GPU loads and stores all of a pass's area).
  HrPush push{0.0f, 0.0f, n_, 0, 0, 0};
  const Image *into = nullptr; // the open render pass's image
  VkPipeline bound = VK_NULL_HANDLE;
  bool setBound = false;
  auto clipped = [](const Image &im, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(static_cast<int32_t>(im.w) - 1, x1);
    y1 = std::min(static_cast<int32_t>(im.h) - 1, y1);
    return x1 < x0 || y1 < y0 ? VkRect2D{}
                              : VkRect2D{{x0, y0},
                                         {static_cast<uint32_t>(x1 - x0 + 1),
                                          static_cast<uint32_t>(y1 - y0 + 1)}};
  };
  auto begin = [&](const Image &im, const VkRect2D &area) {
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = rpTarget_;
    rb.framebuffer = im.fb;
    rb.renderArea = area;
    vkCmdBeginRenderPass(c, &rb, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport vp{0.0f, 0.0f, static_cast<float>(im.w), static_cast<float>(im.h), 0.0f, 1.0f};
    vkCmdSetViewport(c, 0, 1, &vp);
    into = &im;
    push.targetW = static_cast<float>(im.w);
    push.targetH = static_cast<float>(im.h);
    vkCmdPushConstants(c, plReplay_, kVF, 0, sizeof(push), &push);
  };
  auto end = [&] {
    if (into)
      vkCmdEndRenderPass(c);
    into = nullptr;
  };
  auto use = [&](VkPipeline p) {
    if (p == bound)
      return;
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bound = p;
    if (!setBound) {
      vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, plReplay_, 0, 1, &setReplay_, 0,
                              nullptr);
      setBound = true;
    }
  };
  // Draw ops [i, j) of `ops` into `im`, in the open pass or one of their own.
  auto drawRun = [&](const Image &im, const std::vector<hrgpu::Op> &ops, size_t i, size_t j,
                     VkDeviceSize vo) {
    if (into != &im) {
      int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = -1, y1 = -1;
      for (size_t k = i; k < j; ++k) {
        x0 = std::min(x0, ops[k].clipX0);
        y0 = std::min(y0, ops[k].clipY0);
        x1 = std::max(x1, ops[k].clipX1);
        y1 = std::max(y1, ops[k].clipY1);
      }
      const VkRect2D area = clipped(im, x0, y0, x1, y1);
      end();
      if (!area.extent.width)
        return;
      begin(im, area);
    }
    vkCmdBindVertexBuffers(c, 0, 1, &up_.buf, &vo);
    for (size_t k = i; k < j; ++k) {
      const hrgpu::Op &op = ops[k];
      const VkRect2D sc = clipped(im, op.clipX0, op.clipY0, op.clipX1, op.clipY1);
      if (!sc.extent.width)
        continue;
      const bool opaque = op.pass == hrgpu::Pass::Opaque || op.pass == hrgpu::Pass::Sub2Opaque;
      use(opaque                             ? pOpaque_
          : op.pass == hrgpu::Pass::Alpha    ? pAlpha_
          : op.blendMode == 2                ? pSub_
                                             : pAdd_);
      const int pass = static_cast<int>(op.pass);
      if (pass != push.pass) {
        push.pass = pass;
        vkCmdPushConstants(c, plReplay_, kVF, 0, sizeof(push), &push);
      }
      vkCmdSetScissor(c, 0, 1, &sc);
      vkCmdDraw(c, 6, op.count, 0, op.first);
    }
  };

  for (size_t i = start; i < packets.size(); ++i)
    for (const hrgpu::Segment &s : packets[i].segs) {
      if (!s.mat.empty()) {
        const VkDeviceSize o = put(s.mat.data(), s.mat.size() * 4);
        // (The segment's draws go into the same pass: all of the target.)
        const VkRect2D all{{0, 0}, {target_.w, target_.h}};
        end();
        begin(target_, all);
        use(pMat_);
        vkCmdSetScissor(c, 0, 1, &all);
        vkCmdBindVertexBuffers(c, 0, 1, &up_.buf, &o);
        vkCmdDraw(c, 4, static_cast<uint32_t>(s.mat.size() / 2), 0, 0);
      }
      if (s.ops.empty() && s.wide.empty())
        continue;
      const VkDeviceSize vo = put(s.verts.data(), s.verts.size() * sizeof(hrgpu::Vert));
      hrgpu::runLists(
          s,
          [&](size_t k, size_t e) { // a run of uploads between two render passes
            end();
            barrier(vram_.img, RO, DST, 0, VK_ACCESS_TRANSFER_WRITE_BIT, FS, T);
            for (; k < e; ++k) {
              const hrgpu::Op &u = s.ops[k];
              VkBufferImageCopy bc{};
              bc.bufferOffset =
                  put(s.words.data() + u.first, static_cast<VkDeviceSize>(u.w) * u.h * 2);
              bc.bufferRowLength = u.w;
              bc.bufferImageHeight = u.h;
              bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
              bc.imageOffset = {u.x, u.y, 0};
              bc.imageExtent = {u.w, u.h, 1};
              vkCmdCopyBufferToImage(c, up_.buf, vram_.img, DST, 1, &bc);
            }
            barrier(vram_.img, DST, RO, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                    T, FS);
          },
          [&](size_t k, size_t e) {
            if (into == &target_ && s.mat.empty())
              end(); // (an earlier segment's pass may cover less)
            drawRun(target_, s.ops, k, e, vo);
          },
          [&](size_t k, size_t e) {
            if (!wide_.img)
              return;
            while (k < e) {
              if (s.wide[k].kind != hrgpu::Op::Copy) {
                size_t j = k;
                while (j < e && s.wide[j].kind != hrgpu::Op::Copy)
                  ++j;
                end();
                drawRun(wide_, s.wide, k, j, vo);
                k = j;
                continue;
              }
              // The slot copy that the next draws sample.
              const hrgpu::Op &op = s.wide[k++];
              end();
              const VkRect2D r = clipped(wide_, op.clipX0, op.clipY0, op.clipX1, op.clipY1);
              if (!r.extent.width)
                continue;
              barrier(wide_.img, COL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, CA, T);
              barrier(slot_.img, RO, DST, 0, VK_ACCESS_TRANSFER_WRITE_BIT, FS, T);
              VkImageCopy ic{};
              ic.srcSubresource = ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
              ic.srcOffset = {r.offset.x, r.offset.y, 0};
              ic.dstOffset = {r.offset.x,
                              r.offset.y - static_cast<int32_t>(op.first) * hrgpu::kWideRows * n_, 0};
              ic.extent = {r.extent.width, r.extent.height, 1};
              vkCmdCopyImage(c, wide_.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot_.img, DST, 1,
                             &ic);
              barrier(slot_.img, DST, RO, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      T, FS);
              barrier(wide_.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, COL, 0,
                      VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      T, CA);
            }
          });
    }
  end();

  if (compose && direct && wordTagFresh_) { // (bound, though this picture doesn't read it)
    barrier(wordTag_.img, VK_IMAGE_LAYOUT_UNDEFINED, RO, 0, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, FS);
    wordTagFresh_ = false;
  }
  if (compose && !direct) {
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
  }
  if (compose) {
    const VkImage from = direct ? wide_.img : target_.img;
    barrier(from, COL, RO, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, CA,
            FS);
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
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, plComp_, 0, 1,
                            direct ? &setCompWide_ : &setComp_, 0, nullptr);
    HrPush cp{static_cast<float>(f->lit0),       static_cast<float>(f->lit1), n_,
              (direct ? 1 : 0) | (down ? 2 : 0), static_cast<int32_t>(f->x0),
              static_cast<int32_t>(f->y0)};
    vkCmdPushConstants(c, plComp_, kVF, 0, sizeof(cp), &cp);
    vkCmdDraw(c, 3, 1, 0, 0);
    vkCmdEndRenderPass(c); // -> TRANSFER_SRC_OPTIMAL
    barrier(out_.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, CA, T);
    barrier(from, RO, COL, 0,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, FS, CA);
    outSeq_ = f->gpuSeq;
    outN_ = f->n;
    outW_ = cw;
    outH_ = ch;
    outDown_ = down;
  }
  if (compose || again) {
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
  if ((compose || again) && rgb) {
    idle();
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
  return compose || again;
}

} // namespace ps1::gpu
