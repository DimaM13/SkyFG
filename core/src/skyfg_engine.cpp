#include "skyfg_engine.h"
#include "skyfg_shaders_spv.h"
#include "skyfg_synth_rgba8_spv.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace skyfg {

namespace {

constexpr int kMinFlowScale = 25;
constexpr int kMaxFlowScale = 100;
constexpr int kNumPyramidLevels = 5;
constexpr int kMaxL0LongSide = 640;
constexpr int kMinL0LongSide = 160;
constexpr int kMaxSplatPixels = (1 << 20) - 1;

inline uint32_t divUp(int n, int g) {
    return static_cast<uint32_t>(std::max(1, (n + g - 1) / g));
}

struct PcFeatRawRgba {
    int dstW;
    int dstH;
    float srcW;
    float srcH;
    int transferMode;
    int colorMatrix;
};

struct PcFeatDown {
    int dstW;
    int dstH;
    float srcW;
    float srcH;
};

struct PcSize2 {
    int sizeX;
    int sizeY;
};

struct PcGlobalMotion {
    int sizeX;
    int sizeY;
    int dir;
    int pad0;
    float toL0X;
    float toL0Y;
};

struct PcFlowSearch {
    int sizeX;
    int sizeY;
    float scaleX;
    float scaleY;
    float fromL0X;
    float fromL0Y;
    int levelIdx;
    int dir;
    int hasParent;
    int hasCam;
    int useTemporal;
    int pad0;
};

struct PcFlowFilter {
    int sizeX;
    int sizeY;
    int levelIdx;
    int pad0;
};

struct PcOccInpaint {
    int sizeX;
    int sizeY;
    int dir;
    int pad0;
};

struct PcSplatClear {
    int count;
};

struct PcSizeT {
    int sizeX;
    int sizeY;
    float t;
    float pad0;
};

struct PcMacroDown {
    int inW;
    int inH;
    int outW;
    int outH;
    int firstPass;
    int pad0;
};

struct PcSynthRgba {
    int outW;
    int outH;
    float l0W;
    float l0H;
    float t;
    float hudProtect;
    int compareMode;
    int isHdr;
};

} // namespace

SkyFgEngine::SkyFgEngine() = default;

SkyFgEngine::~SkyFgEngine() {
    cleanup();
}

uint32_t SkyFgEngine::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags reqFlags) const {
    for (uint32_t i = 0; i < memProps_.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && ((memProps_.memoryTypes[i].propertyFlags & reqFlags) == reqFlags)) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool SkyFgEngine::createTex(int w, int h, VkFormat fmt, VkImageUsageFlags usage, VkTex& out) {
    out = VkTex{};
    out.w = w;
    out.h = h;
    out.format = fmt;
    out.layout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = { static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1u };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vk_.createImage(device_, &ici, nullptr, &out.image) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vk_.getImageMemoryRequirements(device_, out.image, &req);
    const uint32_t memIdx = findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memIdx == UINT32_MAX) return false;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;
    if (vk_.allocateMemory(device_, &mai, nullptr, &out.memory) != VK_SUCCESS) return false;
    if (vk_.bindImageMemory(device_, out.image, out.memory, 0) != VK_SUCCESS) return false;

    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = out.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = fmt;
    ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (vk_.createImageView(device_, &ivci, nullptr, &out.view) != VK_SUCCESS) return false;
    return true;
}

void SkyFgEngine::destroyTex(VkTex& t) {
    if (device_ == VK_NULL_HANDLE) return;
    if (t.view != VK_NULL_HANDLE) vk_.destroyImageView(device_, t.view, nullptr);
    if (t.image != VK_NULL_HANDLE) vk_.destroyImage(device_, t.image, nullptr);
    if (t.memory != VK_NULL_HANDLE) vk_.freeMemory(device_, t.memory, nullptr);
    t = VkTex{};
}

bool SkyFgEngine::createBuf(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props, VkBuf& out) {
    out = VkBuf{};
    out.size = size;

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vk_.createBuffer(device_, &bci, nullptr, &out.buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vk_.getBufferMemoryRequirements(device_, out.buffer, &req);
    const uint32_t memIdx = findMemoryType(req.memoryTypeBits, props);
    if (memIdx == UINT32_MAX) return false;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;
    if (vk_.allocateMemory(device_, &mai, nullptr, &out.memory) != VK_SUCCESS) return false;
    if (vk_.bindBufferMemory(device_, out.buffer, out.memory, 0) != VK_SUCCESS) return false;
    return true;
}

void SkyFgEngine::destroyBuf(VkBuf& b) {
    if (device_ == VK_NULL_HANDLE) return;
    if (b.buffer != VK_NULL_HANDLE) vk_.destroyBuffer(device_, b.buffer, nullptr);
    if (b.memory != VK_NULL_HANDLE) vk_.freeMemory(device_, b.memory, nullptr);
    b = VkBuf{};
}

bool SkyFgEngine::createPipe(
    const uint32_t* spv, size_t spvBytes,
    const std::vector<VkDescriptorType>& bindingTypes,
    uint32_t pushConstantBytes,
    ComputePipe& out) {
    out = ComputePipe{};
    std::vector<VkDescriptorSetLayoutBinding> bindings(bindingTypes.size());
    for (size_t i = 0; i < bindingTypes.size(); ++i) {
        bindings[i].binding = static_cast<uint32_t>(i);
        bindings[i].descriptorType = bindingTypes[i];
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }

    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = static_cast<uint32_t>(bindings.size());
    dslci.pBindings = bindings.data();
    if (vk_.createDescriptorSetLayout(device_, &dslci, nullptr, &out.setLayout) != VK_SUCCESS) return false;

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pcr.offset = 0;
    pcr.size = pushConstantBytes;

    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &out.setLayout;
    if (pushConstantBytes > 0) {
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pcr;
    }
    if (vk_.createPipelineLayout(device_, &plci, nullptr, &out.pipeLayout) != VK_SUCCESS) return false;

    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = spvBytes;
    smci.pCode = spv;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vk_.createShaderModule(device_, &smci, nullptr, &mod) != VK_SUCCESS) return false;

    VkComputePipelineCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = mod;
    cpci.stage.pName = "main";
    cpci.layout = out.pipeLayout;

    const VkResult res = vk_.createComputePipelines(device_, VK_NULL_HANDLE, 1, &cpci, nullptr, &out.pipeline);
    vk_.destroyShaderModule(device_, mod, nullptr);
    return res == VK_SUCCESS;
}

void SkyFgEngine::destroyPipe(ComputePipe& p) {
    if (device_ == VK_NULL_HANDLE) return;
    if (p.pipeline != VK_NULL_HANDLE) vk_.destroyPipeline(device_, p.pipeline, nullptr);
    if (p.pipeLayout != VK_NULL_HANDLE) vk_.destroyPipelineLayout(device_, p.pipeLayout, nullptr);
    if (p.setLayout != VK_NULL_HANDLE) vk_.destroyDescriptorSetLayout(device_, p.setLayout, nullptr);
    p = ComputePipe{};
}

void SkyFgEngine::transitionTex(
    VkCommandBuffer cmd,
    VkTex& tex,
    VkImageLayout newLayout,
    VkPipelineStageFlags srcStage,
    VkAccessFlags srcAccess,
    VkPipelineStageFlags dstStage,
    VkAccessFlags dstAccess) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = tex.layout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = tex.image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    b.srcAccessMask = (tex.layout == VK_IMAGE_LAYOUT_UNDEFINED) ? 0 : srcAccess;
    b.dstAccessMask = dstAccess;
    vk_.cmdPipelineBarrier(
        cmd,
        (tex.layout == VK_IMAGE_LAYOUT_UNDEFINED) ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : srcStage,
        dstStage,
        0,
        0, nullptr,
        0, nullptr,
        1, &b);
    tex.layout = newLayout;
}

void SkyFgEngine::computeBufferBarrier(VkCommandBuffer cmd) {
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vk_.cmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &mb, 0, nullptr, 0, nullptr);
}

VkDescriptorSet SkyFgEngine::allocAndUpdateSet(
    const ComputePipe& pipe,
    const std::vector<VkDescriptorType>& bindingTypes,
    const std::vector<VkDescriptorImageInfo>& imgInfos,
    const std::vector<VkDescriptorBufferInfo>& bufInfos) {
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = descPool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &pipe.setLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vk_.allocateDescriptorSets(device_, &ai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;

    std::vector<VkWriteDescriptorSet> writes(bindingTypes.size());
    size_t imgIdx = 0;
    size_t bufIdx = 0;
    for (size_t i = 0; i < bindingTypes.size(); ++i) {
        writes[i] = {};
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = static_cast<uint32_t>(i);
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = bindingTypes[i];
        if (bindingTypes[i] == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            writes[i].pBufferInfo = &bufInfos[bufIdx++];
        } else {
            writes[i].pImageInfo = &imgInfos[imgIdx++];
        }
    }
    vk_.updateDescriptorSets(device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return set;
}

bool SkyFgEngine::init(
    VkPhysicalDevice physDev,
    VkDevice device,
    const VkDispatch& vk,
    const EngineConfig& cfg,
    std::string& errOut) {
    cleanup();
    if (physDev == VK_NULL_HANDLE || device == VK_NULL_HANDLE || cfg.width < 8 || cfg.height < 8) {
        errOut = "Invalid SkyFgEngine init arguments";
        return false;
    }

    physDev_ = physDev;
    device_ = device;
    vk_ = vk;
    cfg_ = cfg;
    cfg_.flowScalePercent = std::clamp(cfg.flowScalePercent, kMinFlowScale, kMaxFlowScale);

    vk_.getPhysicalDeviceMemoryProperties(physDev_, &memProps_);

    // Compute 5-level feature/flow pyramid dimensions (exact parity with SkyFrame v3 Fluid Cinema)
    const float scale = static_cast<float>(cfg_.flowScalePercent) / 100.0f;
    const int longSrc = std::max(cfg_.width, cfg_.height);
    const float baseLong = std::min(static_cast<float>(kMaxL0LongSide), static_cast<float>(longSrc) * 0.5f);
    const int targetLong = std::clamp(static_cast<int>(std::lround(baseLong * scale)), kMinL0LongSide, kMaxL0LongSide);

    int l0w = 0, l0h = 0;
    if (cfg_.width >= cfg_.height) {
        l0w = std::max(160, targetLong & ~1);
        l0h = std::max(96, static_cast<int>(std::lround(static_cast<float>(targetLong) * cfg_.height / cfg_.width)) & ~1);
    } else {
        l0h = std::max(160, targetLong & ~1);
        l0w = std::max(96, static_cast<int>(std::lround(static_cast<float>(targetLong) * cfg_.width / cfg_.height)) & ~1);
    }
    while (l0w * l0h > kMaxSplatPixels) {
        l0w = ((l0w * 3) / 4) & ~1;
        l0h = ((l0h * 3) / 4) & ~1;
    }

    int cw = l0w, ch = l0h;
    for (int k = 0; k < kNumPyramidLevels; ++k) {
        pyr_[k] = { cw, ch };
        cw = std::max(16, (cw + 1) / 2);
        ch = std::max(12, (ch + 1) / 2);
    }
    l0Pixels_ = pyr_[0].w * pyr_[0].h;
    m1_ = { std::max(16, (pyr_[0].w + 3) / 4), std::max(12, (pyr_[0].h + 3) / 4) };
    m2_ = { std::max(8, (m1_.w + 1) / 2), std::max(6, (m1_.h + 1) / 2) };

    // Samplers
    auto makeSampler = [&](VkFilter filter, VkSampler& out) -> bool {
        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = filter;
        sci.minFilter = filter;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        return vk_.createSampler(device_, &sci, nullptr, &out) == VK_SUCCESS;
    };
    if (!makeSampler(VK_FILTER_LINEAR, linearSampler_) ||
        !makeSampler(VK_FILTER_NEAREST, nearestSampler_)) {
        errOut = "Failed to create SkyFG samplers";
        cleanup();
        return false;
    }

    // Descriptor pool sized comfortably for 1 estimate + up to 32 synthesized frames per batch
    VkDescriptorPoolSize poolSizes[3] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096 },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2048 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1024 },
    };
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1024;
    dpci.poolSizeCount = 3;
    dpci.pPoolSizes = poolSizes;
    if (vk_.createDescriptorPool(device_, &dpci, nullptr, &descPool_) != VK_SUCCESS) {
        errOut = "Failed to create SkyFG descriptor pool";
        cleanup();
        return false;
    }

    // Create all 18 compute pipelines
    const VkDescriptorType S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const VkDescriptorType B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;

    if (!createPipe(skyfg_spv::sf_feat_raw_rgba, skyfg_spv::sf_feat_raw_rgba_size, { S, I }, sizeof(PcFeatRawRgba), pipeFeatRaw_) ||
        !createPipe(skyfg_spv::sf_feat_down, skyfg_spv::sf_feat_down_size, { S, I }, sizeof(PcFeatDown), pipeFeatDown_) ||
        !createPipe(skyfg_spv::sf_feat_norm, skyfg_spv::sf_feat_norm_size, { S, I }, sizeof(PcSize2), pipeFeatNorm_) ||
        !createPipe(skyfg_spv::sf_global_motion, skyfg_spv::sf_global_motion_size, { S, S, B }, sizeof(PcGlobalMotion), pipeGlobalMotion_) ||
        !createPipe(skyfg_spv::sf_flow_search, skyfg_spv::sf_flow_search_size, { S, S, S, S, B, I }, sizeof(PcFlowSearch), pipeFlowSearch_) ||
        !createPipe(skyfg_spv::sf_flow_filter, skyfg_spv::sf_flow_filter_size, { S, S, S, I }, sizeof(PcFlowFilter), pipeFlowFilter_) ||
        !createPipe(skyfg_spv::sf_analyze_pair, skyfg_spv::sf_analyze_pair_size, { S, S, S, S, B, I, I, I }, sizeof(PcSize2), pipeAnalyzePair_) ||
        !createPipe(skyfg_spv::sf_scene_cut, skyfg_spv::sf_scene_cut_size, { S, S, S, I }, sizeof(PcSize2), pipeSceneCut_) ||
        !createPipe(skyfg_spv::sf_occ_inpaint, skyfg_spv::sf_occ_inpaint_size, { S, S, S, S, B, I }, sizeof(PcOccInpaint), pipeOccInpaint_) ||
        !createPipe(skyfg_spv::sf_splat_clear, skyfg_spv::sf_splat_clear_size, { B }, sizeof(PcSplatClear), pipeSplatClear_) ||
        !createPipe(skyfg_spv::sf_splat_project, skyfg_spv::sf_splat_project_size, { S, S, S, B, B }, sizeof(PcSizeT), pipeSplatProject_) ||
        !createPipe(skyfg_spv::sf_splat_resolve, skyfg_spv::sf_splat_resolve_size, { S, B, B, I, I }, sizeof(PcSizeT), pipeSplatResolve_) ||
        !createPipe(skyfg_spv::sf_macro_down, skyfg_spv::sf_macro_down_size, { S, S, S, I, I }, sizeof(PcMacroDown), pipeMacroDown_) ||
        !createPipe(skyfg_spv::sf_tflow_fill, skyfg_spv::sf_tflow_fill_size, { S, S, S, S, S, B, I, I }, sizeof(PcSizeT), pipeTFlowFill_) ||
        !createPipe(skyfg_spv::sf_tflow_clean, skyfg_spv::sf_tflow_clean_size, { S, S, S, S, S, B, I, I }, sizeof(PcSizeT), pipeTFlowClean_) ||
        !createPipe(skyfg_spv::sf_tflow_polish, skyfg_spv::sf_tflow_polish_size, { S, S, I }, sizeof(PcSize2), pipeTFlowPolish_) ||
        !createPipe(skyfg_spv::sf_tflow_refine, skyfg_spv::sf_tflow_refine_size, { S, S, S, S, I }, sizeof(PcSizeT), pipeTFlowRefine_) ||
        !createPipe(skyfg_spv::sf_synth_rgba, skyfg_spv::sf_synth_rgba_size, { S, S, S, S, S, I }, sizeof(PcSynthRgba), pipeSynthRgba_) ||
        !createPipe(skyfg_spv::sf_synth_rgba8, skyfg_spv::sf_synth_rgba8_size, { S, S, S, S, S, I }, sizeof(PcSynthRgba), pipeSynthRgba8_)) {
        errOut = "Failed to create one or more SkyFG compute pipelines";
        cleanup();
        return false;
    }

    const VkImageUsageFlags rwUsage =
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    for (int k = 0; k < kNumPyramidLevels; ++k) {
        if (!createTex(pyr_[k].w, pyr_[k].h, VK_FORMAT_R8G8B8A8_UNORM, rwUsage, featRaw_[k]) ||
            !createTex(pyr_[k].w, pyr_[k].h, VK_FORMAT_R8G8B8A8_UNORM, rwUsage, featPyr_[0][k]) ||
            !createTex(pyr_[k].w, pyr_[k].h, VK_FORMAT_R8G8B8A8_UNORM, rwUsage, featPyr_[1][k]) ||
            !createTex(pyr_[k].w, pyr_[k].h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, rawF_[k]) ||
            !createTex(pyr_[k].w, pyr_[k].h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, rawB_[k]) ||
            !createTex(pyr_[k].w, pyr_[k].h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, filtF_[k]) ||
            !createTex(pyr_[k].w, pyr_[k].h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, filtB_[k])) {
            errOut = "Failed to allocate SkyFG pyramid textures";
            cleanup();
            return false;
        }
    }

    const Size l0 = pyr_[0];
    if (!createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, prevFieldF_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, prevFieldB_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, pairRawF_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, pairRawB_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, pairCleanF_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, pairCleanB_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R8G8B8A8_UNORM, rwUsage, staticTex_) ||
        !createTex(1, 1, VK_FORMAT_R8G8B8A8_UNORM, rwUsage, sceneTex_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, tFlowRaw_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R8G8B8A8_UNORM, rwUsage, tMaskRaw_) ||
        !createTex(m1_.w, m1_.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, macroF1_) ||
        !createTex(m1_.w, m1_.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, macroW1_) ||
        !createTex(m2_.w, m2_.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, macroF2_) ||
        !createTex(m2_.w, m2_.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, macroW2_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, tFlowFill_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R8G8B8A8_UNORM, rwUsage, tMaskFill_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, tFlowMid_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R16G16B16A16_SFLOAT, rwUsage, tFlowClean_) ||
        !createTex(l0.w, l0.h, VK_FORMAT_R8G8B8A8_UNORM, rwUsage, tMaskClean_)) {
        errOut = "Failed to allocate SkyFG working textures";
        cleanup();
        return false;
    }

    const VkDeviceSize metaBytes = 16u * sizeof(float);
    const VkDeviceSize splatBytes = static_cast<VkDeviceSize>(2 * 5 * l0Pixels_) * sizeof(int32_t);
    if (!createBuf(metaBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, metaBuf_) ||
        !createBuf(splatBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, splatBuf_)) {
        errOut = "Failed to allocate SkyFG SSBOs";
        cleanup();
        return false;
    }

    hasTemporalPrior_ = false;
    needsInitClear_ = true;
    initialized_ = true;
    return true;
}

void SkyFgEngine::cleanup() {
    if (device_ == VK_NULL_HANDLE) return;

    destroyBuf(metaBuf_);
    destroyBuf(splatBuf_);

    for (int k = 0; k < kNumPyramidLevels; ++k) {
        destroyTex(featRaw_[k]);
        destroyTex(featPyr_[0][k]);
        destroyTex(featPyr_[1][k]);
        destroyTex(rawF_[k]);
        destroyTex(rawB_[k]);
        destroyTex(filtF_[k]);
        destroyTex(filtB_[k]);
    }
    destroyTex(prevFieldF_);
    destroyTex(prevFieldB_);
    destroyTex(pairRawF_);
    destroyTex(pairRawB_);
    destroyTex(pairCleanF_);
    destroyTex(pairCleanB_);
    destroyTex(staticTex_);
    destroyTex(sceneTex_);
    destroyTex(tFlowRaw_);
    destroyTex(tMaskRaw_);
    destroyTex(macroF1_);
    destroyTex(macroW1_);
    destroyTex(macroF2_);
    destroyTex(macroW2_);
    destroyTex(tFlowFill_);
    destroyTex(tMaskFill_);
    destroyTex(tFlowMid_);
    destroyTex(tFlowClean_);
    destroyTex(tMaskClean_);

    destroyPipe(pipeFeatRaw_);
    destroyPipe(pipeFeatDown_);
    destroyPipe(pipeFeatNorm_);
    destroyPipe(pipeGlobalMotion_);
    destroyPipe(pipeFlowSearch_);
    destroyPipe(pipeFlowFilter_);
    destroyPipe(pipeAnalyzePair_);
    destroyPipe(pipeSceneCut_);
    destroyPipe(pipeOccInpaint_);
    destroyPipe(pipeSplatClear_);
    destroyPipe(pipeSplatProject_);
    destroyPipe(pipeSplatResolve_);
    destroyPipe(pipeMacroDown_);
    destroyPipe(pipeTFlowFill_);
    destroyPipe(pipeTFlowClean_);
    destroyPipe(pipeTFlowPolish_);
    destroyPipe(pipeTFlowRefine_);
    destroyPipe(pipeSynthRgba_);
    destroyPipe(pipeSynthRgba8_);

    if (linearSampler_ != VK_NULL_HANDLE) vk_.destroySampler(device_, linearSampler_, nullptr);
    if (nearestSampler_ != VK_NULL_HANDLE) vk_.destroySampler(device_, nearestSampler_, nullptr);
    if (descPool_ != VK_NULL_HANDLE) vk_.destroyDescriptorPool(device_, descPool_, nullptr);

    linearSampler_ = VK_NULL_HANDLE;
    nearestSampler_ = VK_NULL_HANDLE;
    descPool_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    physDev_ = VK_NULL_HANDLE;
    initialized_ = false;
    hasTemporalPrior_ = false;
    needsInitClear_ = true;
}

void SkyFgEngine::resetTemporalHistory() {
    hasTemporalPrior_ = false;
}

void SkyFgEngine::beginFrameBatch() {
    if (!initialized_) return;
    vk_.resetDescriptorPool(device_, descPool_, 0);
}

void SkyFgEngine::promoteTemporalPrior() {
    std::swap(filtF_[0], prevFieldF_);
    std::swap(filtB_[0], prevFieldB_);
    hasTemporalPrior_ = true;
}

void SkyFgEngine::ensureInitialClear(VkCommandBuffer cmd) {
    if (!needsInitClear_) return;
    needsInitClear_ = false;

    VkClearColorValue zeroClear{};
    VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    for (VkTex* t : { &prevFieldF_, &prevFieldB_ }) {
        transitionTex(cmd, *t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vk_.cmdClearColorImage(cmd, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zeroClear, 1, &range);
        transitionTex(cmd, *t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    vk_.cmdFillBuffer(cmd, metaBuf_.buffer, 0, metaBuf_.size, 0);
    vk_.cmdFillBuffer(cmd, splatBuf_.buffer, 0, splatBuf_.size, 0);
    computeBufferBarrier(cmd);
}

void SkyFgEngine::recordBuildPyramid(VkCommandBuffer cmd, int slot, VkImageView srcRgbaView) {
    ensureInitialClear(cmd);

    const VkDescriptorType S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const int s = (slot & 1);

    // L0 raw feature extraction directly from live VRAM RGBA/HDR texture
    {
        VkTex& dst0 = featRaw_[0];
        transitionTex(cmd, dst0, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeFeatRaw_, { S, I }, {
            { linearSampler_, srcRgbaView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, dst0.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {});
        PcFeatRawRgba pc{
            dst0.w, dst0.h,
            static_cast<float>(cfg_.width), static_cast<float>(cfg_.height),
            cfg_.transferMode, cfg_.colorMatrix
        };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFeatRaw_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFeatRaw_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeFeatRaw_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcFeatRawRgba), &pc);
        vk_.cmdDispatch(cmd, divUp(dst0.w, 8), divUp(dst0.h, 8), 1);

        transitionTex(cmd, dst0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // L1..L4 recursive 4-tap downsample
    for (int k = 1; k < kNumPyramidLevels; ++k) {
        VkTex& src = featRaw_[k - 1];
        VkTex& dst = featRaw_[k];
        transitionTex(cmd, dst, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeFeatDown_, { S, I }, {
            { linearSampler_, src.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, dst.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {});
        PcFeatDown pc{ dst.w, dst.h, static_cast<float>(src.w), static_cast<float>(src.h) };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFeatDown_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFeatDown_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeFeatDown_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcFeatDown), &pc);
        vk_.cmdDispatch(cmd, divUp(dst.w, 8), divUp(dst.h, 8), 1);

        transitionTex(cmd, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // L0..L4 local-contrast normalization [Y, Y_norm, Cb, Cr]
    for (int k = 0; k < kNumPyramidLevels; ++k) {
        VkTex& src = featRaw_[k];
        VkTex& dst = featPyr_[s][k];
        transitionTex(cmd, dst, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeFeatNorm_, { S, I }, {
            { linearSampler_, src.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, dst.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {});
        PcSize2 pc{ dst.w, dst.h };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFeatNorm_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFeatNorm_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeFeatNorm_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSize2), &pc);
        vk_.cmdDispatch(cmd, divUp(dst.w, 8), divUp(dst.h, 8), 1);

        transitionTex(cmd, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
}

void SkyFgEngine::recordEstimatePair(VkCommandBuffer cmd, int prevSlot, int currSlot) {
    ensureInitialClear(cmd);

    const VkDescriptorType S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const VkDescriptorType B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    auto& pyr0 = featPyr_[prevSlot & 1];
    auto& pyr1 = featPyr_[currSlot & 1];
    const Size l0 = pyr_[0];
    bool hasCam = false;

    for (int k = kNumPyramidLevels - 1; k >= 0; --k) {
        const Size sz = pyr_[k];
        const bool hasParent = (k < kNumPyramidLevels - 1);
        VkTex& parentF = hasParent ? filtF_[k + 1] : prevFieldF_;
        VkTex& parentB = hasParent ? filtB_[k + 1] : prevFieldB_;
        const bool useTemporal = hasTemporalPrior_ && (k <= 2);
        const float fromL0x = static_cast<float>(sz.w) / static_cast<float>(l0.w);
        const float fromL0y = static_cast<float>(sz.h) / static_cast<float>(l0.h);

        auto dispatchSearch = [&](VkTex& srcFeat, VkTex& dstFeat, VkTex& parent, VkTex& temp, VkTex& dstRaw, int dir) {
            transitionTex(cmd, dstRaw, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

            VkDescriptorSet set = allocAndUpdateSet(pipeFlowSearch_, { S, S, S, S, B, I }, {
                { linearSampler_, srcFeat.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, dstFeat.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, parent.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, temp.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { VK_NULL_HANDLE, dstRaw.view, VK_IMAGE_LAYOUT_GENERAL }
            }, {
                { metaBuf_.buffer, 0, metaBuf_.size }
            });
            PcFlowSearch pc{
                srcFeat.w, srcFeat.h,
                static_cast<float>(srcFeat.w) / static_cast<float>(parent.w),
                static_cast<float>(srcFeat.h) / static_cast<float>(parent.h),
                fromL0x, fromL0y,
                k, dir,
                hasParent ? 1 : 0,
                hasCam ? 1 : 0,
                useTemporal ? 1 : 0,
                0
            };
            vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFlowSearch_.pipeline);
            vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFlowSearch_.pipeLayout, 0, 1, &set, 0, nullptr);
            vk_.cmdPushConstants(cmd, pipeFlowSearch_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcFlowSearch), &pc);
            vk_.cmdDispatch(cmd, divUp(srcFeat.w, 8), divUp(srcFeat.h, 8), 1);
        };

        dispatchSearch(pyr0[k], pyr1[k], parentF, prevFieldF_, rawF_[k], 0);
        dispatchSearch(pyr1[k], pyr0[k], parentB, prevFieldB_, rawB_[k], 1);

        transitionTex(cmd, rawF_[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, rawB_[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

        auto dispatchFilter = [&](VkTex& rawFlow, VkTex& srcFeat, VkTex& dstFeat, VkTex& dstFilt) {
            transitionTex(cmd, dstFilt, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

            VkDescriptorSet set = allocAndUpdateSet(pipeFlowFilter_, { S, S, S, I }, {
                { linearSampler_, rawFlow.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, srcFeat.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, dstFeat.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { VK_NULL_HANDLE, dstFilt.view, VK_IMAGE_LAYOUT_GENERAL }
            }, {});
            PcFlowFilter pc{ rawFlow.w, rawFlow.h, k, 0 };
            vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFlowFilter_.pipeline);
            vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeFlowFilter_.pipeLayout, 0, 1, &set, 0, nullptr);
            vk_.cmdPushConstants(cmd, pipeFlowFilter_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcFlowFilter), &pc);
            vk_.cmdDispatch(cmd, divUp(rawFlow.w, 8), divUp(rawFlow.h, 8), 1);
        };

        dispatchFilter(rawF_[k], pyr0[k], pyr1[k], filtF_[k]);
        dispatchFilter(rawB_[k], pyr1[k], pyr0[k], filtB_[k]);

        transitionTex(cmd, filtF_[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, filtB_[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

        if (k == kNumPyramidLevels - 2 || k == kNumPyramidLevels - 3) {
            const float toL0x = static_cast<float>(l0.w) / static_cast<float>(sz.w);
            const float toL0y = static_cast<float>(l0.h) / static_cast<float>(sz.h);

            auto dispatchGlobal = [&](VkTex& flowTex, VkTex& featTex, int dir) {
                VkDescriptorSet set = allocAndUpdateSet(pipeGlobalMotion_, { S, S, B }, {
                    { linearSampler_, flowTex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                    { linearSampler_, featTex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }
                }, {
                    { metaBuf_.buffer, 0, metaBuf_.size }
                });
                PcGlobalMotion pc{ flowTex.w, flowTex.h, dir, 0, toL0x, toL0y };
                vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeGlobalMotion_.pipeline);
                vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeGlobalMotion_.pipeLayout, 0, 1, &set, 0, nullptr);
                vk_.cmdPushConstants(cmd, pipeGlobalMotion_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcGlobalMotion), &pc);
                vk_.cmdDispatch(cmd, 1, 1, 1);
            };

            dispatchGlobal(filtF_[k], pyr0[k], 0);
            computeBufferBarrier(cmd);
            dispatchGlobal(filtB_[k], pyr1[k], 1);
            computeBufferBarrier(cmd);
            hasCam = true;
        }
    }

    // Stage 4A: FB occlusion, border flags, and static HUD / subtitle lock
    {
        transitionTex(cmd, pairRawF_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        transitionTex(cmd, pairRawB_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        transitionTex(cmd, staticTex_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeAnalyzePair_, { S, S, S, S, B, I, I, I }, {
            { linearSampler_, pyr0[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, pyr1[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, filtF_[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, filtB_[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, pairRawF_.view, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, pairRawB_.view, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, staticTex_.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {
            { metaBuf_.buffer, 0, metaBuf_.size }
        });
        PcSize2 pc{ l0.w, l0.h };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeAnalyzePair_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeAnalyzePair_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeAnalyzePair_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSize2), &pc);
        vk_.cmdDispatch(cmd, divUp(l0.w, 8), divUp(l0.h, 8), 1);

        transitionTex(cmd, pairRawF_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, pairRawB_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, staticTex_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // Stage 4B & 4C: Dual-signal scene cut + smooth 8-ray occlusion inpainting
    {
        transitionTex(cmd, sceneTex_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet setScene = allocAndUpdateSet(pipeSceneCut_, { S, S, S, I }, {
            { linearSampler_, pyr0[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, pyr1[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, pairRawF_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, sceneTex_.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {});
        PcSize2 pcScene{ l0.w, l0.h };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeSceneCut_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeSceneCut_.pipeLayout, 0, 1, &setScene, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeSceneCut_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSize2), &pcScene);
        vk_.cmdDispatch(cmd, 1, 1, 1);

        auto dispatchOcc = [&](VkTex& rawPair, VkTex& srcFeat, VkTex& dstFeat, VkTex& cleanPair, int dir) {
            transitionTex(cmd, cleanPair, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

            VkDescriptorSet set = allocAndUpdateSet(pipeOccInpaint_, { S, S, S, S, B, I }, {
                { linearSampler_, rawPair.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, staticTex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, srcFeat.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, dstFeat.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { VK_NULL_HANDLE, cleanPair.view, VK_IMAGE_LAYOUT_GENERAL }
            }, {
                { metaBuf_.buffer, 0, metaBuf_.size }
            });
            PcOccInpaint pc{ rawPair.w, rawPair.h, dir, 0 };
            vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeOccInpaint_.pipeline);
            vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeOccInpaint_.pipeLayout, 0, 1, &set, 0, nullptr);
            vk_.cmdPushConstants(cmd, pipeOccInpaint_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcOccInpaint), &pc);
            vk_.cmdDispatch(cmd, divUp(rawPair.w, 8), divUp(rawPair.h, 8), 1);
        };

        dispatchOcc(pairRawF_, pyr0[0], pyr1[0], pairCleanF_, 0);
        dispatchOcc(pairRawB_, pyr1[0], pyr0[0], pairCleanB_, 1);

        transitionTex(cmd, sceneTex_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, pairCleanF_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, pairCleanB_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
}

void SkyFgEngine::recordSynthesize(
    VkCommandBuffer cmd,
    VkImageView prevRgbaView,
    VkImageView currRgbaView,
    int prevSlot,
    int currSlot,
    float phase,
    float hudProtect,
    bool compareMode,
    VkImageView outView,
    bool outIsRgba8) {
    const VkDescriptorType S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const VkDescriptorType B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const Size l0 = pyr_[0];
    const float t = std::clamp(phase, 0.001f, 0.999f);
    VkTex& feat0L0 = featPyr_[prevSlot & 1][0];
    VkTex& feat1L0 = featPyr_[currSlot & 1][0];

    // Stage 5A: Clear SoftSplat int32 SSBO (barrier first for multi-frame 3x/4x batches on same queue)
    {
        computeBufferBarrier(cmd);
        const int splatCount = 2 * 5 * l0Pixels_;
        VkDescriptorSet set = allocAndUpdateSet(pipeSplatClear_, { B }, {}, {
            { splatBuf_.buffer, 0, splatBuf_.size }
        });
        PcSplatClear pc{ splatCount };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeSplatClear_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeSplatClear_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeSplatClear_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSplatClear), &pc);
        vk_.cmdDispatch(cmd, divUp(splatCount, 64), 1, 1);
        computeBufferBarrier(cmd);
    }

    // Stage 5B: Softmax weighted-average forward splatting
    {
        VkDescriptorSet set = allocAndUpdateSet(pipeSplatProject_, { S, S, S, B, B }, {
            { linearSampler_, pairCleanF_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, pairCleanB_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, staticTex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }
        }, {
            { metaBuf_.buffer, 0, metaBuf_.size },
            { splatBuf_.buffer, 0, splatBuf_.size }
        });
        PcSizeT pc{ l0.w, l0.h, t, 0.0f };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeSplatProject_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeSplatProject_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeSplatProject_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSizeT), &pc);
        vk_.cmdDispatch(cmd, divUp(l0.w, 8), divUp(l0.h, 8), 1);
        computeBufferBarrier(cmd);
    }

    // Stage 5C: Resolve raw SoftSplat cells
    {
        transitionTex(cmd, tFlowRaw_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        transitionTex(cmd, tMaskRaw_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeSplatResolve_, { S, B, B, I, I }, {
            { linearSampler_, staticTex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, tFlowRaw_.view, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, tMaskRaw_.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {
            { metaBuf_.buffer, 0, metaBuf_.size },
            { splatBuf_.buffer, 0, splatBuf_.size }
        });
        PcSizeT pc{ l0.w, l0.h, t, 0.0f };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeSplatResolve_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeSplatResolve_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeSplatResolve_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSizeT), &pc);
        vk_.cmdDispatch(cmd, divUp(l0.w, 8), divUp(l0.h, 8), 1);

        transitionTex(cmd, tFlowRaw_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, tMaskRaw_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // Stage 5D: 2-level overlapping Gaussian MacroFlow (L0 -> L0/4 -> L0/8)
    {
        auto dispatchMacro = [&](VkTex& flowIn, VkTex& weightIn, VkTex& flowOut, VkTex& weightOut, int firstPass) {
            transitionTex(cmd, flowOut, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
            transitionTex(cmd, weightOut, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

            VkDescriptorSet set = allocAndUpdateSet(pipeMacroDown_, { S, S, S, I, I }, {
                { linearSampler_, flowIn.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, weightIn.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { linearSampler_, staticTex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                { VK_NULL_HANDLE, flowOut.view, VK_IMAGE_LAYOUT_GENERAL },
                { VK_NULL_HANDLE, weightOut.view, VK_IMAGE_LAYOUT_GENERAL }
            }, {});
            PcMacroDown pc{ flowIn.w, flowIn.h, flowOut.w, flowOut.h, firstPass, 0 };
            vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeMacroDown_.pipeline);
            vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeMacroDown_.pipeLayout, 0, 1, &set, 0, nullptr);
            vk_.cmdPushConstants(cmd, pipeMacroDown_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcMacroDown), &pc);
            vk_.cmdDispatch(cmd, divUp(flowOut.w, 8), divUp(flowOut.h, 8), 1);

            transitionTex(cmd, flowOut, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            transitionTex(cmd, weightOut, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        };

        dispatchMacro(tFlowRaw_, tMaskRaw_, macroF1_, macroW1_, 1);
        dispatchMacro(macroF1_, macroW1_, macroF2_, macroW2_, 0);
    }

    // Stage 5E: Circular Euclidean hole-fill blended into C2 MacroFlow
    {
        transitionTex(cmd, tFlowFill_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        transitionTex(cmd, tMaskFill_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeTFlowFill_, { S, S, S, S, S, B, I, I }, {
            { linearSampler_, tFlowRaw_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, tMaskRaw_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, macroF2_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, macroW2_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, staticTex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, tFlowFill_.view, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, tMaskFill_.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {
            { metaBuf_.buffer, 0, metaBuf_.size }
        });
        PcSizeT pc{ l0.w, l0.h, t, 0.0f };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeTFlowFill_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeTFlowFill_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeTFlowFill_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSizeT), &pc);
        vk_.cmdDispatch(cmd, divUp(l0.w, 8), divUp(l0.h, 8), 1);

        transitionTex(cmd, tFlowFill_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, tMaskFill_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // Stage 5F: Chaos-adaptive 3x3 circular bilateral + MacroFlow fusion
    {
        transitionTex(cmd, tFlowMid_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        transitionTex(cmd, tMaskClean_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeTFlowClean_, { S, S, S, S, S, B, I, I }, {
            { linearSampler_, tFlowFill_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, tMaskFill_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, macroF2_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, macroW2_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, staticTex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, tFlowMid_.view, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, tMaskClean_.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {
            { metaBuf_.buffer, 0, metaBuf_.size }
        });
        PcSizeT pc{ l0.w, l0.h, t, 0.0f };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeTFlowClean_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeTFlowClean_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeTFlowClean_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSizeT), &pc);
        vk_.cmdDispatch(cmd, divUp(l0.w, 8), divUp(l0.h, 8), 1);

        transitionTex(cmd, tFlowMid_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        transitionTex(cmd, tMaskClean_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // Stage 5F2: Lightweight chaos-gated circular polish
    {
        transitionTex(cmd, tFlowFill_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeTFlowPolish_, { S, S, I }, {
            { linearSampler_, tFlowMid_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, tMaskClean_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, tFlowFill_.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {});
        PcSize2 pc{ l0.w, l0.h };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeTFlowPolish_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeTFlowPolish_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeTFlowPolish_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSize2), &pc);
        vk_.cmdDispatch(cmd, divUp(l0.w, 8), divUp(l0.h, 8), 1);

        transitionTex(cmd, tFlowFill_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // Stage 5G: Direct time-t symmetric sub-pixel refinement
    {
        transitionTex(cmd, tFlowClean_, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

        VkDescriptorSet set = allocAndUpdateSet(pipeTFlowRefine_, { S, S, S, S, I }, {
            { linearSampler_, tFlowFill_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, tMaskClean_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, feat0L0.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, feat1L0.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, tFlowClean_.view, VK_IMAGE_LAYOUT_GENERAL }
        }, {});
        PcSizeT pc{ l0.w, l0.h, t, 0.0f };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeTFlowRefine_.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeTFlowRefine_.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, pipeTFlowRefine_.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSizeT), &pc);
        vk_.cmdDispatch(cmd, divUp(l0.w, 8), divUp(l0.h, 8), 1);

        transitionTex(cmd, tFlowClean_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    // Stage 6: Zero-Copy Native-Resolution RGBA / HDR Catmull-Rom Synthesis + Gaming HUD/Crosshair Lock
    {
        const ComputePipe& synthPipe = outIsRgba8 ? pipeSynthRgba8_ : pipeSynthRgba_;
        VkDescriptorSet set = allocAndUpdateSet(synthPipe, { S, S, S, S, S, I }, {
            { linearSampler_, prevRgbaView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, currRgbaView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, tFlowClean_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { linearSampler_, tMaskClean_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { nearestSampler_, sceneTex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { VK_NULL_HANDLE, outView, VK_IMAGE_LAYOUT_GENERAL }
        }, {});
        PcSynthRgba pc{
            cfg_.width, cfg_.height,
            static_cast<float>(l0.w), static_cast<float>(l0.h),
            t,
            std::clamp(hudProtect, 0.0f, 1.0f),
            compareMode ? 1 : 0,
            cfg_.isHdr ? 1 : 0
        };
        vk_.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synthPipe.pipeline);
        vk_.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, synthPipe.pipeLayout, 0, 1, &set, 0, nullptr);
        vk_.cmdPushConstants(cmd, synthPipe.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PcSynthRgba), &pc);
        vk_.cmdDispatch(cmd, divUp(cfg_.width, 16), divUp(cfg_.height, 16), 1);
    }
}

} // namespace skyfg
