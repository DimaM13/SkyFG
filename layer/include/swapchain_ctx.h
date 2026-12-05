#pragma once

#include "dispatch.h"
#include "skyfg_config.h"
#include "skyfg_engine.h"
#include "skyfg_pacer.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

namespace skyfg::layer {

/**
 * Per-swapchain SkyFG runtime context.
 *
 * Owns:
 *  - Expanded swapchain image list & format/HDR classification
 *  - Private 2-slot VRAM ring textures (prev/curr) + RGBA16F output texture
 *  - Zero-copy SkyFgEngine instance on the game's own VkDevice
 *  - Per-swapchain FramePacer, command buffers, semaphores, and batch fence
 */
class SwapchainContext {
public:
    SwapchainContext(
        std::shared_ptr<DeviceData> dev,
        VkSwapchainKHR swapchain,
        const VkSwapchainCreateInfoKHR& createInfo,
        bool canExpandPresent);
    ~SwapchainContext();

    bool init(const SkyFgSettings& initialSettings, uint32_t queueFamily);
    void destroy();

    VkResult onQueuePresent(
        VkQueue queue,
        uint32_t queueFamily,
        uint32_t realImageIndex,
        const VkPresentInfoKHR& origPresent,
        uint32_t swapchainPosInBatch);

private:
    struct PrivateTex {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    bool createPrivateTex(VkFormat fmt, VkImageUsageFlags usage, PrivateTex& out);
    void destroyPrivateTex(PrivateTex& t);
    bool ensureEngine(const SkyFgSettings& settings, uint32_t queueFamily);
    void recordTransition(
        VkCommandBuffer cmd,
        VkImage img,
        VkImageLayout oldLayout,
        VkImageLayout newLayout,
        VkPipelineStageFlags srcStage,
        VkAccessFlags srcAccess,
        VkPipelineStageFlags dstStage,
        VkAccessFlags dstAccess);
    void recordBlitOrCopy(
        VkCommandBuffer cmd,
        VkImage srcImg, VkFormat srcFmt,
        VkImage dstImg, VkFormat dstFmt);
    void paceUntil(uint64_t deadlineNs);

    std::mutex mu_;
    std::shared_ptr<DeviceData> dev_;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR colorSpace_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool canExpandPresent_ = false;
    bool isHdr_ = false;
    int transferMode_ = 0; // 0 = sRGB/Gamma UNORM, 1 = Linear FP16, 2 = PQ HDR10
    int colorMatrix_ = 0;  // 0 = BT.709, 1 = BT.2020
    std::string formatName_;

    std::vector<VkImage> swapchainImages_;
    uint32_t queueFamily_ = UINT32_MAX;
    VkCommandPool cmdPool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmdEstimate_ = VK_NULL_HANDLE;
    VkCommandBuffer cmdGen_[3]{};
    VkFence batchFence_ = VK_NULL_HANDLE;
    VkSemaphore copyDoneSem_ = VK_NULL_HANDLE;
    VkSemaphore acquireSem_[3]{};
    VkSemaphore genDoneSem_[3]{};

    PrivateTex ringTex_[2]{};
    PrivateTex genOutTex_{};
    int prevSlot_ = 0;
    int currSlot_ = 1;
    bool hasValidPrev_ = false;

    SkyFgEngine engine_;
    FramePacer pacer_;
    int activeFlowScale_ = 0;
    bool resourcesReady_ = false;
    bool permanentlyDisabled_ = false;
    float emaGpuMs_ = 0.0f;
};

} // namespace skyfg::layer
