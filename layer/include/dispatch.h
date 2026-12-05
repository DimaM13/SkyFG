#pragma once

#include "skyfg_config.h"
#include "skyfg_engine.h"

#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <vulkan/vulkan.h>

namespace skyfg::layer {

inline void* dispatchKey(const void* handle) {
    return handle ? *reinterpret_cast<void* const*>(handle) : nullptr;
}

struct InstanceData {
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkGetInstanceProcAddr nextGipa = nullptr;
    PFN_vkDestroyInstance DestroyInstance = nullptr;
    PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices = nullptr;
    PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR GetPhysicalDeviceSurfaceCapabilitiesKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR GetPhysicalDeviceSurfacePresentModesKHR = nullptr;
};

struct QueueInfo {
    VkDevice device = VK_NULL_HANDLE;
    uint32_t familyIndex = 0;
    uint32_t queueIndex = 0;
};

struct DeviceData {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    std::shared_ptr<InstanceData> instanceData;
    std::string gpuName;
    bool supportsRgba16fStorage = false;
    uint32_t defaultGraphicsFamily = 0;

    PFN_vkGetDeviceProcAddr nextGdpa = nullptr;
    PFN_vkDestroyDevice DestroyDevice = nullptr;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
    PFN_vkGetDeviceQueue GetDeviceQueue = nullptr;
    PFN_vkGetDeviceQueue2 GetDeviceQueue2 = nullptr;

    // WSI
    PFN_vkCreateSwapchainKHR CreateSwapchainKHR = nullptr;
    PFN_vkDestroySwapchainKHR DestroySwapchainKHR = nullptr;
    PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR = nullptr;
    PFN_vkAcquireNextImageKHR AcquireNextImageKHR = nullptr;
    PFN_vkAcquireNextImage2KHR AcquireNextImage2KHR = nullptr;
    PFN_vkQueuePresentKHR QueuePresentKHR = nullptr;

    // Sync & command recording
    PFN_vkCreateCommandPool CreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
    PFN_vkResetCommandBuffer ResetCommandBuffer = nullptr;
    PFN_vkQueueSubmit QueueSubmit = nullptr;
    PFN_vkCreateSemaphore CreateSemaphore = nullptr;
    PFN_vkDestroySemaphore DestroySemaphore = nullptr;
    PFN_vkCreateFence CreateFence = nullptr;
    PFN_vkDestroyFence DestroyFence = nullptr;
    PFN_vkWaitForFences WaitForFences = nullptr;
    PFN_vkResetFences ResetFences = nullptr;
    PFN_vkCmdCopyImage CmdCopyImage = nullptr;
    PFN_vkCmdBlitImage CmdBlitImage = nullptr;

    // Compute dispatch subset passed into SkyFgEngine
    VkDispatch engineVk{};
};

class SwapchainContext;

class LayerRegistry {
public:
    static LayerRegistry& get() {
        static LayerRegistry reg;
        return reg;
    }

    void addInstance(VkInstance inst, std::shared_ptr<InstanceData> data) {
        std::unique_lock lock(mu_);
        instances_[dispatchKey(inst)] = std::move(data);
    }

    std::shared_ptr<InstanceData> findInstance(const void* handle) {
        if (!handle) return nullptr;
        std::shared_lock lock(mu_);
        auto it = instances_.find(dispatchKey(handle));
        return (it != instances_.end()) ? it->second : nullptr;
    }

    void removeInstance(VkInstance inst) {
        if (!inst) return;
        std::unique_lock lock(mu_);
        instances_.erase(dispatchKey(inst));
    }

    void addDevice(VkDevice dev, std::shared_ptr<DeviceData> data) {
        std::unique_lock lock(mu_);
        devices_[dispatchKey(dev)] = std::move(data);
    }

    std::shared_ptr<DeviceData> findDevice(const void* handle) {
        if (!handle) return nullptr;
        std::shared_lock lock(mu_);
        auto it = devices_.find(dispatchKey(handle));
        return (it != devices_.end()) ? it->second : nullptr;
    }

    void removeDevice(VkDevice dev) {
        if (!dev) return;
        std::unique_lock lock(mu_);
        devices_.erase(dispatchKey(dev));
    }

    void trackQueue(VkQueue q, VkDevice dev, uint32_t family, uint32_t idx) {
        std::unique_lock lock(mu_);
        queues_[q] = QueueInfo{ dev, family, idx };
    }

    bool findQueue(VkQueue q, QueueInfo& out) {
        std::shared_lock lock(mu_);
        auto it = queues_.find(q);
        if (it == queues_.end()) return false;
        out = it->second;
        return true;
    }

    void untrackQueuesForDevice(VkDevice dev) {
        std::unique_lock lock(mu_);
        for (auto it = queues_.begin(); it != queues_.end();) {
            if (it->second.device == dev) it = queues_.erase(it);
            else ++it;
        }
    }

    void addSwapchain(VkSwapchainKHR sc, std::shared_ptr<SwapchainContext> ctx) {
        std::unique_lock lock(mu_);
        swapchains_[sc] = std::move(ctx);
    }

    std::shared_ptr<SwapchainContext> findSwapchain(VkSwapchainKHR sc) {
        std::shared_lock lock(mu_);
        auto it = swapchains_.find(sc);
        return (it != swapchains_.end()) ? it->second : nullptr;
    }

    std::shared_ptr<SwapchainContext> takeSwapchain(VkSwapchainKHR sc) {
        std::unique_lock lock(mu_);
        auto it = swapchains_.find(sc);
        if (it == swapchains_.end()) return nullptr;
        auto ctx = std::move(it->second);
        swapchains_.erase(it);
        return ctx;
    }

    ConfigStore& configStore() { return configStore_; }

private:
    std::shared_mutex mu_;
    std::unordered_map<void*, std::shared_ptr<InstanceData>> instances_;
    std::unordered_map<void*, std::shared_ptr<DeviceData>> devices_;
    std::unordered_map<VkQueue, QueueInfo> queues_;
    std::unordered_map<VkSwapchainKHR, std::shared_ptr<SwapchainContext>> swapchains_;
    ConfigStore configStore_;
};

} // namespace skyfg::layer
