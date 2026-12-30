#pragma once
#include <array>
#include <atomic>
#include <filesystem>
#include <span>
#include <string_view>
#include <Engine/Graphics/RenderGraph.h>
#include <vector>
#include <Engine/Graphics/RHITypes.h>
#include "Graphics/core/GraphicsDevice.h"
#include "Graphics/core/GraphicsCore.h"
#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

#include "Graphics/backend/Vulkan/Device/VulkanSurface.h"
#include "Graphics/backend/Vulkan/Device/VulkanInstance.h"
#include "Graphics/backend/Vulkan/Device/VulkanPhysicalDevice.h"
#include "Graphics/backend/Vulkan/Device/VulkanLogicalDevice.h"
#include "Graphics/backend/Vulkan/Swapchain/VulkanSwapchain.h"
#include "Graphics/backend/Vulkan/Pipeline/VulkanGraphicsPipeline.h"
#include "Graphics/backend/Vulkan/Pipeline/VulkanComputePipeline.h"
#include "Graphics/backend/Vulkan/Command/VulkanCommandContext.h"
#include "Graphics/backend/Vulkan/Sync/VulkanSyncObjects.h"
#include "Graphics/backend/Vulkan/VMA/VulkanMemoryAllocator.h"
#include "Graphics/backend/Vulkan/UI/VulkanUIRenderer.h"
#include "Graphics/backend/Vulkan/VulkanTransferBatch.h"
#include "Graphics/Renderer/core/TextureUploadBatch.h"
#include "Graphics/Renderer/core/StagingSlabState.h"
#include "Graphics/Renderer/core/PipelineCacheStorage.h"
#include "Graphics/Renderer/core/FrameRingArena.h"
#include <Engine/Thread/Mutex.h>

#ifdef ZERO_ENABLE_PROFILING
#include "Graphics/backend/Vulkan/Debug/VulkanGpuProfiler.h"
#endif
#ifdef ZERO_ENABLE_TRACY
#include <tracy/TracyVulkan.hpp>
#endif

namespace Zero
{
    enum class PresentModePolicy;
    class Window;

    class VulkanDevice : public GraphicsDevice
    {
    public:
        struct RGPhysical {
            vk::Image image{};
            vk::ImageView view{};
            vk::Format format{};
            class VulkanBuffer* buffer = nullptr;
            class VulkanTexture* texture = nullptr;
            uint32_t sampled = RG::Invalid;
            uint32_t storage = RG::Invalid;
        };

        VulkanDevice(Window* window);
        ~VulkanDevice();

        virtual void init() override;
        virtual void SwapBuffers() override;

        virtual bool BeginFrame() override;
        virtual void RenderFrame(class FrameData* frame) override;

#ifdef ZERO_ENABLE_IMGUI_TOOLS
        virtual void InitImGui() override;
        virtual void ShutdownImGui() override;
        virtual void UpdateImGuiTextures() override;
#endif

        virtual void OnFinished() override;

        virtual void OnRenderSurfaceResize() override;

        virtual Buffer* CreateBuffer(const BufferDesc& desc) override;
        virtual void DestroyBuffer(Buffer* buffer) override;
        virtual void UpdateBuffer(Buffer* dst, size_t dstOffset, const void* data, size_t sizeBytes) override;
        virtual void CopyBuffer(Buffer* src, size_t srcOffset, Buffer* dst, size_t dstOffset, size_t sizeBytes) override;
        [[nodiscard]] virtual FrameAllocation AllocateFrameBuffer(FrameData& frame, uint64_t byteSize, uint64_t alignment = 0) noexcept override;
        virtual void CommitFrameAllocations(FrameData* frame, bool attemptedSubmit) noexcept override;

        virtual GraphicsPipeline* CreateGraphicsPipeline(const GraphicsPipelineDesc& desc) override;
        virtual void DestroyGraphicsPipeline(GraphicsPipeline* pipeline) override;

        virtual ComputePipeline* CreateComputePipeline(const ComputePipelineDesc& desc) override;
        virtual void DestroyComputePipeline(ComputePipeline* pipeline) override;

        uint32_t GetBindlessCapacity() const override {
            const uint32_t reserved = 1u + m_physicaldevice.GetStorageCapacity();
            return m_bindlessCapacity > reserved ? (m_bindlessCapacity - reserved) : 0u;
        }
        bool SupportsSceneDepthSampling() const noexcept override { return m_depthSampleable; }
        bool SupportsStorageImages() const noexcept override { return m_physicaldevice.GetStorageCapacity() > 0; }
        bool SupportsMeshShaders() const noexcept override { return m_device.SupportsMeshShaders(); }
        [[nodiscard]] bool SupportsFormatForHdrColor(PixelFormat fmt) const noexcept;
        void RegisterBindlessTexture(uint32_t slotIndex, Texture* texture) override;
        // Retired slots stay unreferenced until overwritten after fence completion.
        void UnregisterBindlessTexture(uint32_t, Texture*) override {}
        [[nodiscard]] uint32_t GetStorageBindlessIndex(Texture* texture, uint32_t mipLevel = 0) const noexcept override;
        virtual Texture* CreateTexture(const ImageDesc& desc) override;
        virtual void DestroyTexture(Texture* texture) override;
        virtual bool UpdateTexture(Texture* dst, const TextureUpdate& update) override;
        virtual bool ReadbackTexture(Texture* src, std::vector<uint8_t>& outBytes) override;

        [[nodiscard]] virtual uint64_t GetLastSubmittedEpoch() const noexcept override { return m_submittedEpoch.load(std::memory_order_acquire); }
        [[nodiscard]] virtual uint64_t GetCompletedGpuEpoch() const noexcept override { return m_completedEpoch.load(std::memory_order_acquire); }

        virtual void ArmFrameCapture() override;
        virtual bool ReadCapturedFrame(std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight) override;

        virtual void FlushTransfers() override;

#ifdef ZERO_ENABLE_PROFILING
        virtual RHI::FrameTimingStats GetLastFrameTimings() const override { return m_lastFrameTimings; }
        virtual void SetGpuProfilerEnabled(bool enabled) override { m_gpuProfiler.SetEnabled(enabled); }
        [[nodiscard]] virtual bool IsGpuProfilerEnabled() const noexcept override { return m_gpuProfiler.IsEnabled(); }
        virtual void ToggleGpuProfilePipelineExpanded(uint32_t pipelineId) override { m_gpuProfiler.TogglePipelineExpanded(pipelineId); }
#endif

        bool recreateSwapChain();

        void recordCommandBuffer(uint32_t imageIndex, class FrameData* frame);
        void recordPendingTransfers(vk::raii::CommandBuffer& commandBuffer, std::span<const VkBuffer> graphSyncedBuffers = {});
        void flushStagingSlab();
        struct ComputeBindState {
            uint32_t pipelineId = ~0u;
            VulkanComputePipeline* pipeline = nullptr;
            vk::PipelineLayout boundDescriptorLayout{};
        };
        void executeComputeDispatches(vk::raii::CommandBuffer& commandBuffer, std::span<const RHI::ComputeDispatch> dispatches, const char* passPrefix, ComputeBindState* bindState = nullptr, bool emitZones = true);
        void emitComputeBarrier(vk::raii::CommandBuffer& commandBuffer, RHI::ComputeBarrier barrier);
        void transition_image_layout(
            uint32_t imageIndex,
            vk::ImageLayout oldLayout,
            vk::ImageLayout newLayout,
            vk::AccessFlags2 srcAccessMask,
            vk::AccessFlags2 dstAccessMask,
            vk::PipelineStageFlags2 srcStageMask,
            vk::PipelineStageFlags2 dstStageMask,
            vk::raii::CommandBuffer& commandBuffer
        );
        void transition_depth_layout(
            vk::ImageLayout oldLayout,
            vk::ImageLayout newLayout,
            vk::AccessFlags2 srcAccessMask,
            vk::AccessFlags2 dstAccessMask,
            vk::PipelineStageFlags2 srcStageMask,
            vk::PipelineStageFlags2 dstStageMask,
            vk::raii::CommandBuffer& commandBuffer
        );
    private:
        void publishDepth();
        bool m_depthSampleable = false;
        RG::State m_depthState{}, m_nextDepthState{};
        struct Target {
            class VulkanTexture* texture = nullptr;
            uint32_t usages = 0;
            uint64_t lastUsedFrame = 0;
        };
        struct GraphBuffer {
            class VulkanBuffer* buffer = nullptr;
            uint64_t lastUsedFrame = 0;
        };
        std::vector<Target> m_graphTargets[MAX_FRAMES_IN_FLIGHT];
        bool m_recordedCapture = false;
        struct SubmittedBuffer {
            RG::State state;
            uint64_t epoch;
            uint32_t slot;
        };
        // Transfers are queued by physical buffer, including uploads to resources
        // that are absent from this frame's graph.
        std::unordered_map<VkBuffer, SubmittedBuffer> m_bufferStates;
        std::vector<std::pair<VkBuffer, RG::State>> m_nextBufferStates;
        std::unordered_map<uint32_t,RG::State> m_textureStates;
        std::vector<std::pair<uint32_t, RG::State>> m_nextTextureStates;
        std::vector<std::pair<class VulkanTexture*, vk::ImageLayout>> m_nextTextureLayouts;
        std::vector<GraphBuffer> m_graphBuffers[MAX_FRAMES_IN_FLIGHT];
        uint32_t m_transientStoragePerSlot = 0;
        std::vector<uint32_t> m_freePersistentStorageSlots;
        std::unordered_map<const class VulkanTexture*, std::vector<uint32_t>> m_persistentStorageSlots;
        uint64_t m_graphFrameCounter = 0;
        void recordDrawList(vk::raii::CommandBuffer&, FrameData*, RHI::RenderPass first, RHI::RenderPass last);
        void recordUI(vk::raii::CommandBuffer&, FrameData*, RG::Op);
        void recordGraphBarriers(vk::raii::CommandBuffer& cmd, const RG::Step& step);
        std::vector<vk::BufferMemoryBarrier2> m_rgScratchBeforeTransfers;
        std::vector<VkBuffer> m_rgScratchSyncedBuffers;
        std::vector<class VulkanTexture*> m_rgScratchUploadedImages;
        std::vector<RGPhysical> m_rgScratchPhysical;
        std::vector<RG::Command> m_rgScratchCommands;
        std::vector<RG::State> m_rgScratchInitialStates;
        std::vector<vk::ImageMemoryBarrier2> m_rgScratchImageBarriers;
        std::vector<vk::BufferMemoryBarrier2> m_rgScratchBufferBarriers;
        RG::Plan m_rgScratchPlan;
        bool prepareCapture();
        void createDepthResources();
        void destroyDepthResources();

        VkImage m_depthImage = VK_NULL_HANDLE;
        VmaAllocation m_depthAllocation = VK_NULL_HANDLE;
        vk::raii::ImageView m_depthImageView{nullptr};
        vk::Format m_depthFormat = vk::Format::eD32Sfloat;
    private:
        using PendingBufferCopy = Zero::PendingBufferCopy;

        struct PendingImageUpload
        {
            class VulkanTexture* texture = nullptr;
            VkDeviceSize srcOffset = 0;
            uint32_t dstX = 0;
            uint32_t dstY = 0;
            uint32_t dstZ = 0;
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t depth = 1;
            uint32_t mipLevel = 0;
            uint32_t arrayLayer = 0;
        };

        static constexpr size_t STAGING_SLAB_SIZE = 32 * 1024 * 1024;
        static constexpr size_t STAGING_BUFFER_SIZE = STAGING_SLAB_SIZE * MAX_FRAMES_IN_FLIGHT;

        struct TransferSlot
        {
            vk::raii::CommandBuffer cmd{nullptr};
            vk::raii::Fence fence{nullptr};
        };

        VkBuffer m_stagingBuffer = VK_NULL_HANDLE;
        VmaAllocation m_stagingAllocation = VK_NULL_HANDLE;
        uint8_t* m_stagingMappedPtr = nullptr;
        StagingSlabState<MAX_FRAMES_IN_FLIGHT> m_stagingSlab{ STAGING_SLAB_SIZE };
        std::array<TransferSlot, MAX_FRAMES_IN_FLIGHT> m_transferSlots{};
        uint32_t m_stagingFlushCount = 0;

        std::vector<PendingBufferCopy> m_pendingBufferCopies;
        TransferBatchScratch m_transferScratch;
        std::vector<PendingImageUpload> m_pendingImageUploads;
        TextureUploadBatchScratch m_textureUploadScratch;
        std::vector<PendingTextureUpload> m_pendingTextureUploadsScratch;
        std::vector<vk::ImageMemoryBarrier2> m_imageBarrierScratch;
    private:
        VulkanInstance m_instance;
        VulkanSurface m_surface;
        VulkanPhysicalDevice m_physicaldevice;
        VulkanLogicalDevice m_device;
        VulkanSwapchain m_swapchain;
        VulkanCommandContext m_commandcontext;
        VulkanSyncObjects m_syncobjects;
        VulkanMemory m_memoryAllocator;
#ifdef ZERO_ENABLE_IMGUI_TOOLS
        vk::raii::DescriptorPool m_ImGuiDescriptorPool{nullptr};
#endif
    private:
        VkFormat m_cachedSwapchainFormat = VK_FORMAT_UNDEFINED;
        uint32_t m_currentImageIndex = 0;
        PresentModePolicy m_currentPolicy;

    private:
        uint32_t currentFrame = 0;
        bool m_frameSkipped = false;
        uint32_t m_consecutiveOomFrames = 0;
        static constexpr uint32_t kMaxConsecutiveOomFrames = 30;
        std::atomic<uint64_t> m_submittedEpoch{0};
        std::atomic<uint64_t> m_completedEpoch{0};
        uint64_t m_frameEpochs[MAX_FRAMES_IN_FLIGHT]{};
        void pollCompletedEpochs() noexcept;
        void initFrameArena();
        void destroyFrameArena() noexcept;
        void reclaimFrameArenaLocked(uint64_t completedEpoch) noexcept;
        static constexpr size_t FRAME_RING_SIZE = 4u * 1024u * 1024u;
        struct FrameArenaOverflow
        {
            uint32_t id = 0u;
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation allocation = VK_NULL_HANDLE;
            uint8_t* mappedPtr = nullptr;
            uint64_t size = 0u;
            uint64_t deviceAddress = 0u;
            uint64_t retireEpoch = 0u;
            bool sealed = false;
        };
        Zero::Mutex m_frameArenaMutex;
        VkBuffer m_frameRingBuffer = VK_NULL_HANDLE;
        VmaAllocation m_frameRingAllocation = VK_NULL_HANDLE;
        uint8_t* m_frameRingMappedPtr = nullptr;
        uint64_t m_frameRingDeviceAddress = 0u;
        FrameRingArena m_frameRingArena;
        std::vector<FrameArenaOverflow> m_frameArenaOverflows;
        uint32_t m_nextFrameOverflowId = 1u;
        uint64_t m_nextTextureVersion = 1;
        void initBindlessTextures();
        void initPipelineCache();
        void savePipelineCache() noexcept;
        vk::raii::PipelineCache m_pipelineCache{ nullptr };
        PipelineCacheKey m_pipelineCacheKey{};
        std::filesystem::path m_pipelineCachePath;
        uint32_t m_bindlessCapacity = 0;
        std::array<vk::raii::Sampler, 4> m_bindlessSamplers{ nullptr, nullptr, nullptr, nullptr };
        vk::raii::DescriptorSetLayout m_bindlessSetLayout{ nullptr };
        vk::raii::DescriptorPool m_bindlessDescriptorPool{ nullptr };
        vk::raii::DescriptorSet m_bindlessDescriptorSet{ nullptr };
        VulkanUIRenderer m_uiRenderer;

        struct FrameCaptureBuffer
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation allocation = VK_NULL_HANDLE;
            void* mapped = nullptr;
            uint32_t width = 0;
            uint32_t height = 0;
            vk::Format format = vk::Format::eUndefined;
            bool armed = false;
            bool ready = false;
        };
        FrameCaptureBuffer m_captureBuffer{};
#ifdef ZERO_ENABLE_PROFILING
        VulkanGpuProfiler m_gpuProfiler;
        RHI::FrameTimingStats m_lastFrameTimings{};
#endif
#ifdef ZERO_ENABLE_TRACY
        TracyVkCtx m_tracyVkCtx = nullptr;
#endif
    private:
        struct FrameFailureSnapshot
        {
            size_t pendingBufferCopyCount = 0;
            uint64_t pendingBufferCopyBytes = 0;
            size_t pendingImageUploadCount = 0;
            size_t drawPacketCount = 0;
            size_t graphStepCount = 0;
            uint64_t transientBytes = 0;
        };
        FrameFailureSnapshot m_frameFailureSnapshot{};
        void logFrameFailureDiagnostics(std::string_view context) const;

        Window* m_Window;
        std::atomic<bool> m_SwapChainDirty{false};
    };
}
