#include "dispatch.h"
#include "swapchain_ctx.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#ifdef _WIN32
#define SKYFG_LAYER_EXPORT __declspec(dllexport)
#else
#define SKYFG_LAYER_EXPORT __attribute__((visibility("default")))
#endif

namespace skyfg::layer {

namespace {

VkLayerInstanceCreateInfo* findInstanceLayerLink(const VkInstanceCreateInfo* pCreateInfo) {
    auto* chain = reinterpret_cast<VkLayerInstanceCreateInfo*>(const_cast<void*>(pCreateInfo->pNext));
    while (chain) {
        if (chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
            chain->function == VK_LAYER_LINK_INFO) {
            return chain;
        }
        chain = reinterpret_cast<VkLayerInstanceCreateInfo*>(const_cast<void*>(chain->pNext));
    }
    return nullptr;
}

VkLayerDeviceCreateInfo* findDeviceLayerLink(const VkDeviceCreateInfo* pCreateInfo) {
    auto* chain = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(pCreateInfo->pNext));
    while (chain) {
        if (chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
            chain->function == VK_LAYER_LINK_INFO) {
            return chain;
        }
        chain = reinterpret_cast<VkLayerDeviceCreateInfo*>(const_cast<void*>(chain->pNext));
    }
    return nullptr;
}

template <typename Fn>
void loadInstFn(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, const char* name, Fn& out) {
    out = reinterpret_cast<Fn>(gipa(inst, name));
}

template <typename Fn>
void loadDevFn(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev, const char* name, Fn& out) {
    out = reinterpret_cast<Fn>(gdpa(dev, name));
}

VKAPI_ATTR VkResult VKAPI_CALL hook_CreateInstance(
    const VkInstanceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkInstance* pInstance) {
    VkLayerInstanceCreateInfo* linkInfo = findInstanceLayerLink(pCreateInfo);
    if (!linkInfo || !linkInfo->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr nextGipa = linkInfo->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    linkInfo->u.pLayerInfo = linkInfo->u.pLayerInfo->pNext;

    auto createInst = reinterpret_cast<PFN_vkCreateInstance>(nextGipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!createInst) return VK_ERROR_INITIALIZATION_FAILED;

    const VkResult res = createInst(pCreateInfo, pAllocator, pInstance);
    if (res != VK_SUCCESS) return res;

    auto data = std::make_shared<InstanceData>();
    data->instance = *pInstance;
    data->nextGipa = nextGipa;
    loadInstFn(nextGipa, *pInstance, "vkDestroyInstance", data->DestroyInstance);
    loadInstFn(nextGipa, *pInstance, "vkEnumeratePhysicalDevices", data->EnumeratePhysicalDevices);
    loadInstFn(nextGipa, *pInstance, "vkGetPhysicalDeviceProperties", data->GetPhysicalDeviceProperties);
    loadInstFn(nextGipa, *pInstance, "vkGetPhysicalDeviceMemoryProperties", data->GetPhysicalDeviceMemoryProperties);
    loadInstFn(nextGipa, *pInstance, "vkGetPhysicalDeviceFormatProperties", data->GetPhysicalDeviceFormatProperties);
    loadInstFn(nextGipa, *pInstance, "vkGetPhysicalDeviceQueueFamilyProperties", data->GetPhysicalDeviceQueueFamilyProperties);
    loadInstFn(nextGipa, *pInstance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", data->GetPhysicalDeviceSurfaceCapabilitiesKHR);
    loadInstFn(nextGipa, *pInstance, "vkGetPhysicalDeviceSurfacePresentModesKHR", data->GetPhysicalDeviceSurfacePresentModesKHR);

    LayerRegistry::get().addInstance(*pInstance, std::move(data));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL hook_DestroyInstance(
    VkInstance instance,
    const VkAllocationCallbacks* pAllocator) {
    if (instance == VK_NULL_HANDLE) return;
    auto data = LayerRegistry::get().findInstance(instance);
    LayerRegistry::get().removeInstance(instance);
    if (data && data->DestroyInstance) {
        data->DestroyInstance(instance, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_CreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDevice* pDevice) {
    VkLayerDeviceCreateInfo* linkInfo = findDeviceLayerLink(pCreateInfo);
    if (!linkInfo || !linkInfo->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr nextGipa = linkInfo->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr nextGdpa = linkInfo->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    linkInfo->u.pLayerInfo = linkInfo->u.pLayerInfo->pNext;

    auto createDev = reinterpret_cast<PFN_vkCreateDevice>(nextGipa(VK_NULL_HANDLE, "vkCreateDevice"));
    if (!createDev) return VK_ERROR_INITIALIZATION_FAILED;

    const VkResult res = createDev(physicalDevice, pCreateInfo, pAllocator, pDevice);
    if (res != VK_SUCCESS) return res;

    auto instData = LayerRegistry::get().findInstance(physicalDevice);
    auto devData = std::make_shared<DeviceData>();
    devData->device = *pDevice;
    devData->physicalDevice = physicalDevice;
    devData->instanceData = instData;
    devData->nextGdpa = nextGdpa;

    if (instData) {
        if (instData->GetPhysicalDeviceProperties) {
            VkPhysicalDeviceProperties props{};
            instData->GetPhysicalDeviceProperties(physicalDevice, &props);
            devData->gpuName = props.deviceName;
        }
        if (instData->GetPhysicalDeviceFormatProperties) {
            VkFormatProperties fp{};
            instData->GetPhysicalDeviceFormatProperties(physicalDevice, VK_FORMAT_R16G16B16A16_SFLOAT, &fp);
            devData->supportsRgba16fStorage =
                (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0 &&
                (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        }
        devData->engineVk.getPhysicalDeviceMemoryProperties = instData->GetPhysicalDeviceMemoryProperties;
    }

    if (pCreateInfo && pCreateInfo->queueCreateInfoCount > 0 && pCreateInfo->pQueueCreateInfos) {
        devData->defaultGraphicsFamily = pCreateInfo->pQueueCreateInfos[0].queueFamilyIndex;
    }

    VkDevice d = *pDevice;
    loadDevFn(nextGdpa, d, "vkDestroyDevice", devData->DestroyDevice);
    loadDevFn(nextGdpa, d, "vkDeviceWaitIdle", devData->DeviceWaitIdle);
    loadDevFn(nextGdpa, d, "vkGetDeviceQueue", devData->GetDeviceQueue);
    loadDevFn(nextGdpa, d, "vkGetDeviceQueue2", devData->GetDeviceQueue2);
    loadDevFn(nextGdpa, d, "vkCreateSwapchainKHR", devData->CreateSwapchainKHR);
    loadDevFn(nextGdpa, d, "vkDestroySwapchainKHR", devData->DestroySwapchainKHR);
    loadDevFn(nextGdpa, d, "vkGetSwapchainImagesKHR", devData->GetSwapchainImagesKHR);
    loadDevFn(nextGdpa, d, "vkAcquireNextImageKHR", devData->AcquireNextImageKHR);
    loadDevFn(nextGdpa, d, "vkAcquireNextImage2KHR", devData->AcquireNextImage2KHR);
    loadDevFn(nextGdpa, d, "vkQueuePresentKHR", devData->QueuePresentKHR);
    loadDevFn(nextGdpa, d, "vkCreateCommandPool", devData->CreateCommandPool);
    loadDevFn(nextGdpa, d, "vkDestroyCommandPool", devData->DestroyCommandPool);
    loadDevFn(nextGdpa, d, "vkAllocateCommandBuffers", devData->AllocateCommandBuffers);
    loadDevFn(nextGdpa, d, "vkBeginCommandBuffer", devData->BeginCommandBuffer);
    loadDevFn(nextGdpa, d, "vkEndCommandBuffer", devData->EndCommandBuffer);
    loadDevFn(nextGdpa, d, "vkResetCommandBuffer", devData->ResetCommandBuffer);
    loadDevFn(nextGdpa, d, "vkQueueSubmit", devData->QueueSubmit);
    loadDevFn(nextGdpa, d, "vkQueueSubmit2", devData->QueueSubmit2);
    loadDevFn(nextGdpa, d, "vkQueueSubmit2KHR", devData->QueueSubmit2KHR);
    loadDevFn(nextGdpa, d, "vkQueueWaitIdle", devData->QueueWaitIdle);
    loadDevFn(nextGdpa, d, "vkQueueBindSparse", devData->QueueBindSparse);
    loadDevFn(nextGdpa, d, "vkCreateSemaphore", devData->CreateSemaphore);
    loadDevFn(nextGdpa, d, "vkDestroySemaphore", devData->DestroySemaphore);
    loadDevFn(nextGdpa, d, "vkCreateFence", devData->CreateFence);
    loadDevFn(nextGdpa, d, "vkDestroyFence", devData->DestroyFence);
    loadDevFn(nextGdpa, d, "vkWaitForFences", devData->WaitForFences);
    loadDevFn(nextGdpa, d, "vkResetFences", devData->ResetFences);
    loadDevFn(nextGdpa, d, "vkCmdCopyImage", devData->CmdCopyImage);
    loadDevFn(nextGdpa, d, "vkCmdBlitImage", devData->CmdBlitImage);

    // Populate SkyFgEngine dispatch subset
    auto& e = devData->engineVk;
    loadDevFn(nextGdpa, d, "vkCreateImage", e.createImage);
    loadDevFn(nextGdpa, d, "vkDestroyImage", e.destroyImage);
    loadDevFn(nextGdpa, d, "vkGetImageMemoryRequirements", e.getImageMemoryRequirements);
    loadDevFn(nextGdpa, d, "vkBindImageMemory", e.bindImageMemory);
    loadDevFn(nextGdpa, d, "vkCreateImageView", e.createImageView);
    loadDevFn(nextGdpa, d, "vkDestroyImageView", e.destroyImageView);
    loadDevFn(nextGdpa, d, "vkCreateBuffer", e.createBuffer);
    loadDevFn(nextGdpa, d, "vkDestroyBuffer", e.destroyBuffer);
    loadDevFn(nextGdpa, d, "vkGetBufferMemoryRequirements", e.getBufferMemoryRequirements);
    loadDevFn(nextGdpa, d, "vkBindBufferMemory", e.bindBufferMemory);
    loadDevFn(nextGdpa, d, "vkAllocateMemory", e.allocateMemory);
    loadDevFn(nextGdpa, d, "vkFreeMemory", e.freeMemory);
    loadDevFn(nextGdpa, d, "vkCreateSampler", e.createSampler);
    loadDevFn(nextGdpa, d, "vkDestroySampler", e.destroySampler);
    loadDevFn(nextGdpa, d, "vkCreateShaderModule", e.createShaderModule);
    loadDevFn(nextGdpa, d, "vkDestroyShaderModule", e.destroyShaderModule);
    loadDevFn(nextGdpa, d, "vkCreateDescriptorSetLayout", e.createDescriptorSetLayout);
    loadDevFn(nextGdpa, d, "vkDestroyDescriptorSetLayout", e.destroyDescriptorSetLayout);
    loadDevFn(nextGdpa, d, "vkCreatePipelineLayout", e.createPipelineLayout);
    loadDevFn(nextGdpa, d, "vkDestroyPipelineLayout", e.destroyPipelineLayout);
    loadDevFn(nextGdpa, d, "vkCreateComputePipelines", e.createComputePipelines);
    loadDevFn(nextGdpa, d, "vkDestroyPipeline", e.destroyPipeline);
    loadDevFn(nextGdpa, d, "vkCreateDescriptorPool", e.createDescriptorPool);
    loadDevFn(nextGdpa, d, "vkDestroyDescriptorPool", e.destroyDescriptorPool);
    loadDevFn(nextGdpa, d, "vkResetDescriptorPool", e.resetDescriptorPool);
    loadDevFn(nextGdpa, d, "vkAllocateDescriptorSets", e.allocateDescriptorSets);
    loadDevFn(nextGdpa, d, "vkUpdateDescriptorSets", e.updateDescriptorSets);
    loadDevFn(nextGdpa, d, "vkCmdBindPipeline", e.cmdBindPipeline);
    loadDevFn(nextGdpa, d, "vkCmdBindDescriptorSets", e.cmdBindDescriptorSets);
    loadDevFn(nextGdpa, d, "vkCmdPushConstants", e.cmdPushConstants);
    loadDevFn(nextGdpa, d, "vkCmdDispatch", e.cmdDispatch);
    loadDevFn(nextGdpa, d, "vkCmdPipelineBarrier", e.cmdPipelineBarrier);
    loadDevFn(nextGdpa, d, "vkCmdClearColorImage", e.cmdClearColorImage);
    loadDevFn(nextGdpa, d, "vkCmdFillBuffer", e.cmdFillBuffer);

    LayerRegistry::get().addDevice(d, std::move(devData));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL hook_DestroyDevice(
    VkDevice device,
    const VkAllocationCallbacks* pAllocator) {
    if (device == VK_NULL_HANDLE) return;
    // Drain & destroy any lingering swapchain contexts before destroying the VkDevice
    for (auto& ctx : LayerRegistry::get().swapchainsForDevice(device)) {
        ctx->destroy();
    }
    auto devData = LayerRegistry::get().findDevice(device);
    LayerRegistry::get().untrackQueuesForDevice(device);
    LayerRegistry::get().removeDevice(device);
    if (devData && devData->DestroyDevice) {
        devData->DestroyDevice(device, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_DeviceWaitIdle(VkDevice device) {
    for (auto& ctx : LayerRegistry::get().swapchainsForDevice(device)) {
        ctx->drainPresentThread(true);
    }
    auto devData = LayerRegistry::get().findDevice(device);
    if (!devData || !devData->DeviceWaitIdle) return VK_ERROR_DEVICE_LOST;
    return devData->DeviceWaitIdle(device);
}

VKAPI_ATTR void VKAPI_CALL hook_GetDeviceQueue(
    VkDevice device,
    uint32_t queueFamilyIndex,
    uint32_t queueIndex,
    VkQueue* pQueue) {
    auto devData = LayerRegistry::get().findDevice(device);
    if (!devData || !devData->GetDeviceQueue) return;
    devData->GetDeviceQueue(device, queueFamilyIndex, queueIndex, pQueue);
    if (pQueue && *pQueue != VK_NULL_HANDLE) {
        LayerRegistry::get().trackQueue(*pQueue, device, queueFamilyIndex, queueIndex);
    }
}

VKAPI_ATTR void VKAPI_CALL hook_GetDeviceQueue2(
    VkDevice device,
    const VkDeviceQueueInfo2* pQueueInfo,
    VkQueue* pQueue) {
    auto devData = LayerRegistry::get().findDevice(device);
    if (!devData || !devData->GetDeviceQueue2) return;
    devData->GetDeviceQueue2(device, pQueueInfo, pQueue);
    if (pQueue && *pQueue != VK_NULL_HANDLE && pQueueInfo) {
        LayerRegistry::get().trackQueue(*pQueue, device, pQueueInfo->queueFamilyIndex, pQueueInfo->queueIndex);
    }
}

// Per-VkQueue external-synchronization wrappers so SkyFG's async present pacing thread
// NEVER races with game vkQueueSubmit / vkQueueWaitIdle / vkQueueBindSparse calls!
VKAPI_ATTR VkResult VKAPI_CALL hook_QueueSubmit(
    VkQueue queue,
    uint32_t submitCount,
    const VkSubmitInfo* pSubmits,
    VkFence fence) {
    auto devData = LayerRegistry::get().findDevice(queue);
    if (!devData || !devData->QueueSubmit) return VK_ERROR_DEVICE_LOST;
    auto qMu = LayerRegistry::get().queueMutex(queue);
    std::lock_guard<std::mutex> lk(*qMu);
    return devData->QueueSubmit(queue, submitCount, pSubmits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_QueueSubmit2(
    VkQueue queue,
    uint32_t submitCount,
    const VkSubmitInfo2* pSubmits,
    VkFence fence) {
    auto devData = LayerRegistry::get().findDevice(queue);
    if (!devData || !devData->QueueSubmit2) return VK_ERROR_DEVICE_LOST;
    auto qMu = LayerRegistry::get().queueMutex(queue);
    std::lock_guard<std::mutex> lk(*qMu);
    return devData->QueueSubmit2(queue, submitCount, pSubmits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_QueueSubmit2KHR(
    VkQueue queue,
    uint32_t submitCount,
    const VkSubmitInfo2KHR* pSubmits,
    VkFence fence) {
    auto devData = LayerRegistry::get().findDevice(queue);
    if (!devData || !devData->QueueSubmit2KHR) return VK_ERROR_DEVICE_LOST;
    auto qMu = LayerRegistry::get().queueMutex(queue);
    std::lock_guard<std::mutex> lk(*qMu);
    return devData->QueueSubmit2KHR(queue, submitCount, pSubmits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_QueueWaitIdle(VkQueue queue) {
    auto devData = LayerRegistry::get().findDevice(queue);
    if (!devData || !devData->QueueWaitIdle) return VK_ERROR_DEVICE_LOST;
    auto qMu = LayerRegistry::get().queueMutex(queue);
    std::lock_guard<std::mutex> lk(*qMu);
    return devData->QueueWaitIdle(queue);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_QueueBindSparse(
    VkQueue queue,
    uint32_t bindInfoCount,
    const VkBindSparseInfo* pBindInfo,
    VkFence fence) {
    auto devData = LayerRegistry::get().findDevice(queue);
    if (!devData || !devData->QueueBindSparse) return VK_ERROR_DEVICE_LOST;
    auto qMu = LayerRegistry::get().queueMutex(queue);
    std::lock_guard<std::mutex> lk(*qMu);
    return devData->QueueBindSparse(queue, bindInfoCount, pBindInfo, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_CreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain) {
    auto devData = LayerRegistry::get().findDevice(device);
    if (!devData || !devData->CreateSwapchainKHR) return VK_ERROR_INITIALIZATION_FAILED;

    // Drain any old swapchain being replaced before creating the new swapchain
    if (pCreateInfo && pCreateInfo->oldSwapchain != VK_NULL_HANDLE) {
        if (auto oldCtx = LayerRegistry::get().findSwapchain(pCreateInfo->oldSwapchain)) {
            oldCtx->drainPresentThread(true);
        }
    }

    VkSwapchainCreateInfoKHR modInfo = *pCreateInfo;
    bool canExpand = false;
    const SkyFgSettings settings = LayerRegistry::get().configStore().reloadNow();

    if (devData->instanceData && devData->instanceData->GetPhysicalDeviceSurfaceCapabilitiesKHR) {
        VkSurfaceCapabilitiesKHR caps{};
        if (devData->instanceData->GetPhysicalDeviceSurfaceCapabilitiesKHR(
                devData->physicalDevice, pCreateInfo->surface, &caps) == VK_SUCCESS) {
            const VkImageUsageFlags needUsage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            if ((caps.supportedUsageFlags & needUsage) == needUsage) {
                modInfo.imageUsage |= needUsage;
                uint32_t targetCount = pCreateInfo->minImageCount + 3u;
                if (caps.maxImageCount > 0) {
                    targetCount = std::min(targetCount, caps.maxImageCount);
                }
                if (targetCount >= pCreateInfo->minImageCount + 1u) {
                    modInfo.minImageCount = targetCount;
                    canExpand = true;
                }
            }
        }
    }

    // Prefer FIFO in Auto/Fifo mode for tear-free presentation; our async pacing thread
    // ensures generated & real frames are spaced evenly across consecutive VBlanks.
    const VkPresentModeKHR origPresentMode = pCreateInfo->presentMode;
    if (devData->instanceData && devData->instanceData->GetPhysicalDeviceSurfacePresentModesKHR) {
        uint32_t pmCount = 0;
        if (devData->instanceData->GetPhysicalDeviceSurfacePresentModesKHR(
                devData->physicalDevice, pCreateInfo->surface, &pmCount, nullptr) == VK_SUCCESS && pmCount > 0) {
            std::vector<VkPresentModeKHR> modes(pmCount);
            devData->instanceData->GetPhysicalDeviceSurfacePresentModesKHR(
                devData->physicalDevice, pCreateInfo->surface, &pmCount, modes.data());
            VkPresentModeKHR want = VK_PRESENT_MODE_FIFO_KHR;
            if (settings.presentMode == PresentModePref::Mailbox) want = VK_PRESENT_MODE_MAILBOX_KHR;
            else if (settings.presentMode == PresentModePref::Immediate) want = VK_PRESENT_MODE_IMMEDIATE_KHR;
            if (std::find(modes.begin(), modes.end(), want) != modes.end()) {
                modInfo.presentMode = want;
            }
        }
    }

    const VkResult res = devData->CreateSwapchainKHR(device, &modInfo, pAllocator, pSwapchain);
    if (res != VK_SUCCESS) {
        return devData->CreateSwapchainKHR(device, pCreateInfo, pAllocator, pSwapchain);
    }

    auto ctx = std::make_shared<SwapchainContext>(
        devData, *pSwapchain, modInfo, origPresentMode, pCreateInfo->minImageCount, canExpand);
    ctx->init(settings, devData->defaultGraphicsFamily);
    LayerRegistry::get().addSwapchain(*pSwapchain, device, std::move(ctx));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL hook_DestroySwapchainKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* pAllocator) {
    auto devData = LayerRegistry::get().findDevice(device);
    if (auto ctx = LayerRegistry::get().takeSwapchain(swapchain)) {
        ctx->destroy();
    }
    if (devData && devData->DestroySwapchainKHR) {
        devData->DestroySwapchainKHR(device, swapchain, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_QueuePresentKHR(
    VkQueue queue,
    const VkPresentInfoKHR* pPresentInfo) {
    if (!pPresentInfo || pPresentInfo->swapchainCount == 0) {
        auto devData = LayerRegistry::get().findDevice(queue);
        if (!devData || !devData->QueuePresentKHR) return VK_SUCCESS;
        auto qMu = LayerRegistry::get().queueMutex(queue);
        std::lock_guard<std::mutex> lk(*qMu);
        return devData->QueuePresentKHR(queue, pPresentInfo);
    }

    QueueInfo qi{};
    auto devData = LayerRegistry::get().findDevice(queue);
    uint32_t qFamily = devData ? devData->defaultGraphicsFamily : 0;
    if (LayerRegistry::get().findQueue(queue, qi)) {
        qFamily = qi.familyIndex;
    }

    if (pPresentInfo->swapchainCount == 1) {
        if (auto ctx = LayerRegistry::get().findSwapchain(pPresentInfo->pSwapchains[0])) {
            return ctx->onQueuePresent(queue, qFamily, pPresentInfo->pImageIndices[0], *pPresentInfo, 0);
        }
    }

    if (!devData || !devData->QueuePresentKHR) return VK_ERROR_DEVICE_LOST;
    auto qMu = LayerRegistry::get().queueMutex(queue);
    std::lock_guard<std::mutex> lk(*qMu);
    return devData->QueuePresentKHR(queue, pPresentInfo);
}

} // namespace

} // namespace skyfg::layer

extern "C" {

SKYFG_LAYER_EXPORT const char* skyfg_layer_version() {
    return SKYFG_VERSION_STR;
}

SKYFG_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(
    VkDevice device,
    const char* pName) {
    if (!pName) return nullptr;
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    if (std::strcmp(pName, "vkDestroyDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_DestroyDevice);
    if (std::strcmp(pName, "vkDeviceWaitIdle") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_DeviceWaitIdle);
    if (std::strcmp(pName, "vkGetDeviceQueue") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_GetDeviceQueue);
    if (std::strcmp(pName, "vkGetDeviceQueue2") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_GetDeviceQueue2);
    if (std::strcmp(pName, "vkQueueSubmit") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueueSubmit);
    if (std::strcmp(pName, "vkQueueWaitIdle") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueueWaitIdle);
    if (std::strcmp(pName, "vkQueueBindSparse") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueueBindSparse);
    if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_CreateSwapchainKHR);
    if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_DestroySwapchainKHR);
    if (std::strcmp(pName, "vkQueuePresentKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueuePresentKHR);

    auto devData = skyfg::layer::LayerRegistry::get().findDevice(device);
    if (devData) {
        if (std::strcmp(pName, "vkQueueSubmit2") == 0 && devData->QueueSubmit2) {
            return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueueSubmit2);
        }
        if (std::strcmp(pName, "vkQueueSubmit2KHR") == 0 && devData->QueueSubmit2KHR) {
            return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueueSubmit2KHR);
        }
        if (devData->nextGdpa) {
            return devData->nextGdpa(device, pName);
        }
    }
    return nullptr;
}

SKYFG_LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(
    VkInstance instance,
    const char* pName) {
    if (!pName) return nullptr;
    if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(vkGetInstanceProcAddr);
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    if (std::strcmp(pName, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_CreateInstance);
    if (std::strcmp(pName, "vkDestroyInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_DestroyInstance);
    if (std::strcmp(pName, "vkCreateDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_CreateDevice);
    if (std::strcmp(pName, "vkDestroyDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_DestroyDevice);
    if (std::strcmp(pName, "vkDeviceWaitIdle") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_DeviceWaitIdle);
    if (std::strcmp(pName, "vkGetDeviceQueue") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_GetDeviceQueue);
    if (std::strcmp(pName, "vkGetDeviceQueue2") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_GetDeviceQueue2);
    if (std::strcmp(pName, "vkQueueSubmit") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueueSubmit);
    if (std::strcmp(pName, "vkQueueWaitIdle") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueueWaitIdle);
    if (std::strcmp(pName, "vkQueueBindSparse") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueueBindSparse);
    if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_CreateSwapchainKHR);
    if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_DestroySwapchainKHR);
    if (std::strcmp(pName, "vkQueuePresentKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(skyfg::layer::hook_QueuePresentKHR);

    auto instData = skyfg::layer::LayerRegistry::get().findInstance(instance);
    if (instData && instData->nextGipa) {
        return instData->nextGipa(instance, pName);
    }
    return nullptr;
}

SKYFG_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(
    VkNegotiateLayerInterface* pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion > 2) {
        pVersionStruct->loaderLayerInterfaceVersion = 2;
    }
    pVersionStruct->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
    pVersionStruct->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}

} // extern "C"
