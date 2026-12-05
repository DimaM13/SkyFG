#include "swapchain_ctx.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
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
        outTransfer = 2; // PQ
        outMatrix = 1;   // BT.2020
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
        // Blitting *_SRGB -> RGBA16F converts to exact FP16 linear with zero banding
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

} // namespace

SwapchainContext::SwapchainContext(
    std::shared_ptr<DeviceData> dev,
    VkSwapchainKHR swapchain,
    const VkSwapchainCreateInfoKHR& createInfo,
    bool canExpandPresent)
    : dev_(std::move(dev)),
      swapchain_(swapchain),
      swapchainFormat_(createInfo.imageFormat),
      colorSpace_(createInfo.imageColorSpace),
      width_(createInfo.imageExtent.width),
      height_(createInfo.imageExtent.height),
      canExpandPresent_(canExpandPresent) {
    isHdr_ = isHdrSwapchain(swapchainFormat_, colorSpace_, transferMode_, colorMatrix_);
    formatName_ = formatToString(swapchainFormat_);
}

SwapchainContext::~SwapchainContext() {
    destroy();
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
    if (!dev_ || !dev_->supportsRgba16fStorage || width_ < 160 || height_ < 96) {
        permanentlyDisabled_ = true;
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

    return ensureEngine(initialSettings, queueFamily);
}

bool SwapchainContext::ensureEngine(const SkyFgSettings& settings, uint32_t queueFamily) {
    if (permanentlyDisabled_) return false;
    if (resourcesReady_ && activeFlowScale_ == settings.flowScalePercent && queueFamily_ == queueFamily) {
        return true;
    }

    // Drain any in-flight SkyFG batch before rebuilding resources
    if (batchFence_ != VK_NULL_HANDLE) {
        dev_->WaitForFences(dev_->device, 1, &batchFence_, VK_TRUE, 2'000'000'000ULL);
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

        VkCommandBuffer bufs[4]{};
        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmdPool_;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 4;
        if (dev_->AllocateCommandBuffers(dev_->device, &cbai, bufs) != VK_SUCCESS) {
            permanentlyDisabled_ = true;
            return false;
        }
        cmdEstimate_ = bufs[0];
        cmdGen_[0] = bufs[1];
        cmdGen_[1] = bufs[2];
        cmdGen_[2] = bufs[3];
    }

    if (batchFence_ == VK_NULL_HANDLE) {
        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (dev_->CreateFence(dev_->device, &fci, nullptr, &batchFence_) != VK_SUCCESS) {
            permanentlyDisabled_ = true;
            return false;
        }
    }

    auto makeSem = [&](VkSemaphore& s) -> bool {
        if (s != VK_NULL_HANDLE) return true;
        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        return dev_->CreateSemaphore(dev_->device, &sci, nullptr, &s) == VK_SUCCESS;
    };
    if (!makeSem(copyDoneSem_) ||
        !makeSem(acquireSem_[0]) || !makeSem(acquireSem_[1]) || !makeSem(acquireSem_[2]) ||
        !makeSem(genDoneSem_[0]) || !makeSem(genDoneSem_[1]) || !makeSem(genDoneSem_[2])) {
        permanentlyDisabled_ = true;
        return false;
    }

    // Ring textures: FP16 for HDR & *_SRGB (exact linear conversion, zero banding), UNORM8 for plain SDR
    const VkFormat ringFmt = (isHdr_ || isSrgbFormat(swapchainFormat_))
        ? VK_FORMAT_R16G16B16A16_SFLOAT
        : VK_FORMAT_R8G8B8A8_UNORM;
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
        if (settings.diagnostics) {
            std::fprintf(stderr, "[SkyFG] Engine init failed: %s\n", err.c_str());
        }
        permanentlyDisabled_ = true;
        return false;
    }

    activeFlowScale_ = settings.flowScalePercent;
    hasValidPrev_ = false;
    pacer_.reset();
    resourcesReady_ = true;
    return true;
}

void SwapchainContext::destroy() {
    std::lock_guard<std::mutex> lock(mu_);
    if (!dev_ || dev_->device == VK_NULL_HANDLE) return;

    if (batchFence_ != VK_NULL_HANDLE) {
        dev_->WaitForFences(dev_->device, 1, &batchFence_, VK_TRUE, 2'000'000'000ULL);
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
    killSem(copyDoneSem_);
    for (int i = 0; i < 3; ++i) {
        killSem(acquireSem_[i]);
        killSem(genDoneSem_[i]);
    }
    if (batchFence_ != VK_NULL_HANDLE) {
        dev_->DestroyFence(dev_->device, batchFence_, nullptr);
        batchFence_ = VK_NULL_HANDLE;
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
        (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : srcStage,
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

void SwapchainContext::paceUntil(uint64_t deadlineNs) {
    const uint64_t now = steadyNowNs();
    if (deadlineNs <= now) return;
    // Bound pacing wait to 35 ms so we never stall game responsiveness
    const uint64_t waitNs = std::min<uint64_t>(deadlineNs - now, 35'000'000ULL);
    if (waitNs > 1'200'000ULL) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(waitNs - 500'000ULL));
    }
    while (steadyNowNs() < now + waitNs) {
        std::this_thread::yield();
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

    auto passthroughReal = [&](const char* note) -> VkResult {
        SkyFgLiveStatus st{};
        st.active = false;
        st.hdr = isHdr_;
        st.compareMode = settings.compareMode;
        st.width = static_cast<int>(width_);
        st.height = static_cast<int>(height_);
        st.flowScalePercent = settings.flowScalePercent;
        st.activeMultiplier = 1;
        st.sourceFps = pacer_.sourceFps();
        st.outputFps = st.sourceFps;
        st.gpuMs = emaGpuMs_;
        st.policyName = (settings.policy == PacingPolicy::Adaptive) ? "adaptive" : "fixed";
        st.gpuName = dev_->gpuName;
        st.formatName = formatName_;
        st.stateNote = note;
        store.publishStatus(st, nowNs);
        return dev_->QueuePresentKHR(queue, &origPresent);
    };

    if (permanentlyDisabled_ || !canExpandPresent_ || !settings.enabled ||
        (isHdr_ && !settings.allowHdr) ||
        origPresent.swapchainCount != 1 || swapchainPosInBatch != 0 ||
        realImageIndex >= swapchainImages_.size()) {
        hasValidPrev_ = false;
        pacer_.reset();
        return passthroughReal(!settings.enabled ? "disabled" : (isHdr_ && !settings.allowHdr ? "hdr_disabled" : "passthrough"));
    }

    if (!ensureEngine(settings, queueFamily)) {
        return passthroughReal("init_failed");
    }

    const FramePlan plan = pacer_.planPresent(nowNs, settings);
    if (plan.resetHistory) {
        hasValidPrev_ = false;
        engine_.resetTemporalHistory();
    }

    // Wait for our previous SkyFG batch to finish before reusing descriptor pool & command buffers
    if (dev_->WaitForFences(dev_->device, 1, &batchFence_, VK_TRUE, 250'000'000ULL) != VK_SUCCESS) {
        return passthroughReal("fence_timeout");
    }
    dev_->ResetFences(dev_->device, 1, &batchFence_);
    engine_.beginFrameBatch();

    const uint64_t tWorkStart = steadyNowNs();
    const bool doGenerate = hasValidPrev_ && (plan.genCount > 0);

    // 1. Record Command Buffer 0: copy real swapchain image -> ringTex_[currSlot] + build pyramid (+ estimate pair)
    dev_->ResetCommandBuffer(cmdEstimate_, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    dev_->BeginCommandBuffer(cmdEstimate_, &bi);

    VkImage realImg = swapchainImages_[realImageIndex];
    PrivateTex& dstRing = ringTex_[currSlot_];

    recordTransition(cmdEstimate_, realImg,
        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    recordTransition(cmdEstimate_, dstRing.image,
        dstRing.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

    recordBlitOrCopy(cmdEstimate_, realImg, swapchainFormat_, dstRing.image, dstRing.format);

    recordTransition(cmdEstimate_, realImg,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
    recordTransition(cmdEstimate_, dstRing.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    dstRing.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    engine_.recordBuildPyramid(cmdEstimate_, currSlot_, dstRing.view);
    if (doGenerate) {
        engine_.recordEstimatePair(cmdEstimate_, prevSlot_, currSlot_);
    }
    dev_->EndCommandBuffer(cmdEstimate_);

    // Submit Command Buffer 0 waiting on game's original wait semaphores
    std::vector<VkPipelineStageFlags> waitStages(origPresent.waitSemaphoreCount, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkSubmitInfo estSub{};
    estSub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    estSub.waitSemaphoreCount = origPresent.waitSemaphoreCount;
    estSub.pWaitSemaphores = origPresent.pWaitSemaphores;
    estSub.pWaitDstStageMask = waitStages.empty() ? nullptr : waitStages.data();
    estSub.commandBufferCount = 1;
    estSub.pCommandBuffers = &cmdEstimate_;
    estSub.signalSemaphoreCount = 1;
    estSub.pSignalSemaphores = &copyDoneSem_;

    if (dev_->QueueSubmit(queue, 1, &estSub, doGenerate ? VK_NULL_HANDLE : batchFence_) != VK_SUCCESS) {
        // Fallback: signal fence via wait and pass through cleanly
        return dev_->QueuePresentKHR(queue, &origPresent);
    }

    int deliveredGen = 0;
    VkSemaphore realWaitSem = copyDoneSem_;

    // 2. Synthesize & present each paced intermediate frame BEFORE presenting the real frame
    if (doGenerate) {
        for (int k = 0; k < plan.genCount; ++k) {
            uint32_t genImgIdx = 0;
            const VkResult acq = dev_->AcquireNextImageKHR(
                dev_->device, swapchain_, 50'000'000ULL, acquireSem_[k], VK_NULL_HANDLE, &genImgIdx);
            if ((acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) || genImgIdx >= swapchainImages_.size()) {
                // Swapchain busy or resizing: cleanly finish batch and present real frame!
                break;
            }

            VkCommandBuffer cmd = cmdGen_[k];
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
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

            recordBlitOrCopy(cmd, genOutTex_.image, genOutTex_.format, genImg, swapchainFormat_);

            recordTransition(cmd, genImg,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);

            dev_->EndCommandBuffer(cmd);

            VkSemaphore gWaits[2] = { acquireSem_[k], realWaitSem };
            VkPipelineStageFlags gStages[2] = { VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT };
            const bool isLastGen = (k == plan.genCount - 1);

            VkSubmitInfo gSub{};
            gSub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            gSub.waitSemaphoreCount = (k == 0) ? 2u : 1u;
            gSub.pWaitSemaphores = gWaits;
            gSub.pWaitDstStageMask = gStages;
            gSub.commandBufferCount = 1;
            gSub.pCommandBuffers = &cmd;
            gSub.signalSemaphoreCount = 1;
            gSub.pSignalSemaphores = &genDoneSem_[k];

            if (dev_->QueueSubmit(queue, 1, &gSub, isLastGen ? batchFence_ : VK_NULL_HANDLE) != VK_SUCCESS) {
                break;
            }

            paceUntil(plan.deadlinesNs[k]);

            VkPresentInfoKHR genPresent{};
            genPresent.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            genPresent.waitSemaphoreCount = 1;
            genPresent.pWaitSemaphores = &genDoneSem_[k];
            genPresent.swapchainCount = 1;
            genPresent.pSwapchains = &swapchain_;
            genPresent.pImageIndices = &genImgIdx;
            const VkResult gpRes = dev_->QueuePresentKHR(queue, &genPresent);
            if (gpRes != VK_SUCCESS && gpRes != VK_SUBOPTIMAL_KHR) {
                break;
            }
            deliveredGen++;
        }

        // If we broke out before signaling batchFence_, submit a tiny empty fence signal on the queue
        if (deliveredGen < plan.genCount) {
            VkSubmitInfo fenceSub{};
            fenceSub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            dev_->QueueSubmit(queue, 0, nullptr, batchFence_);
        }
    }

    // 3. Present the real game frame cleanly after generated frames
    if (deliveredGen > 0) {
        paceUntil(plan.deadlinesNs[plan.genCount]);
    }
    VkPresentInfoKHR realPresent = origPresent;
    // Wait on copyDoneSem_ (only if no generated frame already consumed it!)
    VkSemaphore waitForReal = copyDoneSem_;
    if (deliveredGen == 0) {
        realPresent.waitSemaphoreCount = 1;
        realPresent.pWaitSemaphores = &waitForReal;
    } else {
        // copyDoneSem_ was already waited on by gen[0], so realImg copy is guaranteed complete on queue
        realPresent.waitSemaphoreCount = 0;
        realPresent.pWaitSemaphores = nullptr;
    }
    const VkResult finalRes = dev_->QueuePresentKHR(queue, &realPresent);

    // 4. Advance ring slots & temporal prior
    if (doGenerate) {
        engine_.promoteTemporalPrior();
    }
    std::swap(prevSlot_, currSlot_);
    hasValidPrev_ = true;

    const float workMs = static_cast<float>(steadyNowNs() - tWorkStart) / 1e6f;
    emaGpuMs_ = (emaGpuMs_ <= 0.01f) ? workMs : (emaGpuMs_ * 0.85f + workMs * 0.15f);

    SkyFgLiveStatus st{};
    st.active = (deliveredGen > 0);
    st.hdr = isHdr_;
    st.compareMode = settings.compareMode;
    st.width = static_cast<int>(width_);
    st.height = static_cast<int>(height_);
    st.flowScalePercent = settings.flowScalePercent;
    st.activeMultiplier = deliveredGen + 1;
    st.sourceFps = plan.estimatedSourceFps;
    st.outputFps = plan.estimatedSourceFps * static_cast<float>(deliveredGen + 1);
    st.gpuMs = emaGpuMs_;
    st.policyName = (settings.policy == PacingPolicy::Adaptive) ? "adaptive" : "fixed";
    st.gpuName = dev_->gpuName;
    st.formatName = formatName_;
    st.stateNote = (deliveredGen > 0) ? "generating" : "warmup";
    store.publishStatus(st, nowNs);

    return finalRes;
}

} // namespace skyfg::layer
