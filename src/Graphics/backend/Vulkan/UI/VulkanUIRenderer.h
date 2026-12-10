#pragma once
#include <Engine/UI/UIFrame.h>
#include <Engine/Graphics/GraphicsTypes.h>
#include "Graphics/core/GraphicsCore.h"
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

namespace Zero
{
    class VulkanLogicalDevice;
    class VulkanMemory;
    class VulkanCommandContext;
    class VulkanGraphicsPipeline;
    class VulkanBuffer;
    class VulkanTexture;

    class VulkanUIRenderer
    {
    public:
        VulkanUIRenderer();
        ~VulkanUIRenderer();

        VulkanUIRenderer(const VulkanUIRenderer&) = delete;
        VulkanUIRenderer& operator=(const VulkanUIRenderer&) = delete;

        void Init(VulkanLogicalDevice* device,
                  VulkanMemory* allocator,
                  VulkanCommandContext* commandContext,
                  vk::Sampler linearClampSampler);
        void Shutdown();

        void Record(vk::raii::CommandBuffer& cmd,
                    uint32_t frameSlot,
                    vk::Extent2D swapchainExtent,
                    vk::Format colorFormat,
                    vk::Format depthFormat,
                    const UIFrame& uiFrame,
                    uint64_t completedGpuEpoch,
                    uint64_t currentSubmitEpoch);

    private:
        struct FrameStream
        {
            FrameStream();
            ~FrameStream();
            std::unique_ptr<VulkanBuffer> vb;
            std::unique_ptr<VulkanBuffer> ib;
            void* vbMapped = nullptr;
            void* ibMapped = nullptr;
            size_t vbCapacityBytes = 0;
            size_t ibCapacityBytes = 0;
        };

        struct DescriptorKey
        {
            uint64_t textureVersion = 0;
            VkSampler sampler = VK_NULL_HANDLE;

            bool operator==(const DescriptorKey& other) const noexcept = default;
        };

        struct DescriptorKeyHash
        {
            size_t operator()(const DescriptorKey& k) const noexcept
            {
                size_t h1 = std::hash<uint64_t>{}(k.textureVersion);
                size_t h2 = std::hash<uint64_t>{}(reinterpret_cast<uint64_t>(k.sampler));
                return h1 ^ (h2 * 0x9E3779B97F4A7C15ull + 0x9E3779B9ull + (h1 << 6) + (h1 >> 2));
            }
        };

        struct DescriptorEntry
        {
            vk::DescriptorSet set = VK_NULL_HANDLE;
            uint64_t lastUsedEpoch = 0;
        };

        void CreatePermanentWhiteTexture();
        bool EnsurePipeline(vk::Format colorFormat, vk::Format depthFormat, SampleCount samples);
        bool EnsureFrameStreamCapacity(uint32_t frameSlot, size_t requiredVbBytes, size_t requiredIbBytes);
        vk::DescriptorSet GetOrCreateDescriptorSet(const VulkanTexture* tex, uint64_t completedEpoch, uint64_t currentEpoch);
        void PruneDescriptorCache(uint64_t completedEpoch);

        VulkanLogicalDevice* m_device = nullptr;
        VulkanMemory* m_allocator = nullptr;
        VulkanCommandContext* m_commandContext = nullptr;
        vk::Sampler m_sampler = VK_NULL_HANDLE;

        std::unique_ptr<VulkanTexture> m_whiteTexture;
        std::unique_ptr<VulkanGraphicsPipeline> m_pipeline;
        vk::Format m_cachedColorFormat = vk::Format::eUndefined;
        vk::Format m_cachedDepthFormat = vk::Format::eUndefined;
        SampleCount m_cachedSamples = SampleCount::Count1;

        std::array<FrameStream, MAX_FRAMES_IN_FLIGHT> m_frameStreams{};

        vk::raii::DescriptorPool m_descriptorPool{ nullptr };
        std::unordered_map<DescriptorKey, DescriptorEntry, DescriptorKeyHash> m_descriptorCache;
        static constexpr size_t kMaxDescriptorSets = 512;
    };
}
