#include "swapchain_ctx.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <thread>

namespace skyfg::layer {

namespace {

uint64_t steadyNowNs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

bool isSrgbFormat(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_B8G8R8A8_SRGB:
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
            return true;
        default:
            return false;
    }
}

bool isHdrSwapchain(VkFormat fmt, VkColorSpaceKHR cs, int& outTransfer, int& outMatrix) {
    outTransfer = 0;
    outMatrix = 0;
    if (cs == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
        outTransfer = 2;
        outMatrix = 1;
        return true;
    }
    if (cs == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ||
        cs == VK_COLOR_SPACE_HDR10_HLG_EXT ||
        fmt == VK_FORMAT_R16G16B16A16_SFLOAT) {
        outTransfer = (cs == VK_COLOR_SPACE_HDR10_HLG_EXT) ? 0 : 1;
        outMatrix = (cs == VK_COLOR_SPACE_HDR10_HLG_EXT) ? 1 : 0;
        return true;
    }
    if (isSrgbFormat(fmt)) {
        outTransfer = 1;
        outMatrix = 0;
        return false;
    }
    return false;
}

std::string formatToString(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_B8G8R8A8_UNORM: return "BGRA8_UNORM";
        case VK_FORMAT_B8G8R8A8_SRGB: return "BGRA8_SRGB";
        case VK_FORMAT_R8G8B8A8_UNORM: return "RGBA8_UNORM";
        case VK_FORMAT_R8G8B8A8_SRGB: return "RGBA8_SRGB";
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10_HDR10";
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return "A2R10G10B10_HDR10";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "RGBA16F_HDR";
        default: return "VK_FORMAT_" + std::to_string(static_cast<int>(fmt));
    }
}

const char* presentModeName(VkPresentModeKHR pm) {
    switch (pm) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
        case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
        default: return "OTHER";
    }
}

} // namespace

SwapchainContext::SwapchainContext(
    std::shared_ptr<DeviceData> dev,
    VkSwapchainKHR swapchain,
    const VkSwapchainCreateInfoKHR& createInfo,
    VkPresentModeKHR origPresentMode,
    uint32_t origMinImages,
    bool canExpandPresent)
    : dev_(std::move(dev)),
      swapchain_(swapchain),
      swapchainFormat_(createInfo.imageFormat),
      colorSpace_(createInfo.imageColorSpace),
      origPresentMode_(origPresentMode),
      actualPresentMode_(createInfo.presentMode),
      origMinImages_(origMinImages),
      width_(createInfo.imageExtent.width),
      height_(createInfo.imageExtent.height),
      canExpandPresent_(canExpandPresent) {
    isHdr_ = isHdrSwapchain(swapchainFormat_, colorSpace_, transferMode_, colorMatrix_);
    formatName_ = formatToString(swapchainFormat_);
}

SwapchainContext::~SwapchainContext() {
    destroy();
}

void SwapchainContext::startPresentThreadLocked() {
    if (presentThreadRunning_) return;
    {
        std::lock_guard<std::mutex> plk(presentMu_);
        stopPresentThread_ = false;
        abortPresentSleep_ = false;
        hasPendingBatch_ = false;
        presentBusy_ = false;
        lastPresentSentNs_ = 0;
        lastAsyncPresentRes_ = VK_SUCCESS;
    }
    presentThreadRunning_ = true;
    presentThread_ = std::thread(&SwapchainContext::presentThreadLoop, this);
}

void SwapchainContext::stopPresentThreadLocked() {
    if (!presentThreadRunning_) return;
    {
        std::lock_guard<std::mutex> plk(presentMu_);
        stopPresentThread_ = true;
        abortPresentSleep_ = true;
    }
    presentCv_.notify_all();
    if (presentThread_.joinable()) {
        presentThread_.join();
    }
    presentThreadRunning_ = false;
}

void SwapchainContext::drainPresentThread(bool abortSleep) {
    std::unique_lock<std::mutex> plk(presentMu_);
    if (!presentThreadRunning_) return;
    if (abortSleep) {
        abortPresentSleep_ = true;
        presentCv_.notify_all();
    }
    presentDoneCv_.wait(plk, [&]() {
        return !hasPendingBatch_ && !presentBusy_;
    });
    abortPresentSleep_ = false;
}

void SwapchainContext::presentThreadLoop() {
    while (true) {
        PendingPresentBatch batch{};
        {
            std::unique_lock<std::mutex> plk(presentMu_);
            presentCv_.wait(plk, [&]() {
                return stopPresentThread_ || hasPendingBatch_;
            });
            if (stopPresentThread_) {
                hasPendingBatch_ = false;
                presentBusy_ = false;
                presentDoneCv_.notify_all();
                return;
            }
            batch = pendingBatch_;
            hasPendingBatch_ = false;
            presentBusy_ = true;
        }

        // 1. Wait until GPU finishes cmdEstimate + cmdGen (NO locks held!)
        const VkResult fRes = dev_->WaitForFences(dev_->device, 1, &batch.batchFence, VK_TRUE, 250'000'000ULL);
        const uint64_t fenceReadyNs = steadyNowNs();
        const float batchGpuMs = static_cast<float>(fenceReadyNs - batch.submitNs) / 1e6f;

        VkResult worstRes = (fRes == VK_SUCCESS) ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
        float measuredGapMs = 0.0f;

        // 2. Deliver [gen0..gen(n-1), real] spaced evenly across display VBlanks!
        if (fRes == VK_SUCCESS) {
            for (int i = 0; i < batch.count; ++i) {
                uint64_t targetNs = 0;
                {
                    std::unique_lock<std::mutex> plk(presentMu_);
                    if (stopPresentThread_) break;
                    const uint64_t now = steadyNowNs();
                    if (lastPresentSentNs_ > 0 && now < lastPresentSentNs_ + batch.slotIntervalNs && !abortPresentSleep_) {
                        targetNs = lastPresentSentNs_ + batch.slotIntervalNs;
                        const uint64_t waitNs = std::min<uint64_t>(targetNs - now, 45'000'000ULL);
                        targetNs = now + waitNs;
                        if (waitNs > 1'200'000ULL) {
                            const auto wakeTp = std::chrono::steady_clock::now() +
                                                std::chrono::nanoseconds(waitNs - 650'000ULL);
                            presentCv_.wait_until(plk, wakeTp, [&]() {
                                return stopPresentThread_ || abortPresentSleep_;
                            });
                        }
                    }
                    if (stopPresentThread_) break;
                    if (abortPresentSleep_) targetNs = 0;
                }

                // Short high-precision spin for the final ~0.65 ms (outside locks)
                if (targetNs > 0) {
                    while (steadyNowNs() < targetNs) {
                        std::this_thread::yield();
                    }
                }

                VkPresentInfoKHR pi{};
                pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
                pi.waitSemaphoreCount = 1;
                pi.pWaitSemaphores = &batch.waitSems[i];
                pi.swapchainCount = 1;
                pi.pSwapchains = &swapchain_;
                pi.pImageIndices = &batch.imageIndices[i];

                VkResult pRes = VK_SUCCESS;
                {
                    std::lock_guard<std::mutex> qlk(*batch.queueMu);
                    pRes = dev_->QueuePresentKHR(batch.queue, &pi);
                }

                const uint64_t sentNs = steadyNowNs();
                {
                    std::lock_guard<std::mutex> plk(presentMu_);
                    if (lastPresentSentNs_ > 0 && sentNs > lastPresentSentNs_) {
                        const float gMs = static_cast<float>(sentNs - lastPresentSentNs_) / 1e6f;
                        if (gMs < 150.0f) {
                            measuredGapMs = gMs;
                            asyncEmaGapMs_ = (asyncEmaGapMs_ <= 0.01f) ? gMs : (asyncEmaGapMs_ * 0.85f + gMs * 0.15f);
                        }
                    }
                    // Smooth anchor: lock onto targetNs if within +/-3ms so drift never accumulates
                    if (targetNs > 0 && sentNs >= targetNs && (sentNs - targetNs) <= 3'000'000ULL) {
                        lastPresentSentNs_ = targetNs;
                    } else {
                        lastPresentSentNs_ = sentNs;
                    }
                }

                if (pRes != VK_SUCCESS) {
                    worstRes = pRes;
                    if (pRes < 0) break; // VK_ERROR_OUT_OF_DATE_KHR / SURFACE_LOST / DEVICE_LOST
                }
            }
        }

        (void)measuredGapMs;
        {
            std::lock_guard<std::mutex> plk(presentMu_);
            asyncEmaGpuMs_ = (asyncEmaGpuMs_ <= 0.01f) ? batchGpuMs : (asyncEmaGpuMs_ * 0.85f + batchGpuMs * 0.15f);
            if (worstRes != VK_SUCCESS) {
                lastAsyncPresentRes_ = worstRes;
            }
            presentBusy_ = false;
        }
        presentDoneCv_.notify_all();
    }
}

bool SwapchainContext::createPrivateTex(VkFormat fmt, VkImageUsageFlags usage, PrivateTex& out) {
    out = PrivateTex{};
    out.format = fmt;
    out.layout = VK_IMAGE_LAYOUT_UNDEFINED;

    const auto& vk = dev_->engineVk;
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = { width_, height_, 1u };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vk.createImage(dev_->device, &ici, nullptr, &out.image) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vk.getImageMemoryRequirements(dev_->device, out.image, &req);
    VkPhysicalDeviceMemoryProperties mp{};
    vk.getPhysicalDeviceMemoryProperties(dev_->physicalDevice, &mp);
    uint32_t memIdx = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((req.memoryTypeBits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            memIdx = i;
            break;
        }
    }
    if (memIdx == UINT32_MAX) return false;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;
    if (vk.allocateMemory(dev_->device, &mai, nullptr, &out.memory) != VK_SUCCESS) return false;
    if (vk.bindImageMemory(dev_->device, out.image, out.memory, 0) != VK_SUCCESS) return false;

    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = out.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = fmt;
    ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (vk.createImageView(dev_->device, &ivci, nullptr, &out.view) != VK_SUCCESS) return false;
    return true;
}

void SwapchainContext::destroyPrivateTex(PrivateTex& t) {
    if (!dev_ || dev_->device == VK_NULL_HANDLE) return;
    const auto& vk = dev_->engineVk;
    if (t.view != VK_NULL_HANDLE) vk.destroyImageView(dev_->device, t.view, nullptr);
    if (t.image != VK_NULL_HANDLE) vk.destroyImage(dev_->device, t.image, nullptr);
    if (t.memory != VK_NULL_HANDLE) vk.freeMemory(dev_->device, t.memory, nullptr);
    t = PrivateTex{};
}

bool SwapchainContext::init(const SkyFgSettings& initialSettings, uint32_t queueFamily) {
    std::lock_guard<std::mutex> lock(mu_);
    auto& store = LayerRegistry::get().configStore();

    if (!dev_ || !dev_->supportsRgba16fStorage || width_ < 160 || height_ < 96) {
        permanentlyDisabled_ = true;
        store.logLine("[SkyFG] Swapchain bypassed (unsupported format or tiny window " +
                      std::to_string(width_) + "x" + std::to_string(height_) + ")");
        return false;
    }

    uint32_t imgCount = 0;
    if (dev_->GetSwapchainImagesKHR(dev_->device, swapchain_, &imgCount, nullptr) != VK_SUCCESS || imgCount < 2) {
        permanentlyDisabled_ = true;
        return false;
    }
    swapchainImages_.resize(imgCount);
    if (dev_->GetSwapchainImagesKHR(dev_->device, swapchain_, &imgCount, swapchainImages_.data()) != VK_SUCCESS) {
        permanentlyDisabled_ = true;
        return false;
    }

    const int spare = static_cast<int>(imgCount) - static_cast<int>(origMinImages_);
    maxGenCapacity_ = canExpandPresent_ ? std::clamp(spare, 0, 3) : 0;

    std::ostringstream ss;
    ss << "[SkyFG v" << SKYFG_VERSION_STR << "] Swapchain created: gpu=\"" << dev_->gpuName
       << "\" res=" << width_ << "x" << height_
       << " fmt=" << formatName_
       << " hdr=" << (isHdr_ ? 1 : 0)
       << " transfer=" << transferMode_
       << " present=" << presentModeName(origPresentMode_) << "->" << presentModeName(actualPresentMode_)
       << " images=" << origMinImages_ << "->" << imgCount
       << " maxGen=" << maxGenCapacity_
       << " flowScale=" << initialSettings.flowScalePercent << "% (async-pacer)";
    store.logLine(ss.str());

    startPresentThreadLocked();
    return ensureEngine(initialSettings, queueFamily);
}

bool SwapchainContext::ensureEngine(const SkyFgSettings& settings, uint32_t queueFamily) {
    if (permanentlyDisabled_) return false;
    if (resourcesReady_ && activeFlowScale_ == settings.flowScalePercent && queueFamily_ == queueFamily) {
        return true;
    }

    // Drain async present thread & all 4 in-flight sync slots cleanly before rebuilding
    drainPresentThread(true);
    for (int i = 0; i < kSyncSlots; ++i) {
        if (syncSlots_[i].batchFence != VK_NULL_HANDLE) {
            dev_->WaitForFences(dev_->device, 1, &syncSlots_[i].batchFence, VK_TRUE, 2'000'000'000ULL);
        }
    }

    if (cmdPool_ == VK_NULL_HANDLE || queueFamily_ != queueFamily) {
        if (cmdPool_ != VK_NULL_HANDLE) {
            dev_->DestroyCommandPool(dev_->device, cmdPool_, nullptr);
            cmdPool_ = VK_NULL_HANDLE;
        }
        queueFamily_ = queueFamily;

        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = queueFamily_;
        if (dev_->CreateCommandPool(dev_->device, &cpci, nullptr, &cmdPool_) != VK_SUCCESS) {
            permanentlyDisabled_ = true;
            return false;
        }

        VkCommandBuffer bufs[kSyncSlots * 4]{};
        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmdPool_;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = kSyncSlots * 4;
        if (dev_->AllocateCommandBuffers(dev_->device, &cbai, bufs) != VK_SUCCESS) {
            permanentlyDisabled_ = true;
            return false;
        }
        for (int i = 0; i < kSyncSlots; ++i) {
            syncSlots_[i].cmdEstimate = bufs[i * 4 + 0];
            syncSlots_[i].cmdGen[0] = bufs[i * 4 + 1];
            syncSlots_[i].cmdGen[1] = bufs[i * 4 + 2];
            syncSlots_[i].cmdGen[2] = bufs[i * 4 + 3];
        }
    }

    auto makeSem = [&](VkSemaphore& s) -> bool {
        if (s != VK_NULL_HANDLE) return true;
        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        return dev_->CreateSemaphore(dev_->device, &sci, nullptr, &s) == VK_SUCCESS;
    };

    for (int i = 0; i < kSyncSlots; ++i) {
        auto& sl = syncSlots_[i];
        if (sl.batchFence == VK_NULL_HANDLE) {
            VkFenceCreateInfo fci{};
            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            if (dev_->CreateFence(dev_->device, &fci, nullptr, &sl.batchFence) != VK_SUCCESS) {
                permanentlyDisabled_ = true;
                return false;
            }
        }
        if (!makeSem(sl.estDoneSem) || !makeSem(sl.realReadySem)) {
            permanentlyDisabled_ = true;
            return false;
        }
        for (int k = 0; k < 3; ++k) {
            if (!makeSem(sl.acquireSem[k]) || !makeSem(sl.genDoneSem[k]) || !makeSem(sl.genChainSem[k])) {
                permanentlyDisabled_ = true;
                return false;
            }
        }
    }

    const VkFormat ringFmt = (isHdr_ || isSrgbFormat(swapchainFormat_))
        ? VK_FORMAT_R16G16B16A16_SFLOAT
        : (swapchainFormat_ == VK_FORMAT_B8G8R8A8_UNORM
            ? VK_FORMAT_B8G8R8A8_UNORM
            : VK_FORMAT_R8G8B8A8_UNORM);
    const VkImageUsageFlags ringUsage =
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkImageUsageFlags outUsage =
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    if (ringTex_[0].image == VK_NULL_HANDLE) {
        if (!createPrivateTex(ringFmt, ringUsage, ringTex_[0]) ||
            !createPrivateTex(ringFmt, ringUsage, ringTex_[1]) ||
            !createPrivateTex(VK_FORMAT_R16G16B16A16_SFLOAT, outUsage, genOutTex_)) {
            permanentlyDisabled_ = true;
            return false;
        }
    }

    EngineConfig ecfg{};
    ecfg.width = static_cast<int>(width_);
    ecfg.height = static_cast<int>(height_);
    ecfg.flowScalePercent = settings.flowScalePercent;
    ecfg.transferMode = transferMode_;
    ecfg.colorMatrix = colorMatrix_;
    ecfg.isHdr = isHdr_;

    std::string err;
    if (!engine_.init(dev_->physicalDevice, dev_->device, dev_->engineVk, ecfg, err)) {
        LayerRegistry::get().configStore().logLine("[SkyFG] ERROR: Engine init failed: " + err);
        permanentlyDisabled_ = true;
        return false;
    }

    activeFlowScale_ = settings.flowScalePercent;
    hasValidPrev_ = false;
    lastSubmittedSyncIdx_ = -1;
    pacer_.reset();
    resourcesReady_ = true;
    return true;
}

void SwapchainContext::destroy() {
    std::lock_guard<std::mutex> lock(mu_);
    stopPresentThreadLocked();
    if (!dev_ || dev_->device == VK_NULL_HANDLE) return;

    for (int i = 0; i < kSyncSlots; ++i) {
        if (syncSlots_[i].batchFence != VK_NULL_HANDLE) {
            dev_->WaitForFences(dev_->device, 1, &syncSlots_[i].batchFence, VK_TRUE, 2'000'000'000ULL);
        }
    }

    engine_.cleanup();
    destroyPrivateTex(ringTex_[0]);
    destroyPrivateTex(ringTex_[1]);
    destroyPrivateTex(genOutTex_);

    auto killSem = [&](VkSemaphore& s) {
        if (s != VK_NULL_HANDLE) {
            dev_->DestroySemaphore(dev_->device, s, nullptr);
            s = VK_NULL_HANDLE;
        }
    };
    for (int i = 0; i < kSyncSlots; ++i) {
        auto& sl = syncSlots_[i];
        killSem(sl.estDoneSem);
        killSem(sl.realReadySem);
        for (int k = 0; k < 3; ++k) {
            killSem(sl.acquireSem[k]);
            killSem(sl.genDoneSem[k]);
            killSem(sl.genChainSem[k]);
        }
        if (sl.batchFence != VK_NULL_HANDLE) {
            dev_->DestroyFence(dev_->device, sl.batchFence, nullptr);
            sl.batchFence = VK_NULL_HANDLE;
        }
    }
    if (cmdPool_ != VK_NULL_HANDLE) {
        dev_->DestroyCommandPool(dev_->device, cmdPool_, nullptr);
        cmdPool_ = VK_NULL_HANDLE;
    }
    resourcesReady_ = false;
}

void SwapchainContext::recordTransition(
    VkCommandBuffer cmd,
    VkImage img,
    VkImageLayout oldLayout,
    VkImageLayout newLayout,
    VkPipelineStageFlags srcStage,
    VkAccessFlags srcAccess,
    VkPipelineStageFlags dstStage,
    VkAccessFlags dstAccess) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    b.srcAccessMask = (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) ? 0 : srcAccess;
    b.dstAccessMask = dstAccess;
    dev_->engineVk.cmdPipelineBarrier(
        cmd,
        srcStage,
        dstStage,
        0,
        0, nullptr,
        0, nullptr,
        1, &b);
}

void SwapchainContext::recordBlitOrCopy(
    VkCommandBuffer cmd,
    VkImage srcImg, VkFormat srcFmt,
    VkImage dstImg, VkFormat dstFmt) {
    if (srcFmt == dstFmt) {
        VkImageCopy ic{};
        ic.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        ic.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        ic.extent = { width_, height_, 1u };
        dev_->CmdCopyImage(cmd, srcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           dstImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    } else {
        VkImageBlit bl{};
        bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        bl.srcOffsets[1] = { static_cast<int32_t>(width_), static_cast<int32_t>(height_), 1 };
        bl.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        bl.dstOffsets[1] = { static_cast<int32_t>(width_), static_cast<int32_t>(height_), 1 };
        dev_->CmdBlitImage(cmd, srcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           dstImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
    }
}

void SwapchainContext::paceUntil(uint64_t deadlineNs, uint64_t maxWaitNs) {
    const uint64_t now = steadyNowNs();
    if (deadlineNs <= now) return;
    const uint64_t waitNs = std::min<uint64_t>(deadlineNs - now, maxWaitNs);
    if (waitNs > 1'500'000ULL) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(waitNs - 600'000ULL));
    }
    while (steadyNowNs() < now + waitNs) {
        std::this_thread::yield();
    }
}

void SwapchainContext::updateWindowedFps(
    uint64_t nowNs,
    int deliveredGen,
    int plannedGen,
    bool acquireFailed,
    VkResult presentRes,
    const SkyFgSettings& settings,
    const char* stateNote) {
    if (windowStartNs_ == 0) {
        windowStartNs_ = nowNs;
    }
    winRealFrames_++;
    winGenFrames_ += static_cast<uint32_t>(std::max(0, deliveredGen));
    winPlannedGen_ += static_cast<uint32_t>(std::max(0, plannedGen));
    if (acquireFailed) winAcqFails_++;

    const double elapsedSec = static_cast<double>(nowNs - windowStartNs_) / 1e9;
    if (elapsedSec >= 1.0) {
        measuredSrcFps_ = static_cast<float>(static_cast<double>(winRealFrames_) / elapsedSec);
        measuredOutFps_ = static_cast<float>(static_cast<double>(winRealFrames_ + winGenFrames_) / elapsedSec);

        {
            std::lock_guard<std::mutex> plk(presentMu_);
            if (asyncEmaGpuMs_ > 0.01f) emaGpuMs_ = asyncEmaGpuMs_;
            if (asyncEmaGapMs_ > 0.01f) emaGapMs_ = asyncEmaGapMs_;
        }

        auto& store = LayerRegistry::get().configStore();
        SkyFgLiveStatus st{};
        st.active = (winGenFrames_ > 0);
        st.hdr = isHdr_;
        st.compareMode = settings.compareMode;
        st.width = static_cast<int>(width_);
        st.height = static_cast<int>(height_);
        st.flowScalePercent = settings.flowScalePercent;
        st.activeMultiplier = (winRealFrames_ > 0)
            ? static_cast<int>(std::lround(static_cast<double>(winRealFrames_ + winGenFrames_) / winRealFrames_))
            : 1;
        st.sourceFps = measuredSrcFps_;
        st.outputFps = measuredOutFps_;
        st.gpuMs = emaGpuMs_;
        st.policyName = (settings.policy == PacingPolicy::Adaptive) ? "adaptive" : "fixed";
        st.gpuName = dev_->gpuName;
        st.formatName = formatName_;
        st.stateNote = stateNote;
        store.publishStatus(st, nowNs, true);

        char buf[384];
        std::snprintf(
            buf, sizeof(buf),
            "[SkyFG] state=%s src=%.1f out=%.1f real=%u gen=%u/%u acqFail=%u gpu=%.1fms gap=%.1fms flow=%d%% cap=%d cmp=%d res=%d",
            stateNote,
            measuredSrcFps_, measuredOutFps_,
            winRealFrames_, winGenFrames_, winPlannedGen_, winAcqFails_,
            emaGpuMs_, emaGapMs_,
            settings.flowScalePercent, settings.sourceFpsCap,
            settings.compareMode ? 1 : 0,
            static_cast<int>(presentRes));
        store.logLine(buf);

        windowStartNs_ = nowNs;
        winRealFrames_ = 0;
        winGenFrames_ = 0;
        winPlannedGen_ = 0;
        winAcqFails_ = 0;
    }
}

VkResult SwapchainContext::onQueuePresent(
    VkQueue queue,
    uint32_t queueFamily,
    uint32_t realImageIndex,
    const VkPresentInfoKHR& origPresent,
    uint32_t swapchainPosInBatch) {
    std::lock_guard<std::mutex> lock(mu_);

    const uint64_t nowNs = steadyNowNs();
    auto& store = LayerRegistry::get().configStore();
    const SkyFgSettings settings = store.poll(nowNs);
    auto qMu = LayerRegistry::get().queueMutex(queue);

    // Propagate any fatal async swapchain result (e.g. VK_ERROR_OUT_OF_DATE_KHR on resize) immediately
    {
        std::lock_guard<std::mutex> plk(presentMu_);
        if (lastAsyncPresentRes_ < 0) {
            const VkResult err = lastAsyncPresentRes_;
            lastAsyncPresentRes_ = VK_SUCCESS;
            if (origPresent.pResults) origPresent.pResults[0] = err;
            return err;
        }
    }

    auto passthroughReal = [&](const char* note) -> VkResult {
        drainPresentThread(false);
        {
            std::lock_guard<std::mutex> plk(presentMu_);
            lastPresentSentNs_ = 0;
        }
        VkResult r = VK_SUCCESS;
        {
            std::lock_guard<std::mutex> qlk(*qMu);
            r = dev_->QueuePresentKHR(queue, &origPresent);
        }
        updateWindowedFps(nowNs, 0, 0, false, r, settings, note);
        return r;
    };

    if (permanentlyDisabled_ || maxGenCapacity_ <= 0 || !settings.enabled ||
        (isHdr_ && !settings.allowHdr) ||
        origPresent.swapchainCount != 1 || swapchainPosInBatch != 0 ||
        realImageIndex >= swapchainImages_.size()) {
        hasValidPrev_ = false;
        pacer_.reset();
        lastCapAnchorNs_ = 0;
        return passthroughReal(!settings.enabled ? "disabled" : (isHdr_ && !settings.allowHdr ? "hdr_disabled" : "passthrough"));
    }

    if (!ensureEngine(settings, queueFamily)) {
        return passthroughReal("init_failed");
    }

    // 1. Optional clean Source FPS Cap (locks real game cadence e.g. 30->60 or 45->90 on Steam Deck!)
    if (settings.sourceFpsCap >= 20) {
        const uint64_t capPeriodNs = static_cast<uint64_t>(1'000'000'000.0 / static_cast<double>(settings.sourceFpsCap));
        if (lastCapAnchorNs_ > 0 && nowNs < lastCapAnchorNs_ + capPeriodNs) {
            paceUntil(lastCapAnchorNs_ + capPeriodNs, capPeriodNs);
        }
        const uint64_t afterCapNs = steadyNowNs();
        if (lastCapAnchorNs_ == 0 || afterCapNs > lastCapAnchorNs_ + capPeriodNs * 2) {
            lastCapAnchorNs_ = afterCapNs;
        } else {
            lastCapAnchorNs_ += capPeriodNs;
        }
    } else {
        lastCapAnchorNs_ = 0;
    }

    // 2. Ensure previous async batch has finished presenting real(N-1) (already idle ~10ms ago at 30fps!)
    //    Guarantees strict chronological order: gen(N-1) -> real(N-1) -> gen(N) -> real(N)
    //    AND guarantees previous batchFence already signaled before resetting engine descPool_!
    drainPresentThread(false);

    const uint64_t frameStartNs = steadyNowNs();
    FramePlan plan = pacer_.planPresent(frameStartNs, settings);
    plan.genCount = std::min(plan.genCount, maxGenCapacity_);

    if (plan.resetHistory) {
        hasValidPrev_ = false;
        engine_.resetTemporalHistory();
        std::lock_guard<std::mutex> plk(presentMu_);
        lastPresentSentNs_ = 0;
    }

    if (lastSubmittedSyncIdx_ >= 0) {
        VkFence prevFence = syncSlots_[lastSubmittedSyncIdx_].batchFence;
        if (dev_->WaitForFences(dev_->device, 1, &prevFence, VK_TRUE, 250'000'000ULL) != VK_SUCCESS) {
            return passthroughReal("fence_timeout");
        }
    }
    const int curIdx = syncIdx_;
    syncIdx_ = (syncIdx_ + 1) % kSyncSlots;
    FrameSyncSlot& slot = syncSlots_[curIdx];

    if (dev_->WaitForFences(dev_->device, 1, &slot.batchFence, VK_TRUE, 250'000'000ULL) != VK_SUCCESS) {
        return passthroughReal("slot_fence_timeout");
    }
    dev_->ResetFences(dev_->device, 1, &slot.batchFence);
    engine_.beginFrameBatch();

    const uint64_t tSubmitStart = steadyNowNs();
    const bool doGenerate = hasValidPrev_ && (plan.genCount > 0);

    // 3. Record Command Buffer 0: DCC-safe copy realImg -> ringTex_[currSlot] + pyramid (+ estimatePair)
    dev_->ResetCommandBuffer(slot.cmdEstimate, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    dev_->BeginCommandBuffer(slot.cmdEstimate, &bi);

    VkImage realImg = swapchainImages_[realImageIndex];
    PrivateTex& dstRing = ringTex_[currSlot_];

    recordTransition(slot.cmdEstimate, realImg,
        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    recordTransition(slot.cmdEstimate, dstRing.image,
        dstRing.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

    recordBlitOrCopy(slot.cmdEstimate, realImg, swapchainFormat_, dstRing.image, dstRing.format);

    recordTransition(slot.cmdEstimate, realImg,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT);
    recordTransition(slot.cmdEstimate, dstRing.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    dstRing.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    engine_.recordBuildPyramid(slot.cmdEstimate, currSlot_, dstRing.view);
    if (doGenerate) {
        engine_.recordEstimatePair(slot.cmdEstimate, prevSlot_, currSlot_);
    }
    dev_->EndCommandBuffer(slot.cmdEstimate);

    std::vector<VkPipelineStageFlags> waitStages(origPresent.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSemaphore estSigSem = doGenerate ? slot.estDoneSem : slot.realReadySem;
    VkSubmitInfo estSub{};
    estSub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    estSub.waitSemaphoreCount = origPresent.waitSemaphoreCount;
    estSub.pWaitSemaphores = origPresent.pWaitSemaphores;
    estSub.pWaitDstStageMask = waitStages.empty() ? nullptr : waitStages.data();
    estSub.commandBufferCount = 1;
    estSub.pCommandBuffers = &slot.cmdEstimate;
    estSub.signalSemaphoreCount = 1;
    estSub.pSignalSemaphores = &estSigSem;

    {
        std::lock_guard<std::mutex> qlk(*qMu);
        if (dev_->QueueSubmit(queue, 1, &estSub, doGenerate ? VK_NULL_HANDLE : slot.batchFence) != VK_SUCCESS) {
            return passthroughReal("est_submit_failed");
        }
    }

    int deliveredGen = 0;
    uint32_t genIndices[3]{};
    bool acqFailed = false;
    bool realReadySignaled = !doGenerate;

    // 4. Synthesize each generated frame on GPU (with full semaphore chaining)
    if (doGenerate) {
        VkSemaphore prevStageSem = slot.estDoneSem;
        for (int k = 0; k < plan.genCount; ++k) {
            uint32_t genImgIdx = 0;
            const VkResult acq = dev_->AcquireNextImageKHR(
                dev_->device, swapchain_, 60'000'000ULL, slot.acquireSem[k], VK_NULL_HANDLE, &genImgIdx);
            if ((acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) ||
                genImgIdx >= swapchainImages_.size() ||
                genImgIdx == realImageIndex) {
                acqFailed = true;
                break;
            }

            VkCommandBuffer cmd = slot.cmdGen[k];
            dev_->ResetCommandBuffer(cmd, 0);
            dev_->BeginCommandBuffer(cmd, &bi);

            recordTransition(cmd, genOutTex_.image,
                genOutTex_.layout, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
            genOutTex_.layout = VK_IMAGE_LAYOUT_GENERAL;

            engine_.recordSynthesize(
                cmd,
                ringTex_[prevSlot_].view,
                ringTex_[currSlot_].view,
                prevSlot_,
                currSlot_,
                plan.phases[k],
                settings.hudProtect,
                settings.compareMode,
                genOutTex_.view);

            recordTransition(cmd, genOutTex_.image,
                VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            genOutTex_.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

            VkImage genImg = swapchainImages_[genImgIdx];
            recordTransition(cmd, genImg,
                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

            recordBlitOrCopy(cmd, genOutTex_.image, genOutTex_.format, genImg, swapchainFormat_);

            recordTransition(cmd, genImg,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT);

            dev_->EndCommandBuffer(cmd);

            const bool isLastGen = (k == plan.genCount - 1);
            VkSemaphore gWaits[2] = { slot.acquireSem[k], prevStageSem };
            VkPipelineStageFlags gStages[2] = {
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
            };
            VkSemaphore gSignals[2] = {
                slot.genDoneSem[k],
                isLastGen ? slot.realReadySem : slot.genChainSem[k]
            };

            VkSubmitInfo gSub{};
            gSub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            gSub.waitSemaphoreCount = 2;
            gSub.pWaitSemaphores = gWaits;
            gSub.pWaitDstStageMask = gStages;
            gSub.commandBufferCount = 1;
            gSub.pCommandBuffers = &cmd;
            gSub.signalSemaphoreCount = 2;
            gSub.pSignalSemaphores = gSignals;

            VkResult subRes = VK_SUCCESS;
            {
                std::lock_guard<std::mutex> qlk(*qMu);
                subRes = dev_->QueueSubmit(queue, 1, &gSub, isLastGen ? slot.batchFence : VK_NULL_HANDLE);
            }
            if (subRes != VK_SUCCESS) {
                acqFailed = true;
                break;
            }
            if (isLastGen) {
                realReadySignaled = true;
            } else {
                prevStageSem = slot.genChainSem[k];
            }

            genIndices[deliveredGen] = genImgIdx;
            deliveredGen++;
        }

        if (!realReadySignaled) {
            VkPipelineStageFlags bridgeStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            VkSubmitInfo bridgeSub{};
            bridgeSub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            bridgeSub.waitSemaphoreCount = 1;
            bridgeSub.pWaitSemaphores = &prevStageSem;
            bridgeSub.pWaitDstStageMask = &bridgeStage;
            bridgeSub.signalSemaphoreCount = 1;
            bridgeSub.pSignalSemaphores = &slot.realReadySem;
            std::lock_guard<std::mutex> qlk(*qMu);
            dev_->QueueSubmit(queue, 1, &bridgeSub, slot.batchFence);
            realReadySignaled = true;
        }
    }

    // 5. Present:
    //    - If we generated frames, enqueue [gen0..gen(n-1), real] on our Async Present Pacing Thread
    //      so EVERY frame hits its own VBlank evenly spaced (e.g. 16.67ms for 30->60, 11.11ms for 30->90)
    //      WITHOUT stalling the game thread and WITHOUT Gamescope overwriting genImg!
    //    - During warmup / 0-gen passthrough, present realImg directly with zero pacing delay.
    VkResult finalRes = VK_SUCCESS;
    if (deliveredGen > 0) {
        const double maxHz = static_cast<double>(std::clamp(settings.maxRefreshHz, 30, 360));
        const double minSlotNs = (1e9 / maxHz) * 0.96;
        double refIntervalNs = pacer_.emaIntervalNs();
        if (settings.sourceFpsCap >= 20) {
            const double capNs = 1e9 / static_cast<double>(settings.sourceFpsCap);
            refIntervalNs = std::max(refIntervalNs, capNs * 0.98);
        }
        const double naturalSlotNs = refIntervalNs / static_cast<double>(deliveredGen + 1);
        const uint64_t slotIntervalNs = static_cast<uint64_t>(std::clamp(naturalSlotNs, minSlotNs, 45'000'000.0));

        PendingPresentBatch batch{};
        batch.queue = queue;
        batch.queueMu = qMu;
        batch.batchFence = slot.batchFence;
        batch.submitNs = tSubmitStart;
        batch.slotIntervalNs = slotIntervalNs;
        batch.count = deliveredGen + 1;
        for (int k = 0; k < deliveredGen; ++k) {
            batch.imageIndices[k] = genIndices[k];
            batch.waitSems[k] = slot.genDoneSem[k];
        }
        batch.imageIndices[deliveredGen] = realImageIndex;
        batch.waitSems[deliveredGen] = slot.realReadySem;

        {
            std::lock_guard<std::mutex> plk(presentMu_);
            pendingBatch_ = batch;
            hasPendingBatch_ = true;
            if (lastAsyncPresentRes_ == VK_SUBOPTIMAL_KHR) {
                finalRes = VK_SUBOPTIMAL_KHR;
                lastAsyncPresentRes_ = VK_SUCCESS;
            }
        }
        presentCv_.notify_one();

        if (origPresent.pResults) {
            origPresent.pResults[0] = finalRes;
        }
    } else {
        {
            std::lock_guard<std::mutex> plk(presentMu_);
            lastPresentSentNs_ = 0;
        }
        VkPresentInfoKHR realPresent = origPresent;
        realPresent.waitSemaphoreCount = 1;
        realPresent.pWaitSemaphores = &slot.realReadySem;
        std::lock_guard<std::mutex> qlk(*qMu);
        finalRes = dev_->QueuePresentKHR(queue, &realPresent);
    }

    lastSubmittedSyncIdx_ = curIdx;

    // 6. Advance ring slots & temporal prior
    if (doGenerate) {
        engine_.promoteTemporalPrior();
    }
    std::swap(prevSlot_, currSlot_);
    hasValidPrev_ = true;

    updateWindowedFps(
        steadyNowNs(),
        deliveredGen,
        doGenerate ? plan.genCount : 0,
        acqFailed,
        finalRes,
        settings,
        (deliveredGen > 0) ? "generating" : "warmup");

    return finalRes;
}

} // namespace skyfg::layer
