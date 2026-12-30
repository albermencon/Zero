#include "pch.h"
#include "Graphics/backend/Vulkan/VulkanDevice.h"
#include "Graphics/Renderer/core/GpuEpochTracker.h"
#include "Graphics/backend/Vulkan/Buffer/VulkanBuffer.h"
#include "Graphics/backend/Vulkan/Texture/VulkanTexture.h"
#include "Engine/Graphics/MemoryDomain.h"
#include "Graphics/backend/Vulkan/Translator/VulkanTranslator.h"
#ifdef ZERO_ENABLE_IMGUI_TOOLS
#include "Engine/Graphics/ImGuiFrame.h"
#endif
#include <Engine/Graphics/FrameData.h>
#include <Engine/Math/Frustum.h>
#include "Graphics/Renderer/RenderInterfaceImpl.h"
#include <Engine/Core.h>
#include <Engine/Log.h>
#include <Engine/Profiler/Profiler.h>
#include <Engine/Window.h>
#include <Engine/Graphics/RenderResources.h>
#include <GLFW/glfw3.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <limits>
#include <thread>
#ifdef ZERO_ENABLE_IMGUI_TOOLS
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>
#endif

#ifdef ZERO_ENABLE_PROFILING
#include <cstdio>
#include <cstring>
#include <optional>
#endif

#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

/*
* TODO: Create a validation system for extensions and layers
* TODO: Make present mode configurable
*/

namespace Zero
{
    namespace
    {
        constexpr uint64_t kFrameFenceTimeoutNs = 500'000'000ULL;
        constexpr uint64_t kTransferFenceTimeoutNs = 2'000'000'000ULL;

        void StorePersistentStorageUsed(size_t freeCount) noexcept
        {
            auto& stats = RenderInterfaceImpl::Get();
            const uint32_t cap = stats.rgPersistentStorageCapacity.load(std::memory_order_relaxed);
            const uint32_t freeSlots = static_cast<uint32_t>(freeCount);
            stats.rgPersistentStorageUsed.store(cap >= freeSlots ? (cap - freeSlots) : 0u, std::memory_order_relaxed);
        }
    }

#ifdef ZERO_ENABLE_PROFILING
    namespace
    {
        const char* RenderPassPrefix(RHI::RenderPass pass) noexcept
        {
            switch (pass)
            {
            case RHI::RenderPass::DepthPrepass: return "Depth";
            case RHI::RenderPass::Sky:          return "Sky";
            case RHI::RenderPass::Opaque:       return "Opaque";
            case RHI::RenderPass::Transparent:  return "Transparent";
            case RHI::RenderPass::UI:           return "UI";
            default:                            return "Pass";
            }
        }

        const char* PresentModeName(vk::PresentModeKHR mode) noexcept
        {
            switch (mode)
            {
            case vk::PresentModeKHR::eImmediate:                return "Immediate";
            case vk::PresentModeKHR::eMailbox:                  return "Mailbox";
            case vk::PresentModeKHR::eFifo:                     return "Fifo";
            case vk::PresentModeKHR::eFifoRelaxed:              return "FifoRelaxed";
            case vk::PresentModeKHR::eSharedDemandRefresh:      return "SharedDemandRefresh";
            case vk::PresentModeKHR::eSharedContinuousRefresh:  return "SharedContinuousRefresh";
            default:                                            return "Unknown";
            }
        }

        void FormatPassPipelineLabel(char (&dst)[48], const char* prefix, const char* pipelineName) noexcept
        {
            const char* safePrefix = (prefix && prefix[0] != '\0') ? prefix : "Pass";
            const char* safeName = (pipelineName && pipelineName[0] != '\0') ? pipelineName : "Pipeline";
            std::snprintf(dst, sizeof(dst), "%s/%s", safePrefix, safeName);
            dst[sizeof(dst) - 1] = '\0';
        }

        class VulkanGpuZoneScope
        {
        public:
            VulkanGpuZoneScope(
                VulkanGpuProfiler* profiler,
#ifdef ZERO_ENABLE_TRACY
                TracyVkCtx tracyCtx,
#endif
                uint32_t frameIndex,
                vk::raii::CommandBuffer* cmd,
                const char* name
#ifdef ZERO_ENABLE_TRACY
                , uint32_t line,
                const char* file,
                const char* func
#endif
                )
                : m_profiler(profiler)
                , m_frameIndex(frameIndex)
                , m_cmd(cmd)
            {
                if (!m_cmd || (m_profiler && !m_profiler->IsEnabled()))
                    return;

                if (m_profiler)
                {
                    m_profiler->BeginZone(m_frameIndex, *m_cmd, name);
                    m_active = true;
                }
#ifdef ZERO_ENABLE_TRACY
                if (tracyCtx)
                {
                    m_tracyScope.emplace(
                        tracyCtx,
                        line,
                        file, std::strlen(file),
                        func, std::strlen(func),
                        name, std::strlen(name),
                        **m_cmd,
                        true
                    );
                }
#endif
            }

            ~VulkanGpuZoneScope()
            {
#ifdef ZERO_ENABLE_TRACY
                m_tracyScope.reset();
#endif
                if (m_active && m_profiler && m_cmd)
                    m_profiler->EndZone(m_frameIndex, *m_cmd);
            }

            VulkanGpuZoneScope(const VulkanGpuZoneScope&) = delete;
            VulkanGpuZoneScope& operator=(const VulkanGpuZoneScope&) = delete;

        private:
            VulkanGpuProfiler* m_profiler = nullptr;
            uint32_t m_frameIndex = 0;
            vk::raii::CommandBuffer* m_cmd = nullptr;
            bool m_active = false;
#ifdef ZERO_ENABLE_TRACY
            std::optional<tracy::VkCtxScope> m_tracyScope;
#endif
        };
    }

#ifdef ZERO_ENABLE_TRACY
    #define ZERO_VK_GPU_ZONE(varName, profilerPtr, frameIdx, cmdRef, zoneName) \
        VulkanGpuZoneScope varName(profilerPtr, m_tracyVkCtx, frameIdx, &(cmdRef), zoneName, TracyLine, TracyFile, TracyFunction)
    #define ZERO_VK_GPU_ZONE_EMPLACE(optVar, profilerPtr, frameIdx, cmdPtr, zoneName) \
        (optVar).emplace(profilerPtr, m_tracyVkCtx, frameIdx, cmdPtr, zoneName, TracyLine, TracyFile, TracyFunction)
#else
    #define ZERO_VK_GPU_ZONE(varName, profilerPtr, frameIdx, cmdRef, zoneName) \
        VulkanGpuZoneScope varName(profilerPtr, frameIdx, &(cmdRef), zoneName)
    #define ZERO_VK_GPU_ZONE_EMPLACE(optVar, profilerPtr, frameIdx, cmdPtr, zoneName) \
        (optVar).emplace(profilerPtr, frameIdx, cmdPtr, zoneName)
#endif
#else
    #define ZERO_VK_GPU_ZONE(varName, profilerPtr, frameIdx, cmdRef, zoneName) ((void)0)
    #define ZERO_VK_GPU_ZONE_EMPLACE(optVar, profilerPtr, frameIdx, cmdPtr, zoneName) ((void)0)
#endif

    VulkanDevice::VulkanDevice(Window* window)
        : m_instance()
        , m_surface(m_instance.Get(), *window)
        , m_physicaldevice(m_instance.Get())
        , m_device(m_surface.Get(), m_physicaldevice.Get(), m_physicaldevice.GetCapabilities())
        , m_swapchain(&m_device, &m_physicaldevice, &m_surface, window, window->GetPresentModePolicy())
        , m_commandcontext(&m_device)
        , m_syncobjects(&m_device, &m_swapchain)
        , m_Window(window)
        , m_currentPolicy(window->GetPresentModePolicy())
    {
        ZERO_CORE_INFO("Initializing Vulkan Device...");
        init();
    }

    VulkanDevice::~VulkanDevice()
    {
        m_device.Get().waitIdle();
        savePipelineCache();
#ifdef ZERO_ENABLE_TRACY
        if (m_tracyVkCtx)
        {
            TracyVkDestroy(m_tracyVkCtx);
            m_tracyVkCtx = nullptr;
        }
#endif
#ifdef ZERO_ENABLE_PROFILING
        m_gpuProfiler.Shutdown();
#endif
        for (auto& pool : m_graphTargets) for (auto& target : pool) DestroyTexture(target.texture);
        for (auto& pool : m_graphBuffers) for (auto& entry : pool) DestroyBuffer(entry.buffer);
        m_uiRenderer.Shutdown();
        for (auto& slot : m_transferSlots)
        {
            slot.cmd.clear();
            slot.fence.clear();
        }
        m_stagingSlab.resetAllSlots();
        m_commandcontext.GetCommandPool().reset();
        m_bindlessDescriptorSet.clear();
        m_bindlessDescriptorPool.clear();
        m_bindlessSetLayout.clear();
        for (auto& sampler : m_bindlessSamplers)
            sampler.clear();
        destroyDepthResources();
        if (m_captureBuffer.buffer != VK_NULL_HANDLE && m_memoryAllocator.GetAllocator() != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(m_memoryAllocator.GetAllocator(), m_captureBuffer.buffer, m_captureBuffer.allocation);
            m_captureBuffer.buffer = VK_NULL_HANDLE;
            m_captureBuffer.allocation = VK_NULL_HANDLE;
            m_captureBuffer.mapped = nullptr;
        }
        destroyFrameArena();
        if (m_stagingBuffer != VK_NULL_HANDLE && m_memoryAllocator.GetAllocator() != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(m_memoryAllocator.GetAllocator(), m_stagingBuffer, m_stagingAllocation);
            m_stagingBuffer = VK_NULL_HANDLE;
            m_stagingAllocation = VK_NULL_HANDLE;
            m_stagingMappedPtr = nullptr;
        }
        m_memoryAllocator.Shutdown();
        m_pipelineCache.clear();
    }

    void VulkanDevice::initPipelineCache()
    {
        const vk::PhysicalDeviceProperties props = m_physicaldevice.Get().getProperties();
        m_pipelineCacheKey = {};
        m_pipelineCacheKey.backendId = kPipelineCacheBackendVulkan;
        m_pipelineCacheKey.vendorId = props.vendorID;
        m_pipelineCacheKey.deviceId = props.deviceID;
        m_pipelineCacheKey.driverVersion = props.driverVersion;
        std::memcpy(m_pipelineCacheKey.pipelineCacheUuid, props.pipelineCacheUUID.data(), sizeof(m_pipelineCacheKey.pipelineCacheUuid));

        m_pipelineCachePath = std::filesystem::path("cache") / "pipelines" / FormatPipelineCacheFilename(m_pipelineCacheKey);
        const std::vector<uint8_t> initialData = LoadPipelineCacheFile(m_pipelineCachePath, m_pipelineCacheKey);

        vk::PipelineCacheCreateInfo cacheInfo{};
        if (!initialData.empty())
        {
            cacheInfo.initialDataSize = initialData.size();
            cacheInfo.pInitialData = initialData.data();
        }

        try
        {
            m_pipelineCache = vk::raii::PipelineCache(m_device.Get(), cacheInfo);
            if (!initialData.empty())
                ZERO_CORE_INFO("Loaded Vulkan pipeline cache ({} bytes): {}", initialData.size(), m_pipelineCachePath.string());
            else
                ZERO_CORE_INFO("Initialized empty Vulkan pipeline cache: {}", m_pipelineCachePath.string());
        }
        catch (const std::exception& e)
        {
            ZERO_CORE_WARN("Failed to initialize Vulkan pipeline cache from disk ({}). Falling back to empty cache.", e.what());
            vk::PipelineCacheCreateInfo emptyInfo{};
            try
            {
                m_pipelineCache = vk::raii::PipelineCache(m_device.Get(), emptyInfo);
            }
            catch (const std::exception& fallbackError)
            {
                ZERO_CORE_ERROR("Failed to create empty Vulkan pipeline cache: {}", fallbackError.what());
                m_pipelineCache = nullptr;
            }
        }
    }

    void VulkanDevice::savePipelineCache() noexcept
    {
        if (!*m_pipelineCache || m_pipelineCachePath.empty())
            return;

        try
        {
            const std::vector<uint8_t> cacheData = m_pipelineCache.getData();
            if (cacheData.empty())
                return;

            if (SavePipelineCacheFileAtomic(m_pipelineCachePath, m_pipelineCacheKey, cacheData))
                ZERO_CORE_INFO("Saved Vulkan pipeline cache ({} bytes): {}", cacheData.size(), m_pipelineCachePath.string());
            else
                ZERO_CORE_WARN("Failed to persist Vulkan pipeline cache to {}", m_pipelineCachePath.string());
        }
        catch (const std::exception& e)
        {
            ZERO_CORE_WARN("Exception while saving Vulkan pipeline cache: {}", e.what());
        }
        catch (...)
        {
            ZERO_CORE_WARN("Unknown exception while saving Vulkan pipeline cache.");
        }
    }

    void VulkanDevice::initBindlessTextures()
    {
        const auto& device = m_device.Get();
        m_bindlessCapacity = m_physicaldevice.GetMaxBindlessSampledImages();
        const float maxSamplerAniso = m_physicaldevice.Get().getProperties().limits.maxSamplerAnisotropy;
        const bool supportsAniso = m_physicaldevice.Get().getFeatures().samplerAnisotropy && (maxSamplerAniso >= 2.0f);
        std::array<vk::Sampler, 4> samplers{};
        for (uint32_t i = 0; i < samplers.size(); ++i)
        {
            const auto id = static_cast<SamplerId>(i);
            const bool linear = id == SamplerId::LinearClamp || id == SamplerId::LinearRepeat;
            const bool repeat = id == SamplerId::LinearRepeat || id == SamplerId::NearestRepeat;
            const bool useAniso = (id == SamplerId::LinearRepeat) && supportsAniso;
            vk::SamplerCreateInfo info{};
            info.magFilter = info.minFilter = linear ? vk::Filter::eLinear : vk::Filter::eNearest;
            info.mipmapMode = linear ? vk::SamplerMipmapMode::eLinear : vk::SamplerMipmapMode::eNearest;
            info.addressModeU = info.addressModeV = info.addressModeW =
                repeat ? vk::SamplerAddressMode::eRepeat : vk::SamplerAddressMode::eClampToEdge;
            info.anisotropyEnable = useAniso ? VK_TRUE : VK_FALSE;
            info.maxAnisotropy = useAniso ? std::min(maxSamplerAniso, 16.0f) : 1.0f;
            info.maxLod = VK_LOD_CLAMP_NONE;
            m_bindlessSamplers[i] = vk::raii::Sampler(device, info);
            samplers[i] = *m_bindlessSamplers[i];
        }

        constexpr auto stages = vk::ShaderStageFlagBits::eAll;
        const uint32_t storageCapacity = m_physicaldevice.GetStorageCapacity();
        std::array<vk::DescriptorSetLayoutBinding, 6> bindings{};
        std::array<vk::DescriptorBindingFlags, 6> flags{};
        uint32_t bindingCount = 0;

        constexpr auto images = vk::DescriptorBindingFlagBits::ePartiallyBound |
                                vk::DescriptorBindingFlagBits::eUpdateAfterBind;

        bindings[bindingCount] = { 0, vk::DescriptorType::eSampledImage, m_bindlessCapacity, stages };
        flags[bindingCount++] = images;
        bindings[bindingCount] = { 1, vk::DescriptorType::eSampledImage, m_bindlessCapacity, stages };
        flags[bindingCount++] = images;
        bindings[bindingCount] = { 2, vk::DescriptorType::eSampler, 4, stages, samplers.data() };
        flags[bindingCount++] = {};
        if (storageCapacity > 0)
        {
            bindings[bindingCount] = { 3, vk::DescriptorType::eStorageImage, storageCapacity, vk::ShaderStageFlagBits::eCompute };
            flags[bindingCount++] = images;
        }
        bindings[bindingCount] = { 4, vk::DescriptorType::eSampledImage, m_bindlessCapacity, stages };
        flags[bindingCount++] = images;
        bindings[bindingCount] = { 5, vk::DescriptorType::eSampledImage, m_bindlessCapacity, stages };
        flags[bindingCount++] = images;

        vk::DescriptorSetLayoutBindingFlagsCreateInfo bindingFlags{ bindingCount, flags.data() };
        vk::DescriptorSetLayoutCreateInfo layoutInfo{
            vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool, bindingCount, bindings.data(), &bindingFlags };
        m_bindlessSetLayout = vk::raii::DescriptorSetLayout(device, layoutInfo);

        const vk::DescriptorPoolSize sizes[] = {
            { vk::DescriptorType::eSampledImage, 4 * m_bindlessCapacity },
            { vk::DescriptorType::eSampler, 4 },
            { vk::DescriptorType::eStorageImage, storageCapacity }
        };
        const uint32_t poolSizeCount = storageCapacity > 0 ? 3u : 2u;
        vk::DescriptorPoolCreateInfo poolInfo{
            vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind | vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
            1, poolSizeCount, sizes };
        m_bindlessDescriptorPool = vk::raii::DescriptorPool(device, poolInfo);
        vk::DescriptorSetAllocateInfo alloc{ *m_bindlessDescriptorPool, 1, &*m_bindlessSetLayout };
        m_bindlessDescriptorSet = std::move(vk::raii::DescriptorSets(device, alloc).front());

        const uint32_t totalStorage = m_physicaldevice.GetStorageCapacity();
        m_transientStoragePerSlot = totalStorage >= 6u
            ? ((totalStorage * 2u / 3u) / MAX_FRAMES_IN_FLIGHT)
            : (totalStorage / MAX_FRAMES_IN_FLIGHT);
        m_freePersistentStorageSlots.clear();
        m_persistentStorageSlots.clear();
        const uint32_t persistentStart = m_transientStoragePerSlot * MAX_FRAMES_IN_FLIGHT;
        auto& stats = RenderInterfaceImpl::Get();
        stats.rgTransientStoragePerSlot.store(m_transientStoragePerSlot, std::memory_order_relaxed);
        stats.rgPersistentStorageCapacity.store(totalStorage - persistentStart, std::memory_order_relaxed);
        stats.rgPersistentStorageUsed.store(0u, std::memory_order_relaxed);
        for (uint32_t s = totalStorage; s > persistentStart; --s)
            m_freePersistentStorageSlots.push_back(s - 1u);
    }

    void VulkanDevice::RegisterBindlessTexture(uint32_t slotIndex, Texture* texture)
    {
        if (!slotIndex || slotIndex >= GetBindlessCapacity() || !texture || !*m_bindlessDescriptorSet)
            return;

        auto* tex = static_cast<VulkanTexture*>(texture);
        if (hasUsage(tex->GetUsage(), ImageUsage::Storage) && tex->GetViewType() == ImageViewType::View2D)
        {
            vk::DescriptorImageInfo image{ nullptr, tex->GetImageView(), vk::ImageLayout::eGeneral };
            vk::WriteDescriptorSet sampleWrite{ *m_bindlessDescriptorSet, 0, slotIndex, 1,
                                                vk::DescriptorType::eSampledImage, &image };
            const uint32_t mipCount = tex->GetMipLevels();
            if (mipCount > 1 && tex->GetMipStorageViewCount() == mipCount)
            {
                if (m_freePersistentStorageSlots.size() >= mipCount)
                {
                    std::vector<uint32_t> slots;
                    slots.reserve(mipCount);
                    std::vector<vk::DescriptorImageInfo> infos;
                    infos.reserve(mipCount);
                    std::vector<vk::WriteDescriptorSet> writes;
                    writes.reserve(mipCount + 1);
                    writes.push_back(sampleWrite);
                    for (uint32_t mip = 0; mip < mipCount; ++mip)
                    {
                        const uint32_t storageSlot = m_freePersistentStorageSlots.back();
                        m_freePersistentStorageSlots.pop_back();
                        slots.push_back(storageSlot);
                        infos.push_back(vk::DescriptorImageInfo{ nullptr, tex->GetMipStorageImageView(mip), vk::ImageLayout::eGeneral });
                    }
                    for (uint32_t mip = 0; mip < mipCount; ++mip)
                    {
                        writes.push_back(vk::WriteDescriptorSet{
                            *m_bindlessDescriptorSet, 3, slots[mip], 1, vk::DescriptorType::eStorageImage, &infos[mip]
                        });
                    }
                    m_device.Get().updateDescriptorSets(writes, nullptr);
                    m_persistentStorageSlots[tex] = std::move(slots);
                    StorePersistentStorageUsed(m_freePersistentStorageSlots.size());
                }
                else
                {
                    ZERO_CORE_ERROR("Insufficient persistent storage descriptor slots ({} needed, {} free)",
                                    mipCount, m_freePersistentStorageSlots.size());
                    m_device.Get().updateDescriptorSets(sampleWrite, nullptr);
                }
            }
            else if (!m_freePersistentStorageSlots.empty())
            {
                const uint32_t storageSlot = m_freePersistentStorageSlots.back();
                m_freePersistentStorageSlots.pop_back();
                m_persistentStorageSlots[tex] = { storageSlot };
                StorePersistentStorageUsed(m_freePersistentStorageSlots.size());
                vk::WriteDescriptorSet writes[] = {
                    sampleWrite,
                    { *m_bindlessDescriptorSet, 3, storageSlot, 1, vk::DescriptorType::eStorageImage, &image }
                };
                m_device.Get().updateDescriptorSets(writes, nullptr);
            }
            else
            {
                ZERO_CORE_ERROR("Insufficient persistent storage descriptor slots (1 needed, 0 free)");
                m_device.Get().updateDescriptorSets(sampleWrite, nullptr);
            }
            return;
        }

        uint32_t binding = 0u;
        switch (tex->GetViewType())
        {
        case ImageViewType::View2DArray: binding = 1u; break;
        case ImageViewType::ViewCube:    binding = 4u; break;
        case ImageViewType::View3D:      binding = 5u; break;
        default:                         binding = 0u; break;
        }
        vk::DescriptorImageInfo image{ nullptr, tex->GetImageView(), vk::ImageLayout::eShaderReadOnlyOptimal };
        vk::WriteDescriptorSet write{ *m_bindlessDescriptorSet, binding, slotIndex, 1,
                                      vk::DescriptorType::eSampledImage, &image };
        m_device.Get().updateDescriptorSets(write, nullptr);
    }

    uint32_t VulkanDevice::GetStorageBindlessIndex(Texture* texture, uint32_t mipLevel) const noexcept
    {
        if (!texture)
            return UINT32_MAX;
        const auto* tex = static_cast<const VulkanTexture*>(texture);
        const auto it = m_persistentStorageSlots.find(tex);
        if (it == m_persistentStorageSlots.end() || mipLevel >= it->second.size())
            return UINT32_MAX;
        return it->second[mipLevel];
    }

    void VulkanDevice::init() {
        m_memoryAllocator.Initialize(*m_instance.Get(), *m_physicaldevice.Get(), *m_device.Get());
        createDepthResources();

        ZERO_CORE_INFO("Memory allocator succesfully initialized");

        VkBufferCreateInfo stagingBufferInfo{};
        stagingBufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingBufferInfo.size = STAGING_BUFFER_SIZE;
        stagingBufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        stagingBufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo stagingAllocInfo{};
        stagingAllocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
        stagingAllocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VmaAllocationInfo allocResult{};
        VkResult stagingResult = vmaCreateBuffer(
            m_memoryAllocator.GetAllocator(),
            &stagingBufferInfo,
            &stagingAllocInfo,
            &m_stagingBuffer,
            &m_stagingAllocation,
            &allocResult
        );

        if (stagingResult == VK_SUCCESS && allocResult.pMappedData)
        {
            m_stagingMappedPtr = static_cast<uint8_t*>(allocResult.pMappedData);
            ZERO_CORE_INFO("Persistent staging buffer initialized ({} MB across {} frame slabs).",
                STAGING_BUFFER_SIZE / (1024 * 1024), MAX_FRAMES_IN_FLIGHT);
        }
        else
        {
            ZERO_CORE_ERROR("Failed to allocate persistent staging buffer.");
        }

        initFrameArena();
        initPipelineCache();
        initBindlessTextures();
        publishDepth();
        m_uiRenderer.Init(&m_device, &m_memoryAllocator, &m_commandcontext, *m_bindlessSamplers[0]);

#ifdef ZERO_ENABLE_PROFILING
        m_gpuProfiler.Init(m_physicaldevice.Get(), m_device.Get(), m_device.GetFamilyGraphicsIndex());
#endif
#ifdef ZERO_ENABLE_TRACY
        {
            vk::CommandBufferAllocateInfo tracyCmdAlloc{};
            tracyCmdAlloc.commandPool = *m_commandcontext.GetCommandPool();
            tracyCmdAlloc.level = vk::CommandBufferLevel::ePrimary;
            tracyCmdAlloc.commandBufferCount = 1;
            vk::raii::CommandBuffers tracyCmds(m_device.Get(), tracyCmdAlloc);

            m_tracyVkCtx = TracyVkContext(
                *m_instance.Get(),
                *m_physicaldevice.Get(),
                *m_device.Get(),
                *m_device.GetGraphicsQueue(),
                *tracyCmds[0],
                m_instance.Get().getDispatcher()->vkGetInstanceProcAddr,
                m_device.Get().getDispatcher()->vkGetDeviceProcAddr
            );
            if (m_tracyVkCtx)
            {
                constexpr const char kQueueName[] = "GraphicsQueue";
                TracyVkContextName(m_tracyVkCtx, kQueueName, sizeof(kQueueName) - 1);
            }
        }
#endif

        ZERO_CORE_INFO("Vulkan Device initialized successfully.");
    }

    void VulkanDevice::SwapBuffers()
    {
        ZERO_PROFILE_FUNCTION();

        if (m_frameSkipped)
        {
            m_frameSkipped = false;
            currentFrame = (currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;
            return;
        }

        vk::PresentInfoKHR presentInfo{};
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pWaitSemaphores = &*m_syncobjects.GetRenderFinishedSemaphores()[m_currentImageIndex];
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = &*m_swapchain.Get();
        presentInfo.pImageIndices = &m_currentImageIndex;

        vk::Result result = vk::Result::eSuccess;
        {
            ZERO_PROFILE_SCOPE("QueuePresent");
            result = m_device.GetPresentQueue().presentKHR(presentInfo);
        }

        if (result == vk::Result::eErrorOutOfDateKHR ||
            result == vk::Result::eSuboptimalKHR)
        {
            m_SwapChainDirty.store(true, std::memory_order_release);
        }

        currentFrame = (currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;
    }
    void VulkanDevice::pollCompletedEpochs() noexcept
    {
        const uint64_t currentCompleted = m_completedEpoch.load(std::memory_order_relaxed);
        std::array<bool, MAX_FRAMES_IN_FLIGHT> signaled{};
        const VkDevice rawDevice = static_cast<VkDevice>(*m_device.Get());
        const auto vkGetFenceStatusFn = m_device.Get().getDispatcher()->vkGetFenceStatus;
        for (uint32_t s = 0; s < MAX_FRAMES_IN_FLIGHT; ++s)
        {
            const uint64_t epoch = m_frameEpochs[s];
            if (epoch > currentCompleted)
            {
                const VkFence fence = static_cast<VkFence>(*m_syncobjects.GetInFlightFences()[s]);
                signaled[s] = (vkGetFenceStatusFn(rawDevice, fence) == VK_SUCCESS);
            }
            else
            {
                signaled[s] = false;
            }
        }
        const uint64_t safe = ComputeSafeCompletedEpoch(currentCompleted, m_frameEpochs, signaled);
        if (safe > currentCompleted)
        {
            m_completedEpoch.store(safe, std::memory_order_release);
            Zero::ScopedLock lock(m_frameArenaMutex);
            reclaimFrameArenaLocked(safe);
        }
    }

    bool VulkanDevice::BeginFrame()
    {
        ZERO_PROFILE_FUNCTION();
        pollCompletedEpochs();

        PresentModePolicy requestedPolicy = m_Window->GetPresentModePolicy();
        if (m_currentPolicy != requestedPolicy)
        {
            m_currentPolicy = requestedPolicy;
            m_SwapChainDirty.store(true, std::memory_order_release);
        }

        if (m_SwapChainDirty.load(std::memory_order_acquire) &&
            m_SwapChainDirty.exchange(false, std::memory_order_acq_rel))
        {
            if (!recreateSwapChain())
                m_SwapChainDirty.store(true, std::memory_order_release);
            return false;
        }

        // Keep fence time separate from swapchain acquisition and query collection.
#ifdef ZERO_ENABLE_PROFILING
        using Clock = std::chrono::steady_clock;
        using Milliseconds = std::chrono::duration<float, std::milli>;
        const auto frameWait = Clock::now();
#endif
        vk::Result fenceResult = vk::Result::eSuccess;
        {
            ZERO_PROFILE_SCOPE("WaitForFence");
            fenceResult = m_device.Get().waitForFences(*m_syncobjects.GetInFlightFences()[currentFrame], vk::True, kFrameFenceTimeoutNs);
        }

        if (fenceResult != vk::Result::eSuccess)
        {
            ZERO_CORE_ERROR("VulkanDevice::BeginFrame waitForFences failed (VkResult={})", static_cast<int>(fenceResult));
            if (fenceResult != vk::Result::eTimeout)
                m_SwapChainDirty.store(true, std::memory_order_release);
            return false;
        }
        pollCompletedEpochs();

#ifdef ZERO_ENABLE_PROFILING
        m_lastFrameTimings.cpuFenceWaitMs = Milliseconds(Clock::now() - frameWait).count();
        const auto collectStart = Clock::now();
        m_gpuProfiler.Collect(currentFrame, m_lastFrameTimings);
        m_gpuProfiler.ResetFrameState(currentFrame);
        m_lastFrameTimings.cpuQueryCollectMs = Milliseconds(Clock::now() - collectStart).count();
        m_lastFrameTimings.cpuImageFenceWaitMs = 0.0f;
        m_lastFrameTimings.secondFenceWaitHit = 0;
        m_lastFrameTimings.stagingFlushCount = 0;
        m_lastFrameTimings.swapchainImageCount = static_cast<uint32_t>(m_swapchain.GetImages().size());
        const uint64_t curSubmitted = m_submittedEpoch.load(std::memory_order_relaxed);
        m_lastFrameTimings.gpuSlotFrameOffset = (m_frameEpochs[currentFrame] > 0 && curSubmitted >= m_frameEpochs[currentFrame])
            ? (curSubmitted - m_frameEpochs[currentFrame]) : 0;
        {
            const char* modeStr = PresentModeName(m_swapchain.GetPresentMode());
            const size_t n = std::min(std::strlen(modeStr), sizeof(m_lastFrameTimings.presentModeName) - 1);
            std::memcpy(m_lastFrameTimings.presentModeName, modeStr, n);
            m_lastFrameTimings.presentModeName[n] = '\0';
        }
#endif

        m_stagingSlab.resetFrame();
        m_stagingFlushCount = 0;

        // Grab an image from the framebuffer
        // First parameter indices the timeout in nanoseconds, beign the max unsigned 64 bit integer effictivily disable the timeout
        // The next to parameters are the syncronizations objects to be signaled when the presentation engine is finished using the image
        // It is possible to specify a semaphore, a fence or both.
        // The last paramater specifies a variable to output the index of the swap chain image that has become avaible
        vk::Result result = vk::Result::eSuccess;
        uint32_t imageIndex = 0;
        {
            ZERO_PROFILE_SCOPE("AcquireNextImage");
#ifdef ZERO_ENABLE_PROFILING
            const auto acquireStart = Clock::now();
#endif
            auto acquired = m_swapchain.Get().acquireNextImage(kFrameFenceTimeoutNs, *m_syncobjects.GetImageAvailableSemaphores()[currentFrame], nullptr);
#ifdef ZERO_ENABLE_PROFILING
            m_lastFrameTimings.cpuAcquireImageMs = Milliseconds(Clock::now() - acquireStart).count();
#endif
            result = acquired.result;
            imageIndex = acquired.value;
        }

        if (result == vk::Result::eTimeout)
        {
            ZERO_CORE_ERROR("VulkanDevice::BeginFrame acquireNextImage timed out ({} ms)", kFrameFenceTimeoutNs / 1'000'000ULL);
            return false;
        }

        if (result == vk::Result::eErrorOutOfDateKHR)
        {
            m_SwapChainDirty.store(true, std::memory_order_release);
            return false;
        }

        if (result != vk::Result::eSuccess && result != vk::Result::eSuboptimalKHR)
        {
            ZERO_CORE_ERROR("VulkanDevice::BeginFrame acquireNextImage failed (VkResult={})", static_cast<int>(result));
            currentFrame = (currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;
            return false;
        }

        m_currentImageIndex = imageIndex;
        m_frameSkipped = false;

        return true;
    }

#ifdef ZERO_ENABLE_IMGUI_TOOLS
    void VulkanDevice::InitImGui()
    {
        vk::DescriptorPoolSize poolSizes[] = {
            {vk::DescriptorType::eSampler, 1000},
            {vk::DescriptorType::eCombinedImageSampler, 1000},
            {vk::DescriptorType::eSampledImage, 1000},
            {vk::DescriptorType::eStorageImage, 1000},
            {vk::DescriptorType::eUniformTexelBuffer, 1000},
            {vk::DescriptorType::eStorageTexelBuffer, 1000},
            {vk::DescriptorType::eUniformBuffer, 1000},
            {vk::DescriptorType::eStorageBuffer, 1000},
            {vk::DescriptorType::eUniformBufferDynamic, 1000},
            {vk::DescriptorType::eStorageBufferDynamic, 1000},
            {vk::DescriptorType::eInputAttachment, 1000}
        };

        vk::DescriptorPoolCreateInfo poolInfo{};
        poolInfo.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
        poolInfo.maxSets = 1000 * 11;
        poolInfo.poolSizeCount = static_cast<uint32_t>(std::size(poolSizes));
        poolInfo.pPoolSizes = poolSizes;

        m_ImGuiDescriptorPool = vk::raii::DescriptorPool(m_device.Get(), poolInfo);

        ImGui_ImplVulkan_InitInfo initInfo = {};
        initInfo.Instance = *m_instance.Get();
        initInfo.PhysicalDevice = *m_physicaldevice.Get();
        initInfo.Device = *m_device.Get();
        initInfo.QueueFamily = m_device.GetFamilyGraphicsIndex();
        initInfo.Queue = *m_device.GetGraphicsQueue();
        initInfo.PipelineCache = *m_pipelineCache ? static_cast<VkPipelineCache>(*m_pipelineCache) : VK_NULL_HANDLE;
        initInfo.DescriptorPool = *m_ImGuiDescriptorPool;
        const uint32_t swapchainImageCount = static_cast<uint32_t>(m_swapchain.GetImages().size());
        initInfo.MinImageCount = std::max(2u, swapchainImageCount);
        initInfo.ImageCount = swapchainImageCount;
        initInfo.Allocator = nullptr;
        initInfo.CheckVkResultFn = nullptr;
        initInfo.UseDynamicRendering = true;
        
        initInfo.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        static VkFormat colorFormat;
        colorFormat = static_cast<VkFormat>(m_swapchain.GetFormat());
        initInfo.PipelineInfoMain.PipelineRenderingCreateInfo = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
        initInfo.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        initInfo.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &colorFormat;
        initInfo.PipelineInfoMain.PipelineRenderingCreateInfo.depthAttachmentFormat = static_cast<VkFormat>(m_depthFormat);

        ImGui_ImplVulkan_Init(&initInfo);
    }

    void VulkanDevice::ShutdownImGui()
    {
        m_device.Get().waitIdle();
        ImGui_ImplVulkan_Shutdown();
        m_ImGuiDescriptorPool.clear();
    }

    void VulkanDevice::UpdateImGuiTextures()
    {
        for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)
        {
            if (tex->Status != ImTextureStatus_OK)
                ImGui_ImplVulkan_UpdateTexture(tex);
        }
    }
#endif

    void VulkanDevice::RenderFrame(FrameData* frame)
    {
        ZERO_PROFILE_FUNCTION();
        bool inRecording = true;
        try
        {
            m_commandcontext.GetCommandBuffers()[currentFrame].reset();
            {
                ZERO_PROFILE_SCOPE("RecordCommandBuffer");
                recordCommandBuffer(m_currentImageIndex, frame);
            }
            inRecording = false;

            vk::PipelineStageFlags waitMask(vk::PipelineStageFlagBits::eColorAttachmentOutput);
            vk::SubmitInfo submitInfo{};
            submitInfo.waitSemaphoreCount = 1;
            submitInfo.pWaitSemaphores = &*m_syncobjects.GetImageAvailableSemaphores()[currentFrame];
            submitInfo.pWaitDstStageMask = &waitMask;
            submitInfo.commandBufferCount = 1;
            submitInfo.pCommandBuffers = &*m_commandcontext.GetCommandBuffers()[currentFrame];
            submitInfo.signalSemaphoreCount = 1;
            submitInfo.pSignalSemaphores = &*m_syncobjects.GetRenderFinishedSemaphores()[m_currentImageIndex];

            // Wait only if the last GPU epoch that used this swapchain image has not completed yet.
            // Tracking epochs instead of raw vk::Fence handles avoids falsely waiting on a newer frame
            // after that fence slot was recycled (classic gcd(FIF, swapchainImageCount) == 1 stall).
            auto& imageLastEpochs = m_syncobjects.GetImageLastEpochs();
            if (m_currentImageIndex < imageLastEpochs.size())
            {
                const uint64_t imgEpoch = imageLastEpochs[m_currentImageIndex];
                const uint64_t completed = m_completedEpoch.load(std::memory_order_relaxed);
                if (imgEpoch > completed)
                {
                    for (uint32_t s = 0; s < MAX_FRAMES_IN_FLIGHT; ++s)
                    {
                        if (m_frameEpochs[s] == imgEpoch)
                        {
                            const vk::Fence imgFence = *m_syncobjects.GetInFlightFences()[s];
                            if (m_device.Get().getDispatcher()->vkGetFenceStatus(
                                    static_cast<VkDevice>(*m_device.Get()),
                                    static_cast<VkFence>(imgFence)) == VK_NOT_READY)
                            {
#ifdef ZERO_ENABLE_PROFILING
                                using Clock = std::chrono::steady_clock;
                                using Milliseconds = std::chrono::duration<float, std::milli>;
                                const auto imageWait = Clock::now();
                                m_lastFrameTimings.secondFenceWaitHit = 1;
#endif
                                const vk::Result imgWaitResult = m_device.Get().waitForFences(imgFence, vk::True, kFrameFenceTimeoutNs);
#ifdef ZERO_ENABLE_PROFILING
                                m_lastFrameTimings.cpuImageFenceWaitMs = Milliseconds(Clock::now() - imageWait).count();
#endif
                                if (imgWaitResult != vk::Result::eSuccess)
                                {
                                    ZERO_CORE_ERROR("VulkanDevice::RenderFrame waitForFences (swapchain image) failed (VkResult={})",
                                                    static_cast<int>(imgWaitResult));
                                    return;
                                }
                                pollCompletedEpochs();
                            }
                            break;
                        }
                    }
                }
            }

            {
                ZERO_PROFILE_SCOPE("QueueSubmit");
                m_device.Get().resetFences(*m_syncobjects.GetInFlightFences()[currentFrame]);
                m_device.GetGraphicsQueue().submit(submitInfo,
                    *m_syncobjects.GetInFlightFences()[currentFrame]);
                m_depthState = m_nextDepthState;
                const uint64_t nextEpoch = m_submittedEpoch.load(std::memory_order_relaxed) + 1;
                if (m_currentImageIndex < imageLastEpochs.size())
                    imageLastEpochs[m_currentImageIndex] = nextEpoch;
                for (const auto& [buffer, state] : m_nextBufferStates)
                    m_bufferStates[buffer] = {state, nextEpoch, currentFrame};
                m_nextBufferStates.clear();
                for (const auto& [handle, state] : m_nextTextureStates) m_textureStates[handle] = state;
                m_nextTextureStates.clear();
                for (auto& [tex, layout] : m_nextTextureLayouts) if (tex) tex->SetLayout(layout);
                m_nextTextureLayouts.clear();
                if (m_recordedCapture) { m_captureBuffer.ready = true; m_captureBuffer.armed = false; }
                m_submittedEpoch.store(nextEpoch, std::memory_order_release);
                m_frameEpochs[currentFrame] = nextEpoch;
            }
#ifdef ZERO_ENABLE_PROFILING
            m_gpuProfiler.MarkSubmitted(currentFrame);
#endif
            m_consecutiveOomFrames = 0;
        }
        catch (const vk::OutOfDeviceMemoryError& e)
        {
            if (!inRecording)
            {
                ZERO_CORE_CRITICAL("VulkanDevice::RenderFrame submit hit OutOfDeviceMemory: {}", e.what());
                logFrameFailureDiagnostics("RenderFrame Submit OutOfDeviceMemory");
                throw;
            }

            ++m_consecutiveOomFrames;
            ZERO_CORE_CRITICAL("VulkanDevice::RenderFrame recording hit OutOfDeviceMemory (consecutive {}/{}): {}",
                               m_consecutiveOomFrames, kMaxConsecutiveOomFrames, e.what());
            logFrameFailureDiagnostics("RenderFrame OutOfDeviceMemory");

            try
            {
                m_commandcontext.GetCommandBuffers()[currentFrame].reset(vk::CommandBufferResetFlagBits::eReleaseResources);
            }
            catch (...)
            {
            }

            m_nextBufferStates.clear();
            m_nextTextureStates.clear();
            m_nextTextureLayouts.clear();
            m_recordedCapture = false;
            m_captureBuffer.armed = false;
            m_pendingBufferCopies.clear();
            m_pendingImageUploads.clear();
            m_textureUploadScratch.clear();
            m_pendingTextureUploadsScratch.clear();
            m_imageBarrierScratch.clear();
            m_stagingSlab.resetCursor();

            for (auto& target : m_graphTargets[currentFrame])
            {
                if (target.texture)
                    DestroyTexture(target.texture);
            }
            m_graphTargets[currentFrame].clear();
            for (auto& entry : m_graphBuffers[currentFrame])
            {
                if (entry.buffer)
                    DestroyBuffer(entry.buffer);
            }
            m_graphBuffers[currentFrame].clear();

            m_frameSkipped = true;
            m_SwapChainDirty.store(true, std::memory_order_release);

            if (m_consecutiveOomFrames >= kMaxConsecutiveOomFrames)
            {
                ZERO_CORE_CRITICAL("VulkanDevice::RenderFrame exceeded {} consecutive OutOfDeviceMemory frames; aborting",
                                   kMaxConsecutiveOomFrames);
                throw;
            }

            const uint32_t backoffMs = std::min(50u, 4u * m_consecutiveOomFrames);
            std::this_thread::sleep_for(std::chrono::milliseconds(backoffMs));
        }
        catch (const std::exception& e)
        {
            ZERO_CORE_CRITICAL("VulkanDevice::RenderFrame caught exception: {}", e.what());
            logFrameFailureDiagnostics("RenderFrame");
            throw;
        }
    }

    void VulkanDevice::logFrameFailureDiagnostics(std::string_view context) const
    {
        size_t bufferCopyCount = m_frameFailureSnapshot.pendingBufferCopyCount;
        uint64_t bufferCopyBytes = m_frameFailureSnapshot.pendingBufferCopyBytes;
        if (bufferCopyCount == 0 && !m_pendingBufferCopies.empty())
        {
            bufferCopyCount = m_pendingBufferCopies.size();
            for (const auto& copy : m_pendingBufferCopies)
                bufferCopyBytes += static_cast<uint64_t>(copy.size);
        }

        size_t imageUploadCount = m_frameFailureSnapshot.pendingImageUploadCount;
        if (imageUploadCount == 0 && !m_pendingImageUploads.empty())
            imageUploadCount = m_pendingImageUploads.size();

        ZERO_CORE_CRITICAL(
            "VulkanDevice failure diagnostics [{}]: pendingBufferCopies={} ({} bytes), pendingImageUploads={}, drawPackets={}, graphSteps={}, transientBytes={}",
            context,
            bufferCopyCount,
            bufferCopyBytes,
            imageUploadCount,
            m_frameFailureSnapshot.drawPacketCount,
            m_frameFailureSnapshot.graphStepCount,
            m_frameFailureSnapshot.transientBytes
        );

        const VmaAllocator allocator = m_memoryAllocator.GetAllocator();
        if (allocator == VK_NULL_HANDLE)
        {
            ZERO_CORE_CRITICAL("VulkanDevice failure diagnostics [{}]: VMA allocator is null", context);
            return;
        }

        const VkPhysicalDeviceMemoryProperties* memProps = nullptr;
        vmaGetMemoryProperties(allocator, &memProps);
        const uint32_t heapCount = memProps ? std::min<uint32_t>(memProps->memoryHeapCount, VK_MAX_MEMORY_HEAPS) : 0;

        VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
        vmaGetHeapBudgets(allocator, budgets);

        for (uint32_t i = 0; i < heapCount; ++i)
        {
            const VmaBudget& b = budgets[i];
            ZERO_CORE_CRITICAL(
                "  VMA heap[{}]: usage={} budget={} blockBytes={} allocationBytes={} allocations={} blocks={}",
                i,
                b.usage,
                b.budget,
                b.statistics.blockBytes,
                b.statistics.allocationBytes,
                b.statistics.allocationCount,
                b.statistics.blockCount
            );
        }
    }

    void VulkanDevice::OnFinished()
    {
        m_device.Get().waitIdle();
        const uint64_t completed = m_submittedEpoch.load(std::memory_order_relaxed);
        m_completedEpoch.store(completed, std::memory_order_release);
        Zero::ScopedLock lock(m_frameArenaMutex);
        reclaimFrameArenaLocked(completed);
    }

    void VulkanDevice::ArmFrameCapture()
    {
        m_captureBuffer.ready = false;
        m_captureBuffer.armed = true;
    }

    bool VulkanDevice::ReadCapturedFrame(std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight)
    {
        m_device.Get().waitIdle();
        m_completedEpoch.store(m_submittedEpoch.load(std::memory_order_relaxed), std::memory_order_release);

        if (!m_captureBuffer.ready || !m_captureBuffer.mapped ||
            m_captureBuffer.width == 0 || m_captureBuffer.height == 0)
        {
            return false;
        }

        const uint32_t w = m_captureBuffer.width;
        const uint32_t h = m_captureBuffer.height;
        const uint64_t bytes = static_cast<uint64_t>(w) * h * 4;
        vmaInvalidateAllocation(m_memoryAllocator.GetAllocator(), m_captureBuffer.allocation, 0, bytes);

        outWidth = w;
        outHeight = h;
        outRgba.resize(static_cast<size_t>(bytes));
        const uint8_t* src = static_cast<const uint8_t*>(m_captureBuffer.mapped);

        const bool isBgra = (m_captureBuffer.format == vk::Format::eB8G8R8A8Srgb ||
                             m_captureBuffer.format == vk::Format::eB8G8R8A8Unorm);
        if (isBgra)
        {
            for (size_t i = 0; i < static_cast<size_t>(bytes); i += 4)
            {
                outRgba[i + 0] = src[i + 2];
                outRgba[i + 1] = src[i + 1];
                outRgba[i + 2] = src[i + 0];
                outRgba[i + 3] = src[i + 3];
            }
        }
        else
        {
            std::memcpy(outRgba.data(), src, static_cast<size_t>(bytes));
        }

        m_captureBuffer.ready = false;
        return true;
    }

    void VulkanDevice::OnRenderSurfaceResize()
    {
        m_SwapChainDirty.store(true, std::memory_order_release);
    }

    bool VulkanDevice::recreateSwapChain()
    {
        if (!m_swapchain.recreateSwapChain(m_currentPolicy))
            return false;
        const uint64_t completed = m_submittedEpoch.load(std::memory_order_relaxed);
        m_completedEpoch.store(completed, std::memory_order_release);
        {
            Zero::ScopedLock lock(m_frameArenaMutex);
            reclaimFrameArenaLocked(completed);
        }
        m_syncobjects.recreateSyncObjects();
        destroyDepthResources();
        createDepthResources();
#ifdef ZERO_ENABLE_PROFILING
        m_gpuProfiler.ResetGapTracking();
#endif
#ifdef ZERO_ENABLE_IMGUI_TOOLS
        if (*m_ImGuiDescriptorPool)
        {
            const uint32_t swapchainImageCount = static_cast<uint32_t>(m_swapchain.GetImages().size());
            ImGui_ImplVulkan_SetMinImageCount(std::max(2u, swapchainImageCount));
        }
#endif
        return true;
    }

    void VulkanDevice::recordDrawList(vk::raii::CommandBuffer& commandBuffer, FrameData* frame,
                                      RHI::RenderPass first, RHI::RenderPass last)
    {
        if (frame && !frame->drawPackets.empty())
        {
            auto& impl = RenderInterfaceImpl::Get();

            auto getVkBuffer = [&impl](BufferHandle handle) -> vk::Buffer {
                if (!handle.IsValid()) return nullptr;
                Buffer* b = impl.bufferRegistry.GetBackendResource(handle);
                if (!b) return nullptr;
                return vk::Buffer(static_cast<VulkanBuffer*>(b)->GetHandle());
            };

            auto getVkBufferByIndex = [&impl](uint32_t index) -> vk::Buffer {
                if (index == 0) return nullptr;
                Buffer* b = impl.bufferRegistry.GetBackendResourceByIndex(index);
                if (!b) return nullptr;
                return vk::Buffer(static_cast<VulkanBuffer*>(b)->GetHandle());
            };

            auto getGraphicsPipeline = [&impl](uint16_t pipelineId) -> VulkanGraphicsPipeline* {
                if (pipelineId == 0) return nullptr;
                Pipeline* p = impl.pipelineRegistry.GetBackendResourceByIndex(pipelineId);
                if (!p || p->IsCompute()) return nullptr;
                return static_cast<VulkanGraphicsPipeline*>(p);
            };

            RHI::RenderPass currentPass = RHI::RenderPass::Opaque;
            bool hasCurrentPass = false;
            uint16_t currentPipelineId = 0;
            VulkanGraphicsPipeline* currentPipeline = nullptr;
            BufferHandle currentVb{};
            BufferHandle currentIb{};
            RHI::IndexType currentIndexType = RHI::IndexType::UInt32;
#ifdef ZERO_ENABLE_PROFILING
            std::optional<VulkanGpuZoneScope> activePipelineZone;
#endif

            auto packets = std::span(frame->drawPackets);
            auto selector = [](const auto& p){ return RHI::GetRenderPassFromSortKey(p.sortKey); };
            auto begin = std::ranges::lower_bound(packets, first, {}, selector);
            auto end = std::ranges::upper_bound(packets, last, {}, selector);
            for (const auto& packet : std::ranges::subrange(begin,end))
            {
                const RHI::RenderPass packetPass = RHI::GetRenderPassFromSortKey(packet.sortKey);
                const uint16_t pipelineId = RHI::GetPipelineIdFromSortKey(packet.sortKey);
                const bool pipelineChanged = (pipelineId != currentPipelineId);
                const bool passChanged = (!hasCurrentPass || packetPass != currentPass);

                if (pipelineChanged)
                {
                    currentPipelineId = pipelineId;
                    currentPipeline = getGraphicsPipeline(pipelineId);
                    if (currentPipeline && *currentPipeline->GetPipeline())
                    {
                        commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, *currentPipeline->GetPipeline());
                        commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                            *currentPipeline->GetPipelineLayout(), 0, *m_bindlessDescriptorSet, nullptr);
                    }
                }

                if (passChanged || pipelineChanged)
                {
                    currentPass = packetPass;
                    hasCurrentPass = true;
#ifdef ZERO_ENABLE_PROFILING
                    activePipelineZone.reset();
                    if (m_gpuProfiler.IsEnabled() && currentPipeline && *currentPipeline->GetPipeline())
                    {
                        char zoneLabel[48]{};
                        FormatPassPipelineLabel(zoneLabel, RenderPassPrefix(packetPass), currentPipeline->GetDebugName());
                        ZERO_VK_GPU_ZONE_EMPLACE(activePipelineZone, &m_gpuProfiler, currentFrame, &commandBuffer, zoneLabel);
                    }
#endif
                }

                if (!currentPipeline || !*currentPipeline->GetPipeline())
                    continue;

                const auto type = static_cast<RHI::DrawCmdType>(packet.cmdType);
                const bool isMeshDraw = (type == RHI::DrawCmdType::MultiDrawMeshTasksIndirect ||
                                         type == RHI::DrawCmdType::MultiDrawMeshTasksIndirectCount);
                if (isMeshDraw && !m_device.SupportsMeshShaders())
                    continue;

                const bool hasIndexBuffer = !isMeshDraw &&
                    packet.geometryId < frame->geometryTable.size() &&
                    frame->geometryTable[packet.geometryId].indexBuffer.IsValid();
                if (type == RHI::DrawCmdType::Indexed && !hasIndexBuffer)
                    continue;

                if (!isMeshDraw && packet.geometryId < frame->geometryTable.size())
                {
                    const auto& geom = frame->geometryTable[packet.geometryId];

                    if (geom.vertexBuffer.IsValid())
                    {
                        vk::Buffer vb = getVkBuffer(geom.vertexBuffer);
                        if (!vb)
                            continue;

                        if (geom.vertexBuffer != currentVb)
                        {
                            commandBuffer.bindVertexBuffers(0, vb, { 0 });
                            currentVb = geom.vertexBuffer;
                        }
                    }

                    if (geom.indexBuffer.IsValid())
                    {
                        vk::Buffer ib = getVkBuffer(geom.indexBuffer);
                        if (!ib)
                            continue;

                        if (geom.indexBuffer != currentIb || geom.indexType != currentIndexType)
                        {
                            const vk::IndexType vkIndexType = (geom.indexType == RHI::IndexType::UInt16)
                                ? vk::IndexType::eUint16
                                : vk::IndexType::eUint32;
                            commandBuffer.bindIndexBuffer(ib, 0, vkIndexType);
                            currentIb = geom.indexBuffer;
                            currentIndexType = geom.indexType;
                        }
                    }
                }

                if (currentPipeline->GetPushConstantSize() > 0)
                {
                    struct PushConstants
                    {
                        Mat4 viewProj;
                        Mat4 model;
                    } push;
                    push.viewProj = frame->viewProj;
                    if (packet.transformIndex < frame->transform.size())
                    {
                        push.model = frame->transform[packet.transformIndex];
                    }
                    else
                    {
                        push.model = Mat4::Identity();
                    }

                    uint32_t pushSize = std::min(currentPipeline->GetPushConstantSize(), static_cast<uint32_t>(sizeof(push)));
                    commandBuffer.pushConstants(
                        *currentPipeline->GetPipelineLayout(),
                        currentPipeline->GetPushConstantStages(),
                        0,
                        vk::ArrayProxy<const uint8_t>(pushSize, reinterpret_cast<const uint8_t*>(&push))
                    );
                }

                switch (type)
                {
                case RHI::DrawCmdType::Arrays:
                    commandBuffer.draw(packet.arrays.vertexCount, 1, packet.arrays.firstVertex, 0);
                    break;

                case RHI::DrawCmdType::Indexed:
                    commandBuffer.drawIndexed(packet.indexed.indexCount, 1, packet.indexed.firstIndex, packet.indexed.vertexOffset, 0);
                    break;

                case RHI::DrawCmdType::Instanced:
                    if (hasIndexBuffer)
                    {
                        commandBuffer.drawIndexed(packet.instanced.indexCount, packet.instanced.instanceCount, packet.instanced.firstIndex, packet.instanced.vertexOffset, packet.instanced.firstInstance);
                    }
                    else
                    {
                        commandBuffer.draw(packet.instanced.indexCount, packet.instanced.instanceCount, packet.instanced.firstIndex, packet.instanced.firstInstance);
                    }
                    break;

                case RHI::DrawCmdType::MultiDrawIndirect:
                {
                    vk::Buffer indirectBuffer = getVkBufferByIndex(packet.mdi.indirectBufferId);
                    if (indirectBuffer)
                    {
                        if (hasIndexBuffer)
                        {
                            constexpr uint32_t stride = sizeof(VkDrawIndexedIndirectCommand);
                            commandBuffer.drawIndexedIndirect(indirectBuffer, packet.mdi.offset, packet.mdi.drawCount, stride);
                        }
                        else
                        {
                            constexpr uint32_t stride = sizeof(VkDrawIndirectCommand);
                            commandBuffer.drawIndirect(indirectBuffer, packet.mdi.offset, packet.mdi.drawCount, stride);
                        }
                    }
                    break;
                }

                case RHI::DrawCmdType::MultiDrawIndirectCount:
                {
                    vk::Buffer indirectBuffer = getVkBufferByIndex(packet.mdiCount.indirectBufferId);
                    vk::Buffer countBuffer = getVkBufferByIndex(packet.mdiCount.countBufferId);
                    if (indirectBuffer && countBuffer)
                    {
                        if (hasIndexBuffer)
                        {
                            constexpr uint32_t stride = sizeof(VkDrawIndexedIndirectCommand);
                            commandBuffer.drawIndexedIndirectCount(
                                indirectBuffer,
                                packet.mdiCount.indirectOffset,
                                countBuffer,
                                packet.mdiCount.countOffset,
                                packet.mdiCount.maxDrawCount,
                                stride
                            );
                        }
                        else
                        {
                            constexpr uint32_t stride = sizeof(VkDrawIndirectCommand);
                            commandBuffer.drawIndirectCount(
                                indirectBuffer,
                                packet.mdiCount.indirectOffset,
                                countBuffer,
                                packet.mdiCount.countOffset,
                                packet.mdiCount.maxDrawCount,
                                stride
                            );
                        }
                    }
                    break;
                }

                case RHI::DrawCmdType::MultiDrawMeshTasksIndirect:
                {
                    vk::Buffer indirectBuffer = getVkBufferByIndex(packet.mdi.indirectBufferId);
                    if (indirectBuffer)
                    {
                        constexpr uint32_t stride = sizeof(vk::DrawMeshTasksIndirectCommandEXT);
                        commandBuffer.drawMeshTasksIndirectEXT(
                            indirectBuffer,
                            packet.mdi.offset,
                            packet.mdi.drawCount,
                            stride
                        );
                    }
                    break;
                }

                case RHI::DrawCmdType::MultiDrawMeshTasksIndirectCount:
                {
                    vk::Buffer indirectBuffer = getVkBufferByIndex(packet.mdiCount.indirectBufferId);
                    vk::Buffer countBuffer = getVkBufferByIndex(packet.mdiCount.countBufferId);
                    if (indirectBuffer && countBuffer)
                    {
                        constexpr uint32_t stride = sizeof(vk::DrawMeshTasksIndirectCommandEXT);
                        commandBuffer.drawMeshTasksIndirectCountEXT(
                            indirectBuffer,
                            packet.mdiCount.indirectOffset,
                            countBuffer,
                            packet.mdiCount.countOffset,
                            packet.mdiCount.maxDrawCount,
                            stride
                        );
                    }
                    break;
                }
                }
            }
        }

    }

    void VulkanDevice::recordUI(vk::raii::CommandBuffer& commandBuffer, FrameData* frame, RG::Op op)
    {
        if (op == RG::Op::NativeUI && frame && !frame->ui.batches.empty())
        {
            ZERO_VK_GPU_ZONE(uiZone, &m_gpuProfiler, currentFrame, commandBuffer, "NativeUI");
            m_uiRenderer.Record(
                commandBuffer,
                currentFrame,
                m_swapchain.GetExtent(),
                m_swapchain.GetFormat(),
                m_depthFormat,
                frame->ui,
                m_completedEpoch.load(std::memory_order_relaxed),
                m_submittedEpoch.load(std::memory_order_relaxed) + 1
            );
        }

#ifdef ZERO_ENABLE_IMGUI_TOOLS
        ImDrawData* drawData = op == RG::Op::ImGui && frame ? frame->imguiFrame.GetNativeDrawData() : nullptr;
        if (drawData)
        {
#ifdef ZERO_ENABLE_PROFILING
            std::optional<VulkanGpuZoneScope> imguiZone;
            if (m_gpuProfiler.IsEnabled() && drawData->CmdListsCount > 0)
            {
                ZERO_VK_GPU_ZONE_EMPLACE(imguiZone, &m_gpuProfiler, currentFrame, &commandBuffer, "ImGui");
            }
#endif
            ImGui_ImplVulkan_RenderDrawData(drawData, *commandBuffer);
        }
#endif

    }

    bool VulkanDevice::prepareCapture()
    {
        if (!m_captureBuffer.armed || !m_swapchain.canCapture()) return false;
        const auto ext = m_swapchain.GetExtent();
        const uint64_t bytes = uint64_t(ext.width) * ext.height * 4;
        if (!bytes) return false;
        if (m_captureBuffer.buffer != VK_NULL_HANDLE &&
            (m_captureBuffer.width != ext.width || m_captureBuffer.height != ext.height))
        {
            vmaDestroyBuffer(m_memoryAllocator.GetAllocator(), m_captureBuffer.buffer, m_captureBuffer.allocation);
            m_captureBuffer.buffer = VK_NULL_HANDLE;
            m_captureBuffer.allocation = VK_NULL_HANDLE;
            m_captureBuffer.mapped = nullptr;
        }
        if (m_captureBuffer.buffer == VK_NULL_HANDLE)
        {
            VkBufferCreateInfo bufInfo{};
            bufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bufInfo.size = bytes;
            bufInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

            VmaAllocationCreateInfo allocInfo{};
            allocInfo.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
            allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

            VmaAllocationInfo vmaInfo{};
            if (vmaCreateBuffer(m_memoryAllocator.GetAllocator(), &bufInfo, &allocInfo,
                                &m_captureBuffer.buffer, &m_captureBuffer.allocation, &vmaInfo) == VK_SUCCESS)
            {
                m_captureBuffer.mapped = vmaInfo.pMappedData;
                m_captureBuffer.width = ext.width;
                m_captureBuffer.height = ext.height;
            }
        }


        return m_captureBuffer.buffer != VK_NULL_HANDLE;
    }

    void VulkanDevice::transition_image_layout(uint32_t imageIndex, vk::ImageLayout oldLayout, vk::ImageLayout newLayout, vk::AccessFlags2 srcAccessMask, vk::AccessFlags2 dstAccessMask, vk::PipelineStageFlags2 srcStageMask, vk::PipelineStageFlags2 dstStageMask, vk::raii::CommandBuffer& commandBuffer)
    {
        vk::ImageMemoryBarrier2 barrier{};
        // Source synchronization scope
        barrier.srcStageMask = srcStageMask;
        barrier.srcAccessMask = srcAccessMask;

        // Destination synchronization scope
        barrier.dstStageMask = dstStageMask;
        barrier.dstAccessMask = dstAccessMask;

        // Layout transition info
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;

        // Queue ownership transfer (ignored here)
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

        // Target image
        barrier.image = m_swapchain.GetImages()[imageIndex];

        // Subresource range
        barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
        barrier.subresourceRange.baseMipLevel = 0;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.baseArrayLayer = 0;
        barrier.subresourceRange.layerCount = 1;

        vk::DependencyInfo dependencyInfo{};
        dependencyInfo.dependencyFlags = {};
        dependencyInfo.imageMemoryBarrierCount = 1;
        dependencyInfo.pImageMemoryBarriers = &barrier;

        commandBuffer.pipelineBarrier2(dependencyInfo);
    }

    GraphicsPipeline* VulkanDevice::CreateGraphicsPipeline(const GraphicsPipelineDesc& desc)
    {
        try
        {
            return new VulkanGraphicsPipeline(&m_device, desc, *m_bindlessSetLayout, &m_pipelineCache);
        }
        catch (const std::exception& e)
        {
            ZERO_CORE_ERROR("Failed to create Vulkan graphics pipeline: {0}", e.what());
            return nullptr;
        }
    }

    void VulkanDevice::DestroyGraphicsPipeline(GraphicsPipeline* pipeline)
    {
        delete pipeline;
    }

    ComputePipeline* VulkanDevice::CreateComputePipeline(const ComputePipelineDesc& desc)
    {
        try
        {
            return new VulkanComputePipeline(&m_device, desc, *m_bindlessSetLayout, &m_pipelineCache);
        }
        catch (const std::exception& e)
        {
            ZERO_CORE_ERROR("Failed to create Vulkan compute pipeline: {0}", e.what());
            return nullptr;
        }
    }

    void VulkanDevice::DestroyComputePipeline(ComputePipeline* pipeline)
    {
        delete pipeline;
    }

    bool VulkanDevice::SupportsFormatForHdrColor(PixelFormat fmt) const noexcept
    {
        const vk::Format vkFmt = Vulkan::toVkFormat(fmt);
        if (vkFmt == vk::Format::eUndefined)
            return false;
        const auto features = m_physicaldevice.Get().getFormatProperties(vkFmt).optimalTilingFeatures;
        constexpr vk::FormatFeatureFlags required =
            vk::FormatFeatureFlagBits::eColorAttachment |
            vk::FormatFeatureFlagBits::eColorAttachmentBlend |
            vk::FormatFeatureFlagBits::eSampledImageFilterLinear;
        return (features & required) == required;
    }

    namespace
    {
        [[nodiscard]] uint32_t GetTextureBpp(PixelFormat fmt) noexcept
        {
            switch (fmt)
            {
            case PixelFormat::RGBA16_Float:
                return 8;
            case PixelFormat::R32_Float:
            case PixelFormat::R32_UInt:
            case PixelFormat::RG11B10_Float:
                return 4;
            case PixelFormat::R8_UNorm:
                return 1;
            case PixelFormat::RG8_UNorm:
            case PixelFormat::R16_Float:
                return 2;
            case PixelFormat::RGBA8_UNorm:
            case PixelFormat::RGBA8_UNorm_sRGB:
            case PixelFormat::BGRA8_UNorm:
            case PixelFormat::BGRA8_UNorm_sRGB:
                return 4;
            default:
                return 0;
            }
        }

        void TransitionImageSubresource(vk::raii::CommandBuffer& cmd,
                                        VkImage image,
                                        uint32_t mipLevelCount,
                                        uint32_t layerCount,
                                        vk::ImageLayout oldLayout,
                                        vk::ImageLayout newLayout,
                                        vk::PipelineStageFlags2 srcStage,
                                        vk::AccessFlags2 srcAccess,
                                        vk::PipelineStageFlags2 dstStage,
                                        vk::AccessFlags2 dstAccess)
        {
            vk::ImageMemoryBarrier2 barrier{};
            barrier.srcStageMask = srcStage;
            barrier.srcAccessMask = srcAccess;
            barrier.dstStageMask = dstStage;
            barrier.dstAccessMask = dstAccess;
            barrier.oldLayout = oldLayout;
            barrier.newLayout = newLayout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
            barrier.subresourceRange.baseMipLevel = 0;
            barrier.subresourceRange.levelCount = mipLevelCount;
            barrier.subresourceRange.baseArrayLayer = 0;
            barrier.subresourceRange.layerCount = layerCount;

            vk::DependencyInfo dep{};
            dep.imageMemoryBarrierCount = 1;
            dep.pImageMemoryBarriers = &barrier;
            cmd.pipelineBarrier2(dep);
        }
    }

    Texture* VulkanDevice::CreateTexture(const ImageDesc& desc)
    {
        const auto& limits = m_physicaldevice.Get().getProperties().limits;
        const bool is2D = (desc.type == ImageType::Image2D);
        const bool is3D = (desc.type == ImageType::Image3D);
        const bool validDims = is2D
            ? (desc.width > 0 && desc.height > 0 && desc.width <= limits.maxImageDimension2D && desc.height <= limits.maxImageDimension2D &&
               desc.depth == 1 && desc.arrayLayers > 0 && desc.arrayLayers <= limits.maxImageArrayLayers)
            : (is3D && desc.width > 0 && desc.height > 0 && desc.depth > 0 &&
               desc.width <= limits.maxImageDimension3D && desc.height <= limits.maxImageDimension3D && desc.depth <= limits.maxImageDimension3D &&
               desc.arrayLayers == 1 && !desc.isArray && !desc.isCubeCompatible && !hasUsage(desc.usage, ImageUsage::Storage));
        if (!validDims ||
            desc.samples != SampleCount::Count1 ||
            (desc.isCubeCompatible && (desc.width != desc.height || desc.arrayLayers != 6 || desc.isArray || hasUsage(desc.usage, ImageUsage::Storage))) ||
            desc.isDepthFormat() || !hasUsage(desc.usage, ImageUsage::Sampled))
        {
            ZERO_CORE_ERROR("Unsupported ImageDesc in VulkanDevice::CreateTexture");
            return nullptr;
        }

        const uint32_t maxExtent = is3D ? std::max({ desc.width, desc.height, desc.depth }) : std::max(desc.width, desc.height);
        const uint32_t maxMips = std::bit_width(maxExtent);
        const uint32_t mipCount = desc.mipLevels == 0 ? maxMips : std::min(desc.mipLevels, maxMips);
        ImageDesc resolvedDesc = desc;
        resolvedDesc.mipLevels = mipCount;

        const vk::Format vkFormat = Vulkan::toVkFormat(desc.format);
        if (vkFormat == vk::Format::eUndefined || GetTextureBpp(desc.format) == 0)
        {
            ZERO_CORE_ERROR("Unsupported PixelFormat in VulkanDevice::CreateTexture");
            return nullptr;
        }
        if (hasUsage(desc.usage, ImageUsage::Storage))
        {
            const auto features = m_physicaldevice.Get().getFormatProperties(vkFormat).optimalTilingFeatures;
            const auto required = vk::FormatFeatureFlagBits::eStorageImage | vk::FormatFeatureFlagBits::eSampledImage;
            if ((features & required) != required)
            {
                ZERO_CORE_ERROR("Storage image format features unsupported in VulkanDevice::CreateTexture");
                return nullptr;
            }
        }

        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.flags = desc.isCubeCompatible ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        imageInfo.imageType = is3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        imageInfo.extent.width = desc.width;
        imageInfo.extent.height = desc.height;
        imageInfo.extent.depth = is3D ? desc.depth : 1;
        imageInfo.mipLevels = mipCount;
        imageInfo.arrayLayers = desc.arrayLayers;
        imageInfo.format = static_cast<VkFormat>(vkFormat);
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage = static_cast<VkImageUsageFlags>(Vulkan::toVkImageUsage(desc.usage | ImageUsage::CopyDst));
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;

        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkResult res = vmaCreateImage(
            m_memoryAllocator.GetAllocator(),
            &imageInfo,
            &allocInfo,
            &image,
            &allocation,
            nullptr
        );
        if (res != VK_SUCCESS || image == VK_NULL_HANDLE)
        {
            ZERO_CORE_ERROR("vmaCreateImage failed for {}x{}x{} texture (VkResult={})", desc.width, desc.height, desc.arrayLayers, static_cast<int>(res));
            return nullptr;
        }

        const vk::ImageViewType viewType = is3D
            ? vk::ImageViewType::e3D
            : (desc.isCubeCompatible
                ? vk::ImageViewType::eCube
                : ((desc.isArray || desc.arrayLayers > 1)
                    ? vk::ImageViewType::e2DArray
                    : vk::ImageViewType::e2D));

        vk::raii::ImageView imageView{ nullptr };
        std::vector<vk::raii::ImageView> mipStorageViews;
        try
        {
            vk::ImageViewCreateInfo viewInfo{};
            viewInfo.image = image;
            viewInfo.viewType = viewType;
            viewInfo.format = vkFormat;
            viewInfo.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
            viewInfo.subresourceRange.baseMipLevel = 0;
            viewInfo.subresourceRange.levelCount = mipCount;
            viewInfo.subresourceRange.baseArrayLayer = 0;
            viewInfo.subresourceRange.layerCount = desc.arrayLayers;
            imageView = vk::raii::ImageView(m_device.Get(), viewInfo);

            if (hasUsage(desc.usage, ImageUsage::Storage) && mipCount > 1 && viewType == vk::ImageViewType::e2D)
            {
                mipStorageViews.reserve(mipCount);
                for (uint32_t mip = 0; mip < mipCount; ++mip)
                {
                    vk::ImageViewCreateInfo mipViewInfo{};
                    mipViewInfo.image = image;
                    mipViewInfo.viewType = vk::ImageViewType::e2D;
                    mipViewInfo.format = vkFormat;
                    mipViewInfo.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
                    mipViewInfo.subresourceRange.baseMipLevel = mip;
                    mipViewInfo.subresourceRange.levelCount = 1;
                    mipViewInfo.subresourceRange.baseArrayLayer = 0;
                    mipViewInfo.subresourceRange.layerCount = 1;
                    mipStorageViews.emplace_back(m_device.Get(), mipViewInfo);
                }
            }
        }
        catch (const std::exception& e)
        {
            ZERO_CORE_ERROR("Failed to create Vulkan ImageView: {}", e.what());
            mipStorageViews.clear();
            imageView.clear();
            vmaDestroyImage(m_memoryAllocator.GetAllocator(), image, allocation);
            return nullptr;
        }

#ifdef ZERO_DEBUG
        if (desc.debugName)
        {
            vmaSetAllocationName(m_memoryAllocator.GetAllocator(), allocation, desc.debugName);
            VkDevice rawDevice = *m_device.Get();
            if (rawDevice != VK_NULL_HANDLE)
            {
                VkDebugUtilsObjectNameInfoEXT nameInfo{};
                nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
                nameInfo.objectType = VK_OBJECT_TYPE_IMAGE;
                nameInfo.objectHandle = reinterpret_cast<uint64_t>(image);
                nameInfo.pObjectName = desc.debugName;
                auto fn = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
                    vkGetDeviceProcAddr(rawDevice, "vkSetDebugUtilsObjectNameEXT"));
                if (fn)
                    fn(rawDevice, &nameInfo);
            }
        }
#endif

        return new VulkanTexture(
            &m_memoryAllocator,
            image,
            allocation,
            std::move(imageView),
            vkFormat,
            resolvedDesc,
            m_nextTextureVersion++,
            std::move(mipStorageViews)
        );
    }

    void VulkanDevice::DestroyTexture(Texture* texture)
    {
        if (!texture)
            return;

        VulkanTexture* vkTex = static_cast<VulkanTexture*>(texture);
        if (auto it = m_persistentStorageSlots.find(vkTex); it != m_persistentStorageSlots.end())
        {
            for (uint32_t slot : it->second)
                m_freePersistentStorageSlots.push_back(slot);
            m_persistentStorageSlots.erase(it);
            StorePersistentStorageUsed(m_freePersistentStorageSlots.size());
        }
        m_pendingImageUploads.erase(
            std::remove_if(m_pendingImageUploads.begin(), m_pendingImageUploads.end(),
                [vkTex](const PendingImageUpload& up) { return up.texture == vkTex; }),
            m_pendingImageUploads.end()
        );
        delete vkTex;
    }

    bool VulkanDevice::UpdateTexture(Texture* dst, const TextureUpdate& update)
    {
        if (!dst || !update.data || update.dataSize == 0 || update.width == 0 || update.height == 0 || update.depth == 0)
            return false;

        VulkanTexture* vkTex = static_cast<VulkanTexture*>(dst);
        if (update.mipLevel >= vkTex->GetMipLevels() || update.arrayLayer >= vkTex->GetArrayLayers())
            return false;
        const uint32_t mipWidth = std::max(1u, vkTex->GetWidth() >> update.mipLevel);
        const uint32_t mipHeight = std::max(1u, vkTex->GetHeight() >> update.mipLevel);
        const uint32_t mipDepth = std::max(1u, vkTex->GetDepth() >> update.mipLevel);
        if (update.dstX > mipWidth || update.dstY > mipHeight || update.dstZ > mipDepth ||
            update.width > mipWidth - update.dstX ||
            update.height > mipHeight - update.dstY ||
            update.depth > mipDepth - update.dstZ)
        {
            ZERO_CORE_ERROR("UpdateTexture region out of bounds");
            return false;
        }

        const uint32_t bpp = GetTextureBpp(vkTex->GetFormat());
        if (bpp == 0)
            return false;

        const uint64_t rowBytes = static_cast<uint64_t>(update.width) * bpp;
        const uint64_t srcPitch = update.srcRowPitch == 0 ? rowBytes : static_cast<uint64_t>(update.srcRowPitch);
        if (srcPitch < rowBytes)
            return false;

        if (update.height > 1 && static_cast<uint64_t>(update.height - 1) > (std::numeric_limits<uint64_t>::max() - rowBytes) / srcPitch)
            return false;

        const uint64_t lastSliceBytes = update.height > 1
            ? (static_cast<uint64_t>(update.height - 1) * srcPitch + rowBytes)
            : rowBytes;
        uint64_t srcSliceBytes = 0;
        uint64_t requiredInputBytes = lastSliceBytes;
        if (update.depth > 1)
        {
            if (srcPitch > (std::numeric_limits<uint64_t>::max() / update.height))
                return false;
            srcSliceBytes = srcPitch * update.height;
            if (static_cast<uint64_t>(update.depth - 1) > (std::numeric_limits<uint64_t>::max() - lastSliceBytes) / srcSliceBytes)
                return false;
            requiredInputBytes = static_cast<uint64_t>(update.depth - 1) * srcSliceBytes + lastSliceBytes;
        }
        if (update.dataSize < requiredInputBytes)
            return false;

        const uint64_t uploadSliceBytes = rowBytes * update.height;
        if (uploadSliceBytes > (std::numeric_limits<uint64_t>::max() / update.depth))
            return false;
        const uint64_t uploadBytes = uploadSliceBytes * update.depth;
        if (!m_stagingMappedPtr || uploadBytes == 0)
            return false;

        const size_t alignedSize = static_cast<size_t>((uploadBytes + 15ull) & ~15ull);
        if (m_stagingSlab.needsFlush(alignedSize))
        {
            flushStagingSlab();
        }
        if (!m_stagingSlab.canFit(alignedSize))
        {
            ZERO_CORE_ERROR("Staging slab exhausted for texture upload ({} bytes needed, {} available)",
                            alignedSize, STAGING_SLAB_SIZE - m_stagingSlab.slabCursor);
            return false;
        }

        const size_t slabOffset = (currentFrame * STAGING_SLAB_SIZE) + m_stagingSlab.slabCursor;
        uint8_t* dstPtr = m_stagingMappedPtr + slabOffset;
        const uint8_t* srcPtr = static_cast<const uint8_t*>(update.data);

        if (srcPitch == rowBytes)
        {
            std::memcpy(dstPtr, srcPtr, static_cast<size_t>(uploadBytes));
        }
        else
        {
            for (uint32_t z = 0; z < update.depth; ++z)
            {
                uint8_t* dstSlice = dstPtr + static_cast<size_t>(z) * uploadSliceBytes;
                const uint8_t* srcSlice = srcPtr + static_cast<size_t>(z) * srcSliceBytes;
                for (uint32_t row = 0; row < update.height; ++row)
                {
                    std::memcpy(dstSlice + static_cast<size_t>(row) * rowBytes,
                                srcSlice + static_cast<size_t>(row) * srcPitch,
                                static_cast<size_t>(rowBytes));
                }
            }
        }

        vmaFlushAllocation(m_memoryAllocator.GetAllocator(), m_stagingAllocation, slabOffset, alignedSize);

        m_pendingImageUploads.push_back(PendingImageUpload{
            vkTex,
            static_cast<VkDeviceSize>(slabOffset),
            update.dstX,
            update.dstY,
            update.dstZ,
            update.width,
            update.height,
            update.depth,
            update.mipLevel,
            update.arrayLayer
        });
        m_stagingSlab.advanceCursor(alignedSize);
        return true;
    }

    bool VulkanDevice::ReadbackTexture(Texture* src, std::vector<uint8_t>& outBytes)
    {
        if (!src)
            return false;

        VulkanTexture* vkTex = static_cast<VulkanTexture*>(src);
        if (!hasUsage(vkTex->GetUsage(), ImageUsage::CopySrc))
        {
            ZERO_CORE_ERROR("ReadbackTexture requires ImageUsage::CopySrc");
            return false;
        }

        const uint32_t bpp = GetTextureBpp(vkTex->GetFormat());
        const uint32_t layers = vkTex->GetArrayLayers();
        const uint32_t depth = vkTex->GetDepth();
        if (bpp == 0 || layers == 0 || depth == 0)
            return false;

        const uint64_t sliceBytes = static_cast<uint64_t>(vkTex->GetWidth()) * vkTex->GetHeight() * bpp;
        if (sliceBytes == 0 || sliceBytes > (std::numeric_limits<uint64_t>::max() / depth))
            return false;
        const uint64_t layerBytes = sliceBytes * depth;
        if (layerBytes > (std::numeric_limits<uint64_t>::max() / layers))
            return false;
        const uint64_t byteCount = layerBytes * layers;

        VkBufferCreateInfo bufInfo{};
        bufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufInfo.size = byteCount;
        bufInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
        allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VkBuffer readbackBuffer = VK_NULL_HANDLE;
        VmaAllocation readbackAlloc = VK_NULL_HANDLE;
        VmaAllocationInfo readbackAllocInfo{};
        if (vmaCreateBuffer(m_memoryAllocator.GetAllocator(), &bufInfo, &allocInfo,
                            &readbackBuffer, &readbackAlloc, &readbackAllocInfo) != VK_SUCCESS)
        {
            return false;
        }

        // Wait for queued GPU work so image contents are ready before copying
        m_device.Get().waitIdle();
        m_completedEpoch.store(m_submittedEpoch.load(std::memory_order_relaxed), std::memory_order_release);

        vk::CommandBufferAllocateInfo cmdAlloc{};
        cmdAlloc.commandPool = *m_commandcontext.GetCommandPool();
        cmdAlloc.level = vk::CommandBufferLevel::ePrimary;
        cmdAlloc.commandBufferCount = 1;
        vk::raii::CommandBuffers cmds(m_device.Get(), cmdAlloc);
        vk::raii::CommandBuffer& cmd = cmds[0];

        cmd.begin(vk::CommandBufferBeginInfo{ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });

        const vk::ImageLayout oldLayout = vkTex->GetLayout();
        const vk::PipelineStageFlags2 srcStage =
            oldLayout == vk::ImageLayout::eUndefined
                ? vk::PipelineStageFlagBits2::eNone
                : (vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader);
        TransitionImageSubresource(
            cmd,
            vkTex->GetHandle(),
            vkTex->GetMipLevels(),
            layers,
            oldLayout,
            vk::ImageLayout::eTransferSrcOptimal,
            srcStage,
            vk::AccessFlags2{},
            vk::PipelineStageFlagBits2::eTransfer,
            vk::AccessFlagBits2::eTransferRead
        );

        vk::BufferImageCopy region{};
        region.bufferOffset = 0;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        region.imageSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, layers };
        region.imageOffset = vk::Offset3D{ 0, 0, 0 };
        region.imageExtent = vk::Extent3D{ vkTex->GetWidth(), vkTex->GetHeight(), depth };
        cmd.copyImageToBuffer(vkTex->GetHandle(), vk::ImageLayout::eTransferSrcOptimal, readbackBuffer, region);

        const vk::ImageLayout restoreLayout = (oldLayout == vk::ImageLayout::eUndefined)
            ? (hasUsage(vkTex->GetUsage(), ImageUsage::Storage)
                ? vk::ImageLayout::eGeneral
                : vk::ImageLayout::eShaderReadOnlyOptimal)
            : oldLayout;
        const vk::AccessFlags2 restoreAccess = (restoreLayout == vk::ImageLayout::eGeneral)
            ? (vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite)
            : vk::AccessFlagBits2::eShaderSampledRead;
        TransitionImageSubresource(
            cmd,
            vkTex->GetHandle(),
            vkTex->GetMipLevels(),
            layers,
            vk::ImageLayout::eTransferSrcOptimal,
            restoreLayout,
            vk::PipelineStageFlagBits2::eTransfer,
            vk::AccessFlagBits2::eTransferRead,
            vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader,
            restoreAccess
        );
        vkTex->SetLayout(restoreLayout);
        cmd.end();

        vk::raii::Fence fence(m_device.Get(), vk::FenceCreateInfo{});
        vk::SubmitInfo submit{};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &*cmd;
        m_device.GetGraphicsQueue().submit(submit, *fence);
        const vk::Result waitResult = m_device.Get().waitForFences(*fence, vk::True, kTransferFenceTimeoutNs);
        if (waitResult != vk::Result::eSuccess)
        {
            ZERO_CORE_ERROR("VulkanDevice::ReadbackTexture waitForFences failed (VkResult={})",
                            static_cast<int>(waitResult));
            if (waitResult == vk::Result::eTimeout)
            {
                (void)cmd.release();
                (void)fence.release();
                return false;
            }
            vmaDestroyBuffer(m_memoryAllocator.GetAllocator(), readbackBuffer, readbackAlloc);
            return false;
        }

        vmaInvalidateAllocation(m_memoryAllocator.GetAllocator(), readbackAlloc, 0, byteCount);
        outBytes.resize(static_cast<size_t>(byteCount));
        if (readbackAllocInfo.pMappedData)
        {
            std::memcpy(outBytes.data(), readbackAllocInfo.pMappedData, static_cast<size_t>(byteCount));
        }

        vmaDestroyBuffer(m_memoryAllocator.GetAllocator(), readbackBuffer, readbackAlloc);
        return true;
    }

    Buffer* VulkanDevice::CreateBuffer(const BufferDesc& desc)
    {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = desc.size;
        bufferInfo.usage = Vulkan::toVkBufferUsage(desc.usage);
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        if (desc.memory == MemoryDomain::GPU)
        {
            bufferInfo.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        }

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = Vulkan::toVmaMemoryUsage(desc.memory);

        // Persistently map host-visible memory
        if (desc.memory != MemoryDomain::GPU)
        {
            allocInfo.flags |= VMA_ALLOCATION_CREATE_MAPPED_BIT;
            allocInfo.requiredFlags |= VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        }

        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VmaAllocationInfo allocResult{};

        VkResult result = vmaCreateBuffer(
            m_memoryAllocator.GetAllocator(),
            &bufferInfo,
            &allocInfo,
            &buffer,
            &allocation,
            &allocResult
        );

        if (result != VK_SUCCESS)
        {
            ZERO_CORE_ERROR("Failed to create Vulkan Buffer");
            return nullptr;
        }

        void* mappedPtr = (desc.memory != MemoryDomain::GPU) ? allocResult.pMappedData : nullptr;
        VulkanBuffer* vulkanBuffer = new VulkanBuffer(&m_memoryAllocator, buffer, allocation, desc.size, desc.usage, desc.memory, mappedPtr);

        if (bufferInfo.usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
        {
            vk::BufferDeviceAddressInfo addrInfo{ buffer };
            vk::DeviceAddress deviceAddress = m_device.Get().getBufferAddress(addrInfo);
            vulkanBuffer->SetDeviceAddress(static_cast<uint64_t>(deviceAddress));
        }

        if (desc.initialData && desc.initialDataSize > 0)
        {
            UpdateBuffer(vulkanBuffer, 0, desc.initialData, desc.initialDataSize);
        }

#ifdef ZERO_DEBUG
        if (desc.debugName)
        {
            vmaSetAllocationName(m_memoryAllocator.GetAllocator(), allocation, desc.debugName);

            // Extract the raw C handle from the RAII wrapper
            VkDevice rawDevice = *m_device.Get();

            if (rawDevice != VK_NULL_HANDLE) 
            {
                VkDebugUtilsObjectNameInfoEXT nameInfo{};
                nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
                nameInfo.objectType = VK_OBJECT_TYPE_BUFFER;
                nameInfo.objectHandle = reinterpret_cast<uint64_t>(buffer);
                nameInfo.pObjectName = desc.debugName;

                auto vkSetDebugUtilsObjectNameEXT = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
                    vkGetDeviceProcAddr(rawDevice, "vkSetDebugUtilsObjectNameEXT"));
                
                if (vkSetDebugUtilsObjectNameEXT)
                {
                    vkSetDebugUtilsObjectNameEXT(rawDevice, &nameInfo);
                }
            }
        }
#endif

        return vulkanBuffer;
    }

    void VulkanDevice::DestroyBuffer(Buffer* buffer)
    {
        if (buffer)
        {
            const auto handle = static_cast<VulkanBuffer*>(buffer)->GetHandle();
            m_bufferStates.erase(handle);
            for (size_t i = 0; i < m_nextBufferStates.size(); ++i)
            {
                if (m_nextBufferStates[i].first == handle)
                {
                    m_nextBufferStates[i] = m_nextBufferStates.back();
                    m_nextBufferStates.pop_back();
                    break;
                }
            }
            delete buffer;
        }
    }

    void VulkanDevice::UpdateBuffer(Buffer* dst, size_t dstOffset, const void* data, size_t sizeBytes)
    {
        if (!dst || !data || sizeBytes == 0) return;

        VulkanBuffer* vkDst = static_cast<VulkanBuffer*>(dst);
        if (vkDst->IsMappable())
        {
            // A GPU barrier cannot delay this CPU write. Wait only for this
            // allocation's last submission if its frame slot is still in flight.
            const auto last = m_bufferStates.find(vkDst->GetHandle());
            if (last != m_bufferStates.end() && last->second.epoch > m_completedEpoch.load(std::memory_order_relaxed))
            {
                pollCompletedEpochs();
                if (ShouldWaitForBufferSlot(last->second.epoch, last->second.slot,
                                            m_completedEpoch.load(std::memory_order_relaxed), m_frameEpochs))
                {
                    const auto& fence = m_syncobjects.GetInFlightFences()[last->second.slot];
                    const vk::Result waitResult = m_device.Get().waitForFences(*fence, vk::True, kFrameFenceTimeoutNs);
                    if (waitResult != vk::Result::eSuccess)
                    {
                        ZERO_CORE_ERROR("VulkanDevice::UpdateBuffer waitForFences failed (VkResult={}); skipping mapped buffer write",
                                        static_cast<int>(waitResult));
                        return;
                    }
                    pollCompletedEpochs();
                }
            }
            VmaAllocationInfo allocResult{};
            vmaGetAllocationInfo(m_memoryAllocator.GetAllocator(), vkDst->GetAllocation(), &allocResult);

            if (allocResult.pMappedData)
            {
                memcpy(static_cast<uint8_t*>(allocResult.pMappedData) + dstOffset, data, sizeBytes);
            }
        }
        else
        {
            if (m_stagingMappedPtr)
            {
                const uint8_t* srcBytes = static_cast<const uint8_t*>(data);
                size_t srcOff = 0;
                size_t remaining = sizeBytes;
                while (remaining > 0)
                {
                    const size_t chunkSize = (std::min)(remaining, STAGING_SLAB_SIZE);
                    const size_t alignedSize = (chunkSize + 15) & ~size_t(15);
                    if (!m_stagingSlab.canFit(alignedSize))
                    {
                        flushStagingSlab();
                    }

                    const size_t slabOffset = (currentFrame * STAGING_SLAB_SIZE) + m_stagingSlab.slabCursor;
                    memcpy(m_stagingMappedPtr + slabOffset, srcBytes + srcOff, chunkSize);
                    vmaFlushAllocation(m_memoryAllocator.GetAllocator(), m_stagingAllocation, slabOffset, alignedSize);

                    m_pendingBufferCopies.push_back({
                        m_stagingBuffer,
                        vkDst->GetHandle(),
                        static_cast<VkDeviceSize>(slabOffset),
                        static_cast<VkDeviceSize>(dstOffset + srcOff),
                        static_cast<VkDeviceSize>(chunkSize)
                    });
                    m_stagingSlab.advanceCursor(alignedSize);
                    srcOff += chunkSize;
                    remaining -= chunkSize;
                }
            }
            else
            {
                ZERO_CORE_ERROR("Staging buffer uninitialized; dropping update for GPU buffer.");
            }
        }
    }

    void VulkanDevice::initFrameArena()
    {
        const vk::PhysicalDeviceProperties props = m_physicaldevice.Get().getProperties();
        const uint64_t minAlign = std::max<uint64_t>({
            16ull,
            static_cast<uint64_t>(props.limits.minStorageBufferOffsetAlignment),
            static_cast<uint64_t>(props.limits.minUniformBufferOffsetAlignment)
        });

        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = FRAME_RING_SIZE;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                     VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                     VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
        allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
        allocInfo.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        VmaAllocationInfo result{};
        if (vmaCreateBuffer(m_memoryAllocator.GetAllocator(), &info, &allocInfo,
                            &m_frameRingBuffer, &m_frameRingAllocation, &result) == VK_SUCCESS &&
            result.pMappedData)
        {
            m_frameRingMappedPtr = static_cast<uint8_t*>(result.pMappedData);
            vk::BufferDeviceAddressInfo addrInfo{ m_frameRingBuffer };
            m_frameRingDeviceAddress = static_cast<uint64_t>(m_device.Get().getBufferAddress(addrInfo));
            m_frameRingArena.Init(FRAME_RING_SIZE, minAlign);
            ZERO_CORE_INFO("Frame ring arena initialized ({} MB, minAlign={} B).",
                FRAME_RING_SIZE / (1024 * 1024), m_frameRingArena.MinAlignment());
        }
        else
        {
            ZERO_CORE_ERROR("Failed to allocate frame ring arena.");
        }
    }

    void VulkanDevice::destroyFrameArena() noexcept
    {
        Zero::ScopedLock lock(m_frameArenaMutex);
        const VmaAllocator allocator = m_memoryAllocator.GetAllocator();
        if (allocator != VK_NULL_HANDLE)
        {
            for (auto& block : m_frameArenaOverflows)
            {
                if (block.buffer != VK_NULL_HANDLE)
                    vmaDestroyBuffer(allocator, block.buffer, block.allocation);
            }
            if (m_frameRingBuffer != VK_NULL_HANDLE)
                vmaDestroyBuffer(allocator, m_frameRingBuffer, m_frameRingAllocation);
        }
        m_frameArenaOverflows.clear();
        m_frameRingBuffer = VK_NULL_HANDLE;
        m_frameRingAllocation = VK_NULL_HANDLE;
        m_frameRingMappedPtr = nullptr;
        m_frameRingDeviceAddress = 0u;
        m_frameRingArena.Reset();
    }

    void VulkanDevice::reclaimFrameArenaLocked(uint64_t completedEpoch) noexcept
    {
        m_frameRingArena.ReclaimCompleted(completedEpoch);
        const VmaAllocator allocator = m_memoryAllocator.GetAllocator();
        for (size_t i = 0; i < m_frameArenaOverflows.size(); )
        {
            auto& block = m_frameArenaOverflows[i];
            if (block.sealed && completedEpoch >= block.retireEpoch)
            {
                if (allocator != VK_NULL_HANDLE && block.buffer != VK_NULL_HANDLE)
                    vmaDestroyBuffer(allocator, block.buffer, block.allocation);
                block = m_frameArenaOverflows.back();
                m_frameArenaOverflows.pop_back();
            }
            else
            {
                ++i;
            }
        }
    }

    FrameAllocation VulkanDevice::AllocateFrameBuffer(FrameData& frame, uint64_t byteSize, uint64_t alignment) noexcept
    {
        if (byteSize == 0u || !m_frameRingMappedPtr)
            return {};

        const uint64_t completed = m_completedEpoch.load(std::memory_order_acquire);
        {
            Zero::ScopedLock lock(m_frameArenaMutex);
            reclaimFrameArenaLocked(completed);
            const auto slice = m_frameRingArena.Allocate(byteSize, alignment);
            if (slice.IsValid())
            {
                frame.frameArena.ringBytes += slice.consumedBytes;
                return {
                    slice.offset,
                    slice.size,
                    m_frameRingDeviceAddress + slice.offset,
                    m_frameRingMappedPtr + slice.offset
                };
            }
        }

        const uint64_t alignedSize = std::max<uint64_t>(byteSize, m_frameRingArena.MinAlignment());
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = alignedSize;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                     VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                     VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
        allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
        allocInfo.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VmaAllocationInfo result{};
        if (vmaCreateBuffer(m_memoryAllocator.GetAllocator(), &info, &allocInfo,
                            &buffer, &allocation, &result) != VK_SUCCESS || !result.pMappedData)
        {
            ZERO_CORE_ERROR("VulkanDevice::AllocateFrameBuffer overflow allocation failed ({} B)", byteSize);
            return {};
        }

        vk::BufferDeviceAddressInfo addrInfo{ buffer };
        const uint64_t deviceAddress = static_cast<uint64_t>(m_device.Get().getBufferAddress(addrInfo));
        try
        {
            Zero::ScopedLock lock(m_frameArenaMutex);
            const uint32_t id = m_nextFrameOverflowId++;
            m_frameArenaOverflows.push_back({
                id,
                buffer,
                allocation,
                static_cast<uint8_t*>(result.pMappedData),
                alignedSize,
                deviceAddress,
                0u,
                false
            });
            frame.frameArena.overflowBlockIds.push_back(id);
        }
        catch (...)
        {
            vmaDestroyBuffer(m_memoryAllocator.GetAllocator(), buffer, allocation);
            return {};
        }

        return { 0u, byteSize, deviceAddress, result.pMappedData };
    }

    void VulkanDevice::CommitFrameAllocations(FrameData* frame, bool) noexcept
    {
        if (!frame || (frame->frameArena.ringBytes == 0u && frame->frameArena.overflowBlockIds.empty()))
            return;

        const uint64_t targetEpoch = m_submittedEpoch.load(std::memory_order_relaxed);
        Zero::ScopedLock lock(m_frameArenaMutex);
        if (frame->frameArena.ringBytes > 0u)
            m_frameRingArena.SealFrame(frame->frameArena.ringBytes, targetEpoch);
        for (uint32_t id : frame->frameArena.overflowBlockIds)
        {
            for (auto& block : m_frameArenaOverflows)
            {
                if (block.id == id)
                {
                    block.sealed = true;
                    block.retireEpoch = targetEpoch;
                    break;
                }
            }
        }
        frame->frameArena.Clear();
    }

    void VulkanDevice::CopyBuffer(Buffer* src, size_t srcOffset, Buffer* dst, size_t dstOffset, size_t sizeBytes)
    {
        if (!dst || sizeBytes == 0) return;

        VulkanBuffer* vkDst = static_cast<VulkanBuffer*>(dst);

        if (src)
        {
            VulkanBuffer* vkSrc = static_cast<VulkanBuffer*>(src);
            m_pendingBufferCopies.push_back({
                vkSrc->GetHandle(),
                vkDst->GetHandle(),
                static_cast<VkDeviceSize>(srcOffset),
                static_cast<VkDeviceSize>(dstOffset),
                static_cast<VkDeviceSize>(sizeBytes)
            });
        }
    }

    void VulkanDevice::FlushTransfers()
    {
    }

    void VulkanDevice::flushStagingSlab()
    {
        const bool hasPendingWork = !m_pendingBufferCopies.empty() || !m_pendingImageUploads.empty();
        const FlushAcquire acquire = m_stagingSlab.beginFlush(currentFrame, hasPendingWork);
        if (!acquire.shouldFlush)
            return;

        m_stagingFlushCount = m_stagingSlab.flushCount;
#ifdef ZERO_ENABLE_PROFILING
        m_lastFrameTimings.stagingFlushCount = m_stagingFlushCount;
#endif

        TransferSlot& slot = m_transferSlots[currentFrame];
        if (acquire.needsAllocate)
        {
            if (*slot.cmd)
                (void)slot.cmd.release();
            if (*slot.fence)
                (void)slot.fence.release();

            vk::CommandBufferAllocateInfo cmdAlloc{};
            cmdAlloc.commandPool = *m_commandcontext.GetCommandPool();
            cmdAlloc.level = vk::CommandBufferLevel::ePrimary;
            cmdAlloc.commandBufferCount = 1;
            vk::raii::CommandBuffers cmds(m_device.Get(), cmdAlloc);
            slot.cmd = std::move(cmds[0]);
            slot.fence = vk::raii::Fence(m_device.Get(), vk::FenceCreateInfo{});
        }
        else if (acquire.needsReset)
        {
            slot.cmd.reset();
            m_device.Get().resetFences(*slot.fence);
        }

        vk::raii::CommandBuffer& cmd = slot.cmd;
        cmd.begin(vk::CommandBufferBeginInfo{ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });
        const bool hasDeviceCopy = std::ranges::any_of(m_pendingBufferCopies, [this](const PendingBufferCopy& c) {
            return c.srcBuffer != m_stagingBuffer;
        });
        if (hasDeviceCopy)
        {
            vk::MemoryBarrier2 preBarrier{};
            preBarrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer | vk::PipelineStageFlagBits2::eComputeShader;
            preBarrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eShaderStorageWrite;
            preBarrier.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
            preBarrier.dstAccessMask = vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite;
            vk::DependencyInfo preDep{};
            preDep.memoryBarrierCount = 1;
            preDep.pMemoryBarriers = &preBarrier;
            cmd.pipelineBarrier2(preDep);
        }
        recordPendingTransfers(cmd);
        cmd.end();

        vk::SubmitInfo submit{};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &*cmd;
        m_device.GetGraphicsQueue().submit(submit, *slot.fence);
        const vk::Result waitResult = m_device.Get().waitForFences(*slot.fence, vk::True, kTransferFenceTimeoutNs);
        if (waitResult != vk::Result::eSuccess)
        {
            ZERO_CORE_ERROR("VulkanDevice::flushStagingSlab waitForFences failed (VkResult={})",
                            static_cast<int>(waitResult));
            if (waitResult == vk::Result::eTimeout)
            {
                (void)slot.cmd.release();
                (void)slot.fence.release();
                m_stagingSlab.endFlush(currentFrame, FlushWaitResult::Timeout);
            }
            else
            {
                m_stagingSlab.endFlush(currentFrame, FlushWaitResult::Error);
            }
            return;
        }

        m_stagingSlab.endFlush(currentFrame, FlushWaitResult::Success);
    }

    void VulkanDevice::recordPendingTransfers(vk::raii::CommandBuffer& commandBuffer, std::span<const VkBuffer> graphSyncedBuffers)
    {
        if (m_pendingBufferCopies.empty() && m_pendingImageUploads.empty())
            return;

        uint64_t copyBytes = 0;
        for (const auto& copy : m_pendingBufferCopies)
            copyBytes += static_cast<uint64_t>(copy.size);
        m_frameFailureSnapshot.pendingBufferCopyCount += m_pendingBufferCopies.size();
        m_frameFailureSnapshot.pendingBufferCopyBytes += copyBytes;
        m_frameFailureSnapshot.pendingImageUploadCount += m_pendingImageUploads.size();

        const TransferBatchResult batchResult = RecordBatchedBufferCopies(
            m_pendingBufferCopies,
            m_stagingBuffer,
            graphSyncedBuffers,
            m_transferScratch,
            [&commandBuffer](VkBuffer src, VkBuffer dst, std::span<const VkBufferCopy> regions) {
                commandBuffer.copyBuffer(
                    vk::Buffer(src),
                    vk::Buffer(dst),
                    vk::ArrayProxy<const vk::BufferCopy>(
                        static_cast<uint32_t>(regions.size()),
                        reinterpret_cast<const vk::BufferCopy*>(regions.data())
                    )
                );
            },
            [&commandBuffer]() {
                vk::MemoryBarrier2 transferBarrier{};
                transferBarrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
                transferBarrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
                transferBarrier.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
                transferBarrier.dstAccessMask = vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite;
                vk::DependencyInfo dep{};
                dep.memoryBarrierCount = 1;
                dep.pMemoryBarriers = &transferBarrier;
                commandBuffer.pipelineBarrier2(dep);
            }
        );
        const bool hasUnsyncedBufferTransfers = batchResult.hasUnsyncedBufferTransfers;
        m_pendingBufferCopies.clear();

        if (hasUnsyncedBufferTransfers)
        {
            vk::MemoryBarrier2 barrier{};
            barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
            barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
            barrier.dstStageMask = vk::PipelineStageFlagBits2::eVertexInput |
                                   vk::PipelineStageFlagBits2::eVertexShader |
                                   vk::PipelineStageFlagBits2::eFragmentShader |
                                   vk::PipelineStageFlagBits2::eComputeShader |
                                   vk::PipelineStageFlagBits2::eDrawIndirect;
            barrier.dstAccessMask = vk::AccessFlagBits2::eVertexAttributeRead |
                                    vk::AccessFlagBits2::eIndexRead |
                                    vk::AccessFlagBits2::eShaderStorageRead |
                                    vk::AccessFlagBits2::eShaderStorageWrite |
                                    vk::AccessFlagBits2::eUniformRead |
                                    vk::AccessFlagBits2::eIndirectCommandRead;

            vk::DependencyInfo depInfo{};
            depInfo.memoryBarrierCount = 1;
            depInfo.pMemoryBarriers = &barrier;

            commandBuffer.pipelineBarrier2(depInfo);
        }

        if (!m_pendingImageUploads.empty())
        {
            m_pendingTextureUploadsScratch.clear();
            m_pendingTextureUploadsScratch.reserve(m_pendingImageUploads.size());

            for (const auto& up : m_pendingImageUploads)
            {
                PendingTextureUpload dst{};
                if (up.texture)
                {
                    dst.textureKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(up.texture));
                    dst.srcOffset = up.srcOffset;
                    dst.dstX = up.dstX;
                    dst.dstY = up.dstY;
                    dst.dstZ = up.dstZ;
                    dst.width = up.width;
                    dst.height = up.height;
                    dst.depth = up.depth;
                    dst.mipLevel = up.mipLevel;
                    dst.arrayLayer = up.arrayLayer;
                    dst.isStorage = hasUsage(up.texture->GetUsage(), ImageUsage::Storage);
                    dst.mipLevelCount = up.texture->GetMipLevels();
                    dst.arrayLayerCount = up.texture->GetArrayLayers();

                    const vk::ImageLayout oldLayout = up.texture->GetLayout();
                    if (oldLayout == vk::ImageLayout::eUndefined)
                        dst.initialState = TextureUploadState::Undefined;
                    else if (oldLayout == vk::ImageLayout::eShaderReadOnlyOptimal)
                        dst.initialState = TextureUploadState::ShaderRead;
                    else if (oldLayout == vk::ImageLayout::eGeneral)
                        dst.initialState = TextureUploadState::Storage;
                    else if (oldLayout == vk::ImageLayout::eTransferDstOptimal)
                        dst.initialState = TextureUploadState::TransferDst;
                    else
                        dst.initialState = TextureUploadState::Other;
                }
                m_pendingTextureUploadsScratch.push_back(dst);
            }

            auto emitBarrierBatch = [&](std::span<const TextureTransition> transitions)
            {
                m_imageBarrierScratch.clear();
                m_imageBarrierScratch.reserve(transitions.size());

                for (const auto& tr : transitions)
                {
                    VulkanTexture* tex = reinterpret_cast<VulkanTexture*>(static_cast<uintptr_t>(tr.textureKey));
                    if (!tex)
                        continue;

                    vk::ImageMemoryBarrier2 barrier{};
                    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = tex->GetHandle();
                    barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
                    barrier.subresourceRange.baseMipLevel = 0;
                    barrier.subresourceRange.levelCount = tr.mipLevelCount;
                    barrier.subresourceRange.baseArrayLayer = 0;
                    barrier.subresourceRange.layerCount = tr.arrayLayerCount;

                    if (tr.newState == TextureUploadState::TransferDst)
                    {
                        barrier.newLayout = vk::ImageLayout::eTransferDstOptimal;
                        barrier.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
                        barrier.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;

                        if (tr.oldState == TextureUploadState::Undefined)
                        {
                            barrier.oldLayout = vk::ImageLayout::eUndefined;
                            barrier.srcStageMask = vk::PipelineStageFlagBits2::eNone;
                            barrier.srcAccessMask = vk::AccessFlags2{};
                        }
                        else if (tr.oldState == TextureUploadState::ShaderRead || tr.oldState == TextureUploadState::Storage)
                        {
                            barrier.oldLayout = (tr.oldState == TextureUploadState::Storage)
                                ? vk::ImageLayout::eGeneral
                                : vk::ImageLayout::eShaderReadOnlyOptimal;
                            barrier.srcStageMask = vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader;
                            barrier.srcAccessMask = (tr.oldState == TextureUploadState::Storage)
                                ? vk::AccessFlagBits2::eShaderStorageWrite
                                : vk::AccessFlags2{};
                        }
                        else if (tr.oldState == TextureUploadState::TransferDst)
                        {
                            barrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
                            barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
                            barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
                        }
                        else
                        {
                            continue;
                        }
                    }
                    else
                    {
                        const bool isStorage = (tr.newState == TextureUploadState::Storage);
                        barrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
                        barrier.newLayout = isStorage
                            ? vk::ImageLayout::eGeneral
                            : vk::ImageLayout::eShaderReadOnlyOptimal;
                        barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
                        barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
                        barrier.dstStageMask = vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader;
                        barrier.dstAccessMask = isStorage
                            ? (vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite)
                            : vk::AccessFlagBits2::eShaderSampledRead;
                    }

                    m_imageBarrierScratch.push_back(barrier);
                    tex->SetLayout(barrier.newLayout);
                }

                if (!m_imageBarrierScratch.empty())
                {
                    vk::DependencyInfo dep{};
                    dep.imageMemoryBarrierCount = static_cast<uint32_t>(m_imageBarrierScratch.size());
                    dep.pImageMemoryBarriers = m_imageBarrierScratch.data();
                    commandBuffer.pipelineBarrier2(dep);
                }
            };

            auto emitCopy = [&](const PendingTextureUpload& up)
            {
                VulkanTexture* tex = reinterpret_cast<VulkanTexture*>(static_cast<uintptr_t>(up.textureKey));
                vk::BufferImageCopy region{};
                region.bufferOffset = up.srcOffset;
                region.bufferRowLength = 0;
                region.bufferImageHeight = 0;
                region.imageSubresource = { vk::ImageAspectFlagBits::eColor, up.mipLevel, up.arrayLayer, 1 };
                region.imageOffset = vk::Offset3D{ static_cast<int32_t>(up.dstX), static_cast<int32_t>(up.dstY), static_cast<int32_t>(up.dstZ) };
                region.imageExtent = vk::Extent3D{ up.width, up.height, up.depth };
                commandBuffer.copyBufferToImage(m_stagingBuffer, tex->GetHandle(), vk::ImageLayout::eTransferDstOptimal, region);
            };

            (void)RecordBatchedTextureUploads(
                m_pendingTextureUploadsScratch,
                m_textureUploadScratch,
                emitBarrierBatch,
                emitCopy
            );

            m_pendingTextureUploadsScratch.clear();
            m_pendingImageUploads.clear();
        }
    }

    void VulkanDevice::emitComputeBarrier(vk::raii::CommandBuffer& commandBuffer, RHI::ComputeBarrier barrier)
    {
        vk::MemoryBarrier2 memBarrier{};
        switch (barrier)
        {
        case RHI::ComputeBarrier::ComputeToHost:
            memBarrier.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
            memBarrier.srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite;
            memBarrier.dstStageMask = vk::PipelineStageFlagBits2::eHost;
            memBarrier.dstAccessMask = vk::AccessFlagBits2::eHostRead;
            break;

        case RHI::ComputeBarrier::ComputeToCompute:
            memBarrier.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
            memBarrier.srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite;
            memBarrier.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
            memBarrier.dstAccessMask = vk::AccessFlagBits2::eShaderStorageRead | vk::AccessFlagBits2::eShaderStorageWrite;
            break;

        case RHI::ComputeBarrier::ComputeToDrawIndirect:
            memBarrier.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
            memBarrier.srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite;
            memBarrier.dstStageMask = vk::PipelineStageFlagBits2::eDrawIndirect | vk::PipelineStageFlagBits2::eVertexShader;
            memBarrier.dstAccessMask = vk::AccessFlagBits2::eIndirectCommandRead | vk::AccessFlagBits2::eShaderStorageRead;
            break;

        case RHI::ComputeBarrier::ComputeToGraphics:
            memBarrier.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
            memBarrier.srcAccessMask = vk::AccessFlagBits2::eShaderStorageWrite;
            memBarrier.dstStageMask = vk::PipelineStageFlagBits2::eVertexInput |
                                      vk::PipelineStageFlagBits2::eVertexShader |
                                      vk::PipelineStageFlagBits2::eFragmentShader;
            memBarrier.dstAccessMask = vk::AccessFlagBits2::eVertexAttributeRead |
                                      vk::AccessFlagBits2::eIndexRead |
                                      vk::AccessFlagBits2::eShaderStorageRead |
                                      vk::AccessFlagBits2::eUniformRead;
            break;

        default:
            return;
        }

        vk::DependencyInfo depInfo{};
        depInfo.memoryBarrierCount = 1;
        depInfo.pMemoryBarriers = &memBarrier;
        commandBuffer.pipelineBarrier2(depInfo);
    }

    void VulkanDevice::executeComputeDispatches(vk::raii::CommandBuffer& commandBuffer, std::span<const RHI::ComputeDispatch> dispatches, const char* passPrefix, ComputeBindState* bindState, bool emitZones)
    {
        (void)passPrefix;
        if (dispatches.empty())
            return;

        auto& impl = RenderInterfaceImpl::Get();
        ComputeBindState localState{};
        ComputeBindState& state = bindState ? *bindState : localState;
#ifdef ZERO_ENABLE_PROFILING
        uint32_t activeZonePipelineId = ~0u;
        std::optional<VulkanGpuZoneScope> activePipelineZone;
#endif

        for (const auto& dispatch : dispatches)
        {
            if (!dispatch.pipeline.IsValid())
                continue;

            const uint32_t pipelineId = dispatch.pipeline.GetIndex();
            if (pipelineId != state.pipelineId)
            {
                state.pipelineId = pipelineId;
                Pipeline* p = impl.pipelineRegistry.GetBackendResource(dispatch.pipeline);
                if (p && p->IsCompute())
                {
                    state.pipeline = static_cast<VulkanComputePipeline*>(p);
                    commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, *state.pipeline->GetPipeline());
                    const vk::PipelineLayout layout = *state.pipeline->GetPipelineLayout();
                    if (layout != state.boundDescriptorLayout)
                    {
                        commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                            layout, 0, *m_bindlessDescriptorSet, nullptr);
                        state.boundDescriptorLayout = layout;
                    }
                }
                else
                {
                    state.pipeline = nullptr;
                }
            }

            VulkanComputePipeline* currentPipeline = state.pipeline;
#ifdef ZERO_ENABLE_PROFILING
            if (emitZones && pipelineId != activeZonePipelineId)
            {
                activePipelineZone.reset();
                activeZonePipelineId = pipelineId;
                if (m_gpuProfiler.IsEnabled() && currentPipeline)
                {
                    char zoneLabel[48]{};
                    FormatPassPipelineLabel(zoneLabel, passPrefix, currentPipeline->GetDebugName());
                    ZERO_VK_GPU_ZONE_EMPLACE(activePipelineZone, &m_gpuProfiler, currentFrame, &commandBuffer, zoneLabel);
                }
            }
#endif

            if (!currentPipeline)
                continue;

            if (dispatch.pushConstantSize > 0)
            {
#ifdef ZERO_DEBUG
                if (dispatch.pushConstantSize > sizeof(dispatch.pushConstants) ||
                    (dispatch.pushConstantSize & 3) != 0 ||
                    currentPipeline->GetPushConstantSize() < dispatch.pushConstantSize)
                {
                    ZERO_CORE_ERROR("Malformed compute push constants: size {0}, buffer capacity {1}, pipeline layout {2}",
                                    dispatch.pushConstantSize, sizeof(dispatch.pushConstants), currentPipeline->GetPushConstantSize());
                    continue;
                }
#endif
                if (dispatch.pushConstantSize <= sizeof(dispatch.pushConstants) &&
                    (dispatch.pushConstantSize & 3) == 0 &&
                    currentPipeline->GetPushConstantSize() >= dispatch.pushConstantSize)
                {
                    commandBuffer.pushConstants(
                        *currentPipeline->GetPipelineLayout(),
                        vk::ShaderStageFlagBits::eCompute,
                        0,
                        vk::ArrayProxy<const uint8_t>(dispatch.pushConstantSize, reinterpret_cast<const uint8_t*>(dispatch.pushConstants))
                    );
                }
            }

            commandBuffer.dispatch(dispatch.groupCountX, dispatch.groupCountY, dispatch.groupCountZ);

            if (dispatch.barrier != RHI::ComputeBarrier::None)
            {
                emitComputeBarrier(commandBuffer, dispatch.barrier);
            }
        }
    }

    void VulkanDevice::transition_depth_layout(vk::ImageLayout oldLayout, vk::ImageLayout newLayout, vk::AccessFlags2 srcAccessMask, vk::AccessFlags2 dstAccessMask, vk::PipelineStageFlags2 srcStageMask, vk::PipelineStageFlags2 dstStageMask, vk::raii::CommandBuffer& commandBuffer)
    {
        if (m_depthImage == VK_NULL_HANDLE) return;

        vk::ImageMemoryBarrier2 barrier{};
        barrier.srcStageMask = srcStageMask;
        barrier.srcAccessMask = srcAccessMask;
        barrier.dstStageMask = dstStageMask;
        barrier.dstAccessMask = dstAccessMask;
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = m_depthImage;
        barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eDepth;
        barrier.subresourceRange.baseMipLevel = 0;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.baseArrayLayer = 0;
        barrier.subresourceRange.layerCount = 1;

        vk::DependencyInfo dependencyInfo{};
        dependencyInfo.imageMemoryBarrierCount = 1;
        dependencyInfo.pImageMemoryBarriers = &barrier;

        commandBuffer.pipelineBarrier2(dependencyInfo);
    }

    void VulkanDevice::createDepthResources()
    {
        m_depthFormat = vk::Format::eD32Sfloat;
        const vk::Extent2D extent = m_swapchain.GetExtent();
        if (extent.width == 0 || extent.height == 0)
        {
            m_depthSampleable = false;
            m_depthState = {};
            return;
        }

        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent.width = extent.width;
        imageInfo.extent.height = extent.height;
        imageInfo.extent.depth = 1;
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.format = static_cast<VkFormat>(m_depthFormat);
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        VkImageFormatProperties support{};
        m_depthSampleable = vkGetPhysicalDeviceImageFormatProperties(*m_physicaldevice.Get(), imageInfo.format, imageInfo.imageType,
            imageInfo.tiling, imageInfo.usage | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &support) == VK_SUCCESS &&
            extent.width <= support.maxExtent.width && extent.height <= support.maxExtent.height;
        if (m_depthSampleable) imageInfo.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;

        VkResult res = vmaCreateImage(
            m_memoryAllocator.GetAllocator(),
            &imageInfo,
            &allocInfo,
            &m_depthImage,
            &m_depthAllocation,
            nullptr
        );
        if (res != VK_SUCCESS || m_depthImage == VK_NULL_HANDLE)
        {
            ZERO_CORE_ERROR("Failed to create depth image (VkResult={})", static_cast<int>(res));
            m_depthSampleable = false;
            m_depthState = {};
            return;
        }

        vk::ImageViewCreateInfo viewInfo{};
        viewInfo.image = m_depthImage;
        viewInfo.viewType = vk::ImageViewType::e2D;
        viewInfo.format = m_depthFormat;
        viewInfo.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eDepth;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;

        m_depthImageView = vk::raii::ImageView(m_device.Get(), viewInfo);
        m_depthState = {};
        publishDepth();
    }

    void VulkanDevice::publishDepth()
    {
        if (!m_depthSampleable || !*m_bindlessDescriptorSet) return;
        vk::DescriptorImageInfo image{nullptr, *m_depthImageView, vk::ImageLayout::eDepthStencilReadOnlyOptimal};
        vk::WriteDescriptorSet write{*m_bindlessDescriptorSet, 0, m_bindlessCapacity-1, 1, vk::DescriptorType::eSampledImage, &image};
        m_device.Get().updateDescriptorSets(write, nullptr);
    }

    void VulkanDevice::destroyDepthResources()
    {
        m_depthImageView.clear();
        if (m_depthImage != VK_NULL_HANDLE && m_memoryAllocator.GetAllocator() != VK_NULL_HANDLE)
        {
            vmaDestroyImage(m_memoryAllocator.GetAllocator(), m_depthImage, m_depthAllocation);
            m_depthImage = VK_NULL_HANDLE;
            m_depthAllocation = VK_NULL_HANDLE;
        }
    }
}
