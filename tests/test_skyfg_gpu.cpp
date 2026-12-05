#include "skyfg_config.h"
#include "skyfg_engine.h"
#include "skyfg_pacer.h"

#include <volk.h>
#include <vulkan/vk_layer.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace skyfg;

namespace {

#define CHECK(cond, msg)                                                              \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);      \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

uint16_t floatToHalf(float f) {
    uint32_t x = 0;
    std::memcpy(&x, &f, sizeof(x));
    const uint32_t sign = (x >> 16) & 0x8000u;
    int32_t exp = static_cast<int32_t>((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x007FFFFFu;
    if (exp <= 0) return static_cast<uint16_t>(sign);
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
}

float halfToFloat(uint16_t h) {
    const uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t out = 0;
    if (exp == 0) {
        if (mant == 0) out = sign;
        else {
            float v = std::ldexp(static_cast<float>(mant), -24);
            return (h & 0x8000u) ? -v : v;
        }
    } else if (exp == 31) {
        out = sign | 0x7F800000u | (mant << 13);
    } else {
        out = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &out, sizeof(f));
    return f;
}

void testConfigAndPacer() {
    // 1. ConfigStore parsing & clamping
    const std::string json = R"({
        "enabled": true,
        "policy": "adaptive",
        "multiplier": 9,
        "adaptiveTargetFps": 90,
        "flowScalePercent": 50,
        "hudProtect": 0.9,
        "compareMode": true,
        "allowHdr": true,
        "presentMode": "fifo",
        "maxRefreshHz": 90,
        "sourceFpsCap": 45
    })";
    const SkyFgSettings s = ConfigStore::parseJson(json);
    CHECK(s.enabled, "enabled");
    CHECK(s.policy == PacingPolicy::Adaptive, "policy adaptive");
    CHECK(s.multiplier == 4, "multiplier clamped to 4");
    CHECK(s.adaptiveTargetFps == 90, "adaptiveTargetFps");
    CHECK(s.flowScalePercent == 50, "flowScalePercent");
    CHECK(std::abs(s.hudProtect - 0.9f) < 1e-4f, "hudProtect");
    CHECK(s.compareMode, "compareMode");
    CHECK(s.presentMode == PresentModePref::Fifo, "presentMode fifo");
    CHECK(s.sourceFpsCap == 45, "sourceFpsCap");
    std::printf("[1] ConfigStore JSON parsing & clamping: PASS\n");

    // 2. FramePacer warm-up, fixed 2x/3x, discontinuity, and adaptive hysteresis
    FramePacer pacer;
    SkyFgSettings cfg{};
    cfg.enabled = true;
    cfg.policy = PacingPolicy::Fixed;
    cfg.multiplier = 2;
    cfg.maxRefreshHz = 90;

    const uint64_t step30 = 33'333'333ULL;
    auto p1 = pacer.planPresent(1'000'000'000ULL, cfg);
    auto p2 = pacer.planPresent(1'000'000'000ULL + step30, cfg);
    auto p3 = pacer.planPresent(1'000'000'000ULL + 2 * step30, cfg);
    CHECK(p1.genCount == 0 && p2.genCount == 0, "warmup passes through first 2 frames");
    CHECK(p3.genCount == 1 && std::abs(p3.phases[0] - 0.5f) < 1e-4f, "3rd frame starts 2x generation at t=0.5");
    CHECK(p3.deadlinesNs[1] > p3.deadlinesNs[0], "real deadline follows generated deadline");

    // Discontinuity > 250ms resets cleanly
    auto pDisc = pacer.planPresent(1'500'000'000ULL, cfg);
    CHECK(pDisc.resetHistory && pDisc.genCount == 0, "discontinuity snaps cleanly");

    // Adaptive 60 FPS on 30 FPS game -> 2x; on 60 FPS game -> 1x passthrough
    cfg.policy = PacingPolicy::Adaptive;
    cfg.adaptiveTargetFps = 60;
    pacer.reset();
    uint64_t t = 2'000'000'000ULL;
    FramePlan last{};
    for (int i = 0; i < 6; ++i) {
        last = pacer.planPresent(t, cfg);
        t += step30;
    }
    CHECK(last.genCount == 1, "adaptive 30->60 selects 2x (genCount=1)");

    // Native 60 FPS -> passthrough after stabilization
    pacer.reset();
    const uint64_t step60 = 16'666'667ULL;
    for (int i = 0; i < 10; ++i) {
        last = pacer.planPresent(t, cfg);
        t += step60;
    }
    CHECK(last.genCount == 0, "adaptive 60->60 stays native passthrough");
    std::printf("[2] FramePacer (warmup, fixed 2x, discontinuity, adaptive 60): PASS\n");
}

void testLayerAbi(const char* layerPath) {
    if (!layerPath || layerPath[0] == '\0') return;
    using VersionFn = const char* (*)();
    using NegotiateFn = VkResult (VKAPI_PTR *)(VkNegotiateLayerInterface*);

    VersionFn verFn = nullptr;
    NegotiateFn negFn = nullptr;
#ifdef _WIN32
    HMODULE mod = LoadLibraryA(layerPath);
    CHECK(mod != nullptr, "LoadLibraryA(VkLayer_skyfg) failed");
    verFn = reinterpret_cast<VersionFn>(GetProcAddress(mod, "skyfg_layer_version"));
    negFn = reinterpret_cast<NegotiateFn>(GetProcAddress(mod, "vkNegotiateLoaderLayerInterfaceVersion"));
#else
    void* mod = dlopen(layerPath, RTLD_NOW);
    CHECK(mod != nullptr, "dlopen(libVkLayer_skyfg.so) failed");
    verFn = reinterpret_cast<VersionFn>(dlsym(mod, "skyfg_layer_version"));
    negFn = reinterpret_cast<NegotiateFn>(dlsym(mod, "vkNegotiateLoaderLayerInterfaceVersion"));
#endif
    CHECK(verFn != nullptr && std::strcmp(verFn(), SKYFG_VERSION_STR) == 0, "skyfg_layer_version matches SKYFG_VERSION_STR");
    CHECK(negFn != nullptr, "vkNegotiateLoaderLayerInterfaceVersion exported");

    VkNegotiateLayerInterface ni{};
    ni.sType = LAYER_NEGOTIATE_INTERFACE_STRUCT;
    ni.loaderLayerInterfaceVersion = 2;
    CHECK(negFn(&ni) == VK_SUCCESS, "negotiate returns VK_SUCCESS");
    CHECK(ni.pfnGetInstanceProcAddr != nullptr && ni.pfnGetDeviceProcAddr != nullptr, "valid layer proc addrs");
    CHECK(ni.pfnGetDeviceProcAddr(VK_NULL_HANDLE, "vkCreateSwapchainKHR") != nullptr, "hooks vkCreateSwapchainKHR");
    CHECK(ni.pfnGetDeviceProcAddr(VK_NULL_HANDLE, "vkQueuePresentKHR") != nullptr, "hooks vkQueuePresentKHR");
    CHECK(ni.pfnGetDeviceProcAddr(VK_NULL_HANDLE, "vkQueueSubmit") != nullptr, "hooks vkQueueSubmit");
    CHECK(ni.pfnGetDeviceProcAddr(VK_NULL_HANDLE, "vkDeviceWaitIdle") != nullptr, "hooks vkDeviceWaitIdle");
    std::printf("[3] Vulkan Implicit Layer ABI (%s, v%s): PASS\n", layerPath, verFn());
#ifdef _WIN32
    FreeLibrary(mod);
#else
    dlclose(mod);
#endif
}

struct GpuHarness {
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t qFamily = 0;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memProps{};
    std::string gpuName;

    bool init() {
        if (volkInitialize() != VK_SUCCESS) return false;
        VkApplicationInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        ai.pApplicationName = "SkyFG_GPU_Test";
        ai.apiVersion = VK_API_VERSION_1_2;
        VkInstanceCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &ai;
        if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return false;
        volkLoadInstance(inst);

        uint32_t count = 0;
        vkEnumeratePhysicalDevices(inst, &count, nullptr);
        if (count == 0) return false;
        std::vector<VkPhysicalDevice> devs(count);
        vkEnumeratePhysicalDevices(inst, &count, devs.data());
        phys = devs[0];
        for (auto p : devs) {
            VkPhysicalDeviceProperties pr{};
            vkGetPhysicalDeviceProperties(p, &pr);
            if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                phys = p;
                break;
            }
        }
        VkPhysicalDeviceProperties pr{};
        vkGetPhysicalDeviceProperties(phys, &pr);
        gpuName = pr.deviceName;
        vkGetPhysicalDeviceMemoryProperties(phys, &memProps);

        uint32_t qfCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &qfCount, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qfCount);
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &qfCount, qfs.data());
        for (uint32_t i = 0; i < qfCount; ++i) {
            if ((qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qfs[i].queueFlags & VK_QUEUE_TRANSFER_BIT)) {
                qFamily = i;
                break;
            }
        }

        float prio = 1.0f;
        VkDeviceQueueCreateInfo dqci{};
        dqci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        dqci.queueFamilyIndex = qFamily;
        dqci.queueCount = 1;
        dqci.pQueuePriorities = &prio;

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &dqci;
        if (vkCreateDevice(phys, &dci, nullptr, &dev) != VK_SUCCESS) return false;
        volkLoadDevice(dev);
        vkGetDeviceQueue(dev, qFamily, 0, &queue);

        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = qFamily;
        vkCreateCommandPool(dev, &cpci, nullptr, &cmdPool);

        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmdPool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        vkAllocateCommandBuffers(dev, &cbai, &cmd);

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        vkCreateFence(dev, &fci, nullptr, &fence);
        return true;
    }

    VkDispatch makeDispatch() const {
        VkDispatch d{};
        d.getPhysicalDeviceMemoryProperties = vkGetPhysicalDeviceMemoryProperties;
        d.createImage = vkCreateImage;
        d.destroyImage = vkDestroyImage;
        d.getImageMemoryRequirements = vkGetImageMemoryRequirements;
        d.bindImageMemory = vkBindImageMemory;
        d.createImageView = vkCreateImageView;
        d.destroyImageView = vkDestroyImageView;
        d.createBuffer = vkCreateBuffer;
        d.destroyBuffer = vkDestroyBuffer;
        d.getBufferMemoryRequirements = vkGetBufferMemoryRequirements;
        d.bindBufferMemory = vkBindBufferMemory;
        d.allocateMemory = vkAllocateMemory;
        d.freeMemory = vkFreeMemory;
        d.createSampler = vkCreateSampler;
        d.destroySampler = vkDestroySampler;
        d.createShaderModule = vkCreateShaderModule;
        d.destroyShaderModule = vkDestroyShaderModule;
        d.createDescriptorSetLayout = vkCreateDescriptorSetLayout;
        d.destroyDescriptorSetLayout = vkDestroyDescriptorSetLayout;
        d.createPipelineLayout = vkCreatePipelineLayout;
        d.destroyPipelineLayout = vkDestroyPipelineLayout;
        d.createComputePipelines = vkCreateComputePipelines;
        d.destroyPipeline = vkDestroyPipeline;
        d.createDescriptorPool = vkCreateDescriptorPool;
        d.destroyDescriptorPool = vkDestroyDescriptorPool;
        d.resetDescriptorPool = vkResetDescriptorPool;
        d.allocateDescriptorSets = vkAllocateDescriptorSets;
        d.updateDescriptorSets = vkUpdateDescriptorSets;
        d.cmdBindPipeline = vkCmdBindPipeline;
        d.cmdBindDescriptorSets = vkCmdBindDescriptorSets;
        d.cmdPushConstants = vkCmdPushConstants;
        d.cmdDispatch = vkCmdDispatch;
        d.cmdPipelineBarrier = vkCmdPipelineBarrier;
        d.cmdClearColorImage = vkCmdClearColorImage;
        d.cmdFillBuffer = vkCmdFillBuffer;
        return d;
    }

    uint32_t findMem(uint32_t bits, VkMemoryPropertyFlags req) const {
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && ((memProps.memoryTypes[i].propertyFlags & req) == req)) return i;
        }
        return UINT32_MAX;
    }

    void makeTex(int w, int h, VkFormat fmt, VkImageUsageFlags usage,
                 VkImage& img, VkDeviceMemory& mem, VkImageView& view) const {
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
        CHECK(vkCreateImage(dev, &ici, nullptr, &img) == VK_SUCCESS, "vkCreateImage");
        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(dev, img, &mr);
        VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size,
                                  findMem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
        CHECK(vkAllocateMemory(dev, &mai, nullptr, &mem) == VK_SUCCESS, "vkAllocateMemory");
        CHECK(vkBindImageMemory(dev, img, mem, 0) == VK_SUCCESS, "vkBindImageMemory");
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = img;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = fmt;
        ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        CHECK(vkCreateImageView(dev, &ivci, nullptr, &view) == VK_SUCCESS, "vkCreateImageView");
    }

    void makeBuf(VkDeviceSize sz, VkBufferUsageFlags usage, VkBuffer& buf, VkDeviceMemory& mem, void** mapped) const {
        VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, sz, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr };
        CHECK(vkCreateBuffer(dev, &bci, nullptr, &buf) == VK_SUCCESS, "vkCreateBuffer");
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(dev, buf, &mr);
        VkMemoryAllocateInfo mai{
            VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size,
            findMem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
        };
        CHECK(vkAllocateMemory(dev, &mai, nullptr, &mem) == VK_SUCCESS, "vkAllocateMemory(buf)");
        CHECK(vkBindBufferMemory(dev, buf, mem, 0) == VK_SUCCESS, "vkBindBufferMemory");
        CHECK(vkMapMemory(dev, mem, 0, sz, 0, mapped) == VK_SUCCESS, "vkMapMemory");
    }

    void barrier(VkImage img, VkImageLayout oldL, VkImageLayout newL) const {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = oldL;
        b.newLayout = newL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
    }

    void submitAndWait() const {
        vkEndCommandBuffer(cmd);
        vkResetFences(dev, 1, &fence);
        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr };
        CHECK(vkQueueSubmit(queue, 1, &si, fence) == VK_SUCCESS, "vkQueueSubmit");
        CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS, "vkWaitForFences");
    }

    ~GpuHarness() {
        if (dev) {
            vkDeviceWaitIdle(dev);
            if (fence) vkDestroyFence(dev, fence, nullptr);
            if (cmdPool) vkDestroyCommandPool(dev, cmdPool, nullptr);
            vkDestroyDevice(dev, nullptr);
        }
        if (inst) vkDestroyInstance(inst, nullptr);
    }
};

void runGpuSuite(GpuHarness& gpu) {
    std::printf("Running live Vulkan 1.2 GPU tests on: %s\n", gpu.gpuName.c_str());

    // ===== TEST A: Steam Deck 1280x800 SDR + Midpoint + Gaming Crosshair Lock + Split-Screen Compare + Speed =====
    {
        const int W = 1280, H = 800;
        VkImage inImg[2]{}, outImg{};
        VkDeviceMemory inMem[2]{}, outMem{};
        VkImageView inView[2]{}, outView{};
        for (int i = 0; i < 2; ++i) {
            gpu.makeTex(W, H, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        inImg[i], inMem[i], inView[i]);
        }
        gpu.makeTex(W, H, VK_FORMAT_R16G16B16A16_SFLOAT,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                    outImg, outMem, outView);

        VkBuffer upBuf{}, dlBuf{};
        VkDeviceMemory upMem{}, dlMem{};
        void* upPtr = nullptr;
        void* dlPtr = nullptr;
        const VkDeviceSize inBytes = static_cast<VkDeviceSize>(W) * H * 4;
        const VkDeviceSize outBytes = static_cast<VkDeviceSize>(W) * H * 8; // RGBA16F
        gpu.makeBuf(inBytes * 2, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, upBuf, upMem, &upPtr);
        gpu.makeBuf(outBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, dlBuf, dlMem, &dlPtr);

        auto paintSdr = [&](uint8_t* dst, int boxX, int sweepX, bool brightCut) {
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    uint8_t r = 24, g = 28, b = 34;
                    if (brightCut) {
                        r = 225; g = 225; b = 225;
                    } else {
                        // Moving target block on right half (x = 760 -> 820) AND left half (x = 240 -> 300)
                        if (y >= 340 && y < 460 && ((x >= boxX && x < boxX + 96) || (x >= boxX + 520 && x < boxX + 616))) {
                            r = 230; g = 210; b = 60;
                        }
                        // Fast moving background pillar sweeping right behind center crosshair (x=640,y=400)
                        if (y >= 350 && y < 450 && x >= sweepX && x < sweepX + 120) {
                            r = 45; g = 140; b = 190;
                        }
                        // Static thin 3x3 gaming crosshair right at center (640, 400)
                        if ((std::abs(x - 640) <= 1 && std::abs(y - 400) <= 8) ||
                            (std::abs(y - 400) <= 1 && std::abs(x - 640) <= 8)) {
                            r = 250; g = 250; b = 250;
                        }
                    }
                    const size_t idx = (static_cast<size_t>(y) * W + x) * 4;
                    dst[idx + 0] = r; dst[idx + 1] = g; dst[idx + 2] = b; dst[idx + 3] = 255;
                }
            }
        };

        auto* u8 = static_cast<uint8_t*>(upPtr);
        paintSdr(u8, 240, 560, false);
        paintSdr(u8 + inBytes, 280, 620, false);

        SkyFgEngine eng;
        EngineConfig cfg{ W, H, 75, 0, 0, false };
        std::string err;
        CHECK(eng.init(gpu.phys, gpu.dev, gpu.makeDispatch(), cfg, err), err.c_str());

        auto runPair = [&](float phase, bool compareMode, bool doUpload) {
            VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr };
            vkResetCommandBuffer(gpu.cmd, 0);
            vkBeginCommandBuffer(gpu.cmd, &bi);
            eng.beginFrameBatch();
            if (doUpload) {
                for (int i = 0; i < 2; ++i) {
                    gpu.barrier(inImg[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                    VkBufferImageCopy r{};
                    r.bufferOffset = i * inBytes;
                    r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                    r.imageExtent = { static_cast<uint32_t>(W), static_cast<uint32_t>(H), 1u };
                    vkCmdCopyBufferToImage(gpu.cmd, upBuf, inImg[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
                    gpu.barrier(inImg[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                }
                eng.recordBuildPyramid(gpu.cmd, 0, inView[0]);
                eng.recordBuildPyramid(gpu.cmd, 1, inView[1]);
                eng.recordEstimatePair(gpu.cmd, 0, 1);
            }
            gpu.barrier(outImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            eng.recordSynthesize(gpu.cmd, inView[0], inView[1], 0, 1, phase, 0.85f, compareMode, outView);
            gpu.barrier(outImg, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy dl{};
            dl.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            dl.imageExtent = { static_cast<uint32_t>(W), static_cast<uint32_t>(H), 1u };
            vkCmdCopyImageToBuffer(gpu.cmd, outImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dlBuf, 1, &dl);
            gpu.submitAndWait();
        };

        // 1. Midpoint + Crosshair lock check
        runPair(0.5f, false, true);
        auto* fp16 = static_cast<const uint16_t*>(dlPtr);
        auto findBlockCenter = [&](int y, int xStart, int xEnd) {
            double sum = 0.0; int cnt = 0;
            for (int x = xStart; x < xEnd; ++x) {
                const float r = halfToFloat(fp16[(y * W + x) * 4 + 0]);
                if (r > 0.72f) { sum += x; cnt++; }
            }
            return cnt > 0 ? sum / cnt : -1.0;
        };
        const double midX = findBlockCenter(400, 200, 420); // frame0 center = 288, frame1 center = 328 -> mid = 308
        const float chR = halfToFloat(fp16[(400 * W + 640) * 4 + 0]);
        const float chG = halfToFloat(fp16[(400 * W + 640) * 4 + 1]);
        const float chB = halfToFloat(fp16[(400 * W + 640) * 4 + 2]);
        std::printf("[4] 1280x800 SDR Midpoint X=%.1f (expected ~308), Crosshair RGB=(%.2f,%.2f,%.2f)\n", midX, chR, chG, chB);
        CHECK(std::abs(midX - 308.0) < 4.0, "Midpoint tracking accurate within 4px");
        CHECK(chR > 0.85f && chG > 0.85f && chB > 0.85f, "Static center crosshair preserved crisply");

        // 2. Live Split-Screen Compare Mode check
        runPair(0.5f, true, false);
        const double cmpLeftX = findBlockCenter(400, 200, 420);       // should hold frame0 = ~288
        const double cmpRightX = findBlockCenter(400, 720, 960);      // frame0=808, frame1=848 -> mid ~828
        const float divR = halfToFloat(fp16[(400 * W + 640) * 4 + 0]);
        std::printf("[5] Split-Screen Compare: Left X=%.1f (~288), Divider=%.2f (~0.45), Right X=%.1f (~828)\n",
                    cmpLeftX, divR, cmpRightX);
        CHECK(std::abs(cmpLeftX - 288.0) < 2.0, "Compare Left holds frame 0");
        CHECK(std::abs(divR - 0.45f) < 0.05f, "Compare center divider drawn");
        CHECK(std::abs(cmpRightX - 828.0) < 4.0, "Compare Right smoothly interpolated");

        // 3. Benchmark zero-copy 1280x800 pure GPU speed (no CPU readback!)
        const auto t0 = std::chrono::steady_clock::now();
        constexpr int kIters = 20;
        for (int it = 0; it < kIters; ++it) {
            VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr };
            vkResetCommandBuffer(gpu.cmd, 0);
            vkBeginCommandBuffer(gpu.cmd, &bi);
            eng.beginFrameBatch();
            eng.recordBuildPyramid(gpu.cmd, 1, inView[1]);
            eng.recordEstimatePair(gpu.cmd, 0, 1);
            gpu.barrier(outImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            eng.recordSynthesize(gpu.cmd, inView[0], inView[1], 0, 1, 0.5f, 0.85f, false, outView);
            gpu.submitAndWait();
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / kIters;
        std::printf("[6] 1280x800 Zero-Copy GPU Throughput: %.2f ms/frame (%.1f FPS)\n", ms, 1000.0 / ms);

        // 4. Hard Scene-Cut Snap check
        paintSdr(u8 + inBytes, 280, 620, true);
        runPair(0.5f, false, true);
        const float cutCorner = halfToFloat(fp16[(100 * W + 100) * 4 + 0]);
        std::printf("[7] Hard Scene-Cut Snap (dark->bright, t=0.5): corner R=%.2f\n", cutCorner);
        CHECK(cutCorner < 0.18f || cutCorner > 0.80f, "Zero ghosting across hard scene cut");

        eng.cleanup();
        vkDestroyBuffer(gpu.dev, upBuf, nullptr); vkFreeMemory(gpu.dev, upMem, nullptr);
        vkDestroyBuffer(gpu.dev, dlBuf, nullptr); vkFreeMemory(gpu.dev, dlMem, nullptr);
        for (int i = 0; i < 2; ++i) {
            vkDestroyImageView(gpu.dev, inView[i], nullptr);
            vkDestroyImage(gpu.dev, inImg[i], nullptr);
            vkFreeMemory(gpu.dev, inMem[i], nullptr);
        }
        vkDestroyImageView(gpu.dev, outView, nullptr);
        vkDestroyImage(gpu.dev, outImg, nullptr);
        vkFreeMemory(gpu.dev, outMem, nullptr);
    }

    // ===== TEST B: 1920x1080 Linear FP16 HDR (scRGB specular > 1.0 preserved!) =====
    {
        const int W = 1920, H = 1080;
        VkImage inImg[2]{}, outImg{};
        VkDeviceMemory inMem[2]{}, outMem{};
        VkImageView inView[2]{}, outView{};
        for (int i = 0; i < 2; ++i) {
            gpu.makeTex(W, H, VK_FORMAT_R16G16B16A16_SFLOAT,
                        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        inImg[i], inMem[i], inView[i]);
        }
        gpu.makeTex(W, H, VK_FORMAT_R16G16B16A16_SFLOAT,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                    outImg, outMem, outView);

        VkBuffer upBuf{}, dlBuf{};
        VkDeviceMemory upMem{}, dlMem{};
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(W) * H * 8;
        void* upPtr = nullptr;
        void* dlPtr = nullptr;
        gpu.makeBuf(bytes * 2, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, upBuf, upMem, &upPtr);
        gpu.makeBuf(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, dlBuf, dlMem, &dlPtr);

        auto paintHdr = [&](uint16_t* dst, int boxX) {
            const uint16_t bg = floatToHalf(0.08f);
            const uint16_t hi = floatToHalf(3.50f); // HDR specular > 1.0!
            const uint16_t one = floatToHalf(1.0f);
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    const bool inBox = (y >= 480 && y < 600 && x >= boxX && x < boxX + 120);
                    const uint16_t v = inBox ? hi : bg;
                    const size_t idx = (static_cast<size_t>(y) * W + x) * 4;
                    dst[idx + 0] = v; dst[idx + 1] = v; dst[idx + 2] = v; dst[idx + 3] = one;
                }
            }
        };
        auto* u16 = static_cast<uint16_t*>(upPtr);
        paintHdr(u16, 400);
        paintHdr(u16 + (bytes / 2), 460);

        SkyFgEngine eng;
        EngineConfig cfg{ W, H, 75, 1 /* linear FP16 */, 0, true /* isHdr */ };
        std::string err;
        CHECK(eng.init(gpu.phys, gpu.dev, gpu.makeDispatch(), cfg, err), err.c_str());

        VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr };
        vkResetCommandBuffer(gpu.cmd, 0);
        vkBeginCommandBuffer(gpu.cmd, &bi);
        eng.beginFrameBatch();
        for (int i = 0; i < 2; ++i) {
            gpu.barrier(inImg[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy r{};
            r.bufferOffset = i * bytes;
            r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            r.imageExtent = { static_cast<uint32_t>(W), static_cast<uint32_t>(H), 1u };
            vkCmdCopyBufferToImage(gpu.cmd, upBuf, inImg[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
            gpu.barrier(inImg[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        eng.recordBuildPyramid(gpu.cmd, 0, inView[0]);
        eng.recordBuildPyramid(gpu.cmd, 1, inView[1]);
        eng.recordEstimatePair(gpu.cmd, 0, 1);
        gpu.barrier(outImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        eng.recordSynthesize(gpu.cmd, inView[0], inView[1], 0, 1, 0.5f, 0.85f, false, outView);
        gpu.barrier(outImg, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy dl{};
        dl.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        dl.imageExtent = { static_cast<uint32_t>(W), static_cast<uint32_t>(H), 1u };
        vkCmdCopyImageToBuffer(gpu.cmd, outImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dlBuf, 1, &dl);
        gpu.submitAndWait();

        auto* fp16 = static_cast<const uint16_t*>(dlPtr);
        float peak = 0.0f;
        double sumX = 0.0; int cnt = 0;
        for (int x = 350; x < 650; ++x) {
            const float r = halfToFloat(fp16[(540 * W + x) * 4 + 0]);
            if (r > peak) peak = r;
            if (r > 2.0f) { sumX += x; cnt++; }
        }
        const double hdrMidX = (cnt > 0) ? (sumX / cnt) : -1.0; // frame0 center=460, frame1=520 -> mid=490
        std::printf("[8] 1920x1080 Linear FP16 HDR: Midpoint X=%.1f (~490), Peak HDR=%.2f (input 3.50)\n", hdrMidX, peak);
        CHECK(peak > 3.0f, "HDR specular > 1.0 preserved without SDR clamping");
        CHECK(std::abs(hdrMidX - 490.0) < 5.0, "HDR midpoint tracking accurate");

        eng.cleanup();
        vkDestroyBuffer(gpu.dev, upBuf, nullptr); vkFreeMemory(gpu.dev, upMem, nullptr);
        vkDestroyBuffer(gpu.dev, dlBuf, nullptr); vkFreeMemory(gpu.dev, dlMem, nullptr);
        for (int i = 0; i < 2; ++i) {
            vkDestroyImageView(gpu.dev, inView[i], nullptr);
            vkDestroyImage(gpu.dev, inImg[i], nullptr);
            vkFreeMemory(gpu.dev, inMem[i], nullptr);
        }
        vkDestroyImageView(gpu.dev, outView, nullptr);
        vkDestroyImage(gpu.dev, outImg, nullptr);
        vkFreeMemory(gpu.dev, outMem, nullptr);
    }
}

} // namespace

int main(int argc, char** argv) {
    testConfigAndPacer();
    if (argc > 1) {
        testLayerAbi(argv[1]);
    }
    GpuHarness gpu;
    CHECK(gpu.init(), "Failed to initialize Vulkan 1.2 device");
    runGpuSuite(gpu);
    std::printf("\nALL SKYFG v%s TESTS PASSED!\n", SKYFG_VERSION_STR);
    return 0;
}
