/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * skyframe-fg-host — Native SkyFrame Fluid Cinema Frame Generation Host
 * implementing MAKO Renderer v5.5.0's mako-fg-host IPC protocol (hostProtocol = 3).
 *
 * Runs our Vulkan 1.2 SkyFrame Fluid Cinema v2.0.2 optical-flow + Visibility
 * Z-Buffer Splat + Edge-Aware Bilinear + Universal Anti-Ghosting HUD/Crosshair/Weapon
 * Protection engine directly on MAKO's external Vulkan opaque-FD images and shared
 * timeline semaphore!
 *
 * Transport / Renderer base: MAKO v5.5.0 (GPL-3.0-or-later, Eugenio Segala & contributors).
 */

#include "skyfg_engine.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

// ==================== MAKO v5.5.0 mako_fg_protocol.hpp (protocol v3) ====================
constexpr uint32_t kHostProtocol = 3;
constexpr size_t kMaxOutputs = 32;
constexpr int kHostDescriptor = 3;

enum Op : uint32_t {
    OpHello = 1,
    OpDevices = 2,
    OpSupports = 3,
    OpOpen = 4,
    OpSchedule = 5,
    OpReady = 6,
    OpEnableProfiling = 7,
    OpReadProfile = 8,
};

struct alignas(8) Request {
    uint32_t op, count;
    uint64_t timeout;
    int32_t device, encoding, period;
    uint32_t half, width, height;
    float flow, times[kMaxOutputs], interval;
};

struct Reply {
    int32_t failed;
    uint32_t first, second;
    char text[4084];
};

struct GpuInfo {
    int32_t index;
    uint32_t vendor, id;
    char pci[32], name[256];
    uint8_t driverUuid[16], deviceUuid[16];
};

struct alignas(8) ProfileData {
    double previousWait, submit, input, analysis, span;
    double synthesis[kMaxOutputs], output[kMaxOutputs], generated[kMaxOutputs];
    uint32_t validBits, synthesisCount, outputCount, generatedCount;
    float period;
};

static_assert(sizeof(Request) == 176 && sizeof(ProfileData) == 832);
constexpr size_t kReplyHeader = offsetof(Reply, text);

// ==================== Lightweight Logger (~/.cache/skyfg/skyframe-host.log) ====================
std::mutex g_logMu;
bool g_logOpened = false;
std::string g_logPath;

void hostLog(const std::string& msg) {
    std::lock_guard<std::mutex> lk(g_logMu);
    if (!g_logOpened) {
        const char* xdg = std::getenv("XDG_CACHE_HOME");
        const char* home = std::getenv("HOME");
        std::string dir;
        if (xdg && xdg[0]) dir = std::string(xdg) + "/skyfg";
        else if (home && home[0]) dir = std::string(home) + "/.cache/skyfg";
        if (!dir.empty()) {
            mkdir(dir.c_str(), 0755);
            g_logPath = dir + "/skyframe-host.log";
        }
        g_logOpened = true;
    }
    if (g_logPath.empty()) return;
    std::ofstream out(g_logPath, std::ios::app);
    if (out.is_open()) {
        out << "[SkyFrameHost] " << msg << "\n";
        out.flush();
    }
}

void sendReply(int sock, uint32_t first = 0, uint32_t second = 0) {
    Reply m{};
    m.first = first;
    m.second = second;
    send(sock, &m, kReplyHeader, MSG_NOSIGNAL);
}

void sendError(int sock, const std::string& err) {
    hostLog("ERROR: " + err);
    Reply m{};
    m.failed = 1;
    std::snprintf(m.text, sizeof(m.text), "%s", err.c_str());
    send(sock, &m, kReplyHeader + std::strlen(m.text) + 1, MSG_NOSIGNAL);
}

// ==================== Dynamic Vulkan 1.2 Loader ====================
struct VkInstProcs {
    void* lib = nullptr;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkCreateInstance CreateInstance = nullptr;
    PFN_vkDestroyInstance DestroyInstance = nullptr;
    PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties EnumerateDeviceExtensionProperties = nullptr;
    PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2 = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties = nullptr;
    PFN_vkCreateDevice CreateDevice = nullptr;
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;

    VkInstance instance = VK_NULL_HANDLE;
    std::vector<VkPhysicalDevice> physDevs;
    std::vector<GpuInfo> gpuInfos;

    bool init(std::string& err) {
        lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib) {
            err = "Unable to dlopen libvulkan.so.1";
            return false;
        }
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
        if (!gipa) {
            err = "libvulkan.so.1 missing vkGetInstanceProcAddr";
            return false;
        }
        CreateInstance = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
        if (!CreateInstance) {
            err = "Missing vkCreateInstance";
            return false;
        }

        VkApplicationInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        ai.pApplicationName = "SkyFrame FG Host";
        ai.applicationVersion = VK_MAKE_VERSION(2, 0, 0);
        ai.pEngineName = "SkyFrame Fluid Cinema";
        ai.engineVersion = VK_MAKE_VERSION(2, 0, 0);
        ai.apiVersion = VK_API_VERSION_1_2;

        VkInstanceCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &ai;
        if (CreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
            err = "vkCreateInstance(Vulkan 1.2) failed";
            return false;
        }

        auto loadI = [&](const char* name, auto& fn) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(gipa(instance, name));
        };
        loadI("vkDestroyInstance", DestroyInstance);
        loadI("vkEnumeratePhysicalDevices", EnumeratePhysicalDevices);
        loadI("vkEnumerateDeviceExtensionProperties", EnumerateDeviceExtensionProperties);
        loadI("vkGetPhysicalDeviceProperties2", GetPhysicalDeviceProperties2);
        loadI("vkGetPhysicalDeviceMemoryProperties", GetPhysicalDeviceMemoryProperties);
        loadI("vkGetPhysicalDeviceQueueFamilyProperties", GetPhysicalDeviceQueueFamilyProperties);
        loadI("vkCreateDevice", CreateDevice);
        loadI("vkGetDeviceProcAddr", GetDeviceProcAddr);

        uint32_t count = 0;
        if (!EnumeratePhysicalDevices || EnumeratePhysicalDevices(instance, &count, nullptr) != VK_SUCCESS || count == 0) {
            err = "No Vulkan physical devices found";
            return false;
        }
        physDevs.resize(count);
        EnumeratePhysicalDevices(instance, &count, physDevs.data());
        const size_t maxCount = std::min<size_t>(physDevs.size(), 8);
        gpuInfos.clear();
        for (size_t i = 0; i < maxCount; ++i) {
            VkPhysicalDevice pd = physDevs[i];
            uint32_t extCount = 0;
            EnumerateDeviceExtensionProperties(pd, nullptr, &extCount, nullptr);
            std::vector<VkExtensionProperties> exts(extCount);
            if (extCount > 0) EnumerateDeviceExtensionProperties(pd, nullptr, &extCount, exts.data());
            bool hasPci = false;
            for (const auto& e : exts) {
                if (std::strcmp(e.extensionName, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME) == 0) {
                    hasPci = true;
                    break;
                }
            }

            VkPhysicalDevicePCIBusInfoPropertiesEXT pciProps{};
            pciProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT;
            VkPhysicalDeviceIDProperties idProps{};
            idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
            idProps.pNext = hasPci ? &pciProps : nullptr;
            VkPhysicalDeviceProperties2 props2{};
            props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props2.pNext = &idProps;
            GetPhysicalDeviceProperties2(pd, &props2);

            GpuInfo gi{};
            gi.index = static_cast<int32_t>(i);
            gi.vendor = props2.properties.vendorID;
            gi.id = props2.properties.deviceID;
            if (hasPci) {
                std::snprintf(gi.pci, sizeof(gi.pci), "%04x:%02x:%02x.%x",
                    pciProps.pciDomain, pciProps.pciBus, pciProps.pciDevice, pciProps.pciFunction);
            }
            std::snprintf(gi.name, sizeof(gi.name), "%s", props2.properties.deviceName);
            std::memcpy(gi.driverUuid, idProps.driverUUID, 16);
            std::memcpy(gi.deviceUuid, idProps.deviceUUID, 16);
            gpuInfos.push_back(gi);
        }
        return true;
    }

    ~VkInstProcs() {
        if (instance != VK_NULL_HANDLE && DestroyInstance) {
            DestroyInstance(instance, nullptr);
        }
    }
};

struct GpuDevice {
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkPhysicalDeviceMemoryProperties memProps{};
    std::mutex queueMu;

    skyfg::VkDispatch engVk{};
    PFN_vkDestroyDevice DestroyDevice = nullptr;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
    PFN_vkGetDeviceQueue GetDeviceQueue = nullptr;
    PFN_vkCreateCommandPool CreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
    PFN_vkResetCommandBuffer ResetCommandBuffer = nullptr;
    PFN_vkQueueSubmit QueueSubmit = nullptr;
    PFN_vkCreateFence CreateFence = nullptr;
    PFN_vkDestroyFence DestroyFence = nullptr;
    PFN_vkWaitForFences WaitForFences = nullptr;
    PFN_vkResetFences ResetFences = nullptr;
    PFN_vkCreateSemaphore CreateSemaphore = nullptr;
    PFN_vkDestroySemaphore DestroySemaphore = nullptr;
    PFN_vkImportSemaphoreFdKHR ImportSemaphoreFdKHR = nullptr;

    bool init(const VkInstProcs& inst, VkPhysicalDevice pd, std::string& err) {
        phys = pd;
        inst.GetPhysicalDeviceMemoryProperties(phys, &memProps);

        uint32_t qfCount = 0;
        inst.GetPhysicalDeviceQueueFamilyProperties(phys, &qfCount, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qfCount);
        inst.GetPhysicalDeviceQueueFamilyProperties(phys, &qfCount, qfs.data());

        // Prefer dedicated async compute queue on AMD RDNA 2 so SkyFrame overlaps game graphics!
        uint32_t chosen = UINT32_MAX;
        for (uint32_t i = 0; i < qfCount; ++i) {
            if ((qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                chosen = i;
                break;
            }
        }
        if (chosen == UINT32_MAX) {
            for (uint32_t i = 0; i < qfCount; ++i) {
                if (qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                    chosen = i;
                    break;
                }
            }
        }
        if (chosen == UINT32_MAX) {
            err = "GPU has no compute queue family";
            return false;
        }
        queueFamily = chosen;

        const char* exts[] = {
            VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
            VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
        };

        VkPhysicalDeviceTimelineSemaphoreFeatures tsFeat{};
        tsFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
        tsFeat.timelineSemaphore = VK_TRUE;

        float prio = 1.0f;
        VkDeviceQueueCreateInfo dqci{};
        dqci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        dqci.queueFamilyIndex = queueFamily;
        dqci.queueCount = 1;
        dqci.pQueuePriorities = &prio;

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.pNext = &tsFeat;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &dqci;
        dci.enabledExtensionCount = 2;
        dci.ppEnabledExtensionNames = exts;

        if (inst.CreateDevice(phys, &dci, nullptr, &dev) != VK_SUCCESS) {
            err = "vkCreateDevice failed (missing external_memory_fd / external_semaphore_fd / timeline_semaphore)";
            return false;
        }

        auto loadD = [&](const char* name, auto& fn) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(inst.GetDeviceProcAddr(dev, name));
        };
        loadD("vkDestroyDevice", DestroyDevice);
        loadD("vkDeviceWaitIdle", DeviceWaitIdle);
        loadD("vkGetDeviceQueue", GetDeviceQueue);
        loadD("vkCreateCommandPool", CreateCommandPool);
        loadD("vkDestroyCommandPool", DestroyCommandPool);
        loadD("vkAllocateCommandBuffers", AllocateCommandBuffers);
        loadD("vkBeginCommandBuffer", BeginCommandBuffer);
        loadD("vkEndCommandBuffer", EndCommandBuffer);
        loadD("vkResetCommandBuffer", ResetCommandBuffer);
        loadD("vkQueueSubmit", QueueSubmit);
        loadD("vkCreateFence", CreateFence);
        loadD("vkDestroyFence", DestroyFence);
        loadD("vkWaitForFences", WaitForFences);
        loadD("vkResetFences", ResetFences);
        loadD("vkCreateSemaphore", CreateSemaphore);
        loadD("vkDestroySemaphore", DestroySemaphore);
        loadD("vkImportSemaphoreFdKHR", ImportSemaphoreFdKHR);

        engVk.getPhysicalDeviceMemoryProperties = inst.GetPhysicalDeviceMemoryProperties;
        loadD("vkCreateImage", engVk.createImage);
        loadD("vkDestroyImage", engVk.destroyImage);
        loadD("vkGetImageMemoryRequirements", engVk.getImageMemoryRequirements);
        loadD("vkBindImageMemory", engVk.bindImageMemory);
        loadD("vkCreateImageView", engVk.createImageView);
        loadD("vkDestroyImageView", engVk.destroyImageView);
        loadD("vkCreateBuffer", engVk.createBuffer);
        loadD("vkDestroyBuffer", engVk.destroyBuffer);
        loadD("vkGetBufferMemoryRequirements", engVk.getBufferMemoryRequirements);
        loadD("vkBindBufferMemory", engVk.bindBufferMemory);
        loadD("vkAllocateMemory", engVk.allocateMemory);
        loadD("vkFreeMemory", engVk.freeMemory);
        loadD("vkCreateSampler", engVk.createSampler);
        loadD("vkDestroySampler", engVk.destroySampler);
        loadD("vkCreateShaderModule", engVk.createShaderModule);
        loadD("vkDestroyShaderModule", engVk.destroyShaderModule);
        loadD("vkCreateDescriptorSetLayout", engVk.createDescriptorSetLayout);
        loadD("vkDestroyDescriptorSetLayout", engVk.destroyDescriptorSetLayout);
        loadD("vkCreatePipelineLayout", engVk.createPipelineLayout);
        loadD("vkDestroyPipelineLayout", engVk.destroyPipelineLayout);
        loadD("vkCreateComputePipelines", engVk.createComputePipelines);
        loadD("vkDestroyPipeline", engVk.destroyPipeline);
        loadD("vkCreateDescriptorPool", engVk.createDescriptorPool);
        loadD("vkDestroyDescriptorPool", engVk.destroyDescriptorPool);
        loadD("vkResetDescriptorPool", engVk.resetDescriptorPool);
        loadD("vkAllocateDescriptorSets", engVk.allocateDescriptorSets);
        loadD("vkUpdateDescriptorSets", engVk.updateDescriptorSets);
        loadD("vkCmdBindPipeline", engVk.cmdBindPipeline);
        loadD("vkCmdBindDescriptorSets", engVk.cmdBindDescriptorSets);
        loadD("vkCmdPushConstants", engVk.cmdPushConstants);
        loadD("vkCmdDispatch", engVk.cmdDispatch);
        loadD("vkCmdPipelineBarrier", engVk.cmdPipelineBarrier);
        loadD("vkCmdClearColorImage", engVk.cmdClearColorImage);
        loadD("vkCmdFillBuffer", engVk.cmdFillBuffer);

        if (!ImportSemaphoreFdKHR) {
            err = "Device missing vkImportSemaphoreFdKHR";
            return false;
        }
        GetDeviceQueue(dev, queueFamily, 0, &queue);
        return true;
    }

    uint32_t findDeviceLocalMem(uint32_t typeBits) const {
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) &&
                (memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
                return i;
            }
        }
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if (typeBits & (1u << i)) return i;
        }
        return UINT32_MAX;
    }

    ~GpuDevice() {
        if (dev != VK_NULL_HANDLE && DestroyDevice) {
            if (DeviceWaitIdle) DeviceWaitIdle(dev);
            DestroyDevice(dev, nullptr);
        }
    }
};

struct ImportedImage {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};

bool importExternalImage(
    const GpuDevice& g,
    uint32_t width,
    uint32_t height,
    VkFormat format,
    int& fd,
    ImportedImage& out,
    std::string& err) {
    out = ImportedImage{};

    VkExternalMemoryImageCreateInfo extInfo{};
    extInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    extInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.pNext = &extInfo;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = { width, height, 1u };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (g.engVk.createImage(g.dev, &ici, nullptr, &out.image) != VK_SUCCESS) {
        err = "vkCreateImage(external) failed";
        return false;
    }

    VkMemoryRequirements req{};
    g.engVk.getImageMemoryRequirements(g.dev, out.image, &req);
    const uint32_t memIdx = g.findDeviceLocalMem(req.memoryTypeBits);
    if (memIdx == UINT32_MAX) {
        err = "No suitable memory type for external image";
        return false;
    }

    VkMemoryDedicatedAllocateInfo ded{};
    ded.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    ded.image = out.image;

    VkImportMemoryFdInfoKHR imp{};
    imp.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
    imp.pNext = &ded;
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    imp.fd = fd;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &imp;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;

    if (g.engVk.allocateMemory(g.dev, &mai, nullptr, &out.memory) != VK_SUCCESS) {
        err = "vkAllocateMemory(OPAQUE_FD import) failed";
        return false;
    }
    fd = -1; // Vulkan now owns the fd!

    if (g.engVk.bindImageMemory(g.dev, out.image, out.memory, 0) != VK_SUCCESS) {
        err = "vkBindImageMemory(external) failed";
        return false;
    }

    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = out.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = format;
    ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (g.engVk.createImageView(g.dev, &ivci, nullptr, &out.view) != VK_SUCCESS) {
        err = "vkCreateImageView(external) failed";
        return false;
    }
    return true;
}

void destroyImportedImage(const GpuDevice& g, ImportedImage& img) {
    if (img.view != VK_NULL_HANDLE) g.engVk.destroyImageView(g.dev, img.view, nullptr);
    if (img.image != VK_NULL_HANDLE) g.engVk.destroyImage(g.dev, img.image, nullptr);
    if (img.memory != VK_NULL_HANDLE) g.engVk.freeMemory(g.dev, img.memory, nullptr);
    img = ImportedImage{};
}

bool importTimelineSem(const GpuDevice& g, int& fd, VkSemaphore& out, std::string& err) {
    out = VK_NULL_HANDLE;
    VkSemaphoreTypeCreateInfo stci{};
    stci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    stci.initialValue = 0;

    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    sci.pNext = &stci;
    if (g.CreateSemaphore(g.dev, &sci, nullptr, &out) != VK_SUCCESS) {
        err = "vkCreateSemaphore(timeline) failed";
        return false;
    }

    VkImportSemaphoreFdInfoKHR imp{};
    imp.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR;
    imp.semaphore = out;
    imp.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    imp.fd = fd;
    if (g.ImportSemaphoreFdKHR(g.dev, &imp) != VK_SUCCESS) {
        g.DestroySemaphore(g.dev, out, nullptr);
        out = VK_NULL_HANDLE;
        err = "vkImportSemaphoreFdKHR(timeline) failed";
        return false;
    }
    fd = -1; // Vulkan now owns the fd!
    return true;
}

// ==================== Per-Swapchain SkyFrame Context ====================
void serveContext(std::shared_ptr<GpuDevice> gpu, int sock, Request openReq, std::vector<int> fds) {
    auto closeRemainingFds = [&]() {
        for (int& f : fds) {
            if (f >= 0) {
                close(f);
                f = -1;
            }
        }
    };

    if (openReq.count == 0 || openReq.count > kMaxOutputs || fds.size() != size_t(openReq.count) + 3) {
        closeRemainingFds();
        sendError(sock, "Invalid SkyFrame Open descriptor count");
        close(sock);
        return;
    }

    VkFormat fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
    int transferMode = 0;
    int colorMatrix = 0;
    bool isHdr = false;
    bool outIsRgba8 = false;

    switch (openReq.encoding) {
        case 0: // Sdr8
            fmt = VK_FORMAT_R8G8B8A8_UNORM;
            transferMode = 0;
            colorMatrix = 0;
            isHdr = false;
            outIsRgba8 = true;
            break;
        case 1: // SdrHighPrecision
            fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
            transferMode = 0;
            colorMatrix = 0;
            isHdr = false;
            outIsRgba8 = false;
            break;
        case 2: // Hdr10Pq
            fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
            transferMode = 2;
            colorMatrix = 1;
            isHdr = true;
            outIsRgba8 = false;
            break;
        case 4: // ScRgbLinear
            fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
            transferMode = 1;
            colorMatrix = 0;
            isHdr = true;
            outIsRgba8 = false;
            break;
        default:
            closeRemainingFds();
            sendError(sock, "Unsupported SkyFrame encoding " + std::to_string(openReq.encoding));
            close(sock);
            return;
    }

    ImportedImage srcImg[2]{};
    std::vector<ImportedImage> dstImgs(openReq.count);
    VkSemaphore syncSem = VK_NULL_HANDLE;
    VkSemaphore prepassSem = VK_NULL_HANDLE;
    VkFence cmdFence = VK_NULL_HANDLE;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer cmdPrepass = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> cmdGen(openReq.count, VK_NULL_HANDLE);
    skyfg::SkyFgEngine engine;

    auto cleanup = [&]() {
        if (cmdFence != VK_NULL_HANDLE) {
            gpu->WaitForFences(gpu->dev, 1, &cmdFence, VK_TRUE, 500'000'000ULL);
            gpu->DestroyFence(gpu->dev, cmdFence, nullptr);
        }
        engine.cleanup();
        if (cmdPool != VK_NULL_HANDLE) gpu->DestroyCommandPool(gpu->dev, cmdPool, nullptr);
        if (prepassSem != VK_NULL_HANDLE) gpu->DestroySemaphore(gpu->dev, prepassSem, nullptr);
        if (syncSem != VK_NULL_HANDLE) gpu->DestroySemaphore(gpu->dev, syncSem, nullptr);
        for (auto& d : dstImgs) destroyImportedImage(*gpu, d);
        destroyImportedImage(*gpu, srcImg[0]);
        destroyImportedImage(*gpu, srcImg[1]);
        closeRemainingFds();
    };

    std::string err;
    if (!importExternalImage(*gpu, openReq.width, openReq.height, fmt, fds[0], srcImg[0], err) ||
        !importExternalImage(*gpu, openReq.width, openReq.height, fmt, fds[1], srcImg[1], err) ||
        !importTimelineSem(*gpu, fds[2], syncSem, err)) {
        cleanup();
        sendError(sock, err);
        close(sock);
        return;
    }
    for (uint32_t i = 0; i < openReq.count; ++i) {
        if (!importExternalImage(*gpu, openReq.width, openReq.height, fmt, fds[3 + i], dstImgs[i], err)) {
            cleanup();
            sendError(sock, err);
            close(sock);
            return;
        }
    }

    // Internal timeline semaphore for prepass -> multi-output gen chaining
    {
        VkSemaphoreTypeCreateInfo stci{};
        stci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        stci.initialValue = 0;
        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        sci.pNext = &stci;
        if (gpu->CreateSemaphore(gpu->dev, &sci, nullptr, &prepassSem) != VK_SUCCESS) {
            cleanup();
            sendError(sock, "Failed to create internal timeline semaphore");
            close(sock);
            return;
        }
    }

    {
        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (gpu->CreateFence(gpu->dev, &fci, nullptr, &cmdFence) != VK_SUCCESS) {
            cleanup();
            sendError(sock, "Failed to create batch fence");
            close(sock);
            return;
        }
    }

    {
        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = gpu->queueFamily;
        if (gpu->CreateCommandPool(gpu->dev, &cpci, nullptr, &cmdPool) != VK_SUCCESS) {
            cleanup();
            sendError(sock, "Failed to create command pool");
            close(sock);
            return;
        }

        std::vector<VkCommandBuffer> bufs(openReq.count + 1);
        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmdPool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = static_cast<uint32_t>(bufs.size());
        if (gpu->AllocateCommandBuffers(gpu->dev, &cbai, bufs.data()) != VK_SUCCESS) {
            cleanup();
            sendError(sock, "Failed to allocate command buffers");
            close(sock);
            return;
        }
        cmdPrepass = bufs[0];
        for (uint32_t i = 0; i < openReq.count; ++i) cmdGen[i] = bufs[i + 1];
    }

    // Map MAKO Flow Scale [0.25..1.0] & SkyFrame Mode (1=Quality, 2=Balanced, 3=Perf, 4=ExtraPerf)
    // Tuned for Steam Deck 15W APU: default 80% flow + Balanced -> 52% L0 (~332x208, ~3.5-4.5ms async compute!)
    float modeFactor = 0.85f;
    if (openReq.period == 2) modeFactor = 0.65f;
    else if (openReq.period == 3) modeFactor = 0.50f;
    else if (openReq.period >= 4) modeFactor = 0.38f;
    const float rawFlow = (std::isfinite(openReq.flow) && openReq.flow >= 0.25f && openReq.flow <= 1.0f)
        ? openReq.flow : 0.75f;
    const int flowPercent = std::clamp(static_cast<int>(std::lround(rawFlow * modeFactor * 100.0f)), 25, 100);

    skyfg::EngineConfig ecfg{};
    ecfg.width = static_cast<int>(openReq.width);
    ecfg.height = static_cast<int>(openReq.height);
    ecfg.flowScalePercent = flowPercent;
    ecfg.transferMode = transferMode;
    ecfg.colorMatrix = colorMatrix;
    ecfg.isHdr = isHdr;

    if (!engine.init(gpu->phys, gpu->dev, gpu->engVk, ecfg, err)) {
        cleanup();
        sendError(sock, "SkyFrame engine init failed: " + err);
        close(sock);
        return;
    }

    hostLog("Context opened: " + std::to_string(openReq.width) + "x" + std::to_string(openReq.height) +
            " enc=" + std::to_string(openReq.encoding) +
            " outputs=" + std::to_string(openReq.count) +
            " period=" + std::to_string(openReq.period) +
            " flow=" + std::to_string(flowPercent) + "% (L0=" +
            std::to_string(engine.l0Width()) + "x" + std::to_string(engine.l0Height()) + ")");

    sendReply(sock, static_cast<uint32_t>(engine.l0Width()), static_cast<uint32_t>(engine.l0Height()));

    auto recordAcquireSources = [&](VkCommandBuffer cmd, bool bothSlots, int currSlot) {
        VkImageMemoryBarrier acq[2]{};
        VkImageMemoryBarrier toRo[2]{};
        const uint32_t count = bothSlots ? 2u : 1u;
        for (uint32_t i = 0; i < count; ++i) {
            const int s = bothSlots ? static_cast<int>(i) : currSlot;
            acq[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            acq[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            acq[i].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            acq[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            acq[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            acq[i].dstQueueFamilyIndex = gpu->queueFamily;
            acq[i].image = srcImg[s].image;
            acq[i].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

            toRo[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toRo[i].srcAccessMask = 0;
            toRo[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toRo[i].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            toRo[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            toRo[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toRo[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toRo[i].image = srcImg[s].image;
            toRo[i].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        }
        gpu->engVk.cmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, count, acq);
        gpu->engVk.cmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, count, toRo);
    };

    auto recordReleaseSources = [&](VkCommandBuffer cmd, bool bothSlots, int currSlot) {
        VkImageMemoryBarrier toGen[2]{};
        VkImageMemoryBarrier rel[2]{};
        const uint32_t count = bothSlots ? 2u : 1u;
        for (uint32_t i = 0; i < count; ++i) {
            const int s = bothSlots ? static_cast<int>(i) : currSlot;
            toGen[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toGen[i].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toGen[i].dstAccessMask = 0;
            toGen[i].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            toGen[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            toGen[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toGen[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toGen[i].image = srcImg[s].image;
            toGen[i].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

            rel[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            rel[i].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            rel[i].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            rel[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            rel[i].srcQueueFamilyIndex = gpu->queueFamily;
            rel[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            rel[i].image = srcImg[s].image;
            rel[i].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        }
        gpu->engVk.cmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, count, toGen);
        gpu->engVk.cmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, nullptr, 0, nullptr, count, rel);
    };

    auto recordDiscardDest = [&](VkCommandBuffer cmd, VkImage img) {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        gpu->engVk.cmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &b);
    };

    auto recordReleaseDest = [&](VkCommandBuffer cmd, VkImage img) {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = gpu->queueFamily;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        b.image = img;
        b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        gpu->engVk.cmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, nullptr, 0, nullptr, 1, &b);
    };

    uint64_t timelineIdx = 1;
    uint64_t prepassVal = 0;
    size_t fidx = 0;
    bool slotBuilt[2] = { false, false };
    bool workScheduled = false;
    ProfileData lastProfile{};

    Request req{};
    while (true) {
        ssize_t n = 0;
        do {
            n = recv(sock, &req, sizeof(req), 0);
        } while (n < 0 && errno == EINTR);
        if (n != static_cast<ssize_t>(sizeof(req))) break;

        if (req.op == OpReady) {
            if (!workScheduled) {
                sendReply(sock, 1);
            } else {
                const VkResult r = gpu->WaitForFences(gpu->dev, 1, &cmdFence, VK_TRUE, req.timeout);
                sendReply(sock, (r == VK_SUCCESS) ? 1u : 0u);
            }
            continue;
        }

        if (req.op == OpEnableProfiling) {
            sendReply(sock);
            continue;
        }

        if (req.op == OpReadProfile) {
            Reply rep{};
            std::memcpy(rep.text, &lastProfile, sizeof(lastProfile));
            send(sock, &rep, kReplyHeader + sizeof(lastProfile), MSG_NOSIGNAL);
            continue;
        }

        if (req.op != OpSchedule) {
            sendReply(sock);
            continue;
        }

        if (req.count > openReq.count) {
            sendError(sock, "Schedule count exceeds open output capacity");
            continue;
        }

        const auto tPrevStart = std::chrono::steady_clock::now();
        if (workScheduled) {
            const VkResult wr = gpu->WaitForFences(gpu->dev, 1, &cmdFence, VK_TRUE, 250'000'000ULL);
            if (wr != VK_SUCCESS) {
                sendError(sock, "Timeout waiting for previous SkyFrame GPU batch");
                continue;
            }
        }
        const auto tSubStart = std::chrono::steady_clock::now();
        lastProfile.previousWait = std::chrono::duration<double, std::micro>(tSubStart - tPrevStart).count();

        gpu->ResetFences(gpu->dev, 1, &cmdFence);
        engine.beginFrameBatch();

        const int currSlot = static_cast<int>(fidx & 1u);
        const int prevSlot = currSlot ^ 1;
        const bool needSynth = (req.count > 0);

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        gpu->ResetCommandBuffer(cmdPrepass, 0);
        gpu->BeginCommandBuffer(cmdPrepass, &bi);
        recordAcquireSources(cmdPrepass, needSynth, currSlot);

        // If MAKO starts generating immediately on fidx==0 (e.g. prepare-mako-fg), build prevSlot too!
        if (needSynth && !slotBuilt[prevSlot]) {
            engine.recordBuildPyramid(cmdPrepass, prevSlot, srcImg[prevSlot].view);
            slotBuilt[prevSlot] = true;
        }
        engine.recordBuildPyramid(cmdPrepass, currSlot, srcImg[currSlot].view);
        slotBuilt[currSlot] = true;

        if (needSynth) {
            engine.recordEstimatePair(cmdPrepass, prevSlot, currSlot);
        }

        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

        if (req.count == 0) {
            // History-only update: wait syncSem == timelineIdx, NO signal on syncSem, advance idx += 1!
            recordReleaseSources(cmdPrepass, false, currSlot);
            gpu->EndCommandBuffer(cmdPrepass);

            uint64_t waitVal = timelineIdx;
            VkTimelineSemaphoreSubmitInfo tssi{};
            tssi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            tssi.waitSemaphoreValueCount = 1;
            tssi.pWaitSemaphoreValues = &waitVal;

            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.pNext = &tssi;
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &syncSem;
            si.pWaitDstStageMask = &waitStage;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmdPrepass;

            VkResult sr = VK_SUCCESS;
            {
                std::lock_guard<std::mutex> qlk(gpu->queueMu);
                sr = gpu->QueueSubmit(gpu->queue, 1, &si, cmdFence);
            }
            if (sr != VK_SUCCESS) {
                sendError(sock, "vkQueueSubmit(history) failed");
                continue;
            }
            workScheduled = true;
            timelineIdx += 1;
            fidx += 1;
        } else if (req.count == 1) {
            // Fast 1-output path (2x): single combined command buffer & single QueueSubmit!
            recordDiscardDest(cmdPrepass, dstImgs[0].image);
            engine.recordSynthesize(
                cmdPrepass,
                srcImg[prevSlot].view,
                srcImg[currSlot].view,
                prevSlot,
                currSlot,
                req.times[0],
                0.85f,
                false,
                dstImgs[0].view,
                outIsRgba8);
            recordReleaseDest(cmdPrepass, dstImgs[0].image);
            recordReleaseSources(cmdPrepass, true, currSlot);
            gpu->EndCommandBuffer(cmdPrepass);

            uint64_t waitVal = timelineIdx;
            uint64_t sigVal = timelineIdx + 1;
            VkTimelineSemaphoreSubmitInfo tssi{};
            tssi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            tssi.waitSemaphoreValueCount = 1;
            tssi.pWaitSemaphoreValues = &waitVal;
            tssi.signalSemaphoreValueCount = 1;
            tssi.pSignalSemaphoreValues = &sigVal;

            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.pNext = &tssi;
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &syncSem;
            si.pWaitDstStageMask = &waitStage;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmdPrepass;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &syncSem;

            VkResult sr = VK_SUCCESS;
            {
                std::lock_guard<std::mutex> qlk(gpu->queueMu);
                sr = gpu->QueueSubmit(gpu->queue, 1, &si, cmdFence);
            }
            if (sr != VK_SUCCESS) {
                sendError(sock, "vkQueueSubmit(single) failed");
                continue;
            }
            engine.promoteTemporalPrior();
            workScheduled = true;
            timelineIdx += 2;
            fidx += 1;
        } else {
            // Multi-output path (3x / 4x / Adaptive): prepass + chained per-output submits so
            // each output signals syncSem == timelineIdx + 1 + i as soon as it finishes!
            gpu->EndCommandBuffer(cmdPrepass);
            prepassVal++;

            uint64_t waitVal = timelineIdx;
            uint64_t ppSigVal = prepassVal;
            VkTimelineSemaphoreSubmitInfo ppTssi{};
            ppTssi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            ppTssi.waitSemaphoreValueCount = 1;
            ppTssi.pWaitSemaphoreValues = &waitVal;
            ppTssi.signalSemaphoreValueCount = 1;
            ppTssi.pSignalSemaphoreValues = &ppSigVal;

            VkSubmitInfo ppSi{};
            ppSi.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            ppSi.pNext = &ppTssi;
            ppSi.waitSemaphoreCount = 1;
            ppSi.pWaitSemaphores = &syncSem;
            ppSi.pWaitDstStageMask = &waitStage;
            ppSi.commandBufferCount = 1;
            ppSi.pCommandBuffers = &cmdPrepass;
            ppSi.signalSemaphoreCount = 1;
            ppSi.pSignalSemaphores = &prepassSem;

            VkResult sr = VK_SUCCESS;
            {
                std::lock_guard<std::mutex> qlk(gpu->queueMu);
                sr = gpu->QueueSubmit(gpu->queue, 1, &ppSi, VK_NULL_HANDLE);
            }
            if (sr != VK_SUCCESS) {
                sendError(sock, "vkQueueSubmit(prepass) failed");
                continue;
            }

            bool failed = false;
            for (uint32_t i = 0; i < req.count; ++i) {
                const bool isLast = (i == req.count - 1);
                VkCommandBuffer cmd = cmdGen[i];
                gpu->ResetCommandBuffer(cmd, 0);
                gpu->BeginCommandBuffer(cmd, &bi);
                recordDiscardDest(cmd, dstImgs[i].image);
                engine.recordSynthesize(
                    cmd,
                    srcImg[prevSlot].view,
                    srcImg[currSlot].view,
                    prevSlot,
                    currSlot,
                    req.times[i],
                    0.85f,
                    false,
                    dstImgs[i].view,
                    outIsRgba8);
                recordReleaseDest(cmd, dstImgs[i].image);
                if (isLast) {
                    recordReleaseSources(cmd, true, currSlot);
                }
                gpu->EndCommandBuffer(cmd);

                VkSemaphore wSem = (i == 0) ? prepassSem : syncSem;
                uint64_t wVal = (i == 0) ? prepassVal : (timelineIdx + i);
                uint64_t sVal = timelineIdx + 1 + i;

                VkTimelineSemaphoreSubmitInfo gTssi{};
                gTssi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
                gTssi.waitSemaphoreValueCount = 1;
                gTssi.pWaitSemaphoreValues = &wVal;
                gTssi.signalSemaphoreValueCount = 1;
                gTssi.pSignalSemaphoreValues = &sVal;

                VkSubmitInfo gSi{};
                gSi.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                gSi.pNext = &gTssi;
                gSi.waitSemaphoreCount = 1;
                gSi.pWaitSemaphores = &wSem;
                gSi.pWaitDstStageMask = &waitStage;
                gSi.commandBufferCount = 1;
                gSi.pCommandBuffers = &cmd;
                gSi.signalSemaphoreCount = 1;
                gSi.pSignalSemaphores = &syncSem;

                {
                    std::lock_guard<std::mutex> qlk(gpu->queueMu);
                    sr = gpu->QueueSubmit(gpu->queue, 1, &gSi, isLast ? cmdFence : VK_NULL_HANDLE);
                }
                if (sr != VK_SUCCESS) {
                    failed = true;
                    sendError(sock, "vkQueueSubmit(gen) failed");
                    break;
                }
            }
            if (failed) continue;

            engine.promoteTemporalPrior();
            workScheduled = true;
            timelineIdx += (1 + req.count);
            fidx += 1;
        }

        lastProfile.submit = std::chrono::duration<double, std::micro>(
            std::chrono::steady_clock::now() - tSubStart).count();
        lastProfile.generatedCount = req.count;
        sendReply(sock);
    }

    cleanup();
    close(sock);
}

} // namespace

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    if (fork() != 0) _exit(0);

    VkInstProcs vkInst;
    std::string initErr;
    const bool vkOk = vkInst.init(initErr);
    if (!vkOk) {
        hostLog("Vulkan init error: " + initErr);
    } else {
        hostLog("Started SkyFrame FG Host v2.0.2 (" + std::to_string(vkInst.gpuInfos.size()) + " GPU(s))");
    }

    std::vector<std::shared_ptr<GpuDevice>> devices(vkInst.physDevs.size());
    std::mutex devicesMu;
    std::vector<std::thread> workers;

    Request req{};
    for (;;) {
        alignas(cmsghdr) char cmsgSpace[CMSG_SPACE(sizeof(int) * (kMaxOutputs + 4))];
        iovec part{ &req, sizeof(req) };
        msghdr msg{};
        msg.msg_iov = &part;
        msg.msg_iovlen = 1;
        msg.msg_control = cmsgSpace;
        msg.msg_controllen = sizeof(cmsgSpace);

        ssize_t n = 0;
        do {
            n = recvmsg(kHostDescriptor, &msg, 0);
        } while (n < 0 && errno == EINTR);
        if (n != static_cast<ssize_t>(sizeof(req))) break;

        if (req.op == OpHello) {
            if (!vkOk) {
                sendError(kHostDescriptor, initErr);
                continue;
            }
            Reply rep{};
            rep.first = kHostProtocol;
            rep.second = sizeof(Request);
            std::snprintf(rep.text, sizeof(rep.text), "SkyFrame Fluid Cinema v2.0.2");
            send(kHostDescriptor, &rep, kReplyHeader + std::strlen(rep.text) + 1, MSG_NOSIGNAL);
        } else if (req.op == OpDevices) {
            if (!vkOk) {
                sendError(kHostDescriptor, initErr);
                continue;
            }
            Reply rep{};
            const size_t cnt = std::min<size_t>(vkInst.gpuInfos.size(), 8);
            rep.first = static_cast<uint32_t>(cnt);
            std::memcpy(rep.text, vkInst.gpuInfos.data(), cnt * sizeof(GpuInfo));
            send(kHostDescriptor, &rep, kReplyHeader + cnt * sizeof(GpuInfo), MSG_NOSIGNAL);
        } else if (req.op == OpSupports) {
            // Encoding 3 = Hdr10PqPacked (A2B10G10R10 storage): return 0 so MAKO uses lossless RGBA16F HDR10 (encoding 2)!
            // Encodings 0 (Sdr8), 1 (SdrHighPrecision), 2 (Hdr10Pq), 4 (ScRgbLinear) are natively supported!
            const uint32_t supported = (req.encoding == 0 || req.encoding == 1 || req.encoding == 2 || req.encoding == 4) ? 1u : 0u;
            sendReply(kHostDescriptor, supported);
        } else if (req.op == OpOpen) {
            std::vector<int> fds;
            for (cmsghdr* cm = CMSG_FIRSTHDR(&msg); cm != nullptr; cm = CMSG_NXTHDR(&msg, cm)) {
                if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                    const size_t cnt = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                    const auto* raw = reinterpret_cast<const int*>(CMSG_DATA(cm));
                    fds.insert(fds.end(), raw, raw + cnt);
                }
            }
            if (fds.empty()) continue;
            const int ctxSock = fds[0];
            std::vector<int> imgFds(fds.begin() + 1, fds.end());

            if (!vkOk || req.device < 0 || static_cast<size_t>(req.device) >= vkInst.physDevs.size()) {
                for (int f : imgFds) close(f);
                sendError(ctxSock, "Invalid GPU device index for SkyFrame");
                close(ctxSock);
                continue;
            }

            std::shared_ptr<GpuDevice> devPtr;
            std::string devErr;
            {
                std::lock_guard<std::mutex> dlk(devicesMu);
                if (!devices[req.device]) {
                    auto created = std::make_shared<GpuDevice>();
                    if (!created->init(vkInst, vkInst.physDevs[req.device], devErr)) {
                        for (int f : imgFds) close(f);
                        sendError(ctxSock, devErr);
                        close(ctxSock);
                        continue;
                    }
                    devices[req.device] = std::move(created);
                }
                devPtr = devices[req.device];
            }

            workers.emplace_back(serveContext, std::move(devPtr), ctxSock, req, std::move(imgFds));
        } else {
            sendReply(kHostDescriptor);
        }
    }

    for (auto& w : workers) {
        if (w.joinable()) w.join();
    }
    close(kHostDescriptor);
    return 0;
}
