/**
 * skyfg_bench.cpp — Local Windows/Linux Vulkan 1.2 GPU Benchmark & Visual Quality Harness
 * for SkyFgEngine (Steam Deck 1280x800 testing).
 *
 * Reads raw RGBA8 frames (frame0.raw, frame1.raw, frame2.raw), runs SkyFgEngine on the
 * real local Vulkan GPU (warming up temporal prior on 0->1, then synthesizing 1->2 at t=0.5),
 * writes output RGBA8 (out.raw), and prints exact GPU timestamp profiling (ms) over N iterations!
 */

#include "skyfg_engine.h"

#include <vulkan/vulkan.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

struct VkLoader {
#ifdef _WIN32
    HMODULE lib = nullptr;
#else
    void* lib = nullptr;
#endif
    PFN_vkGetInstanceProcAddr gipa = nullptr;

    bool init() {
#ifdef _WIN32
        lib = LoadLibraryA("vulkan-1.dll");
        if (!lib) return false;
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr"));
#else
        lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!lib) return false;
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
#endif
        return gipa != nullptr;
    }
};

uint32_t findMem(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags req) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & req) == req)) return i;
    }
    return UINT32_MAX;
}

bool readRaw(const std::string& path, std::vector<uint8_t>& out, size_t expectedBytes) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.resize(expectedBytes);
    f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(expectedBytes));
    return f.gcount() == static_cast<std::streamsize>(expectedBytes);
}

bool writeRaw(const std::string& path, const std::vector<uint8_t>& data) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return f.good();
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 8) {
        std::cerr << "Usage: skyfg_bench <w> <h> <flowScalePct> <benchIters> <f0.raw> <f1.raw> <f2.raw> <out.raw> [hudProtect]\n";
        return 2;
    }
    const int W = std::atoi(argv[1]);
    const int H = std::atoi(argv[2]);
    const int flowPct = std::atoi(argv[3]);
    const int benchIters = std::atoi(argv[4]);
    const std::string f0Path = argv[5];
    const std::string f1Path = argv[6];
    const std::string f2Path = argv[7];
    const std::string outPath = (argc >= 9) ? argv[8] : "";
    const float hudProtect = (argc >= 10) ? static_cast<float>(std::atof(argv[9])) : 0.85f;
    const size_t imgBytes = static_cast<size_t>(W) * static_cast<size_t>(H) * 4u;

    std::vector<uint8_t> raw0, raw1, raw2;
    if (!readRaw(f0Path, raw0, imgBytes) || !readRaw(f1Path, raw1, imgBytes) || !readRaw(f2Path, raw2, imgBytes)) {
        std::cerr << "Failed to read raw RGBA8 input files\n";
        return 1;
    }

    VkLoader loader;
    if (!loader.init()) {
        std::cerr << "Failed to load Vulkan loader\n";
        return 1;
    }

    auto CreateInstance = reinterpret_cast<PFN_vkCreateInstance>(loader.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    VkApplicationInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "SkyFG Bench";
    ai.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    VkInstance inst = VK_NULL_HANDLE;
    if (CreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) {
        std::cerr << "vkCreateInstance failed\n";
        return 1;
    }

#define LOADI(name) auto p_##name = reinterpret_cast<PFN_##name>(loader.gipa(inst, #name))
    LOADI(vkDestroyInstance);
    LOADI(vkEnumeratePhysicalDevices);
    LOADI(vkGetPhysicalDeviceProperties);
    LOADI(vkGetPhysicalDeviceMemoryProperties);
    LOADI(vkGetPhysicalDeviceQueueFamilyProperties);
    LOADI(vkCreateDevice);
    LOADI(vkGetDeviceProcAddr);

    uint32_t devCount = 0;
    p_vkEnumeratePhysicalDevices(inst, &devCount, nullptr);
    if (devCount == 0) {
        std::cerr << "No Vulkan physical devices\n";
        return 1;
    }
    std::vector<VkPhysicalDevice> physDevs(devCount);
    p_vkEnumeratePhysicalDevices(inst, &devCount, physDevs.data());
    VkPhysicalDevice phys = physDevs[0];
    VkPhysicalDeviceProperties props{};
    p_vkGetPhysicalDeviceProperties(phys, &props);
    VkPhysicalDeviceMemoryProperties memProps{};
    p_vkGetPhysicalDeviceMemoryProperties(phys, &memProps);

    uint32_t qfCount = 0;
    p_vkGetPhysicalDeviceQueueFamilyProperties(phys, &qfCount, nullptr);
    std::vector<VkQueueFamilyProperties> qfs(qfCount);
    p_vkGetPhysicalDeviceQueueFamilyProperties(phys, &qfCount, qfs.data());
    uint32_t qf = UINT32_MAX;
    for (uint32_t i = 0; i < qfCount; ++i) {
        if ((qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qfs[i].queueFlags & VK_QUEUE_TRANSFER_BIT)) {
            qf = i;
            break;
        }
    }
    if (qf == UINT32_MAX) {
        std::cerr << "No compute+transfer queue\n";
        return 1;
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo dqci{};
    dqci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    dqci.queueFamilyIndex = qf;
    dqci.queueCount = 1;
    dqci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &dqci;
    VkDevice dev = VK_NULL_HANDLE;
    if (p_vkCreateDevice(phys, &dci, nullptr, &dev) != VK_SUCCESS) {
        std::cerr << "vkCreateDevice failed\n";
        return 1;
    }

#define LOADD(name) auto p_##name = reinterpret_cast<PFN_##name>(p_vkGetDeviceProcAddr(dev, #name))
    LOADD(vkDestroyDevice);
    LOADD(vkDeviceWaitIdle);
    LOADD(vkGetDeviceQueue);
    LOADD(vkCreateCommandPool);
    LOADD(vkDestroyCommandPool);
    LOADD(vkAllocateCommandBuffers);
    LOADD(vkBeginCommandBuffer);
    LOADD(vkEndCommandBuffer);
    LOADD(vkResetCommandBuffer);
    LOADD(vkQueueSubmit);
    LOADD(vkCreateFence);
    LOADD(vkDestroyFence);
    LOADD(vkWaitForFences);
    LOADD(vkResetFences);
    LOADD(vkCreateImage);
    LOADD(vkDestroyImage);
    LOADD(vkGetImageMemoryRequirements);
    LOADD(vkBindImageMemory);
    LOADD(vkCreateImageView);
    LOADD(vkDestroyImageView);
    LOADD(vkCreateBuffer);
    LOADD(vkDestroyBuffer);
    LOADD(vkGetBufferMemoryRequirements);
    LOADD(vkBindBufferMemory);
    LOADD(vkAllocateMemory);
    LOADD(vkFreeMemory);
    LOADD(vkMapMemory);
    LOADD(vkUnmapMemory);
    LOADD(vkCmdPipelineBarrier);
    LOADD(vkCmdCopyBufferToImage);
    LOADD(vkCmdCopyImageToBuffer);
    LOADD(vkCreateQueryPool);
    LOADD(vkDestroyQueryPool);
    LOADD(vkCmdResetQueryPool);
    LOADD(vkCmdWriteTimestamp);
    LOADD(vkGetQueryPoolResults);

    skyfg::VkDispatch vk{};
    vk.getPhysicalDeviceMemoryProperties = p_vkGetPhysicalDeviceMemoryProperties;
    vk.createImage = p_vkCreateImage;
    vk.destroyImage = p_vkDestroyImage;
    vk.getImageMemoryRequirements = p_vkGetImageMemoryRequirements;
    vk.bindImageMemory = p_vkBindImageMemory;
    vk.createImageView = p_vkCreateImageView;
    vk.destroyImageView = p_vkDestroyImageView;
    vk.createBuffer = p_vkCreateBuffer;
    vk.destroyBuffer = p_vkDestroyBuffer;
    vk.getBufferMemoryRequirements = p_vkGetBufferMemoryRequirements;
    vk.bindBufferMemory = p_vkBindBufferMemory;
    vk.allocateMemory = p_vkAllocateMemory;
    vk.freeMemory = p_vkFreeMemory;
    vk.createSampler = reinterpret_cast<PFN_vkCreateSampler>(p_vkGetDeviceProcAddr(dev, "vkCreateSampler"));
    vk.destroySampler = reinterpret_cast<PFN_vkDestroySampler>(p_vkGetDeviceProcAddr(dev, "vkDestroySampler"));
    vk.createShaderModule = reinterpret_cast<PFN_vkCreateShaderModule>(p_vkGetDeviceProcAddr(dev, "vkCreateShaderModule"));
    vk.destroyShaderModule = reinterpret_cast<PFN_vkDestroyShaderModule>(p_vkGetDeviceProcAddr(dev, "vkDestroyShaderModule"));
    vk.createDescriptorSetLayout = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(p_vkGetDeviceProcAddr(dev, "vkCreateDescriptorSetLayout"));
    vk.destroyDescriptorSetLayout = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(p_vkGetDeviceProcAddr(dev, "vkDestroyDescriptorSetLayout"));
    vk.createPipelineLayout = reinterpret_cast<PFN_vkCreatePipelineLayout>(p_vkGetDeviceProcAddr(dev, "vkCreatePipelineLayout"));
    vk.destroyPipelineLayout = reinterpret_cast<PFN_vkDestroyPipelineLayout>(p_vkGetDeviceProcAddr(dev, "vkDestroyPipelineLayout"));
    vk.createComputePipelines = reinterpret_cast<PFN_vkCreateComputePipelines>(p_vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
    vk.destroyPipeline = reinterpret_cast<PFN_vkDestroyPipeline>(p_vkGetDeviceProcAddr(dev, "vkDestroyPipeline"));
    vk.createDescriptorPool = reinterpret_cast<PFN_vkCreateDescriptorPool>(p_vkGetDeviceProcAddr(dev, "vkCreateDescriptorPool"));
    vk.destroyDescriptorPool = reinterpret_cast<PFN_vkDestroyDescriptorPool>(p_vkGetDeviceProcAddr(dev, "vkDestroyDescriptorPool"));
    vk.resetDescriptorPool = reinterpret_cast<PFN_vkResetDescriptorPool>(p_vkGetDeviceProcAddr(dev, "vkResetDescriptorPool"));
    vk.allocateDescriptorSets = reinterpret_cast<PFN_vkAllocateDescriptorSets>(p_vkGetDeviceProcAddr(dev, "vkAllocateDescriptorSets"));
    vk.updateDescriptorSets = reinterpret_cast<PFN_vkUpdateDescriptorSets>(p_vkGetDeviceProcAddr(dev, "vkUpdateDescriptorSets"));
    vk.cmdBindPipeline = reinterpret_cast<PFN_vkCmdBindPipeline>(p_vkGetDeviceProcAddr(dev, "vkCmdBindPipeline"));
    vk.cmdBindDescriptorSets = reinterpret_cast<PFN_vkCmdBindDescriptorSets>(p_vkGetDeviceProcAddr(dev, "vkCmdBindDescriptorSets"));
    vk.cmdPushConstants = reinterpret_cast<PFN_vkCmdPushConstants>(p_vkGetDeviceProcAddr(dev, "vkCmdPushConstants"));
    vk.cmdDispatch = reinterpret_cast<PFN_vkCmdDispatch>(p_vkGetDeviceProcAddr(dev, "vkCmdDispatch"));
    vk.cmdPipelineBarrier = p_vkCmdPipelineBarrier;
    vk.cmdClearColorImage = reinterpret_cast<PFN_vkCmdClearColorImage>(p_vkGetDeviceProcAddr(dev, "vkCmdClearColorImage"));
    vk.cmdFillBuffer = reinterpret_cast<PFN_vkCmdFillBuffer>(p_vkGetDeviceProcAddr(dev, "vkCmdFillBuffer"));

    VkQueue queue = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(dev, qf, 0, &queue);

    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = qf;
    VkCommandPool pool = VK_NULL_HANDLE;
    p_vkCreateCommandPool(dev, &cpci, nullptr, &pool);

    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    p_vkAllocateCommandBuffers(dev, &cbai, &cmd);

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    p_vkCreateFence(dev, &fci, nullptr, &fence);

    // Query pool for up to 32 per-stage timestamps
    constexpr uint32_t kMaxStamps = 32;
    VkQueryPoolCreateInfo qpci{};
    qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpci.queryCount = kMaxStamps;
    VkQueryPool qpool = VK_NULL_HANDLE;
    p_vkCreateQueryPool(dev, &qpci, nullptr, &qpool);

    struct Img {
        VkImage img = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    auto makeImg = [&](VkImageUsageFlags usage) -> Img {
        Img r{};
        VkImageCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ci.extent = { static_cast<uint32_t>(W), static_cast<uint32_t>(H), 1u };
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = usage;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        p_vkCreateImage(dev, &ci, nullptr, &r.img);
        VkMemoryRequirements mr{};
        p_vkGetImageMemoryRequirements(dev, r.img, &mr);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = findMem(memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        p_vkAllocateMemory(dev, &mai, nullptr, &r.mem);
        p_vkBindImageMemory(dev, r.img, r.mem, 0);
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = r.img;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        p_vkCreateImageView(dev, &ivci, nullptr, &r.view);
        return r;
    };

    Img img0 = makeImg(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Img img1 = makeImg(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Img img2 = makeImg(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Img imgOut = makeImg(VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

    // Staging buffer
    VkBuffer stageBuf = VK_NULL_HANDLE;
    VkDeviceMemory stageMem = VK_NULL_HANDLE;
    {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = imgBytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        p_vkCreateBuffer(dev, &bci, nullptr, &stageBuf);
        VkMemoryRequirements mr{};
        p_vkGetBufferMemoryRequirements(dev, stageBuf, &mr);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = findMem(memProps, mr.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        p_vkAllocateMemory(dev, &mai, nullptr, &stageMem);
        p_vkBindBufferMemory(dev, stageBuf, stageMem, 0);
    }

    auto barrier = [&](VkImage img, VkImageLayout oldL, VkImageLayout newL,
                       VkPipelineStageFlags ss, VkAccessFlags sa,
                       VkPipelineStageFlags ds, VkAccessFlags da) {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = oldL;
        b.newLayout = newL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        b.srcAccessMask = sa;
        b.dstAccessMask = da;
        p_vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
    };

    auto uploadImg = [&](const std::vector<uint8_t>& src, Img& dst) {
        void* p = nullptr;
        p_vkMapMemory(dev, stageMem, 0, imgBytes, 0, &p);
        std::memcpy(p, src.data(), imgBytes);
        p_vkUnmapMemory(dev, stageMem);

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        p_vkResetCommandBuffer(cmd, 0);
        p_vkBeginCommandBuffer(cmd, &bi);
        barrier(dst.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy bic{};
        bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        bic.imageExtent = { static_cast<uint32_t>(W), static_cast<uint32_t>(H), 1u };
        p_vkCmdCopyBufferToImage(cmd, stageBuf, dst.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
        barrier(dst.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        p_vkEndCommandBuffer(cmd);
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        p_vkResetFences(dev, 1, &fence);
        p_vkQueueSubmit(queue, 1, &si, fence);
        p_vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX);
    };

    uploadImg(raw0, img0);
    uploadImg(raw1, img1);
    uploadImg(raw2, img2);

    skyfg::EngineConfig ecfg{};
    ecfg.width = W;
    ecfg.height = H;
    ecfg.flowScalePercent = flowPct;
    ecfg.transferMode = 0;
    ecfg.colorMatrix = 0;
    ecfg.isHdr = false;

    skyfg::SkyFgEngine engine;
    std::string err;
    if (!engine.init(phys, dev, vk, ecfg, err)) {
        std::cerr << "SkyFgEngine::init failed: " << err << "\n";
        return 1;
    }

    auto submitOne = [&](auto&& recordFn) {
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        p_vkResetCommandBuffer(cmd, 0);
        p_vkBeginCommandBuffer(cmd, &bi);
        recordFn();
        p_vkEndCommandBuffer(cmd);
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        p_vkResetFences(dev, 1, &fence);
        p_vkQueueSubmit(queue, 1, &si, fence);
        p_vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX);
    };

    // Warmup pair 0 -> 1 to populate temporal flow prior
    engine.beginFrameBatch();
    submitOne([&]() {
        barrier(imgOut.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        engine.recordBuildPyramid(cmd, 0, img0.view);
        engine.recordBuildPyramid(cmd, 1, img1.view);
        engine.recordEstimatePair(cmd, 0, 1);
    });
    engine.promoteTemporalPrior();

    // Synthesize pair 1 -> 2 at t = 0.5 and readback result
    engine.beginFrameBatch();
    submitOne([&]() {
        engine.recordBuildPyramid(cmd, 0, img2.view);
        engine.recordEstimatePair(cmd, 1, 0);
        engine.recordSynthesize(cmd, img1.view, img2.view, 1, 0, 0.5f, hudProtect, false, imgOut.view, true);
    });

    if (!outPath.empty()) {
        submitOne([&]() {
            barrier(imgOut.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            VkBufferImageCopy bic{};
            bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            bic.imageExtent = { static_cast<uint32_t>(W), static_cast<uint32_t>(H), 1u };
            p_vkCmdCopyImageToBuffer(cmd, imgOut.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stageBuf, 1, &bic);
            barrier(imgOut.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        });
        void* p = nullptr;
        p_vkMapMemory(dev, stageMem, 0, imgBytes, 0, &p);
        std::vector<uint8_t> outBuf(imgBytes);
        std::memcpy(outBuf.data(), p, imgBytes);
        p_vkUnmapMemory(dev, stageMem);
        writeRaw(outPath, outBuf);
    }

    // GPU timestamp benchmark with detailed per-pass breakdown!
    struct StampCtx {
        PFN_vkCmdWriteTimestamp writeTs;
        VkQueryPool qpool;
        uint32_t count = 0;
        const char* names[kMaxStamps]{};
    } sctx{ p_vkCmdWriteTimestamp, qpool, 0, {} };

    auto stampCb = [](void* u, VkCommandBuffer c, const char* name) {
        auto* sc = static_cast<StampCtx*>(u);
        if (sc->count < kMaxStamps) {
            sc->names[sc->count] = name;
            sc->writeTs(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, sc->qpool, sc->count);
            sc->count++;
        }
    };

    double sumPyr = 0.0, sumEst = 0.0, sumSyn = 0.0, sumTot = 0.0, sumCpu = 0.0;
    double stageSum[kMaxStamps]{};
    uint32_t stageCount = 0;
    const double tsPeriodMs = static_cast<double>(props.limits.timestampPeriod) * 1e-6;
    const int warmupIters = 5;
    engine.setStageStampHook(stampCb, &sctx);
    for (int it = 0; it < warmupIters + benchIters; ++it) {
        auto t0 = std::chrono::steady_clock::now();
        sctx.count = 0;
        engine.beginFrameBatch();
        uint32_t idxPyr = 0, idxEst = 0, idxSyn = 0;
        submitOne([&]() {
            p_vkCmdResetQueryPool(cmd, qpool, 0, kMaxStamps);
            sctx.names[0] = "start";
            p_vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qpool, 0);
            sctx.count = 1;
            engine.recordBuildPyramid(cmd, 0, img2.view);
            idxPyr = sctx.count;
            stampCb(&sctx, cmd, "build_pyr");
            engine.recordEstimatePair(cmd, 1, 0);
            idxEst = sctx.count - 1;
            engine.recordSynthesize(cmd, img1.view, img2.view, 1, 0, 0.5f, hudProtect, false, imgOut.view, true);
            idxSyn = sctx.count - 1;
        });
        auto t1 = std::chrono::steady_clock::now();
        uint64_t ts[kMaxStamps]{};
        p_vkGetQueryPoolResults(dev, qpool, 0, sctx.count, sctx.count * sizeof(uint64_t), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        stageCount = sctx.count;
        if (it >= warmupIters) {
            sumPyr += static_cast<double>(ts[idxPyr] - ts[0]) * tsPeriodMs;
            sumEst += static_cast<double>(ts[idxEst] - ts[idxPyr]) * tsPeriodMs;
            sumSyn += static_cast<double>(ts[idxSyn] - ts[idxEst]) * tsPeriodMs;
            sumTot += static_cast<double>(ts[idxSyn] - ts[0]) * tsPeriodMs;
            sumCpu += std::chrono::duration<double, std::milli>(t1 - t0).count();
            for (uint32_t k = 1; k < stageCount; ++k) {
                stageSum[k] += static_cast<double>(ts[k] - ts[k - 1]) * tsPeriodMs;
            }
        }
    }
    engine.setStageStampHook(nullptr, nullptr);

    if (benchIters > 0) {
        const double inv = 1.0 / benchIters;
        std::printf(
            "BENCH gpu=\"%s\" res=%dx%d flow=%d%% L0=%dx%d pyr_ms=%.3f est_ms=%.3f synth_ms=%.3f total_gpu_ms=%.3f wall_ms=%.3f\n",
            props.deviceName, W, H, flowPct, engine.l0Width(), engine.l0Height(),
            sumPyr * inv, sumEst * inv, sumSyn * inv, sumTot * inv, sumCpu * inv);
        if (benchIters >= 20) {
            std::printf("STAGES:");
            for (uint32_t k = 1; k < stageCount; ++k) {
                std::printf(" %s=%.3f", sctx.names[k], stageSum[k] * inv);
            }
            std::printf("\n");
        }
    }

    engine.cleanup();
    p_vkDestroyQueryPool(dev, qpool, nullptr);
    p_vkDestroyFence(dev, fence, nullptr);
    p_vkDestroyCommandPool(dev, pool, nullptr);
    p_vkDestroyBuffer(dev, stageBuf, nullptr);
    p_vkFreeMemory(dev, stageMem, nullptr);
    for (Img* im : { &img0, &img1, &img2, &imgOut }) {
        p_vkDestroyImageView(dev, im->view, nullptr);
        p_vkDestroyImage(dev, im->img, nullptr);
        p_vkFreeMemory(dev, im->mem, nullptr);
    }
    p_vkDestroyDevice(dev, nullptr);
    p_vkDestroyInstance(inst, nullptr);
    return 0;
}
