#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

namespace skyfg {

/**
 * Lightweight Vulkan device dispatch table so SkyFgEngine runs identically:
 *  - Inside libVkLayer_skyfg.so on the game's OWN VkDevice (100% zero-copy VRAM!)
 *  - Inside standalone test harnesses using volk / libvulkan.
 */
struct VkDispatch {
    PFN_vkGetPhysicalDeviceMemoryProperties getPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkCreateImage createImage = nullptr;
    PFN_vkDestroyImage destroyImage = nullptr;
    PFN_vkGetImageMemoryRequirements getImageMemoryRequirements = nullptr;
    PFN_vkBindImageMemory bindImageMemory = nullptr;
    PFN_vkCreateImageView createImageView = nullptr;
    PFN_vkDestroyImageView destroyImageView = nullptr;
    PFN_vkCreateBuffer createBuffer = nullptr;
    PFN_vkDestroyBuffer destroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements = nullptr;
    PFN_vkBindBufferMemory bindBufferMemory = nullptr;
    PFN_vkAllocateMemory allocateMemory = nullptr;
    PFN_vkFreeMemory freeMemory = nullptr;
    PFN_vkCreateSampler createSampler = nullptr;
    PFN_vkDestroySampler destroySampler = nullptr;
    PFN_vkCreateShaderModule createShaderModule = nullptr;
    PFN_vkDestroyShaderModule destroyShaderModule = nullptr;
    PFN_vkCreateDescriptorSetLayout createDescriptorSetLayout = nullptr;
    PFN_vkDestroyDescriptorSetLayout destroyDescriptorSetLayout = nullptr;
    PFN_vkCreatePipelineLayout createPipelineLayout = nullptr;
    PFN_vkDestroyPipelineLayout destroyPipelineLayout = nullptr;
    PFN_vkCreateComputePipelines createComputePipelines = nullptr;
    PFN_vkDestroyPipeline destroyPipeline = nullptr;
    PFN_vkCreateDescriptorPool createDescriptorPool = nullptr;
    PFN_vkDestroyDescriptorPool destroyDescriptorPool = nullptr;
    PFN_vkResetDescriptorPool resetDescriptorPool = nullptr;
    PFN_vkAllocateDescriptorSets allocateDescriptorSets = nullptr;
    PFN_vkUpdateDescriptorSets updateDescriptorSets = nullptr;
    PFN_vkCmdBindPipeline cmdBindPipeline = nullptr;
    PFN_vkCmdBindDescriptorSets cmdBindDescriptorSets = nullptr;
    PFN_vkCmdPushConstants cmdPushConstants = nullptr;
    PFN_vkCmdDispatch cmdDispatch = nullptr;
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier = nullptr;
    PFN_vkCmdClearColorImage cmdClearColorImage = nullptr;
    PFN_vkCmdFillBuffer cmdFillBuffer = nullptr;
};

struct EngineConfig {
    int width = 0;
    int height = 0;
    int flowScalePercent = 75;
    int transferMode = 0; // 0 = sRGB/Gamma UNORM, 1 = Linear FP16 (sRGB/scRGB), 2 = PQ HDR10
    int colorMatrix = 0;  // 0 = BT.709, 1 = BT.2020
    bool isHdr = false;
};

/**
 * Zero-Copy RGBA/HDR Vulkan 1.2 Compute Engine (SkyFrame Fluid Cinema core).
 *
 * Records all 18 compute dispatches directly into caller-provided VkCommandBuffers
 * on the game's own VkDevice — ZERO CPU readback, ZERO cross-device copies!
 */
class SkyFgEngine {
public:
    SkyFgEngine();
    ~SkyFgEngine();

    SkyFgEngine(const SkyFgEngine&) = delete;
    SkyFgEngine& operator=(const SkyFgEngine&) = delete;

    bool init(
        VkPhysicalDevice physDev,
        VkDevice device,
        const VkDispatch& vk,
        const EngineConfig& cfg,
        std::string& errOut);

    void cleanup();

    void resetTemporalHistory();

    // Must be called once per frame batch after the previous batch has completed on GPU.
    void beginFrameBatch();

    // Swap current L0 filtered flow into temporal prior when advancing sequentially to a new frame pair.
    void promoteTemporalPrior();

    // Build 5-level feature pyramid for ring slot `slot` (0 or 1) from SHADER_READ_ONLY_OPTIMAL RGBA/HDR view.
    void recordBuildPyramid(VkCommandBuffer cmd, int slot, VkImageView srcRgbaView);

    // Estimate bidirectional optical flow, scene cut, and 8-ray occlusion inpainting between `prevSlot` and `currSlot`.
    void recordEstimatePair(VkCommandBuffer cmd, int prevSlot, int currSlot);

    // Synthesize intermediate frame at `phase` in (0, 1) into `outView` (RGBA16F or RGBA8 image in GENERAL layout).
    void recordSynthesize(
        VkCommandBuffer cmd,
        VkImageView prevRgbaView,
        VkImageView currRgbaView,
        int prevSlot,
        int currSlot,
        float phase,
        float hudProtect,
        bool compareMode,
        VkImageView outView,
        bool outIsRgba8 = false);

    // Optional per-pass GPU timestamp hook (nullptr = zero overhead in production)
    using StageStampFn = void (*)(void* user, VkCommandBuffer cmd, const char* stageName);
    void setStageStampHook(StageStampFn fn, void* user) {
        stampFn_ = fn;
        stampUser_ = user;
    }

    const EngineConfig& config() const { return cfg_; }
    int l0Width() const { return pyr_[0].w; }
    int l0Height() const { return pyr_[0].h; }
    bool isInitialized() const { return initialized_; }

private:
    struct Size { int w = 0; int h = 0; };

    struct VkTex {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        int w = 0;
        int h = 0;
    };

    struct VkBuf {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
    };

    struct ComputePipe {
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags reqFlags) const;
    bool createTex(int w, int h, VkFormat fmt, VkImageUsageFlags usage, VkTex& out);
    void destroyTex(VkTex& t);
    bool createBuf(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props, VkBuf& out);
    void destroyBuf(VkBuf& b);
    bool createPipe(
        const uint32_t* spv, size_t spvBytes,
        const std::vector<VkDescriptorType>& bindingTypes,
        uint32_t pushConstantBytes,
        ComputePipe& out);
    void destroyPipe(ComputePipe& p);

    void transitionTex(
        VkCommandBuffer cmd,
        VkTex& tex,
        VkImageLayout newLayout,
        VkPipelineStageFlags srcStage,
        VkAccessFlags srcAccess,
        VkPipelineStageFlags dstStage,
        VkAccessFlags dstAccess);

    void transitionTexBatch(
        VkCommandBuffer cmd,
        VkTex* const* texes,
        size_t count,
        VkImageLayout newLayout,
        VkPipelineStageFlags srcStage,
        VkAccessFlags srcAccess,
        VkPipelineStageFlags dstStage,
        VkAccessFlags dstAccess);

    void computeBufferBarrier(VkCommandBuffer cmd);
    void ensureInitialClear(VkCommandBuffer cmd);

    VkDescriptorSet allocAndUpdateSet(
        const ComputePipe& pipe,
        const std::vector<VkDescriptorType>& bindingTypes,
        const std::vector<VkDescriptorImageInfo>& imgInfos,
        const std::vector<VkDescriptorBufferInfo>& bufInfos);

    VkPhysicalDevice physDev_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkDispatch vk_{};
    VkPhysicalDeviceMemoryProperties memProps_{};
    EngineConfig cfg_{};

    VkSampler linearSampler_ = VK_NULL_HANDLE;
    VkSampler nearestSampler_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;

    Size pyr_[5]{};
    Size m1_{};
    Size m2_{};
    int l0Pixels_ = 0;

    // 18 Compute Pipelines
    ComputePipe pipeFeatRaw_;
    ComputePipe pipeFeatDown_;
    ComputePipe pipeFeatNorm_;
    ComputePipe pipeGlobalMotion_;
    ComputePipe pipeFlowSearch_;
    ComputePipe pipeFlowFilter_;
    ComputePipe pipeAnalyzePair_;
    ComputePipe pipeSceneCut_;
    ComputePipe pipeOccInpaint_;
    ComputePipe pipeSplatClear_;
    ComputePipe pipeSplatProject_;
    ComputePipe pipeSplatResolve_;
    ComputePipe pipeMacroDown_;
    ComputePipe pipeTFlowFill_;
    ComputePipe pipeTFlowClean_;
    ComputePipe pipeTFlowPolish_;
    ComputePipe pipeTFlowRefine_;
    ComputePipe pipeSynthRgba_;
    ComputePipe pipeSynthRgba8_;

    // Feature pyramid: 2 ring slots x 5 levels + scratch raw
    VkTex featRaw_[5];
    VkTex featPyr_[2][5];

    // Bidirectional flow (L0..L4) + temporal priors
    VkTex rawF_[5];
    VkTex rawB_[5];
    VkTex filtF_[5];
    VkTex filtB_[5];
    VkTex prevFieldF_;
    VkTex prevFieldB_;

    // Pair analysis & inpainting textures
    VkTex pairRawF_;
    VkTex pairRawB_;
    VkTex pairCleanF_;
    VkTex pairCleanB_;
    VkTex staticTex_;
    VkTex sceneTex_;

    // Time-t splatting + 2-level MacroFlow + refinement textures
    VkTex tFlowRaw_;
    VkTex tMaskRaw_;
    VkTex macroF1_;
    VkTex macroW1_;
    VkTex macroF2_;
    VkTex macroW2_;
    VkTex tFlowFill_;
    VkTex tMaskFill_;
    VkTex tFlowMid_;
    VkTex tFlowClean_;
    VkTex tMaskClean_;

    // GPU SSBOs
    VkBuf metaBuf_;
    VkBuf splatBuf_;

    bool hasTemporalPrior_ = false;
    bool needsInitClear_ = true;
    bool initialized_ = false;
    StageStampFn stampFn_ = nullptr;
    void* stampUser_ = nullptr;
};

} // namespace skyfg
