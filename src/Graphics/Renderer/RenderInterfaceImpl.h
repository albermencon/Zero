#pragma once
#include <Engine/Graphics/RenderInterface.h>
#include <Engine/Graphics/RenderResources.h>
#include "Graphics/core/ResourceRegistry.h"
#include <Engine/Thread/Mutex.h>
#include <Engine/Thread/ScopedLock.h>
#include <array>
#include <atomic>
#include <string>
#include <vector>

namespace Zero
{
    struct BufferCreateRequest
    {
        BufferHandle handle;
        BufferDesc desc;
        std::vector<uint8_t> ownedInitialData;
    };

    struct BufferOpRequest
    {
        enum class Type : uint8_t { Update, Copy };
        Type type = Type::Update;
        BufferHandle src;
        BufferHandle dst;
        uint64_t srcOffset = 0;
        uint64_t dstOffset = 0;
        uint64_t size = 0;
        std::vector<uint8_t> data;
    };

    struct TextureOpRequest
    {
        enum class Type : uint8_t { Create, Update, Destroy };
        Type type = Type::Create;
        TextureHandle handle{};
        ImageDesc desc{};
        std::string ownedDebugName;
        uint32_t mipLevel = 0;
        uint32_t arrayLayer = 0;
        uint32_t dstX = 0;
        uint32_t dstY = 0;
        uint32_t dstZ = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depth = 1;
        std::vector<uint8_t> data;
    };

    inline constexpr uint8_t kBufferHostRead  = 1u << 0;
    inline constexpr uint8_t kBufferHostWrite = 1u << 1;

    struct BufferMetadata
    {
        std::atomic<void*> mappedPtr{ nullptr };
        std::atomic<uint64_t> byteSize{ 0 };
        std::atomic<uint8_t> hostAccess{ 0 };
        std::atomic<uint32_t> activeHostAccess{ 0 };

        void Reset() noexcept
        {
            mappedPtr.store(nullptr, std::memory_order_relaxed);
            byteSize.store(0, std::memory_order_relaxed);
            hostAccess.store(0, std::memory_order_relaxed);
            activeHostAccess.store(0, std::memory_order_relaxed);
        }
    };

    static constexpr uint32_t kMaxTextureMipLevels = 16;

    struct TextureMetadata
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depth = 1;
        std::atomic<uint32_t> mipLevels{ 0 };
        uint32_t arrayLayers = 1;
        PixelFormat format = PixelFormat::Undefined;
        uint16_t generation = 0;
        bool alive = false;
        uint64_t stagedUpdates = 0;
        std::array<std::atomic<uint32_t>, kMaxTextureMipLevels> storageBindlessIndices{};

        void Reset() noexcept
        {
            width = 0;
            height = 0;
            depth = 1;
            mipLevels.store(0, std::memory_order_relaxed);
            arrayLayers = 1;
            format = PixelFormat::Undefined;
            generation = 0;
            alive = false;
            stagedUpdates = 0;
            for (auto& slot : storageBindlessIndices)
                slot.store(UINT32_MAX, std::memory_order_relaxed);
        }
    };

    struct PipelineCreateRequest
    {
        PipelineHandle handle;
        GraphicsPipelineDesc desc;
#if defined(ZERO_DEBUG) || defined(ZERO_ENABLE_PROFILING)
        std::string ownedDebugName;
#endif
    };

    struct ComputePipelineCreateRequest
    {
        PipelineHandle handle;
        ComputePipelineDesc desc;
#if defined(ZERO_DEBUG) || defined(ZERO_ENABLE_PROFILING)
        std::string ownedDebugName;
#endif
    };

    struct ResourceDestroyRequest
    {
        uint32_t handleValue; // Raw value, we extract generation and index
        enum class Type { Buffer, Texture, Pipeline } type;
    };

    class Buffer;
    class Texture;
    class Pipeline;

    class RenderInterfaceImpl
    {
    public:
        static RenderInterfaceImpl& Get()
        {
            static RenderInterfaceImpl instance;
            return instance;
        }

        ResourceRegistry<Buffer*, BufferHandle, 65536> bufferRegistry;
        std::array<BufferMetadata, 65536> bufferMeta{};
        uint32_t bindlessCapacity = 0;
        bool supportsSceneDepthSampling = false;
        bool supportsStorageImages = false;
        bool supportsMeshShaders = false;
        ResourceRegistry<Texture*, TextureHandle, 16384> textureRegistry;
        ResourceRegistry<Pipeline*, PipelineHandle, 4096> pipelineRegistry;

        Zero::Mutex queueMutex;
        std::vector<BufferCreateRequest> pendingBuffers;
        std::vector<BufferOpRequest> pendingBufferOps;
        std::vector<TextureOpRequest> pendingTextureOps;
        std::array<TextureMetadata, 16384> textureMeta{};
        std::vector<PipelineCreateRequest> pendingPipelines;
        std::vector<ComputePipelineCreateRequest> pendingComputePipelines;
        std::vector<ResourceDestroyRequest> pendingDestroys;

        std::atomic<uint64_t> totalTextureUploadedBytes{ 0 };
        std::atomic<uint32_t> liveNativeTextures{ 0 };
        std::atomic<uint32_t> pendingTextureCreates{ 0 };
        std::atomic<uint32_t> retiredTexturesPendingFence{ 0 };
        std::atomic<uint32_t> failedTextureRequests{ 0 };

        std::atomic<uint32_t> rgLastScopeCount{ 0 };
        std::atomic<uint32_t> rgLastBarrierCount{ 0 };
        std::atomic<uint64_t> rgLastTransientBytes{ 0 };
        std::atomic<uint64_t> rgPeakTransientBytes{ 0 };
        std::atomic<uint64_t> rgFallbackCount{ 0 };
        std::atomic<uint32_t> rgTransientStoragePerSlot{ 0 };
        std::atomic<uint32_t> rgPersistentStorageCapacity{ 0 };
        std::atomic<uint32_t> rgPersistentStorageUsed{ 0 };
        std::atomic<uint64_t> rgTransientImageAllocations{ 0 };

        void Clear()
        {
            {
                Zero::ScopedLock lock(queueMutex);
                pendingBuffers.clear();
                pendingBufferOps.clear();
                pendingTextureOps.clear();
                for (auto& meta : textureMeta)
                    meta.Reset();
                pendingPipelines.clear();
                pendingComputePipelines.clear();
                pendingDestroys.clear();
            }
            bufferRegistry.ResetAll();
            for (auto& meta : bufferMeta)
                meta.Reset();
            textureRegistry.ResetAll();
            pipelineRegistry.ResetAll();
            pendingTextureCreates.store(0, std::memory_order_relaxed);
            retiredTexturesPendingFence.store(0, std::memory_order_relaxed);
            liveNativeTextures.store(0, std::memory_order_relaxed);
            supportsSceneDepthSampling = false;
            supportsStorageImages = false;
            supportsMeshShaders = false;
            rgLastScopeCount.store(0, std::memory_order_relaxed);
            rgLastBarrierCount.store(0, std::memory_order_relaxed);
            rgLastTransientBytes.store(0, std::memory_order_relaxed);
            rgPeakTransientBytes.store(0, std::memory_order_relaxed);
            rgFallbackCount.store(0, std::memory_order_relaxed);
            rgTransientStoragePerSlot.store(0, std::memory_order_relaxed);
            rgPersistentStorageCapacity.store(0, std::memory_order_relaxed);
            rgPersistentStorageUsed.store(0, std::memory_order_relaxed);
            rgTransientImageAllocations.store(0, std::memory_order_relaxed);
        }
    };
}
