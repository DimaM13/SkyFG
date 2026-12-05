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
 * Per-swapchain SkyFG runtime context (v1.0.4).
 *
 * Strictly single-threaded WSI operations (100% Vulkan spec compliant with Mesa X11/XWayland,
 * Gamescope, Steam Overlay, and MangoHud — zero foreign-thread swapchain races or deadlocks!),
 * with 4-slot Vulkan sync ring and GPU-ready VBlank spacing between generated and real frames.
 */
class SwapchainContext {
public:
    SwapchainContext(
        std::shared_ptr<DeviceData> dev,
        VkSwapchainKHR swapchain,
        const VkSwapchainCreateInfoKHR& createInfo,
        VkPresentModeKHR origPresentMode,
        uint32_t origMinImages,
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
    static constexpr int kSyncSlots = 4;

    struct PrivateTex {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    struct FrameSyncSlot {
        VkCommandBuffer cmdEstimate = VK_NULL_HANDLE;
        VkCommandBuffer cmdGen[3]{};
        VkFence batchFence = VK_NULL_HANDLE;
        VkSemaphore estDoneSem = VK_NULL_HANDLE;
        VkSemaphore realReadySem = VK_NULL_HANDLE;
        VkSemaphore acquireSem[3]{};
        VkSemaphore genDoneSem[3]{};
        VkSemaphore genChainSem[3]{};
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
    void paceUntil(uint64_t deadlineNs, uint64_t maxWaitNs = 35'000'000ULL);
    void updateWindowedFps(uint64_t nowNs, int deliveredGen, int plannedGen, bool acquireFailed,
                           VkResult presentRes, const SkyFgSettings& settings, const char* stateNote);

    std::mutex mu_;
    std::shared_ptr<DeviceData> dev_;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR colorSpace_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkPresentModeKHR origPresentMode_ = VK_PRESENT_MODE_FIFO_KHR;
    VkPresentModeKHR actualPresentMode_ = VK_PRESENT_MODE_FIFO_KHR;
    uint32_t origMinImages_ = 2;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool canExpandPresent_ = false;
    bool isHdr_ = false;
    int transferMode_ = 0;
    int colorMatrix_ = 0;
    std::string formatName_;

    std::vector<VkImage> swapchainImages_;
    int maxGenCapacity_ = 0;

    uint32_t queueFamily_ = UINT32_MAX;
    VkCommandPool cmdPool_ = VK_NULL_HANDLE;
    FrameSyncSlot syncSlots_[kSyncSlots]{};
    int syncIdx_ = 0;
    int lastSubmittedSyncIdx_ = -1;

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

    // Accurate 1-second windowed FPS & real GPU / delivery-gap telemetry
    uint64_t windowStartNs_ = 0;
    uint32_t winRealFrames_ = 0;
    uint32_t winGenFrames_ = 0;
    uint32_t winPlannedGen_ = 0;
    uint32_t winAcqFails_ = 0;
    float measuredSrcFps_ = 0.0f;
    float measuredOutFps_ = 0.0f;
    float emaGpuMs_ = 0.0f;
    float emaGapMs_ = 0.0f;
    uint64_t lastCapAnchorNs_ = 0;
};

} // namespace skyfg::layer
